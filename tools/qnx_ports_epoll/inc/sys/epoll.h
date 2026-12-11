/* Lets the shim checks (epoll_test.c) and wake_bench.c build against qnx-ports/epoll unchanged.
 * Includes qnx-ports' own header, then adds what it lacks, so each missing feature shows up as a
 * failed check instead of a compile error:
 *   EPOLLRDHUP, EPOLLEXCLUSIVE, EPOLLONESHOT, EPOLLET  Linux's values; the library is passed them as-is
 *   epoll_pwait()          not in the library; compat.c returns -1/ENOSYS
 *   qnx_epoll_backend()    returns "ionotify" so the edge-triggered checks run too
 *   qnx_epoll_rearm_fd()   shimyard-only hook; a no-op here */
#ifndef QNX_PORTS_EPOLL_COMPAT_H
#define QNX_PORTS_EPOLL_COMPAT_H
#include <signal.h>
#include QNX_PORTS_EPOLL_H
#ifndef EPOLLRDHUP
#define EPOLLRDHUP 0x2000u
#endif
#ifndef EPOLLEXCLUSIVE
#define EPOLLEXCLUSIVE (1u << 28)
#endif
#ifndef EPOLLONESHOT
#define EPOLLONESHOT (1u << 30)
#endif
#ifndef EPOLLET
#define EPOLLET (1u << 31)
#endif
int epoll_pwait(int epfd, struct epoll_event *events, int maxevents, int timeout, const sigset_t *mask);
const char *qnx_epoll_backend(void);
void qnx_epoll_rearm_fd(int fd);
#endif
