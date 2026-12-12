/* vfork.c - Linux vfork / clone(CLONE_VM|CLONE_VFORK) + execve as one QNX posix_spawn.
 *
 * QNX's vfork() is fork(), and a fork copies the whole committed address space of the runtime
 * and the program. A vfork child almost always only rearranges descriptors and signals and then
 * calls execve. So shimx does not fork at vfork: it saves the parent's registers and FPU state
 * and lets the same thread go on as the "child" (sharing memory, as a real vfork does). The child's
 * calls that posix_spawn can express are recorded instead of performed: close, dup2/dup3,
 * rt_sigprocmask, rt_sigaction to SIG_DFL/SIG_IGN, setpgid. At execve shimx starts the new
 * program with posix_spawn (file actions, signal mask and defaults, process group) and resumes
 * the parent with the new pid as vfork's result. Any other call in child mode (exit after a
 * failed exec included) falls back to a real fork at that point: the QNX parent resumes from the
 * saved registers, the QNX child performs the recorded calls for real and carries on. */
#include <spawn.h>
#include "shimx.h"

#define MAXACT 64
struct vf {
	regs_t regs;                 /* the parent, right after its vfork/clone call */
	unsigned char fpu[1024];
	uint64_t mask;               /* the child's emulated signal mask */
	uint64_t sigdef, sigign;     /* reset to SIG_DFL / set to SIG_IGN in the child */
	int pgrp;                    /* -1: unchanged */
	int nact;
	struct { int op, a, b; } act[MAXACT];   /* op 0: close(a), 1: dup2(a, b) */
};

int vfork_begin(struct tb *t, ucontext_t *uc)
{
	regs_t *c = &uc->uc_mcontext.cpu;
	unsigned long flags = c->rax == LX_vfork ? (LX_CLONE_VM | LX_CLONE_VFORK) : c->rdi;
	if (getenv("SHIMX_REALFORK")) return 0;
	if ((flags & (LX_CLONE_VM | LX_CLONE_VFORK)) != (LX_CLONE_VM | LX_CLONE_VFORK) || (flags & LX_CLONE_THREAD)) return 0;
	if (flags & (LX_CLONE_SETTLS | LX_CLONE_PARENT_SETTID | LX_CLONE_CHILD_SETTID | LX_CLONE_CHILD_CLEARTID)) return 0;
	if (tb_count() > 1) return 0;                 /* other threads would see the child's writes run on */
	struct vf *v = t->vf ? t->vf : (t->vf = malloc(sizeof *v));
	v->regs = *c;
	memcpy(v->fpu, &uc->uc_mcontext.fpu, sizeof v->fpu);
	v->mask = t->sigmask;
	v->sigdef = v->sigign = 0;
	v->pgrp = -1;
	v->nact = 0;
	t->vf_active = 1;
	if (c->rax == LX_clone && c->rsi) c->rsp = c->rsi;   /* clone(CLONE_VM|CLONE_VFORK, stack) */
	c->rax = 0;                                          /* we are the child now */
	return 1;
}

/* go back to being the parent: vfork returns `result` */
static void resume_parent(struct tb *t, ucontext_t *uc, long result)
{
	struct vf *v = t->vf;
	uc->uc_mcontext.cpu = v->regs;
	memcpy(&uc->uc_mcontext.fpu, v->fpu, sizeof v->fpu);
	uc->uc_mcontext.cpu.rax = result;
	t->vf_active = 0;
}

static void apply_for_real(struct tb *t)
{
	struct vf *v = t->vf;
	for (int i = 0; i < v->nact; i++) {
		if (v->act[i].op == 0) close(v->act[i].a);
		else dup2(v->act[i].a, v->act[i].b);
	}
	if (v->pgrp >= 0) setpgid(0, v->pgrp);
	t->sigmask = v->mask;
	for (int s = 1; s < 65; s++) {
		int q = sig_l2q(s);
		if (!q || s == 4 || s == 7 || s == 11) continue;
		if (v->sigdef & (1ULL << (s - 1))) signal(q, SIG_DFL);
		if (v->sigign & (1ULL << (s - 1))) signal(q, SIG_IGN);
	}
}

static long vf_spawn(struct tb *t, const char *path, char *const *argv, char *const *envp)
{
	struct vf *v = t->vf;
	char pb[1024];
	const char *hp = gp(path, pb);
	if (access(hp, X_OK) < 0) return lx_err(errno);
	int argc = 0; while (argv && argv[argc]) argc++;
	char **nv = calloc(argc + 8, sizeof *nv);
	int k = 0;
	nv[k++] = g_self;
	if (g_root[0]) { nv[k++] = "-r"; nv[k++] = (char *)g_root; }
	nv[k++] = "-a"; nv[k++] = argc ? argv[0] : (char *)path;
	nv[k++] = (char *)path;
	for (int i = 1; i < argc; i++) nv[k++] = argv[i];
	nv[k] = NULL;
	posix_spawn_file_actions_t fa;
	posix_spawnattr_t at;
	posix_spawn_file_actions_init(&fa);
	posix_spawnattr_init(&at);
	for (int i = 0; i < v->nact; i++) {
		if (v->act[i].op == 0) posix_spawn_file_actions_addclose(&fa, v->act[i].a);
		else posix_spawn_file_actions_adddup2(&fa, v->act[i].a, v->act[i].b);
	}
	short fl = 0;
	sigset_t def; sigemptyset(&def);
	for (int s = 1; s < 65; s++) {
		int q = sig_l2q(s);
		if (q && (v->sigdef & (1ULL << (s - 1)))) sigaddset(&def, q);
	}
	fl |= POSIX_SPAWN_SETSIGDEF;
	posix_spawnattr_setsigdefault(&at, &def);
	if (v->pgrp >= 0) { fl |= POSIX_SPAWN_SETPGROUP; posix_spawnattr_setpgroup(&at, v->pgrp); }
	posix_spawnattr_setflags(&at, fl);
	pid_t pid;
	int e = posix_spawn(&pid, g_self, &fa, &at, nv, envp);
	posix_spawn_file_actions_destroy(&fa);
	posix_spawnattr_destroy(&at);
	free(nv);
	return e ? lx_err(e) : pid;
}

/* A system call made in vfork-child mode. Returns 1 if handled (uc updated), 0 if the call should
 * now be dispatched normally (after a fallback fork, in the QNX child). */
int vfork_child_call(struct tb *t, ucontext_t *uc, long nr)
{
	struct vf *v = t->vf;
	regs_t *c = &uc->uc_mcontext.cpu;
	unsigned long a0 = c->rdi, a1 = c->rsi, a2 = c->rdx, a3 = c->r10;
	long r = 0;
	switch (nr) {
	case LX_close:
		if (v->nact == MAXACT) goto fallback;
		v->act[v->nact].op = 0; v->act[v->nact].a = a0; v->nact++;
		goto done;
	case LX_dup2: case LX_dup3:
		if (v->nact == MAXACT || a0 == a1) goto fallback;
		v->act[v->nact].op = 1; v->act[v->nact].a = a0; v->act[v->nact].b = a1; v->nact++;
		r = a1;
		goto done;
	case LX_rt_sigprocmask: {
		if (a3 != 8) goto fallback;
		uint64_t m = a1 ? *(uint64_t *)a1 : 0;
		if (a2) *(uint64_t *)a2 = v->mask;
		if (a1) { if (a0 == 0) v->mask |= m; else if (a0 == 1) v->mask &= ~m; else v->mask = m; }
		goto done;
	}
	case LX_rt_sigaction: {
		if (a0 < 1 || a0 > 64 || a0 == 9 || a0 == 19) goto fallback;
		if (a2) memset((void *)a2, 0, 32);          /* old action: what the child sees after its resets */
		if (a1) {
			uint64_t h = *(uint64_t *)a1;
			if (h > 1) goto fallback;
			if (h == 0) v->sigdef |= 1ULL << (a0 - 1); else v->sigign |= 1ULL << (a0 - 1);
		}
		goto done;
	}
	case LX_setpgid:
		if (a0 != 0) goto fallback;
		v->pgrp = a1;
		goto done;
	case LX_execve:
		r = vf_spawn(t, (char *)a0, (char **)a1, (char **)a2);
		if (r < 0) goto done;                         /* the child sees the error, as from execve */
		resume_parent(t, uc, r);
		return 1;
	}
fallback: {
		pid_t pid = fork();
		if (pid < 0) { r = lx_err(errno); goto done; }
		if (pid > 0) { resume_parent(t, uc, pid); return 1; }
		t->vf_active = 0;
		t->tid = getpid();
		sysv_after_fork();
		apply_for_real(t);
		return 0;
	}
done:
	c->rax = r;
	return 1;
}
