/* dispatch.c - one Linux system call: route it to its group, then handle the two
 * retries the QNX host needs (EFAULT on lazily committed memory, EINTR from a signal
 * that the program does not see). */
#include "shimx.h"

long sys_gpu(long nr, regs_t *c, struct tb *t);   /* runtime/gpu/shim/sys_gpu.c: DRM ioctls */
static long (*const groups[])(long, regs_t *, struct tb *) = {
	sys_gpu, sys_fs, sys_mem, sys_time, sys_proc, sys_thread, sys_sig, sys_net, sys_event, sys_sched, sys_sysv, sys_misc,
};

static long run(long nr, regs_t *c, struct tb *t)
{
	sigjmp_buf jb;
	sigjmp_buf *old = t->efault;
	if (sigsetjmp(jb, 0)) { t->efault = old; return -LX_EFAULT; }   /* a handler touched a bad guest pointer */
	t->efault = &jb;
	long r = SC_NEXT;
	for (unsigned i = 0; i < sizeof groups / sizeof groups[0] && r == SC_NEXT; i++)
		r = groups[i](nr, c, t);
	t->efault = old;
	if (r == SC_NEXT) {
		V("unimplemented syscall %ld\n", nr);
		r = -LX_ENOSYS;
	}
	return r;
}

/* QNX reports EFAULT (no fault) when a kernel call touches a page we have not committed */
static int commit_args(regs_t *c)
{
	unsigned long a[6] = { c->rdi, c->rsi, c->rdx, c->r10, c->r8, c->r9 }, span = 64 << 10;
	for (int i = 0; i < 6; i++) if (a[i] > span && a[i] < (256UL << 20)) span = a[i];
	int n = 0;
	for (int i = 0; i < 6; i++) if (a[i] >= 0x10000) n += lazy_commit_range(a[i], span);
	return n;
}

long dispatch(regs_t *c, struct tb *t)
{
	long nr = c->rax, r;
	int efault_retry = 1;
	for (;;) {
		r = run(nr, c, t);
		if (r == -LX_EFAULT && efault_retry && commit_args(c)) { efault_retry = 0; continue; }
		if (r == -LX_EINTR && !sig_deliverable(t) && nr != LX_rt_sigsuspend && nr != LX_pause) continue;
		return r;
	}
}
