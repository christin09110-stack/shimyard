/* sys/epoll.h for QNX 8.0, written by `shimyard shims` (PS101/PS102).
 * Put the directory holding this sys/ on the include path and compile qnx_epoll.c into the program.
 * qnx_epoll.c comes in two backends (`shimyard shims --epoll-backend`, qnx_epoll_backend() says which):
 *  - ionotify (default): each set owns a private channel; every descriptor is armed once with
 *    ionotify() and its readiness arrives as a pulse, so a wait costs the same with 0 or 256 idle
 *    descriptors. EPOLLET is a real edge (_NOTIFY_ACTION_EDGEARM): EPOLLOUT|EPOLLET does not spin.
 *    QNX keeps one notification per descriptor: after your own poll()/select() on a descriptor that
 *    is in a set, call qnx_epoll_rearm_fd(fd). A process has 100 channels (RLIMIT_CHANNELS_NP), so
 *    at most about 100 sets at once.
 *  - poll: each wait is one ppoll() over the whole set, O(n) per call. EPOLLET is accepted and
 *    delivered level-triggered (a program that drains to EAGAIN reads the same data; EPOLLOUT|EPOLLET
 *    without EPOLLONESHOT spins on a writable socket: pair it with EPOLLONESHOT). Each set has a wake
 *    pipe, two extra descriptors.
 * Both: epoll_create, epoll_create1, epoll_ctl (ADD/MOD/DEL), epoll_wait, epoll_pwait (the signal
 * mask is installed for the wait only), EPOLLIN/PRI/OUT/ERR/HUP/RDHUP, EPOLLONESHOT (silent until
 * EPOLL_CTL_MOD), data.ptr/fd/u32/u64; any number of threads per set, and epoll_ctl() from another
 * thread takes effect in a wait already in progress. Link with -Wl,--wrap=close and close() drops a
 * descriptor from every set at once, as on Linux; without the wrap call qnx_epoll_forget_fd(fd)
 * before close() (the poll backend also drops it at the next wait, unless the number was reused).
 * EPOLLRDHUP on a stream socket: reported with POLLHUP, and when the peer shut down its writing
 * side (readable, recv(MSG_PEEK) returns 0). That uses recv(), so it is active in programs linked
 * with -lsocket, which is every program with sockets.
 * On a QNX 8.0 pipe, end-of-file after the writer closes is reported as EPOLLIN (poll gives POLLIN).
 * Not supported: EPOLLEXCLUSIVE (rejected with EINVAL), nesting an epoll fd in another. */
#ifndef SHIMYARD_QNX_SYS_EPOLL_H
#define SHIMYARD_QNX_SYS_EPOLL_H
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
/* glibc's <sys/epoll.h> makes __uint32_t visible and Linux code declares event masks with it; on
 * QNX 8.0 io-sock's <sys/socket.h> declares it (as _Uint32t) */
#include <sys/socket.h>

#define EPOLLIN 0x001u
#define EPOLLPRI 0x002u
#define EPOLLOUT 0x004u
#define EPOLLERR 0x008u
#define EPOLLHUP 0x010u
#define EPOLLRDHUP 0x2000u
#define EPOLLRDNORM EPOLLIN
#define EPOLLWRNORM EPOLLOUT
#define EPOLLEXCLUSIVE (1u << 28)
#define EPOLLONESHOT (1u << 30)
#define EPOLLET (1u << 31)
#define EPOLL_CTL_ADD 1
#define EPOLL_CTL_DEL 2
#define EPOLL_CTL_MOD 3
#define EPOLL_CLOEXEC O_CLOEXEC

typedef union epoll_data {
    void *ptr;
    int fd;
    uint32_t u32;
    uint64_t u64;
} epoll_data_t;

struct epoll_event {
    uint32_t events;
    epoll_data_t data;
};

#ifdef __cplusplus
extern "C" {
#endif
int epoll_create(int size);
int epoll_create1(int flags);
int epoll_ctl(int epfd, int op, int fd, struct epoll_event *ev);
int epoll_wait(int epfd, struct epoll_event *events, int maxevents, int timeout);
int epoll_pwait(int epfd, struct epoll_event *events, int maxevents, int timeout, const sigset_t *mask);
void qnx_epoll_forget_fd(int fd);   /* drop fd from every set (what the close() wrap does) */
void qnx_epoll_rearm_fd(int fd);    /* after your own poll()/select() on a watched fd (ionotify backend) */
const char *qnx_epoll_backend(void); /* "ionotify" or "poll" */
#ifdef __cplusplus
}
#endif
#endif
