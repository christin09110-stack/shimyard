/* tpfacts: who owns FS base on QNX 8.0 x86_64, and can a thread change the TP the kernel restores? */
#include <stdio.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <sched.h>
#include <errno.h>
#include <time.h>
#include <sys/neutrino.h>
#include <x86intrin.h>

static unsigned long rdfs(void) { unsigned long v; __asm__ volatile("rdfsbase %0" : "=r"(v)); return v; }
static void wrfs(unsigned long v) { __asm__ volatile("wrfsbase %0" :: "r"(v) : "memory"); }
static unsigned long rdgs(void) { unsigned long v; __asm__ volatile("rdgsbase %0" : "=r"(v)); return v; }
static void wrgs(unsigned long v) { __asm__ volatile("wrgsbase %0" :: "r"(v) : "memory"); }
static void spin_tsc(unsigned long cyc) { unsigned long e = __rdtsc() + cyc; while (__rdtsc() < e) __asm__ volatile("pause"); }
static volatile unsigned long h_fs;
static void usr1(int s) { (void)s; h_fs = rdfs(); }
static unsigned long blk[64] __attribute__((aligned(64)));
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	signal(SIGUSR1, usr1);
	unsigned long orig = rdfs();
	memcpy(blk, (void*)orig, sizeof blk);      /* QNX TLS head: self at 0, __tls ptr at 0x10 */
	unsigned long nf = (unsigned long)blk; blk[0] = nf;
	unsigned long cyc = 3000000000UL;           /* ~1 s at 3 GHz */

	/* GS with no libc at all during the wait */
	wrgs(0x5555000); spin_tsc(cyc); unsigned long g1 = rdgs(); wrgs(0);
	printf("FACT gs after 1s pure spin: %#lx (wrote 0x5555000)\n", g1);
	wrgs(0x5555000); unsigned long g2 = rdgs(); wrgs(0);
	printf("FACT gs immediately after write: %#lx\n", g2);

	/* T1: wrfsbase only */
	wrfs(nf); spin_tsc(cyc); unsigned long a1 = rdfs();
	sched_yield(); unsigned long a2 = rdfs();
	wrfs(nf); usleep(10000); unsigned long a3 = rdfs();
	wrfs(nf); raise(SIGUSR1); unsigned long a4 = rdfs(), ha = h_fs;
	wrfs(orig);
	#define W(x) ((x) == nf ? "new" : (x) == orig ? "QNX-orig" : "other")
	printf("FACT wrfsbase: after 1s spin=%s after sched_yield=%s after usleep=%s after signal=%s handler=%s\n", W(a1), W(a2), W(a3), W(a4), W(ha));

	/* T2: ThreadCtl(_NTO_TCTL_TLS_SET_TP) */
	int r = ThreadCtl(_NTO_TCTL_TLS_SET_TP, (void*)nf);
	unsigned long b0 = rdfs();
	printf("FACT ThreadCtl(TLS_SET_TP)=%d errno=%d fs now=%s\n", r, r ? errno : 0, W(b0));
	if (r == 0) {
		spin_tsc(cyc); unsigned long b1 = rdfs();
		sched_yield(); unsigned long b2 = rdfs();
		usleep(10000); unsigned long b3 = rdfs();
		raise(SIGUSR1); unsigned long b4 = rdfs(), hb = h_fs;
		wrfs(orig); sched_yield(); unsigned long b5 = rdfs();
		printf("FACT after SET_TP: spin=%s yield=%s usleep=%s signal=%s handler=%s; wrfsbase(orig)+yield -> %s\n", W(b1), W(b2), W(b3), W(b4), W(hb), W(b5));
		int N = 200000; double t0 = now();
		for (int i = 0; i < N; i++) { ThreadCtl(_NTO_TCTL_TLS_SET_TP, (void*)nf); }
		double t1 = now();
		printf("FACT ThreadCtl(TLS_SET_TP) cost: %.0f ns/call\n", (t1 - t0) / N * 1e9);
		ThreadCtl(_NTO_TCTL_TLS_SET_TP, (void*)orig);
		printf("FACT restored fs=%s\n", W(rdfs()));
	}
	int N = 10000000; double t0 = now();
	for (int i = 0; i < N; i++) { wrfs(nf); wrfs(orig); }
	printf("FACT wrfsbase pair cost: %.1f ns\n", (now() - t0) / N * 1e9);
	return 0;
}
