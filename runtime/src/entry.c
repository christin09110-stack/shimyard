/* entry.c - how control gets from the Linux program into the runtime and back.
 *
 * Two ways in:
 *  - trap path: every patched site is `ud2`; SIGILL lands in on_sigill() with the full
 *    register context.
 *  - fast path: a site of the form `mov $nr,%eax; syscall` jumps to a per-site stub that
 *    calls shimx_fast_entry (below).
 *
 * The thread pointer: the program owns FS for real (ThreadCtl(_NTO_TCTL_TLS_SET_TP) sets
 * the value the QNX kernel restores). On every way in we find this thread's block by the
 * current FS base (RDFSBASE, no memory access through %fs), switch the TP to the runtime's,
 * and switch it back on the way out. */
#include "shimx.h"

/* ---- thread blocks, looked up by the guest's FS base ---- */
#define TBN 1024
unsigned long shimx_tb_keys[TBN];            /* 0 = empty, 1 = deleted */
struct tb *shimx_tb_vals[TBN];
static struct tb *tb_list;
static pthread_mutex_t tb_lock = PTHREAD_MUTEX_INITIALIZER;

_Static_assert(offsetof(struct tb, guest_tp) == TB_GUEST_TP, "asm offset");
_Static_assert(offsetof(struct tb, fast_saved_rsp) == TB_SAVED_RSP, "asm offset");
_Static_assert(offsetof(struct tb, fast_stack_top) == TB_STACK_TOP, "asm offset");
_Static_assert(offsetof(struct tb, in_runtime) == TB_IN_RUNTIME, "asm offset");

static inline unsigned long rdfs(void) { unsigned long v; __asm__ volatile("rdfsbase %0" : "=r"(v)); return v; }
static inline unsigned tb_hash(unsigned long tp) { return (tp >> 4) & (TBN - 1); }

/* Safe before the TP switch: touches only globals. */
struct tb *tb_self(void)
{
	unsigned long tp = rdfs();
	for (unsigned h = tb_hash(tp), n = 0; n < TBN; n++, h = (h + 1) & (TBN - 1)) {
		unsigned long k = shimx_tb_keys[h];
		if (k == tp) return shimx_tb_vals[h];
		if (!k) break;
	}
	for (struct tb *t = tb_list; t; t = t->next)   /* FS holds a runtime TP: inside the runtime */
		if (t->rt_tp == tp) return t;
	return NULL;
}

static void key_del(unsigned long tp)
{
	for (unsigned h = tb_hash(tp), n = 0; n < TBN; n++, h = (h + 1) & (TBN - 1)) {
		if (shimx_tb_keys[h] == tp) { shimx_tb_keys[h] = 1; return; }
		if (!shimx_tb_keys[h]) return;
	}
}

void tb_set_guest_tp(struct tb *t, unsigned long tp)
{
	pthread_mutex_lock(&tb_lock);
	if (t->guest_tp && t->guest_tp != tp) key_del(t->guest_tp);
	t->guest_tp = tp;
	unsigned h = tb_hash(tp);
	while (shimx_tb_keys[h] > 1 && shimx_tb_keys[h] != tp) h = (h + 1) & (TBN - 1);
	shimx_tb_vals[h] = t;
	__atomic_store_n(&shimx_tb_keys[h], tp, __ATOMIC_RELEASE);
	pthread_mutex_unlock(&tb_lock);
}

struct tb *tb_new(int tid)
{
	struct tb *t = calloc(1, sizeof *t);
	t->rt_tp = rdfs();
	t->tid = tid;
	t->qtid = pthread_self();
	t->fast_mem = malloc(64 << 10);
	t->fast_stack_top = ((unsigned long)t->fast_mem + (64 << 10)) & ~63UL;
	thread_signal_setup(t);
	pthread_mutex_lock(&tb_lock);
	t->next = tb_list; tb_list = t;
	pthread_mutex_unlock(&tb_lock);
	tb_set_guest_tp(t, t->rt_tp);   /* until the program sets its own */
	return t;
}

void tb_free(struct tb *t)
{
	pthread_mutex_lock(&tb_lock);
	key_del(t->guest_tp);
	for (struct tb **pp = &tb_list; *pp; pp = &(*pp)->next)
		if (*pp == t) { *pp = t->next; break; }
	pthread_mutex_unlock(&tb_lock);
	/* the stacks stay allocated: this thread may still be running on them */
}

struct tb *tb_by_tid(int tid)
{
	struct tb *r = NULL;
	pthread_mutex_lock(&tb_lock);
	for (struct tb *t = tb_list; t; t = t->next) if (t->tid == tid) { r = t; break; }
	pthread_mutex_unlock(&tb_lock);
	return r;
}

int tb_count(void)
{
	int n = 0;
	pthread_mutex_lock(&tb_lock);
	for (struct tb *t = tb_list; t; t = t->next) n++;
	pthread_mutex_unlock(&tb_lock);
	return n;
}

void rt_enter(struct tb *t) { if (t->guest_tp != t->rt_tp) ThreadCtl(_NTO_TCTL_TLS_SET_TP, (void *)t->rt_tp); }
void rt_leave(struct tb *t) { if (t->guest_tp != t->rt_tp) ThreadCtl(_NTO_TCTL_TLS_SET_TP, (void *)t->guest_tp); }

void thread_signal_setup(struct tb *t)
{
	stack_t alt = { .ss_sp = malloc(ALT_SZ), .ss_size = ALT_SZ, .ss_flags = 0 };
	t->alt_mem = alt.ss_sp;
	sigaltstack(&alt, NULL);
}

/* ---- fast path ---- */
struct fast_frame { regs_t regs; };
int shimx_fast_full_resume;   /* unused marker kept for the debugger */

/* Returns 0: plain return to the stub, 1: resume at regs->rip/rsp with every register. */
long shimx_fast_dispatch(regs_t *c, struct tb *t, void *xsave)
{
	rt_enter(t);
	n_fast_calls++;
	long nr = c->rax;
	c->rip = stub_resume_ip(c->rip);   /* the asm stored the return address into the stub */
	if (nr == LX_clone || nr == LX_clone3 || nr == LX_vfork || nr == LX_rt_sigreturn || t->vf_active) {
		/* needs the full trapped context: resume on the ud2 site with every register as it was */
		c->rip -= 2;
		rt_leave(t);
		return 1;
	}
	if (verbose > 1) fprintf(stderr, "shimx: [%d] fast syscall %ld (%#lx, %#lx, %#lx, %#lx)\n", t->tid, nr, (unsigned long)c->rdi, (unsigned long)c->rsi, (unsigned long)c->rdx, (unsigned long)c->r10);
	long r = dispatch(c, t);
	if (verbose > 1 && r < 0 && r > -4096) fprintf(stderr, "shimx: [%d]   -> %ld\n", t->tid, r);
	c->rax = r;
	int full = 0;
	if (sig_deliverable(t)) { sig_deliver(t, c, xsave, nr, r); full = 1; }
	rt_leave(t);
	return full;
}

/* Stack on entry: [ret into stub][saved rflags][128-byte red zone][guest data...].
 * Register block layout = X86_64_CPU_REGISTERS: rdi 0, rsi 8, rdx 16, r10 24, r8 32, r9 40,
 * rax 48, rbx 56, rbp 64, rcx 72, r11 80, r12 88, r13 96, r14 104, r15 112, rip 120,
 * cs 128, rflags 136, rsp 144, ss 152. */
__asm__(
	".text\n.globl shimx_fast_entry\n.type shimx_fast_entry,@function\n"
	"shimx_fast_entry:\n"
	"	push %rax\n"
	"	rdfsbase %r11\n"
	"	mov %r11, %rcx\n shr $4, %rcx\n and $1023, %ecx\n"
	"1:	lea shimx_tb_keys(%rip), %rax\n"
	"	mov (%rax,%rcx,8), %rax\n"
	"	cmp %rax, %r11\n je 2f\n"
	"	test %rax, %rax\n jz shimx_fast_miss\n"
	"	inc %ecx\n and $1023, %ecx\n jmp 1b\n"
	"2:	lea shimx_tb_vals(%rip), %rax\n"
	"	mov (%rax,%rcx,8), %r11\n"
	"	pop %rax\n"
	"	mov %rsp, 16(%r11)\n"
	"	movl $1, 32(%r11)\n"
	"	mov 24(%r11), %rsp\n"
	"	sub $160, %rsp\n"
	"	mov %rdi, 0(%rsp)\n mov %rsi, 8(%rsp)\n mov %rdx, 16(%rsp)\n mov %r10, 24(%rsp)\n"
	"	mov %r8, 32(%rsp)\n mov %r9, 40(%rsp)\n mov %rax, 48(%rsp)\n mov %rbx, 56(%rsp)\n"
	"	mov %rbp, 64(%rsp)\n mov %r12, 88(%rsp)\n mov %r13, 96(%rsp)\n mov %r14, 104(%rsp)\n mov %r15, 112(%rsp)\n"
	"	mov %r11, %r12\n"
	"	mov 16(%r12), %rcx\n"
	"	mov (%rcx), %rax\n mov %rax, 120(%rsp)\n"         /* return address into the stub */
	"	mov 8(%rcx), %rax\n mov %rax, 136(%rsp)\n"        /* guest rflags (pushed by the stub) */
	"	lea 144(%rcx), %rax\n mov %rax, 144(%rsp)\n"      /* guest rsp at the syscall */
	"	mov 48(%rsp), %rax\n"
	"	mov %rsp, %rbx\n"
	"	sub $1088, %rsp\n and $-64, %rsp\n"
	"	movq $0, 512(%rsp)\n movq $0, 520(%rsp)\n movq $0, 528(%rsp)\n movq $0, 536(%rsp)\n"
	"	movq $0, 544(%rsp)\n movq $0, 552(%rsp)\n movq $0, 560(%rsp)\n movq $0, 568(%rsp)\n"
	"	mov $7, %eax\n xor %edx, %edx\n xsave64 (%rsp)\n"
	"	mov %rbx, %rdi\n mov %r12, %rsi\n mov %rsp, %rdx\n call shimx_fast_dispatch\n"
	"	mov %rax, %r13\n"
	"	mov $7, %eax\n xor %edx, %edx\n xrstor64 (%rsp)\n"
	"	mov %rbx, %rcx\n"
	"	test %r13, %r13\n jnz 5f\n"
	/* plain return: restore all but rax/rcx/r11, back to the stub */
	"	mov 16(%r12), %r11\n"
	"	mov %r12, %rax\n"
	"	mov 0(%rcx), %rdi\n mov 8(%rcx), %rsi\n mov 16(%rcx), %rdx\n mov 24(%rcx), %r10\n"
	"	mov 32(%rcx), %r8\n mov 40(%rcx), %r9\n mov 56(%rcx), %rbx\n mov 64(%rcx), %rbp\n"
	"	mov 88(%rcx), %r12\n mov 96(%rcx), %r13\n mov 104(%rcx), %r14\n mov 112(%rcx), %r15\n"
	"	mov %r11, %rsp\n"
	"	movl $0, 32(%rax)\n"
	"	mov 48(%rcx), %rax\n"
	"	ret\n"
	/* full resume (signal frame built): every register from the block, jump to rip */
	"5:	movl $0, 32(%r12)\n"
	"	mov 136(%rcx), %rax\n and $0xcd5, %eax\n"         /* status flags only */
	"	mov 144(%rcx), %r11\n sub $8, %r11\n mov %rax, (%r11)\n"
	"	mov 0(%rcx), %rdi\n mov 8(%rcx), %rsi\n mov 16(%rcx), %rdx\n mov 24(%rcx), %r10\n"
	"	mov 32(%rcx), %r8\n mov 40(%rcx), %r9\n mov 48(%rcx), %rax\n mov 56(%rcx), %rbx\n"
	"	mov 64(%rcx), %rbp\n mov 88(%rcx), %r12\n mov 96(%rcx), %r13\n mov 104(%rcx), %r14\n mov 112(%rcx), %r15\n"
	"	mov %r11, %rsp\n popfq\n"
	"	jmp *120(%rcx)\n"
	".globl shimx_fast_miss\n"
	"shimx_fast_miss:\n"
	"	ud2\n"
	".size shimx_fast_entry, .-shimx_fast_entry\n");
extern char shimx_fast_miss[];

/* ---- trap path ---- */
static void on_sigill(int sig, siginfo_t *si, void *ucv)
{
	(void)sig;
	struct tb *t = tb_self();
	ucontext_t *uc = ucv;
	regs_t *c = &uc->uc_mcontext.cpu;
	if (!t) {      /* not a thread we know: nothing sane to do */
		static const char m[] = "shimx: SIGILL on an unknown thread\n";
		write(2, m, sizeof m - 1); _exit(132);
	}
	rt_enter(t);
	t->in_runtime++;
	unsigned long ip = c->rip;
	if (si->si_code > 0 && ip == (unsigned long)shimx_fast_miss)
		die("fast-path entry from a thread with an unknown FS base %#lx", (unsigned long)c->r11);
	if (si->si_code <= 0 || !site_has(ip)) {
		/* a genuine SIGILL of the program, or one sent with kill() */
		t->in_runtime--;
		sig_forward_fault(t, 4, si->si_code, (unsigned long)si->si_addr, uc);
		rt_leave(t);
		return;
	}
	n_traps++;
	long nr = c->rax;
	if (verbose > 1) fprintf(stderr, "shimx: [%d] syscall %ld (%#lx, %#lx, %#lx)\n", t->tid, nr, (unsigned long)c->rdi, (unsigned long)c->rsi, (unsigned long)c->rdx);
	c->rip = ip + 2;
	if ((t->vf_active && vfork_child_call(t, uc, nr)) ||
	    (!t->vf_active && (nr == LX_vfork || nr == LX_clone) && vfork_begin(t, uc))) {
		c->rcx = c->rip;
		c->r11 = c->rflags;
	} else if (nr == LX_rt_sigreturn) {
		do_rt_sigreturn(t, c, &uc->uc_mcontext.fpu);
	} else {
		long r = dispatch(c, t);
		if (verbose > 1 && r < 0 && r > -4096) fprintf(stderr, "shimx: [%d]   -> %ld\n", t->tid, r);
		c->rax = r;
		c->rcx = c->rip;
		c->r11 = c->rflags;
		if (sig_deliverable(t)) sig_deliver(t, c, &uc->uc_mcontext.fpu, nr, r);
	}
	t->in_runtime--;
	rt_leave(t);
}

/* SIGSEGV / SIGBUS: lazy commit, EFAULT recovery inside the runtime, or the program's fault */
static void on_fault(int sig, siginfo_t *si, void *ucv)
{
	struct tb *t = tb_self();
	ucontext_t *uc = ucv;
	regs_t *c = &uc->uc_mcontext.cpu;
	unsigned long addr = (unsigned long)si->si_addr;
	int fs_is_guest = t && rdfs() != t->rt_tp;
	if (t && fs_is_guest) ThreadCtl(_NTO_TCTL_TLS_SET_TP, (void *)t->rt_tp);
	int lz = si->si_code > 0 ? lazy_fault(addr) : 0;
	if (lz == 2 && t && t->last_retry == addr) lz = 0;   /* faulted again on a committed page: real */
	if (t) t->last_retry = lz == 2 ? addr : 0;
	if (lz) {
		if (fs_is_guest) ThreadCtl(_NTO_TCTL_TLS_SET_TP, (void *)t->guest_tp);
		return;
	}
	if (t && t->efault && !fs_is_guest) siglongjmp(*t->efault, 1);
	if (!t) {
		static const char m[] = "shimx: fault on an unknown thread\n";
		write(2, m, sizeof m - 1); _exit(128 + sig);
	}
	if (verbose) fprintf(stderr, "shimx: [%d] fault sig=%d code=%d addr=%#lx rip=%#lx rsp=%#lx in_runtime=%d\n",
			     t->tid, sig, si->si_code, addr, (unsigned long)c->rip, (unsigned long)c->rsp, t->in_runtime);
	if (verbose) lazy_describe(addr);
	sig_forward_fault(t, sig == SIGBUS ? 7 : 11, si->si_code, addr, uc);
	if (fs_is_guest) ThreadCtl(_NTO_TCTL_TLS_SET_TP, (void *)t->guest_tp);
}

void install_trap_handlers(void)
{
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_sigaction = on_sigill;
	sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGILL, &sa, NULL);
	sa.sa_sigaction = on_fault;
	sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
	sigaction(SIGSEGV, &sa, NULL);
	sigaction(SIGBUS, &sa, NULL);
	unblock_host_signals();
}

/* A thread created (or a program exec'd) from inside the SIGILL handler inherits a mask with
 * SIGILL blocked. The program's own mask is emulated, so the host mask stays open for 1..SIGRTMAX
 * (QNX keeps 57-64 for libc: those are left alone). */
void unblock_host_signals(void)
{
	sigset_t ss; sigemptyset(&ss);
	for (int s = 1; s <= SIGRTMAX; s++) sigaddset(&ss, s);
	pthread_sigmask(SIG_UNBLOCK, &ss, NULL);
}
