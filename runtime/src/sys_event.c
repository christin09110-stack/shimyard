/* sys_event.c - epoll, eventfd and timerfd for Linux programs, on Shimyard's QNX shims
 * (src/shimyard/data/shims: epoll on ionotify() + pulses, eventfd on a pipe + counter,
 * timerfd on a kernel timer that delivers pulses). Only the ABI is converted here:
 * Linux's epoll_event is packed (12 bytes), Linux's itimerspec is {interval, value} while
 * QNX's is {value, interval}. */
#include <time.h>
#include "sys/epoll.h"
#include "sys/eventfd.h"
#include "../../../src/shimyard/data/shims/qnx_timerfd.h"
#include "shimx.h"

struct lx_epoll_event { uint32_t events; uint64_t data; } __attribute__((packed));

/* which descriptors are epoll sets (Linux checks this; the shim only knows its own table) */
static unsigned char is_ep[4096];
static long ep_check(int epfd)
{
	if (epfd < 0 || fcntl(epfd, F_GETFD) < 0) return -LX_EBADF;
	if (epfd >= 4096 || !is_ep[epfd]) return -LX_EINVAL;
	return 0;
}
static long ep_new(int fd) { if (fd < 0) return lx_err(errno); if (fd < 4096) is_ep[fd] = 1; return fd; }
struct lx_itimerspec { struct timespec interval, value; };

static long ep_wait(struct tb *t, int epfd, struct lx_epoll_event *out, int max, int timeout)
{
	long e = ep_check(epfd);
	if (e) return e;
	if (max <= 0 || max > 4096) return -LX_EINVAL;
	struct epoll_event ev[max > 256 ? 256 : max];
	int n = epoll_wait(epfd, ev, max > 256 ? 256 : max, timeout);
	if (n < 0) return lx_err(errno == ESRCH ? EINTR : errno);   /* the pulse wait ends with ESRCH on a signal */
	(void)t;
	for (int i = 0; i < n; i++) { out[i].events = ev[i].events; out[i].data = ev[i].data.u64; }
	return n;
}

long sys_event(long nr, regs_t *c, struct tb *t)
{
	unsigned long a0 = c->rdi, a1 = c->rsi, a2 = c->rdx, a3 = c->r10;
	switch (nr) {
	case LX_epoll_create: if ((int)a0 <= 0) return -LX_EINVAL; return ep_new(epoll_create1(0));
	case LX_epoll_create1: if (a0 & ~LX_O_CLOEXEC) return -LX_EINVAL; return ep_new(epoll_create1((a0 & LX_O_CLOEXEC) ? EPOLL_CLOEXEC : 0));
	case LX_epoll_ctl: {
		long chk = ep_check(a0);
		if (chk) return chk;
		struct stat st;
		if (fstat(a2, &st) < 0) return -LX_EBADF;
		if ((int)a0 == (int)a2 || a1 < 1 || a1 > 3) return -LX_EINVAL;
		if (S_ISREG(st.st_mode) || S_ISDIR(st.st_mode)) return -LX_EPERM;   /* Linux: files are always ready */
		if (a1 != 2 && !a3) return -LX_EFAULT;
		struct epoll_event e = { 0 };
		if (a3) {
			struct lx_epoll_event *l = (void *)a3;
			if ((l->events & (1u << 28)) && a1 == 3) return -LX_EINVAL;
			e.events = l->events & ~(1u << 28);   /* EPOLLEXCLUSIVE: wake one waiter; harmless to drop */
			e.data.u64 = l->data;
		}
		return R(epoll_ctl(a0, a1, a2, a3 ? &e : NULL));
	}
	case LX_epoll_wait: case LX_epoll_pwait:
		return ep_wait(t, a0, (void *)a1, a2, (int)a3);
	case LX_eventfd: case LX_eventfd2: {
		int f = 0;
		if (nr == LX_eventfd2) {
			if (a1 & 1) f |= EFD_SEMAPHORE;
			if (a1 & LX_O_CLOEXEC) f |= EFD_CLOEXEC;
			if (a1 & LX_O_NONBLOCK) f |= EFD_NONBLOCK;
		}
		return R(eventfd(a0, f));
	}
	case LX_timerfd_create: {
		int f = 0;
		if (a1 & LX_O_CLOEXEC) f |= TFD_CLOEXEC;
		if (a1 & LX_O_NONBLOCK) f |= TFD_NONBLOCK;
		return R(timerfd_create(clk_l2q(a0), f));
	}
	case LX_timerfd_settime: {
		struct lx_itimerspec *ln = (void *)a2, *lo = (void *)a3;
		struct itimerspec nv = { .it_value = ln->value, .it_interval = ln->interval }, ov;
		if (timerfd_settime(a0, (a1 & 1) ? TFD_TIMER_ABSTIME : 0, &nv, lo ? &ov : NULL) < 0) return lx_err(errno);
		if (lo) { lo->value = ov.it_value; lo->interval = ov.it_interval; }
		return 0;
	}
	case LX_timerfd_gettime: {
		struct itimerspec cv;
		if (timerfd_gettime(a0, &cv) < 0) return lx_err(errno);
		struct lx_itimerspec *lo = (void *)a1;
		lo->value = cv.it_value; lo->interval = cv.it_interval;
		return 0;
	}
	}
	return SC_NEXT;
}

/* read/write/close of a descriptor that may be an eventfd or timerfd */
long ev_read(int fd, void *buf, size_t n)
{
	if (qnx_eventfd_owns(fd)) return R(qnx_eventfd_read(fd, buf, n));
	return R(qnx_timerfd_read(fd, buf, n));
}
long ev_write(int fd, const void *buf, size_t n)
{
	if (qnx_eventfd_owns(fd)) return R(qnx_eventfd_write(fd, buf, n));
	return R(write(fd, buf, n));
}
long ev_close(int fd) { if (fd >= 0 && fd < 4096) is_ep[fd] = 0; return R(qnx_timerfd_close(fd)); }
void ev_rearm(int fd) { qnx_epoll_rearm_fd(fd); }
