/* sys_time.c - clocks and sleeping. */
#include <time.h>
#include <sched.h>
#include "shimx.h"

/* Linux clock ids 0..11 (8,9: ALARM variants, 10: SGI_CYCLE unused, 11: TAI); negative = CPU-time clocks of a pid */
static int clk_valid(long c) { return (int)c >= 0 && (int)c <= 7 && (int)c != 10; }

long sys_time(long nr, regs_t *c, struct tb *t)
{
	unsigned long a0 = c->rdi, a1 = c->rsi, a2 = c->rdx, a3 = c->r10, a4 = c->r8, a5 = c->r9;
	(void)a3; (void)a4; (void)a5; (void)t;
	switch (nr) {
	case LX_sched_yield: return R(sched_yield());
	case LX_nanosleep: {
		struct timespec *ts = (void *)a0;
		if (ts->tv_sec < 0 || ts->tv_nsec < 0 || ts->tv_nsec >= 1000000000) return -LX_EINVAL;
		return R(nanosleep(ts, (void *)a1));
	}
	case LX_clock_nanosleep: {
		struct timespec *ts = (void *)a2;
		if ((int)a0 == 3 /* THREAD_CPUTIME */) return -LX_EINVAL;
		if (!clk_valid(a0) && (int)a0 >= 0) return -LX_EINVAL;
		if ((int)a0 < 0) return -LX_EOPNOTSUPP;
		if (ts->tv_sec < 0 || ts->tv_nsec < 0 || ts->tv_nsec >= 1000000000) return -LX_EINVAL;
		int r = clock_nanosleep(clk_l2q(a0), a1 == 1 ? TIMER_ABSTIME : 0, ts, a1 == 1 ? NULL : (void *)a3);
		return r ? lx_err(r) : 0;
	}
	case LX_clock_gettime: if (!clk_valid(a0)) return -LX_EINVAL; return R(clock_gettime(clk_l2q(a0), (void *)a1));
	case LX_clock_getres: if (!clk_valid(a0)) return -LX_EINVAL; return a1 ? R(clock_getres(clk_l2q(a0), (void *)a1)) : 0;
	case 227 /* clock_settime */: if (!clk_valid(a0)) return -LX_EINVAL; if ((int)a0 != 0) return -LX_EINVAL; return R(clock_settime(CLOCK_REALTIME, (void *)a1));
	case 164 /* settimeofday */: {
		if (!a0) return 0;
		long *tv = (long *)a0;
		if (tv[1] < 0 || tv[1] >= 1000000) return -LX_EINVAL;
		struct timespec ts = { tv[0], tv[1] * 1000 };
		return R(clock_settime(CLOCK_REALTIME, &ts));
	}
	case LX_gettimeofday: { struct timespec t; clock_gettime(CLOCK_REALTIME, &t); if (a0) { ((long *)a0)[0] = t.tv_sec; ((long *)a0)[1] = t.tv_nsec / 1000; } return 0; }
	case LX_time: { time_t t = time(NULL); if (a0) *(long *)a0 = t; return t; }
	}
	return SC_NEXT;
}
