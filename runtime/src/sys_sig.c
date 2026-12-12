/* sys_sig.c - Linux signals for the program, built on QNX signals.
 *
 * Dispositions, the blocked mask and the alternate stack are the program's (emulated,
 * per thread). The host only learns which signals the program handles: for those, QNX
 * delivers to sig_host_handler(), which records the signal as pending on the thread. A
 * pending signal is delivered when it is not blocked and the thread runs its own code:
 * at once (the host handler rewrites the interrupted context into a Linux signal frame)
 * or when the runtime returns from a system call. The frame is the Linux x86_64
 * rt_sigframe, so SA_SIGINFO handlers, sigreturn and unwinders work as on Linux.
 * Signals a program sends to itself never leave the process: they are queued on the
 * target thread, and a private QNX signal (SIGRTMAX, the "kick") interrupts it if it
 * is blocked in a QNX call. */
#include <time.h>
#include "shimx.h"

#define LX_SA_NOCLDSTOP 0x1
#define LX_SA_SIGINFO   0x4
#define LX_SA_RESTORER  0x04000000
#define LX_SA_ONSTACK   0x08000000
#define LX_SA_RESTART   0x10000000
#define LX_SA_NODEFER   0x40000000
#define LX_SA_RESETHAND 0x80000000
#define LX_SS_ONSTACK 1
#define LX_SS_DISABLE 2
#define KICK SIGRTMAX
#define BIT(s) (1ULL << ((s) - 1))
#define UNBLOCKABLE (BIT(9) | BIT(19))           /* SIGKILL, SIGSTOP */

static struct lx_sigaction g_act[65];
static unsigned long restorer;                    /* our own sa_restorer: mov $15,%eax; ud2 */

/* Linux struct sigcontext (x86_64), ucontext and rt_sigframe */
struct lx_sigcontext {
	uint64_t r8, r9, r10, r11, r12, r13, r14, r15, rdi, rsi, rbp, rbx, rdx, rax, rcx, rsp, rip, eflags;
	uint16_t cs, gs, fs, ss;
	uint64_t err, trapno, oldmask, cr2, fpstate, reserved1[8];
};
struct lx_ucontext {
	uint64_t uc_flags, uc_link;
	uint64_t ss_sp; int32_t ss_flags, pad; uint64_t ss_size;
	struct lx_sigcontext mc;
	uint64_t sigmask;
};
struct lx_siginfo { int32_t signo, errno_, code, pad; union { struct { int32_t pid, uid, status, pad2; int64_t utime, stime; } c; uint64_t addr; } u; char fill[128 - 48]; };
struct lx_rt_sigframe { uint64_t pretcode; struct lx_ucontext uc; struct lx_siginfo info; };
_Static_assert(sizeof(struct lx_sigcontext) == 256, "sigcontext");
_Static_assert(sizeof(struct lx_siginfo) == 128, "siginfo");

static inline unsigned long rdfs(void) { unsigned long v; __asm__ volatile("rdfsbase %0" : "=r"(v)); return v; }

int guest_handles(int s) { return s > 0 && s < 65 && g_act[s].handler > 1; }

int sig_deliverable(struct tb *t) { return (t->pending & ~(t->sigmask & ~UNBLOCKABLE)) != 0; }

static void set_pending(struct tb *t, int s, int code, int pid, int uid, int status, unsigned long addr)
{
	t->si[s].code = code; t->si[s].pid = pid; t->si[s].uid = uid; t->si[s].status = status; t->si[s].addr = addr;
	__atomic_or_fetch(&t->pending, BIT(s), __ATOMIC_SEQ_CST);
}

/* Is the interrupted context runtime code (one of this thread's runtime stacks)? */
static int ctx_in_runtime(struct tb *t, unsigned long rsp)
{
	if (t->in_runtime) return 1;
	unsigned long a = (unsigned long)t->alt_mem, f = (unsigned long)t->fast_mem;
	return (rsp >= a && rsp < a + ALT_SZ) || (rsp >= f && rsp < f + (64 << 10));
}

void sig_host_handler(int qsig, siginfo_t *si, void *ucv)
{
	struct tb *t = tb_self();
	if (!t) return;
	ucontext_t *uc = ucv;
	int guest_fs = rdfs() != t->rt_tp;
	if (guest_fs) ThreadCtl(_NTO_TCTL_TLS_SET_TP, (void *)t->rt_tp);
	if (verbose > 1) fprintf(stderr, "shimx: [%d] host signal %d in_runtime=%d pending=%#lx mask=%#lx\n", t->tid, qsig, t->in_runtime, (unsigned long)t->pending, (unsigned long)t->sigmask);
	if (qsig != KICK) {
		int s = sig_q2l(qsig);
		int st = si->si_status;
		if (s == 17 && si->si_code == CLD_KILLED) st = sig_q2l(st);
		set_pending(t, s, si->si_code, si->si_pid, si->si_uid, st, (unsigned long)si->si_addr);
	}
	if (!ctx_in_runtime(t, uc->uc_mcontext.cpu.rsp) && sig_deliverable(t))
		sig_deliver(t, &uc->uc_mcontext.cpu, &uc->uc_mcontext.fpu, -1, 0);
	if (guest_fs) ThreadCtl(_NTO_TCTL_TLS_SET_TP, (void *)t->guest_tp);
}

static void default_action(int s)
{
	int q = sig_l2q(s);
	if (!q || s == 17 || s == 23 || s == 28) return;     /* CHLD, URG, WINCH: ignore */
	signal(q, SIG_DFL);
	sigset_t ss; sigemptyset(&ss); sigaddset(&ss, q); sigprocmask(SIG_UNBLOCK, &ss, NULL);
	kill(getpid(), q);
	_exit(128 + s);
}

/* Rewrite the context `c` (+ FPU image) so the thread continues in the handler. */
void sig_deliver(struct tb *t, regs_t *c, void *fpu, long nr, long result)
{
	uint64_t ready = t->pending & ~(t->sigmask & ~UNBLOCKABLE);
	if (!ready) return;
	int s = __builtin_ctzll(ready) + 1;
	__atomic_and_fetch(&t->pending, ~BIT(s), __ATOMIC_SEQ_CST);
	struct lx_sigaction act = g_act[s];
	if (act.handler == 1) return;                     /* ignored meanwhile */
	if (act.handler == 0) { default_action(s); return; }
	if (nr >= 0 && result == -LX_EINTR) {
		if (act.flags & LX_SA_RESTART) { c->rip -= 2; c->rax = nr; }   /* back onto the ud2 site */
	}
	unsigned long sp = c->rsp;
	int on_alt = t->lx_ss_size && sp > t->lx_ss_sp && sp <= t->lx_ss_sp + t->lx_ss_size;
	if ((act.flags & LX_SA_ONSTACK) && t->lx_ss_size && !(t->lx_ss_flags & LX_SS_DISABLE) && !on_alt)
		sp = t->lx_ss_sp + t->lx_ss_size;
	else
		sp -= 128;                                    /* red zone */
	sp = (sp - 512) & ~63UL;                          /* FXSAVE image */
	unsigned long fp = sp;
	sp = ((sp - sizeof(struct lx_rt_sigframe)) & ~15UL) - 8;
	struct lx_rt_sigframe *f = (void *)sp;
	long bad = GUARD(t, ({
		memcpy((void *)fp, fpu, 512);
		memset(f, 0, sizeof *f);
		f->pretcode = (act.flags & LX_SA_RESTORER) ? act.restorer : restorer;
		f->uc.ss_sp = t->lx_ss_sp; f->uc.ss_size = t->lx_ss_size;
		f->uc.ss_flags = t->lx_ss_size ? (on_alt ? LX_SS_ONSTACK : 0) : LX_SS_DISABLE;
		struct lx_sigcontext *m = &f->uc.mc;
		m->r8 = c->r8; m->r9 = c->r9; m->r10 = c->r10; m->r11 = c->r11; m->r12 = c->r12;
		m->r13 = c->r13; m->r14 = c->r14; m->r15 = c->r15; m->rdi = c->rdi; m->rsi = c->rsi;
		m->rbp = c->rbp; m->rbx = c->rbx; m->rdx = c->rdx; m->rax = c->rax; m->rcx = c->rcx;
		m->rsp = c->rsp; m->rip = c->rip; m->eflags = c->rflags; m->cs = 0x33; m->ss = 0x2b;
		m->oldmask = t->suspend_active ? t->suspend_old : t->sigmask; m->cr2 = t->si[s].addr; m->fpstate = fp;
		f->uc.sigmask = t->suspend_active ? t->suspend_old : t->sigmask;
		f->info.signo = s; f->info.code = t->si[s].code;
		if (s == 11 || s == 7 || s == 4 || s == 8) f->info.u.addr = t->si[s].addr;
		else { f->info.u.c.pid = t->si[s].pid; f->info.u.c.uid = t->si[s].uid; f->info.u.c.status = t->si[s].status; }
		0L; }));
	t->suspend_active = 0;
	if (bad) die("cannot write a signal frame for signal %d at %#lx", s, sp);
	t->sigmask |= act.mask;
	if (!(act.flags & LX_SA_NODEFER)) t->sigmask |= BIT(s);
	if (act.flags & LX_SA_RESETHAND) g_act[s].handler = 0;
	c->rsp = sp;
	c->rip = act.handler;
	c->rdi = s;
	c->rsi = (unsigned long)&f->info;
	c->rdx = (unsigned long)&f->uc;
	c->rax = 0;
	c->rflags &= ~0x400UL;                            /* DF clear on entry */
}

long do_rt_sigreturn(struct tb *t, regs_t *c, void *fpu)
{
	struct lx_ucontext *u = (void *)c->rsp;           /* the handler's `ret` popped pretcode */
	long bad = GUARD(t, ({
		struct lx_sigcontext *m = &u->mc;
		c->r8 = m->r8; c->r9 = m->r9; c->r10 = m->r10; c->r11 = m->r11; c->r12 = m->r12;
		c->r13 = m->r13; c->r14 = m->r14; c->r15 = m->r15; c->rdi = m->rdi; c->rsi = m->rsi;
		c->rbp = m->rbp; c->rbx = m->rbx; c->rdx = m->rdx; c->rax = m->rax; c->rcx = m->rcx;
		c->rsp = m->rsp; c->rip = m->rip;
		c->rflags = (c->rflags & ~0xdd5UL) | (m->eflags & 0xdd5UL);
		if (m->fpstate) memcpy(fpu, (void *)m->fpstate, 512);
		t->sigmask = u->sigmask & ~UNBLOCKABLE;
		0L; }));
	if (bad) die("bad signal frame at %#lx", (unsigned long)u);
	return c->rax;
}

void sig_forward_fault(struct tb *t, int s, int code, unsigned long addr, ucontext_t *uc)
{
	regs_t *c = &uc->uc_mcontext.cpu;
	if (t->in_runtime || !guest_handles(s) || (t->sigmask & BIT(s))) {
		fprintf(stderr, "shimx: [%d] %s at rip=%#lx addr=%#lx%s\n", t->tid, s == 4 ? "illegal instruction" : s == 7 ? "bus error" : "segmentation fault",
			(unsigned long)c->rip, addr, t->in_runtime ? " (inside the runtime)" : "");
		default_action(s);
		_exit(128 + s);
	}
	set_pending(t, s, code, 0, 0, 0, addr);
	sig_deliver(t, c, &uc->uc_mcontext.fpu, -1, 0);
}

void sig_queue_self(int s, int code, int pid, int status)
{
	struct tb *t = tb_self();
	if (t && !(t->pending & BIT(s))) set_pending(t, s, code, pid, getuid(), status, 0);
}

/* Queue a signal on a thread of this process and wake it if it waits in a QNX call. */
static long send_self(struct tb *self, struct tb *target, int s)
{
	if (!guest_handles(s)) {
		if (g_act[s].handler == 1 || s == 17 || s == 23 || s == 28) return 0;
		default_action(s);
	}
	set_pending(target, s, -6 /* SI_TKILL */, getpid(), getuid(), 0, 0);
	if (target != self) pthread_kill(target->qtid, KICK);
	return 0;
}

static void host_disposition(int s)
{
	int q = sig_l2q(s);
	if (!q || s == 4 || s == 7 || s == 11) return;    /* the runtime keeps SIGILL/SIGBUS/SIGSEGV */
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sigemptyset(&sa.sa_mask);
	if (g_act[s].handler == 0) sa.sa_handler = SIG_DFL;
	else if (g_act[s].handler == 1) sa.sa_handler = SIG_IGN;
	else {
		sa.sa_sigaction = sig_host_handler;
		sa.sa_flags = SA_SIGINFO | SA_ONSTACK | ((g_act[s].flags & LX_SA_NOCLDSTOP) ? SA_NOCLDSTOP : 0);
	}
	sigaction(q, &sa, NULL);
}

void sig_init(void)
{
	unsigned char *p = mmap(NULL, PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	static const unsigned char code[] = { 0xb8, 0x0f, 0, 0, 0, 0x0f, 0x05 };   /* mov $15,%eax; syscall */
	memcpy(p, code, sizeof code);
	static const uint8_t prev[8] = { 5 };
	site_add((uint64_t)p + 5, prev, NULL);
	mprotect(p, PG, PROT_READ | PROT_EXEC);
	restorer = (unsigned long)p;
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_sigaction = sig_host_handler;
	sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
	sigemptyset(&sa.sa_mask);
	sigaction(KICK, &sa, NULL);
}

long sys_sig(long nr, regs_t *c, struct tb *t)
{
	unsigned long a0 = c->rdi, a1 = c->rsi, a2 = c->rdx, a3 = c->r10;
	switch (nr) {
	case LX_rt_sigaction: {
		if (a0 < 1 || a0 > 64 || a3 != 8) return -LX_EINVAL;
		if ((a0 == 9 || a0 == 19) && a1) return -LX_EINVAL;
		struct lx_sigaction old = g_act[a0], neu;
		if (a1 && GUARD(t, (neu = *(struct lx_sigaction *)a1, 0L))) return -LX_EFAULT;
		if (a2 && GUARD(t, (*(struct lx_sigaction *)a2 = old, 0L))) return -LX_EFAULT;
		if (a1) { neu.mask &= ~UNBLOCKABLE; g_act[a0] = neu; host_disposition(a0); }
		return 0;
	}
	case LX_rt_sigprocmask: {
		uint64_t m = 0, old = t->sigmask;
		if (a3 != 8) return -LX_EINVAL;
		if (a1 && GUARD(t, (m = *(uint64_t *)a1, 0L))) return -LX_EFAULT;
		if (a2 && GUARD(t, (*(uint64_t *)a2 = old, 0L))) return -LX_EFAULT;
		if (a1) {
			if (a0 == 0) t->sigmask |= m;
			else if (a0 == 1) t->sigmask &= ~m;
			else if (a0 == 2) t->sigmask = m;
			else return -LX_EINVAL;
			t->sigmask &= ~UNBLOCKABLE;
		}
		return 0;
	}
	case LX_rt_sigpending: {
		uint64_t p = t->pending & t->sigmask;
		return GUARD(t, (*(uint64_t *)a0 = p, 0L));
	}
	case LX_rt_sigsuspend: {
		uint64_t m;
		if (GUARD(t, (m = *(uint64_t *)a0, 0L))) return -LX_EFAULT;
		t->suspend_old = t->sigmask; t->suspend_active = 1;
		t->sigmask = m & ~UNBLOCKABLE;
		while (!sig_deliverable(t)) usleep(20000);   /* the host handler or a kick ends the sleep */
		return -LX_EINTR;                             /* the handler runs on the way out */
	}
	case 128 /* rt_sigtimedwait */: {
		uint64_t set; long deadline = -1;
		if (a3 != 8) return -LX_EINVAL;
		if (GUARD(t, (set = *(uint64_t *)a0, 0L))) return -LX_EFAULT;
		if (a2) {
			struct timespec ts, now; ts = *(struct timespec *)a2;
			if (ts.tv_nsec < 0 || ts.tv_nsec >= 1000000000 || ts.tv_sec < 0) return -LX_EINVAL;
			clock_gettime(CLOCK_MONOTONIC, &now);
			deadline = (now.tv_sec + ts.tv_sec) * 1000000000L + now.tv_nsec + ts.tv_nsec;
		}
		for (;;) {
			uint64_t ready = t->pending & set;
			if (ready) {
				int s = __builtin_ctzll(ready) + 1;
				__atomic_and_fetch(&t->pending, ~BIT(s), __ATOMIC_SEQ_CST);
				if (a1) {
					int32_t *o = (int32_t *)a1; memset(o, 0, 128);
					o[0] = s; o[2] = t->si[s].code; o[4] = t->si[s].pid; o[5] = t->si[s].uid;
					if (s == 17) o[6] = t->si[s].status;
				}
				return s;
			}
			if (t->pending & ~t->sigmask & ~set) return -LX_EINTR;   /* another signal is deliverable */
			struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
			long n = now.tv_sec * 1000000000L + now.tv_nsec;
			if (deadline >= 0 && n >= deadline) return -LX_EAGAIN;
			usleep(deadline >= 0 && deadline - n < 5000000 ? (deadline - n) / 1000 + 1 : 5000);
		}
	}
	case LX_pause:
		while (!sig_deliverable(t)) usleep(20000);
		return -LX_EINTR;
	case LX_sigaltstack: {
		struct { uint64_t sp; int32_t flags, pad; uint64_t size; } ns, os;
		os.sp = t->lx_ss_sp; os.size = t->lx_ss_size; os.pad = 0;
		os.flags = t->lx_ss_size ? ((c->rsp > t->lx_ss_sp && c->rsp <= t->lx_ss_sp + t->lx_ss_size) ? LX_SS_ONSTACK : t->lx_ss_flags) : LX_SS_DISABLE;
		if (a0 && GUARD(t, (ns = *(typeof(ns) *)a0, 0L))) return -LX_EFAULT;
		if (a1 && GUARD(t, (*(typeof(os) *)a1 = os, 0L))) return -LX_EFAULT;
		if (a0) {
			if (os.flags == LX_SS_ONSTACK) return -LX_EPERM;
			if (ns.flags & LX_SS_DISABLE) { t->lx_ss_size = 0; t->lx_ss_flags = LX_SS_DISABLE; }
			else { t->lx_ss_sp = ns.sp; t->lx_ss_size = ns.size; t->lx_ss_flags = 0; }
		}
		return 0;
	}
	case LX_kill: case LX_tgkill: case LX_tkill: {
		long pid = nr == LX_tkill ? lx_getpid() : (long)(int)a0;
		long tid = nr == LX_kill ? 0 : (long)(int)(nr == LX_tkill ? a0 : a1);
		int s = nr == LX_tgkill ? (int)a2 : (int)a1;
		if (s < 0 || s > 64) return -LX_EINVAL;
		if (nr != LX_kill) {
			/* tgkill/tkill address one thread: never a process group or "every process" */
			if (pid <= 0 || tid <= 0) return -LX_EINVAL;
			if (pid != lx_getpid()) {
				if (tid != pid) return -3 /* ESRCH: threads of other processes are not addressable */;
				int q = s ? sig_l2q(s) : 0;
				if (s && !q) return -LX_EINVAL;
				return R(kill(pid, q));
			}
		}
		if (pid == lx_getpid()) {
			struct tb *target = tid ? tb_by_tid(tid) : t;
			if (!target) return -3 /* ESRCH */;
			if (!s) return 0;
			return send_self(t, target, s);
		}
		int q = s ? sig_l2q(s) : 0;
		if (s && !q) return -LX_EINVAL;
		return R(kill(pid, q));
	}
	}
	return SC_NEXT;
}
