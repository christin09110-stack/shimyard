/* vdso.c - shimx's Linux vDSO (built on the host with gcc as a tiny freestanding shared object,
 * embedded in shimx, mapped into every Linux program, announced through AT_SYSINFO_EHDR).
 * Each entry point calls the runtime through a table the runtime fills in after mapping; the
 * runtime's functions read the QNX system page (no kernel call, no %fs). Clocks the runtime
 * does not serve fall back to the real system call, which shimx patches like any other. */
struct timespec { long tv_sec, tv_nsec; };
struct timeval { long tv_sec, tv_usec; };

struct shimx_vdso_tab {
	long (*clock_gettime)(int clk, struct timespec *ts);   /* returns 1 if it could not serve clk */
	long (*clock_getres)(int clk, struct timespec *ts);
};
struct shimx_vdso_tab __shimx_vdso_tab __attribute__((visibility("hidden"))) = { 0, 0 };   /* found by name in .symtab */

static long sys2(long nr, long a, long b)
{
	long r;
	__asm__ volatile("syscall" : "=a"(r) : "a"(nr), "D"(a), "S"(b) : "rcx", "r11", "memory");
	return r;
}

long __vdso_clock_gettime(int clk, struct timespec *ts)
{
	if (__shimx_vdso_tab.clock_gettime && __shimx_vdso_tab.clock_gettime(clk, ts) == 0) return 0;
	return sys2(228, clk, (long)ts);
}

long __vdso_clock_getres(int clk, struct timespec *ts)
{
	if (__shimx_vdso_tab.clock_getres && __shimx_vdso_tab.clock_getres(clk, ts) == 0) return 0;
	return sys2(229, clk, (long)ts);
}

long __vdso_gettimeofday(struct timeval *tv, void *tz)
{
	struct timespec ts;
	(void)tz;
	if (tv) {
		long r = __vdso_clock_gettime(0, &ts);
		if (r) return r;
		tv->tv_sec = ts.tv_sec; tv->tv_usec = ts.tv_nsec / 1000;
	}
	return 0;
}

long __vdso_time(long *t)
{
	struct timespec ts;
	__vdso_clock_gettime(0, &ts);
	if (t) *t = ts.tv_sec;
	return ts.tv_sec;
}

long __vdso_getcpu(unsigned *cpu, unsigned *node, void *unused)
{
	(void)unused;
	if (cpu) *cpu = 0;
	if (node) *node = 0;
	return 0;
}

long clock_gettime(int, struct timespec *) __attribute__((weak, alias("__vdso_clock_gettime")));
long clock_getres(int, struct timespec *) __attribute__((weak, alias("__vdso_clock_getres")));
long gettimeofday(struct timeval *, void *) __attribute__((weak, alias("__vdso_gettimeofday")));
long time(long *) __attribute__((weak, alias("__vdso_time")));
long getcpu(unsigned *, unsigned *, void *) __attribute__((weak, alias("__vdso_getcpu")));
