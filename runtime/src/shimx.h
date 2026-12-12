/* shimx.h - shared declarations of the shimx runtime (Linux x86_64 programs on QNX 8.0).
 *
 * Every file of the runtime is built with -fno-stack-protector: code that runs between
 * a trap and the thread-pointer switch must never read %fs. */
#ifndef SHIMX_H
#define SHIMX_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <setjmp.h>
#include <pthread.h>
#include <ucontext.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/neutrino.h>
#include "linux_abi.h"

#define PG 4096UL
#define PGDN(x) ((x) & ~(PG - 1))
#define PGUP(x) (((x) + PG - 1) & ~(PG - 1))

typedef X86_64_CPU_REGISTERS regs_t;

/* ---- globals (main.c) ---- */
extern int verbose;
extern const char *g_root;       /* guest "/" (empty = host /) */
extern char g_self[1024];        /* path of this shimx binary */
extern char g_exe[1024];         /* guest-visible path of the program */
extern int fast_enabled, wide_enabled;
extern long n_sites, n_fast_sites, n_wide_sites;
extern unsigned long n_traps, n_fast_calls;

void die(const char *fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));
#define V(...) do { if (verbose) fprintf(stderr, "shimx: " __VA_ARGS__); } while (0)

/* ---- per-thread block (entry.c). Field order up to `tid` is used by assembly. ---- */
struct tb {
	unsigned long guest_tp;          /*  0: the guest's FS base (key of the lookup table) */
	unsigned long rt_tp;             /*  8: the QNX libc thread pointer of this thread */
	unsigned long fast_saved_rsp;    /* 16: guest rsp at fast entry */
	unsigned long fast_stack_top;    /* 24: top of this thread's fast-path stack */
	volatile int in_runtime;         /* 32: >0 while the runtime runs on behalf of the guest */
	int tid;                         /* Linux thread id */
	pthread_t qtid;                  /* QNX thread id */
	int *clear_child_tid;            /* CLONE_CHILD_CLEARTID / set_tid_address */
	uint64_t sigmask;                /* guest's blocked set (bit n-1 = Linux signal n) */
	volatile uint64_t pending;       /* signals waiting for delivery to this thread */
	uint64_t suspend_old; int suspend_active;   /* rt_sigsuspend: mask to restore after the handler */
	sigjmp_buf *efault;                /* recovery point while a handler touches guest memory */
	unsigned long lx_ss_sp, lx_ss_size; int lx_ss_flags;  /* guest sigaltstack */
	void *alt_mem, *fast_mem;
	unsigned long last_retry;
	int vf_active; struct vf *vf;     /* vfork child mode (vfork.c) */        /* lazy page fault retried once after a race */
	struct { int code, pid, uid, status; unsigned long addr; } si[65];   /* last siginfo per signal */
	struct tb *next;
};
#define ALT_SZ (64 << 10)        /* runtime signal stack per thread */
#define TB_GUEST_TP 0
#define TB_SAVED_RSP 16
#define TB_STACK_TOP 24
#define TB_IN_RUNTIME 32

struct tb *tb_self(void);                       /* lookup by the current FS base (no %fs read) */
struct tb *tb_new(int tid);                     /* for the calling QNX thread */
void tb_set_guest_tp(struct tb *t, unsigned long tp);
void tb_free(struct tb *t);
struct tb *tb_by_tid(int tid);
int tb_count(void);
void rt_enter(struct tb *t);                    /* switch TP to the runtime's */
void rt_leave(struct tb *t);                    /* switch TP to the guest's */
void install_trap_handlers(void);
void unblock_host_signals(void);
void thread_signal_setup(struct tb *t);         /* sigaltstack for the trap handlers */

/* ---- dispatcher (dispatch.c) ---- */
long dispatch(regs_t *c, struct tb *t);
#define SC_NEXT ((long)0x8000000000000000L)    /* "not mine" from a sys_* group */
long sys_fs(long nr, regs_t *c, struct tb *t);
long sys_mem(long nr, regs_t *c, struct tb *t);
long sys_proc(long nr, regs_t *c, struct tb *t);
long sys_thread(long nr, regs_t *c, struct tb *t);
long sys_sig(long nr, regs_t *c, struct tb *t);
long sys_net(long nr, regs_t *c, struct tb *t);
long sys_time(long nr, regs_t *c, struct tb *t);
long sys_event(long nr, regs_t *c, struct tb *t);
long sys_sched(long nr, regs_t *c, struct tb *t);
long sys_sysv(long nr, regs_t *c, struct tb *t);
long sys_misc(long nr, regs_t *c, struct tb *t);
void sysv_after_fork(void);
long ev_read(int fd, void *buf, size_t n);
long ev_write(int fd, const void *buf, size_t n);
long ev_close(int fd);
void ev_rearm(int fd);

/* ---- translation (xlate.c) ---- */
long lx_err(int e);
#define R(x) ({ long _r = (long)(x); _r < 0 ? lx_err(errno) : _r; })
int sig_l2q(int lx);
int sig_q2l(int q);
int wstatus_q2l(int st);
int oflags_l2q(long f);
long oflags_q2l(int q);
int prot_l2q(long p);
int dirfd_l2q(long fd);
const char *gp(const char *p, char *buf);       /* guest path -> host path, buf of 1024 */
const char *gpl(const char *p, char *buf);      /* ... not following a final symlink */
void stat_q2l(const struct stat *s, struct lx_stat *l);
clockid_t clk_l2q(long c);
int rlim_l2q(long r);

/* ---- patching (patch.c) ---- */
#include "x86len.h"
void site_add(uint64_t va, const uint8_t *prev, void *arg);
int site_has(uint64_t va);
unsigned long stub_resume_ip(unsigned long ret_into_stub);
extern void shimx_fast_entry(void);

/* ---- loader (loader.c) ---- */
struct image { unsigned long bias, entry, phdr, phnum, end; char interp[256]; };
int load_elf(const char *path, struct image *im, int is_interp);
int load_elf_buf(const char *name, const unsigned char *file, size_t size, struct image *im, int is_interp);
void patch_file_mapping(int fd, unsigned char *p, unsigned long len, long off);
#include "x86len.h"
long sites_cached(const struct stat *st, long off, unsigned long len, unsigned char *base,
		  void (*scan)(void *ctx, site_cb cb, void *cbarg), void *ctx, int *hit);

/* ---- memory (sys_mem.c) ---- */
void brk_init(unsigned long end);
int lazy_fault(unsigned long addr);             /* 1: committed now, 2: was committed already (retry) */
int lazy_commit_range(unsigned long a, unsigned long len);
void lazy_describe(unsigned long addr);
void *guest_alloc_stack(size_t sz);

/* ---- signals (sys_sig.c) ---- */
void sig_init(void);
void sig_host_handler(int qsig, siginfo_t *si, void *ucv);
int sig_deliverable(struct tb *t);
void sig_deliver(struct tb *t, regs_t *c, void *fpu, long nr, long result);
int sig_restart_wanted(struct tb *t);
long do_rt_sigreturn(struct tb *t, regs_t *c, void *fpu);
int guest_handles(int lxsig);
void sig_queue_self(int lxsig, int code, int pid, int status);
void sig_forward_fault(struct tb *t, int lxsig, int code, unsigned long addr, ucontext_t *uc);

/* ---- processes (sys_proc.c) ---- */
long do_execve(const char *path, char *const *argv, char *const *envp);
int lx_getpid(void);
int id_view(int real);

/* ---- vfork as posix_spawn (vfork.c) ---- */
int vfork_begin(struct tb *t, ucontext_t *uc);
int vfork_child_call(struct tb *t, ucontext_t *uc, long nr);

/* ---- /proc and /sys files (procfs.c) ---- */
int vfile_open(const char *path);   /* fd, -errno, or <= -10000 if not virtual */

/* ---- vdso (vdso.c) ---- */
unsigned long vdso_map(void);

/* ---- futex (futex.c) ---- */
long futex_op(struct tb *t, int *uaddr, int op, int val, const struct timespec *ts, int *uaddr2, int val3);
void futex_wake_addr(int *uaddr, int n);
void futex_init(void);

/* guest-memory access guard: run `body` with EFAULT recovery */
#define GUARD(t, body) ({ sigjmp_buf _jb; long _rv; sigjmp_buf *_old = (t)->efault; \
	if (sigsetjmp(_jb, 0)) { (t)->efault = _old; _rv = -LX_EFAULT; } \
	else { (t)->efault = &_jb; _rv = (body); (t)->efault = _old; } _rv; })

#endif
