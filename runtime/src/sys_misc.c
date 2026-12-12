/* sys_misc.c - POSIX timers, interval timers, capabilities, xattrs, chroot, mmsg, epoll_pwait2:
 * smaller Linux calls with a direct QNX counterpart or a fixed Linux answer. */
#include <time.h>
#include <sys/time.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include "shimx.h"

struct lx_itimerspec { struct timespec interval, value; };
struct lx_sigevent { uint64_t value; int32_t signo, notify; int32_t tid; int32_t pad[11]; };

static long do_timer_create(struct tb *t, long clk, struct lx_sigevent *le, int *idp)
{
	struct sigevent ev;
	clockid_t q = clk == 0 || clk == 5 || clk == 8 ? CLOCK_REALTIME : clk == 2 ? CLOCK_PROCESS_CPUTIME_ID : clk == 3 ? CLOCK_THREAD_CPUTIME_ID : CLOCK_MONOTONIC;
	if (clk < 0 || clk > 11 || clk == 10 || clk == 6 || clk == 5) return -LX_EINVAL;
	memset(&ev, 0, sizeof ev);
	if (!le) {
		SIGEV_SIGNAL_VALUE_INIT(&ev, SIGALRM, 0);
	} else if (le->notify == 1 /* SIGEV_NONE */) {
		SIGEV_NONE_INIT(&ev);
	} else if (le->notify == 0 /* SIGEV_SIGNAL */ || le->notify == 4 /* SIGEV_THREAD_ID */) {
		int qs = sig_l2q(le->signo);
		if (!qs) return -LX_EINVAL;
		if (le->notify == 4) {
			struct tb *target = tb_by_tid(le->tid);
			if (!target) return -LX_EINVAL;
			SIGEV_SIGNAL_THREAD_INIT(&ev, qs, (void *)le->value, SI_TIMER);
			(void)t;
		} else {
			SIGEV_SIGNAL_VALUE_INIT(&ev, qs, (void *)le->value);
		}
	} else {
		return -LX_EINVAL;
	}
	timer_t id;
	if (timer_create(q, &ev, &id) < 0) return lx_err(errno);
	*idp = (int)id;
	return 0;
}

static uint32_t capset_[6]; static int cap_init;

long sys_misc(long nr, regs_t *c, struct tb *t)
{
	unsigned long a0 = c->rdi, a1 = c->rsi, a2 = c->rdx, a3 = c->r10, a4 = c->r8;
	char pb[1024];
	switch (nr) {
	case 222 /* timer_create */: return do_timer_create(t, (int)a0, (void *)a1, (int *)a2);
	case 223 /* timer_settime */: {
		struct lx_itimerspec *ln = (void *)a2, *lo = (void *)a3;
		if (ln->value.tv_nsec < 0 || ln->value.tv_nsec >= 1000000000 || ln->interval.tv_nsec < 0 || ln->interval.tv_nsec >= 1000000000) return -LX_EINVAL;
		struct itimerspec nv = { .it_value = ln->value, .it_interval = ln->interval }, ov;
		if (timer_settime((timer_t)(int)a0, (a1 & 1) ? TIMER_ABSTIME : 0, &nv, &ov) < 0) return lx_err(errno);
		if (lo) { lo->value = ov.it_value; lo->interval = ov.it_interval; }
		return 0;
	}
	case 224 /* timer_gettime */: {
		struct itimerspec cv;
		if (timer_gettime((timer_t)(int)a0, &cv) < 0) return lx_err(errno);
		struct lx_itimerspec *lo = (void *)a1;
		lo->value = cv.it_value; lo->interval = cv.it_interval;
		return 0;
	}
	case 225 /* timer_getoverrun */: return R(timer_getoverrun((timer_t)(int)a0));
	case 226 /* timer_delete */: return R(timer_delete((timer_t)(int)a0));
	case 36 /* getitimer */: case 38 /* setitimer */: {
		if (a0 > 2) return -LX_EINVAL;
		struct itimerval nv, ov;
		long *l = (long *)(nr == 36 ? a1 : a2);
		if (a0 != 0) {   /* ITIMER_VIRTUAL/PROF: kept, not delivered (QNX has only ITIMER_REAL) */
			static long saved[3][4];
			if (nr == 38) {
				long *n = (long *)a1;
				if (n[1] < 0 || n[1] >= 1000000 || n[3] < 0 || n[3] >= 1000000) return -LX_EINVAL;
				if (l) memcpy(l, saved[a0], 32);
				memcpy(saved[a0], n, 32);
			} else memcpy(l, saved[a0], 32);
			return 0;
		}
		if (nr == 38) {
			long *n = (long *)a1;   /* Linux: interval{sec,usec}, value{sec,usec} */
			if (n[1] < 0 || n[1] >= 1000000 || n[3] < 0 || n[3] >= 1000000) return -LX_EINVAL;
			nv.it_interval.tv_sec = n[0]; nv.it_interval.tv_usec = n[1]; nv.it_value.tv_sec = n[2]; nv.it_value.tv_usec = n[3];
			if (setitimer(a0, &nv, &ov) < 0) return lx_err(errno);
		} else if (getitimer(a0, &ov) < 0) return lx_err(errno);
		if (l) { l[0] = ov.it_interval.tv_sec; l[1] = ov.it_interval.tv_usec; l[2] = ov.it_value.tv_sec; l[3] = ov.it_value.tv_usec; }
		return 0;
	}
	case 125 /* capget */: case 126 /* capset */: {
		uint32_t *hdr = (uint32_t *)a0, *data = (uint32_t *)a1;
		if (hdr[0] != 0x20080522 && hdr[0] != 0x20071026 && hdr[0] != 0x19980330) {
			hdr[0] = 0x20080522;
			return (nr == 125 && !data) ? 0 : -LX_EINVAL;
		}
		if ((int)hdr[1] < 0) return -LX_EINVAL;
		int root = id_view(geteuid()) == 0;
		if (!cap_init) { cap_init = 1; if (root) { capset_[0] = capset_[1] = 0xffffffff; capset_[3] = capset_[4] = 0x1ff; } }
		int words = hdr[0] == 0x19980330 ? 1 : 2;
		if (nr == 125) {
			if (!data) return 0;
			if (hdr[1] && (int)hdr[1] != lx_getpid() && kill(hdr[1], 0) < 0) return -3;
			memcpy(data, capset_, words * 12);
			return 0;
		}
		if (hdr[1] && (int)hdr[1] != lx_getpid()) return -LX_EPERM;
		for (int i = 0; i < words; i++) {   /* permitted may only shrink; effective within permitted */
			uint32_t e = data[i * 3], p = data[i * 3 + 1];
			if ((p & ~capset_[i * 3 + 1]) || (e & ~p)) return -LX_EPERM;
		}
		memcpy(capset_, data, words * 12);
		return 0;   /* recorded for the program; QNX abilities stay what the secpol type grants */
	}
	case 188: case 189: case 190: case 191: case 192: case 193:
	case 194: case 195: case 196: case 197: case 198: case 199:
		return -LX_EOPNOTSUPP;   /* no extended attributes on QNX file systems */
	case 161 /* chroot */: {
		if (id_view(geteuid()) != 0) return -LX_EPERM;
		struct stat st;
		const char *hp = gp((char *)a0, pb);
		if (stat(hp, &st) < 0) return lx_err(errno);
		if (!S_ISDIR(st.st_mode)) return -LX_ENOTDIR;
		char real[1024];
		if (!realpath(hp, real)) return lx_err(errno);
		g_root = strdup(real);
		return 0;
	}
	case 307 /* sendmmsg */: case 299 /* recvmmsg */: {
		long n = 0;
		for (unsigned long i = 0; i < a2 && i < 1024; i++) {
			unsigned char *m = (unsigned char *)a1 + i * 64;
			regs_t sub = *c;
			sub.rax = nr == 307 ? LX_sendmsg : LX_recvmsg;
			sub.rdi = a0; sub.rsi = (unsigned long)m; sub.rdx = a3;
			if (nr == 299 && i > 0) sub.rdx |= 0x40;   /* MSG_DONTWAIT after the first */
			long r = sys_net(sub.rax, &sub, t);
			if (r < 0) return n ? n : r;
			*(uint32_t *)(m + 56) = r;
			n++;
			if (nr == 299 && (a3 & 0x10000 /* MSG_WAITFORONE */)) sub.rdx |= 0x40;
		}
		(void)a4;
		return n;
	}
	case 441 /* epoll_pwait2 */: {
		regs_t sub = *c;
		long ms = -1;
		if (a3) { struct timespec *ts = (void *)a3; ms = ts->tv_sec * 1000 + (ts->tv_nsec + 999999) / 1000000; }
		sub.r10 = ms;
		return sys_event(LX_epoll_pwait, &sub, t);
	}
	}
	return SC_NEXT;
}
