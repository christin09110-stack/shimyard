/* sys_sched.c - scheduling calls, kept inside the envelope runtime/ctl gives a program.
 *
 * shimctl starts shimx under SCHED_SPORADIC with a budget, a runmask and locked abilities and
 * exports SHIMX_SCHED_LOCKED / SHIMX_PRIO_CEILING. A Linux program must not trade that budget for
 * plain FIFO: with SHIMX_SCHED_LOCKED set, real-time policy requests get EPERM (what an
 * unprivileged Linux process gets) and nice values are accepted without effect. Otherwise
 * SCHED_FIFO/RR map to QNX's, with the priority capped at SHIMX_PRIO_CEILING. Affinity can only
 * narrow the current runmask, and reading it reports the runmask. */
#include <sched.h>
#include <sys/resource.h>
#include <sys/syspage.h>
#include "shimx.h"

static int locked(void) { static int v = -1; if (v < 0) v = getenv("SHIMX_SCHED_LOCKED") != NULL; return v; }
static int ceiling(void) { static int v = -1; if (v < 0) { const char *e = getenv("SHIMX_PRIO_CEILING"); v = e ? atoi(e) : 63; } return v; }

static int nice_value;

static int self_target(struct tb *t, long pid) { return pid == 0 || pid == t->tid || pid == lx_getpid(); }

static long set_sched(struct tb *t, long pid, int policy, int prio)
{
	if (!self_target(t, pid)) return -LX_EPERM;
	if (policy == 0 || policy == 3 || policy == 5) {   /* SCHED_OTHER, BATCH, IDLE */
		if (locked()) return 0;
		struct sched_param sp = { .sched_priority = 10 };
		int e = pthread_setschedparam(pthread_self(), SCHED_OTHER, &sp);
		return e ? lx_err(e) : 0;
	}
	if (policy != 1 && policy != 2) return -LX_EINVAL;
	if (prio < 1 || prio > 99) return -LX_EINVAL;
	if (locked()) return -LX_EPERM;
	struct sched_param sp = { .sched_priority = prio > ceiling() ? ceiling() : prio };
	int e = pthread_setschedparam(pthread_self(), policy == 1 ? SCHED_FIFO : SCHED_RR, &sp);
	return e ? lx_err(e) : 0;
}

long sys_sched(long nr, regs_t *c, struct tb *t)
{
	unsigned long a0 = c->rdi, a1 = c->rsi, a2 = c->rdx;
	switch (nr) {
	case 144 /* sched_setscheduler */: return set_sched(t, (int)a0, (int)a1, a2 ? *(int *)a2 : 0);
	case 142 /* sched_setparam */: {
		int pol; struct sched_param sp;
		pthread_getschedparam(pthread_self(), &pol, &sp);
		int lpol = pol == SCHED_FIFO ? 1 : pol == SCHED_RR ? 2 : 0;
		return set_sched(t, (int)a0, lpol, *(int *)a1);
	}
	case 145 /* sched_getscheduler */: {
		int pol; struct sched_param sp;
		if (!self_target(t, (int)a0) && kill(a0, 0) < 0) return -3;
		pthread_getschedparam(pthread_self(), &pol, &sp);
		return pol == SCHED_FIFO ? 1 : pol == SCHED_RR ? 2 : 0;
	}
	case 143 /* sched_getparam */: {
		int pol; struct sched_param sp;
		pthread_getschedparam(pthread_self(), &pol, &sp);
		*(int *)a1 = (pol == SCHED_FIFO || pol == SCHED_RR) ? sp.sched_priority : 0;
		return 0;
	}
	case 146 /* sched_get_priority_max */: return (a0 == 1 || a0 == 2) ? 99 : (a0 == 0 || a0 == 3 || a0 == 5) ? 0 : -LX_EINVAL;
	case 147 /* sched_get_priority_min */: return (a0 == 1 || a0 == 2) ? 1 : (a0 == 0 || a0 == 3 || a0 == 5) ? 0 : -LX_EINVAL;
	case 148 /* sched_rr_get_interval */: { long *ts = (long *)a1; ts[0] = 0; ts[1] = 4000000; return 0; }
	case 140 /* getpriority */:
		if (a0 > 2) return -LX_EINVAL;
		return 20 - nice_value;                       /* the raw call returns 20 - nice */
	case 141 /* setpriority */: {
		if (a0 > 2) return -LX_EINVAL;
		if (a0 == 0 && a1 && (int)a1 != lx_getpid() && kill(a1, 0) < 0) return -3;
		int n = (int)a2; if (n < -20) n = -20; if (n > 19) n = 19;
		nice_value = n;                               /* recorded; QNX priorities stay with the envelope */
		return 0;
	}
	case 314 /* sched_setattr */: {
		unsigned *at = (unsigned *)a1;               /* size, policy, flags(8), nice, priority */
		return set_sched(t, (int)a0, at[1], at[5]);
	}
	case 315 /* sched_getattr */: {
		unsigned *at = (unsigned *)a1;
		memset(at, 0, a2 < 48 ? a2 : 48); at[0] = 48;
		return 0;
	}
	case LX_sched_setaffinity: {
		if (!self_target(t, (int)a0)) return -LX_EPERM;
		if (a1 < 8) return -LX_EINVAL;
		unsigned cur = 0;
		ThreadCtl(_NTO_TCTL_RUNMASK_GET_AND_SET, &cur);   /* 0: read only */
		unsigned want = (unsigned)*(uint64_t *)a2 & cur;  /* may only narrow */
		if (!want) return -LX_EINVAL;
		unsigned m = want;
		if (ThreadCtl(_NTO_TCTL_RUNMASK_GET_AND_SET, &m) < 0) return lx_err(errno);
		return 0;
	}
	case LX_sched_getaffinity: {
		if (a1 < 8) return -LX_EINVAL;
		unsigned cur = 0;
		ThreadCtl(_NTO_TCTL_RUNMASK_GET_AND_SET, &cur);
		if (!cur) cur = (1u << _syspage_ptr->num_cpu) - 1;
		memset((void *)a2, 0, a1);
		*(uint64_t *)a2 = cur;
		return 8;
	}
	}
	return SC_NEXT;
}
