/* sys_thread.c - Linux threads as QNX threads: clone(CLONE_THREAD), TLS, exit, futex.
 *
 * One Linux thread = one QNX thread. The new QNX thread gets its own thread block,
 * then sets the kernel-restored thread pointer to the guest's TLS with
 * ThreadCtl(_NTO_TCTL_TLS_SET_TP) and jumps into the program with the parent's registers
 * (rax = 0, rsp = the new stack), exactly where the parent's clone returns. */
#include <limits.h>
#include <time.h>
#include <sys/syspage.h>
#include "shimx.h"
extern long sc_ns_spent, sc_hits, sc_misses;

struct newthr {
	regs_t regs;
	unsigned long tls, flags;
	int *ctid;
	int tid;
	uint64_t sigmask;
};

static int next_tid;

static int alloc_tid(void)
{
	int n = __atomic_add_fetch(&next_tid, 1, __ATOMIC_RELAXED);
	return 0x20000000 + ((getpid() & 0x1fff) << 16) + (n & 0xffff);
}

/* Load every register from the block and continue at regs->rip on regs->rsp. */
static void __attribute__((noreturn)) jump_to_guest(regs_t *r)
{
	__asm__ volatile(
		"mov %0, %%rcx\n\t"
		"mov 0(%%rcx), %%rdi\n\t mov 8(%%rcx), %%rsi\n\t mov 16(%%rcx), %%rdx\n\t mov 24(%%rcx), %%r10\n\t"
		"mov 32(%%rcx), %%r8\n\t mov 40(%%rcx), %%r9\n\t mov 48(%%rcx), %%rax\n\t mov 56(%%rcx), %%rbx\n\t"
		"mov 64(%%rcx), %%rbp\n\t mov 88(%%rcx), %%r12\n\t mov 96(%%rcx), %%r13\n\t mov 104(%%rcx), %%r14\n\t"
		"mov 112(%%rcx), %%r15\n\t mov 144(%%rcx), %%rsp\n\t jmp *120(%%rcx)\n\t" :: "r"(r) : "memory");
	__builtin_unreachable();
}

static void *thread_start(void *arg)
{
	struct newthr nt = *(struct newthr *)arg;
	free(arg);
	unblock_host_signals();
	struct tb *t = tb_new(nt.tid);
	t->sigmask = nt.sigmask;
	if (nt.flags & LX_CLONE_CHILD_CLEARTID) t->clear_child_tid = nt.ctid;
	if (nt.flags & LX_CLONE_CHILD_SETTID) *nt.ctid = nt.tid;
	tb_set_guest_tp(t, nt.tls);
	regs_t r = nt.regs;
	r.rax = 0;
	rt_leave(t);
	jump_to_guest(&r);
}

static long do_clone_thread(regs_t *c, struct tb *t)
{
	unsigned long flags = c->rdi, stack = c->rsi, tls = c->r8;
	int *ptid = (int *)c->rdx, *ctid = (int *)c->r10;
	if (!(flags & LX_CLONE_VM)) return -LX_EINVAL;
	struct newthr *nt = malloc(sizeof *nt);
	nt->regs = *c;
	nt->regs.rsp = stack;
	nt->tls = (flags & LX_CLONE_SETTLS) ? tls : t->guest_tp;
	nt->flags = flags;
	nt->ctid = ctid;
	nt->tid = alloc_tid();
	nt->sigmask = t->sigmask;
	int tid = nt->tid;
	if (flags & LX_CLONE_PARENT_SETTID) *ptid = tid;
	pthread_attr_t at;
	pthread_attr_init(&at);
	pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
	pthread_attr_setstacksize(&at, 256 << 10);
	pthread_t q;
	int e = pthread_create(&q, &at, thread_start, nt);
	pthread_attr_destroy(&at);
	if (e) { free(nt); return lx_err(e); }
	return tid;
}

static long do_clone_process(regs_t *c, struct tb *t)
{
	unsigned long flags = c->rdi, stack = c->rsi;
	pid_t p = fork();
	if (p < 0) return lx_err(errno);
	if (p == 0) {
		t->tid = getpid();
		sysv_after_fork();
		if (stack) c->rsp = stack;
		if (flags & LX_CLONE_SETTLS) tb_set_guest_tp(t, c->r8);
		if (flags & LX_CLONE_CHILD_SETTID) *(int *)c->r10 = getpid();
		if (flags & LX_CLONE_CHILD_CLEARTID) t->clear_child_tid = (int *)c->r10;
	} else if (flags & LX_CLONE_PARENT_SETTID) {
		*(int *)c->rdx = p;
	}
	return p;
}

static void __attribute__((noreturn)) thread_exit(struct tb *t, int code, int group)
{
	if (group || tb_count() <= 1) {
		if (getenv("SHIMX_STATS"))
			fprintf(stderr, "shimx: %ld sites (%ld fast, %ld wide); calls: %lu trapped, %ld fast; site lists: %ld cached, %ld decoded, %.1f ms\n",
				n_sites, n_fast_sites, n_wide_sites, n_traps, n_fast_calls, sc_hits, sc_misses, sc_ns_spent / 1e6);
		_exit(code & 0xff);
	}
	if (t->clear_child_tid) {
		__atomic_store_n(t->clear_child_tid, 0, __ATOMIC_SEQ_CST);
		futex_wake_addr(t->clear_child_tid, INT_MAX);
	}
	tb_free(t);
	pthread_exit(NULL);
}

long sys_thread(long nr, regs_t *c, struct tb *t)
{
	unsigned long a0 = c->rdi, a1 = c->rsi, a2 = c->rdx, a3 = c->r10, a4 = c->r8, a5 = c->r9;
	switch (nr) {
	case LX_arch_prctl:
		if (a0 == LX_ARCH_SET_FS) { tb_set_guest_tp(t, a1); return 0; }   /* applied by rt_leave */
		if (a0 == LX_ARCH_GET_FS) return GUARD(t, (*(unsigned long *)a1 = t->guest_tp, 0));
		if (a0 == 0x1011 || a0 == 0x1012) return -19;   /* ARCH_GET/SET_CPUID: ENODEV (no CPUID faulting) */
		return -LX_EINVAL;
	case LX_set_tid_address: t->clear_child_tid = (int *)a0; return t->tid;
	case LX_gettid: return t->tid;
	case LX_set_robust_list: return 0;
	case LX_rseq: case LX_clone3: return -LX_ENOSYS;
	case LX_clone:
		return (a0 & LX_CLONE_THREAD) ? do_clone_thread(c, t) : do_clone_process(c, t);
	case LX_exit: thread_exit(t, a0, 0);
	case LX_exit_group: thread_exit(t, a0, 1);
	case LX_futex:
		return futex_op(t, (int *)a0, a1, a2, (const struct timespec *)a3, (int *)a4, a5);
	}
	return SC_NEXT;
}
