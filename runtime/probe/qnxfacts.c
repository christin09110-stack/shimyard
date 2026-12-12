/* qnxfacts: answers the questions the x86_64 Linux runtime design depends on.
 * Runs natively on QNX 8.0 x86_64. Each test prints one "FACT" line. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <setjmp.h>
#include <unistd.h>
#include <sched.h>
#include <pthread.h>
#include <errno.h>
#include <time.h>
#include <ucontext.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <sys/storage.h>
#include <cpuid.h>

static sigjmp_buf jb;
static volatile int got;
static void ill_jump(int s, siginfo_t *si, void *uc) { (void)s; (void)si; (void)uc; siglongjmp(jb, 1); }

static unsigned long rdfs(void) { unsigned long v; __asm__ volatile("rdfsbase %0" : "=r"(v)); return v; }
static unsigned long rdgs(void) { unsigned long v; __asm__ volatile("rdgsbase %0" : "=r"(v)); return v; }
static void wrgs(unsigned long v) { __asm__ volatile("wrgsbase %0" :: "r"(v)); }
static void wrfs(unsigned long v) { __asm__ volatile("wrfsbase %0" :: "r"(v)); }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static void spin(double s) { double e = now() + s; while (now() < e) ; }

static void guard(int sig) { struct sigaction sa = {0}; sa.sa_sigaction = ill_jump; sa.sa_flags = SA_SIGINFO; sigemptyset(&sa.sa_mask); sigaction(sig, &sa, NULL); }

static volatile unsigned long h_fs, h_gs;
static void usr1(int s) { (void)s; h_fs = rdfs(); h_gs = rdgs(); }

/* ud2 trap emulation */
static volatile unsigned long traps;
static void ill_emul(int s, siginfo_t *si, void *ucv) {
	(void)s; ucontext_t *uc = ucv;
	unsigned char *ip = (unsigned char *)uc->uc_mcontext.cpu.rip;
	if (ip[0] == 0x0f && ip[1] == 0x0b) {
		uc->uc_mcontext.cpu.rax = uc->uc_mcontext.cpu.rax + 1000 + uc->uc_mcontext.cpu.rdi;
		uc->uc_mcontext.cpu.rip += 2; traps++;
		if (traps == 1) printf("FACT ud2: si_signo=%d si_code=%d si_addr=%p rip=%p rsp=%#lx\n", si->si_signo, si->si_code, si->si_addr, (void*)ip, (unsigned long)uc->uc_mcontext.cpu.rsp);
		return;
	}
	abort();
}
static long do_ud2(long a, long d) { long r = a; __asm__ volatile("ud2" : "+a"(r) : "D"(d) : "memory"); return r; }

static void *thr(void *arg) { (void)arg; int ok = 1; wrgs(0x7777000); for (int i = 0; i < 200; i++) { sched_yield(); if (rdgs() != 0x7777000) ok = 0; } spin(0.5); if (rdgs() != 0x7777000) ok = 0; return (void*)(long)ok; }

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	unsigned a, b, c, d;
	__cpuid(1, a, b, c, d);
	int osxsave = (c >> 27) & 1;
	printf("FACT cpuid1: ecx=%#x edx=%#x xsave=%d osxsave=%d avx=%d\n", c, d, (c >> 26) & 1, osxsave, (c >> 28) & 1);
	__cpuid_count(7, 0, a, b, c, d);
	printf("FACT cpuid7: ebx=%#x fsgsbase=%d avx2=%d avx512f=%d\n", b, b & 1, (b >> 5) & 1, (b >> 16) & 1);
	if (osxsave) { unsigned lo, hi; __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0)); printf("FACT xcr0=%#x%08x\n", hi, lo); }
	__cpuid_count(0xd, 0, a, b, c, d);
	printf("FACT xsave_size_enabled=%u xsave_size_max=%u\n", b, c);

	guard(SIGILL); guard(SIGSEGV);
	int fsgs_ok = 0;
	if (!sigsetjmp(jb, 1)) { unsigned long f = rdfs(); fsgs_ok = 1; printf("FACT rdfsbase allowed: fsbase=%#lx __tls()=%p\n", f, (void*)__tls()); }
	else printf("FACT rdfsbase faults (CR4.FSGSBASE off)\n");
	unsigned long fsv; __asm__ volatile("mov %%fs:0, %0" : "=r"(fsv)); printf("FACT fs:0=%#lx fs:0x10=%p\n", fsv, (void*)__tls());
	unsigned short fsel, gsel; __asm__ volatile("mov %%fs,%0; mov %%gs,%1" : "=r"(fsel), "=r"(gsel)); printf("FACT selectors fs=%#x gs=%#x\n", fsel, gsel);

	if (0 && fsgs_ok) { /* superseded by tpfacts.c */
		printf("FACT gsbase initial=%#lx\n", rdgs());
		wrgs(0x5555000); int ok = rdgs() == 0x5555000;
		spin(1.2); int ok_spin = rdgs() == 0x5555000;
		for (int i = 0; i < 1000; i++) sched_yield(); int ok_yield = rdgs() == 0x5555000;
		usleep(20000); int ok_sleep = rdgs() == 0x5555000;
		signal(SIGUSR1, usr1); raise(SIGUSR1); int ok_sig = rdgs() == 0x5555000;
		printf("FACT gsbase write=%d after_spin1.2s=%d after_1000_yield=%d after_usleep=%d after_signal=%d handler_saw_gs=%#lx handler_fs=%#lx\n", ok, ok_spin, ok_yield, ok_sleep, ok_sig, h_gs, h_fs);
		pthread_t t; void *r; pthread_create(&t, NULL, thr, NULL); pthread_join(t, &r);
		printf("FACT gsbase per-thread (other thread 0x7777000 kept=%ld, main still=%d)\n", (long)r, rdgs() == 0x5555000);
		/* FS: point FS at a private copy of QNX's TLS head so libc keeps working, see if QNX reloads it */
		unsigned long orig = rdfs();
		static unsigned long copy[512] __attribute__((aligned(64)));
		memcpy(copy, (void*)(orig - 2048), sizeof copy);
		unsigned long nf = (unsigned long)copy + 2048;
		*(unsigned long *)nf = nf; /* self pointer */
		wrfs(nf); int f1 = rdfs() == nf;
		spin(1.2); int f2 = rdfs() == nf;
		for (int i = 0; i < 1000; i++) sched_yield(); int f3 = rdfs() == nf;
		usleep(20000); int f4 = rdfs() == nf;
		raise(SIGUSR1); int f5 = rdfs() == nf; unsigned long hf = h_fs;
		wrfs(orig);
		printf("FACT fsbase write=%d after_spin=%d after_yield=%d after_usleep=%d after_signal=%d handler_fs=%s\n", f1, f2, f3, f4, f5, hf == nf ? "guest" : hf == orig ? "qnx-orig" : "other");
		wrgs(0);
	}

	/* ud2 trap round trip */
	struct sigaction sa = {0}; sa.sa_sigaction = ill_emul; sa.sa_flags = SA_SIGINFO; sigemptyset(&sa.sa_mask); sigaction(SIGILL, &sa, NULL);
	long r = do_ud2(5, 7); printf("FACT ud2 emulated result=%ld (expect 1012)\n", r);
	int N = 200000; double t0 = now(); for (int i = 0; i < N; i++) do_ud2(i, 0); double t1 = now();
	printf("FACT ud2 round trip: %.0f ns/call (%d calls)\n", (t1 - t0) / N * 1e9, N);
	/* same with an alternate signal stack */
	stack_t ss = { .ss_sp = malloc(65536), .ss_size = 65536, .ss_flags = 0 }; sigaltstack(&ss, NULL);
	sa.sa_flags = SA_SIGINFO | SA_ONSTACK; sigaction(SIGILL, &sa, NULL);
	t0 = now(); for (int i = 0; i < N; i++) do_ud2(i, 0); t1 = now();
	printf("FACT ud2 round trip on sigaltstack: %.0f ns/call\n", (t1 - t0) / N * 1e9);
	N = 2000000; volatile pid_t p; t0 = now(); for (int i = 0; i < N; i++) p = getpid(); t1 = now(); (void)p;
	printf("FACT native QNX getpid: %.1f ns/call\n", (t1 - t0) / N * 1e9);
	t0 = now(); for (int i = 0; i < N/10; i++) { struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); } t1 = now();
	printf("FACT native QNX clock_gettime: %.1f ns/call\n", (t1 - t0) / (N/10) * 1e9);
	t0 = now(); for (int i = 0; i < N/10; i++) sched_yield(); t1 = now();
	printf("FACT native QNX sched_yield (kernel call): %.1f ns/call\n", (t1 - t0) / (N/10) * 1e9);

	/* mappings */
	guard(SIGSEGV);
	void *m0 = mmap((void*)0, 4096, PROT_READ|PROT_WRITE|PROT_EXEC, MAP_PRIVATE|MAP_ANON|MAP_FIXED, -1, 0);
	printf("FACT mmap fixed at 0: %s\n", m0 == MAP_FAILED ? strerror(errno) : "ok");
	void *m1 = mmap((void*)0x10000, 4096, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANON|MAP_FIXED, -1, 0);
	printf("FACT mmap fixed at 0x10000: %s\n", m1 == MAP_FAILED ? strerror(errno) : "ok");
	void *m2 = mmap((void*)0x400000, 4096, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANON|MAP_FIXED, -1, 0);
	printf("FACT mmap fixed at 0x400000: %s\n", m2 == MAP_FAILED ? strerror(errno) : "ok");
	void *near = mmap((void*)((unsigned long)main & ~0xfffffUL) - 0x10000000, 4096, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANON, -1, 0);
	printf("FACT mmap hint 256MiB below main(%p): got %p\n", (void*)main, near);
	size_t big = 3UL << 30;
	void *b1 = mmap(NULL, big, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANON, -1, 0);
	printf("FACT mmap 3GiB RW anon on 1GiB guest: %s\n", b1 == MAP_FAILED ? strerror(errno) : "ok (lazy)");
	if (b1 != MAP_FAILED) munmap(b1, big);
	void *b2 = mmap(NULL, big, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANON|MAP_LAZY, -1, 0);
	printf("FACT mmap 3GiB RW anon MAP_LAZY: %s\n", b2 == MAP_FAILED ? strerror(errno) : "ok");
	if (b2 != MAP_FAILED) munmap(b2, big);
	void *b3 = mmap(NULL, big, PROT_NONE, MAP_PRIVATE|MAP_ANON, -1, 0);
	printf("FACT mmap 3GiB PROT_NONE: %s\n", b3 == MAP_FAILED ? strerror(errno) : "ok");
	if (b3 != MAP_FAILED) { int e = mprotect(b3, 1 << 20, PROT_READ|PROT_WRITE); printf("FACT mprotect 1MiB of it RW: %s\n", e ? strerror(errno) : "ok"); if (!e) { ((char*)b3)[100] = 1; } munmap(b3, big); }
	/* NX */
	unsigned char *rw = mmap(NULL, 4096, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANON, -1, 0); rw[0] = 0xc3;
	if (!sigsetjmp(jb, 1)) { ((void(*)(void))rw)(); printf("FACT NX: executing RW page did NOT fault\n"); }
	else printf("FACT NX: executing RW page faults (good)\n");
	return 0;
}
