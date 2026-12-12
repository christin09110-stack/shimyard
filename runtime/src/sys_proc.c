/* sys_proc.c - processes, identity, limits, system information. */
#include <sys/wait.h>
#include <sys/utsname.h>
#include <sys/resource.h>
#include <sys/syspage.h>
#include <time.h>
#include <grp.h>
#include <sys/time.h>
#include "shimx.h"

static long sys_wait4(long pid, int *status, long opt, void *ru)
{
	int st = 0, q = 0;
	if (opt & LX_WNOHANG) q |= WNOHANG;
	if (opt & LX_WUNTRACED) q |= WUNTRACED;
	pid_t r = waitpid(pid, &st, q);
	if (r < 0) return lx_err(errno);
	if (status && r > 0) *status = wstatus_q2l(st);
	/* QNX sends no SIGCHLD for a child that a blocked waitpid() reaps (measured: 20 of 20
	 * missed natively). Linux always sends it, so queue it here. */
	if (r > 0 && guest_handles(17)) sig_queue_self(17, WIFEXITED(st) ? 1 : 2, r, WIFEXITED(st) ? WEXITSTATUS(st) : sig_q2l(WTERMSIG(st)));
	if (ru) memset(ru, 0, 144);
	return r;
}

int lx_getpid(void) { return getpid(); }

/* SHIMX_UID_VIEW=N: the program sees N as its uid/gid ("root inside"), QNX keeps checking the real ids */
int id_view(int real)
{
	static int v = -2;
	if (v == -2) { const char *e = getenv("SHIMX_UID_VIEW"); v = e ? atoi(e) : -1; }
	return v >= 0 ? v : real;
}

/* Re-exec this runtime on a new program (Linux execve). */
long do_execve(const char *path, char *const *argv, char *const *envp)
{
	char pb[1024];
	const char *hp = gp(path, pb);
	if (access(hp, X_OK) < 0) return lx_err(errno);
	int argc = 0; while (argv && argv[argc]) argc++;
	char **nv = calloc(argc + 8, sizeof *nv);
	int k = 0;
	nv[k++] = g_self;
	if (g_root[0]) { nv[k++] = "-r"; nv[k++] = (char *)g_root; }
	nv[k++] = "-a"; nv[k++] = argc ? argv[0] : (char *)path;   /* guest argv[0] */
	nv[k++] = (char *)path;
	for (int i = 1; i < argc; i++) nv[k++] = argv[i];
	nv[k] = NULL;
	execve(g_self, nv, envp);
	long e = lx_err(errno);
	free(nv);
	return e;
}

long sys_proc(long nr, regs_t *c, struct tb *t)
{
	unsigned long a0 = c->rdi, a1 = c->rsi, a2 = c->rdx, a3 = c->r10, a4 = c->r8, a5 = c->r9;
	(void)a3; (void)a4; (void)a5; (void)t;
	switch (nr) {
	case LX_getpid: return getpid();
	case LX_getppid: return getppid();
	case LX_getuid: return id_view(getuid());
	case LX_geteuid: return id_view(geteuid());
	case LX_getgid: return id_view(getgid());
	case LX_getegid: return id_view(getegid());
	case LX_setuid: return R(setuid(a0));
	case LX_setgid: return R(setgid(a0));
	case LX_getgroups: return R(getgroups(a0, (gid_t *)a1));
	case 116 /* setgroups */: return R(setgroups(a0, (gid_t *)a1));
	case 113 /* setreuid */: return R(setreuid((int)a0, (int)a1));
	case 114 /* setregid */: return R(setregid((int)a0, (int)a1));
	case 117 /* setresuid */: {
		uid_t r = a0, e = a1, s = a2;
		if ((int)r != -1 || (int)s != -1) { if (setreuid((int)r, (int)e) < 0) return lx_err(errno); return 0; }
		return (int)e == -1 ? 0 : R(seteuid(e));
	}
	case 119 /* setresgid */: {
		gid_t r = a0, e = a1, s = a2;
		if ((int)r != -1 || (int)s != -1) { if (setregid((int)r, (int)e) < 0) return lx_err(errno); return 0; }
		return (int)e == -1 ? 0 : R(setegid(e));
	}
	case 118 /* getresuid */: *(uint32_t *)a0 = id_view(getuid()); *(uint32_t *)a1 = id_view(geteuid()); *(uint32_t *)a2 = id_view(geteuid()); return 0;
	case 120 /* getresgid */: *(uint32_t *)a0 = id_view(getgid()); *(uint32_t *)a1 = id_view(getegid()); *(uint32_t *)a2 = id_view(getegid()); return 0;
	case 101 /* ptrace */: return -LX_EPERM;
	case 135 /* personality */: return (unsigned)a0 == 0xffffffffu || a0 == 0 ? 0 : -LX_EINVAL;
	case 159 /* adjtimex */: case 305 /* clock_adjtime */: {
		/* reading is free; any adjustment goes to QNX's clock_settime so the security policy decides */
		unsigned *tx = (unsigned *)(nr == 159 ? a0 : a1);
		if (nr == 305 && (int)a0 != 0) return -LX_EINVAL;
		if (tx[0] == 0) { struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); long *l = (long *)tx; l[9] = ts.tv_sec; l[10] = ts.tv_nsec / 1000; return 0; }
		struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
		return clock_settime(CLOCK_REALTIME, &ts) < 0 ? lx_err(errno) : 0;
	}
	case 122 /* setfsuid */: { long old = geteuid(); if ((int)a0 != -1) seteuid(a0); return old; }
	case 123 /* setfsgid */: { long old = getegid(); if ((int)a0 != -1) setegid(a0); return old; }
	case LX_setpgid: return R(setpgid(a0, a1));
	case LX_getpgid: return R(getpgid(a0));
	case LX_getpgrp: return R(getpgrp());
	case LX_setsid: return R(setsid());
	case LX_getsid: return R(getsid(a0));
	case LX_uname: {
		struct utsname u; uname(&u);
		struct lx_utsname *l = (void *)a0; memset(l, 0, sizeof *l);
		strcpy(l->sysname, "Linux");
		snprintf(l->nodename, 65, "%s", u.nodename);
		strcpy(l->release, "6.1.0-shimx");
		snprintf(l->version, 65, "#1 SMP shimx on %s %s", u.sysname, u.release);
		strcpy(l->machine, "x86_64");
		strcpy(l->domainname, "(none)");
		return 0;
	}
	case LX_sysinfo: {
		struct lx_sysinfo *s = (void *)a0; memset(s, 0, sizeof *s);
		struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); s->uptime = ts.tv_sec;
		s->totalram = (uint64_t)sysconf(_SC_PHYS_PAGES) * PG; s->freeram = s->totalram / 2;
		s->procs = 1; s->mem_unit = 1;
		return 0;
	}
	case LX_getrlimit: case LX_prlimit64: {
		long res = nr == LX_getrlimit ? a0 : a1;
		void *newl = nr == LX_getrlimit ? NULL : (void *)a2, *old = nr == LX_getrlimit ? (void *)a1 : (void *)a3;
		if (nr == LX_prlimit64 && a0 && a0 != (unsigned long)getpid()) return -LX_EPERM;
		int q = rlim_l2q(res);
		if (q < 0) { if (old) { ((uint64_t *)old)[0] = ((uint64_t *)old)[1] = ~0ULL; } return 0; }
		if (old) {
			struct rlimit r; getrlimit(q, &r);
			if (res == 3) { r.rlim_cur = 8UL << 20; r.rlim_max = RLIM_INFINITY; }   /* our main stack is 8 MiB */
			((uint64_t *)old)[0] = r.rlim_cur == RLIM_INFINITY ? ~0ULL : r.rlim_cur;
			((uint64_t *)old)[1] = r.rlim_max == RLIM_INFINITY ? ~0ULL : r.rlim_max;
		}
		if (newl && res != 3) { struct rlimit r = { ((uint64_t *)newl)[0], ((uint64_t *)newl)[1] }; setrlimit(q, &r); }
		return 0;
	}
	case LX_setrlimit: return 0;
	case LX_getrusage: memset((void *)a1, 0, 144); return 0;
	case LX_getrandom: {
		int fd = open("/dev/urandom", O_RDONLY); if (fd < 0) return lx_err(errno);
		ssize_t n = read(fd, (void *)a0, a1); close(fd); return R(n);
	}
	case LX_prctl: {
		static char name[16] = "";
		switch (a0) {
		case 1 /* PR_SET_PDEATHSIG */: case 4 /* PR_SET_DUMPABLE */: case 8 /* PR_SET_KEEPCAPS */:
		case 36 /* PR_SET_CHILD_SUBREAPER */: case 38 /* PR_SET_NO_NEW_PRIVS */: return 0;
		case 2 /* PR_GET_PDEATHSIG */: if (a1) *(int *)a1 = 0; return 0;
		case 3 /* PR_GET_DUMPABLE */: return 1;
		case 7 /* PR_GET_KEEPCAPS */: case 39 /* PR_GET_NO_NEW_PRIVS */: case 37: return 0;
		case 15 /* PR_SET_NAME */: strncpy(name, (char *)a1, 15); return 0;
		case 16 /* PR_GET_NAME */: memcpy((char *)a1, name, 16); return 0;
		case 23 /* PR_CAPBSET_READ */: return a1 <= 40 ? 1 : -LX_EINVAL;
		case 29 /* PR_SET_TIMERSLACK */: return 0;
		case 30 /* PR_GET_TIMERSLACK */: return 50000;
		case 21 /* PR_GET_SECCOMP */: return 0;
		case 22 /* PR_SET_SECCOMP */: return -LX_EINVAL;
		case 26 /* PR_SET_TSC */: case 25 /* PR_GET_TSC */: return a0 == 25 ? (*(int *)a1 = 1, 0) : 0;
		}
		return -LX_EINVAL;
	}
	case LX_alarm: {
		/* Linux rounds the time left up to whole seconds (QNX truncates) */
		struct itimerval nv = { { 0, 0 }, { (long)a0, 0 } }, ov;
		if (setitimer(ITIMER_REAL, &nv, &ov) < 0) return lx_err(errno);
		long sec = ov.it_value.tv_sec;
		if (ov.it_value.tv_usec >= 500000 || (!sec && ov.it_value.tv_usec)) sec++;
		return sec;
	}
	case LX_wait4: return sys_wait4((long)a0, (int *)a1, a2, (void *)a3);
	case 247 /* waitid */: {
		if (a0 > 2) return -LX_EINVAL;
		if (!(a3 & (4 | 2 | 8))) return -LX_EINVAL;   /* one of WEXITED/WSTOPPED/WCONTINUED */
		int q = ((a3 & 4) ? WEXITED : 0) | ((a3 & 2) ? WSTOPPED : 0) | ((a3 & 8) ? WCONTINUED : 0) |
			((a3 & 1) ? WNOHANG : 0) | ((a3 & 0x1000000) ? WNOWAIT : 0);
		siginfo_t si; memset(&si, 0, sizeof si);
		idtype_t it = a0 == 0 ? P_ALL : a0 == 1 ? P_PID : P_PGID;
		if (waitid(it, a1, &si, q) < 0) return lx_err(errno);
		if (a2) {
			int32_t *o = (int32_t *)a2;
			memset(o, 0, 128);
			if (si.si_pid) {
				o[0] = 17; o[2] = si.si_code; o[4] = si.si_pid; o[5] = si.si_uid;
				o[6] = (si.si_code == CLD_EXITED) ? si.si_status : sig_q2l(si.si_status);
			}
		}
		if (a4) memset((void *)a4, 0, 144);
		return 0;
	}
	case LX_fork: case LX_vfork: {
		pid_t p = fork();
		if (p < 0) return lx_err(errno);
		if (p == 0) { t->tid = getpid(); sysv_after_fork(); }   /* the child is single-threaded: its tid is its pid */
		return p;
	}
	case LX_execve: return do_execve((char *)a0, (char **)a1, (char **)a2);
	}
	return SC_NEXT;
}
