/* qnx_eventfd.c, written by `shimyard shims` (PS103): Linux eventfd for QNX 8.0 on a pipe.
 * See qnx_include/sys/eventfd.h for the calls and the link line.
 *
 * Each eventfd is the read end of a pipe plus a 64-bit counter in this table. The rule that keeps
 * the two in step, always under the lock: the pipe holds exactly one byte while the counter is
 * above zero, and none while it is zero. So poll(), select() and the generated epoll see the
 * descriptor readable exactly when a read() would return a value, as on Linux.
 * Both pipe ends are O_NONBLOCK inside; a blocking eventfd read waits in poll() and retries.
 * Closing: link with -Wl,--wrap=close so close() frees the counter and the pipe's write end. When
 * the timerfd or epoll shims are linked too, whichever __wrap_close/__wrap_read the linker keeps
 * calls the other shims through weak references, so one wrap serves all of them. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <string.h>
#include <unistd.h>
#include "sys/eventfd.h"

struct qnx_eventfd {
    int used;              /* read with __atomic loads so qnx_eventfd_owns() needs no lock */
    int wfd;               /* the pipe's write end */
    int sem;               /* EFD_SEMAPHORE */
    int nonblock;          /* EFD_NONBLOCK, as asked for at creation */
    uint64_t count;
};

static struct qnx_eventfd tab[QNX_EVENTFD_FDMAX];
static int live;           /* eventfds open; read()/write() of other descriptors skip the table while 0 */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t drained = PTHREAD_COND_INITIALIZER;   /* a read made room under 2^64 - 2 */

/* With the wraps the linker points __real_* at libc; without them they stay NULL and the plain
 * calls here are libc's anyway. */
extern int __real_close(int fd) __attribute__((weak));
extern ssize_t __real_read(int fd, void *buf, size_t n) __attribute__((weak));
extern ssize_t __real_write(int fd, const void *buf, size_t n) __attribute__((weak));
extern void qnx_epoll_forget_fd(int fd) __attribute__((weak));
extern void qnx_epoll_rearm_fd(int fd) __attribute__((weak));

static int real_close(int fd) { return __real_close ? __real_close(fd) : close(fd); }
static ssize_t real_read(int fd, void *b, size_t n) { return __real_read ? __real_read(fd, b, n) : read(fd, b, n); }
static ssize_t real_write(int fd, const void *b, size_t n) { return __real_write ? __real_write(fd, b, n) : write(fd, b, n); }

int qnx_eventfd_owns(int fd)
{
    return fd >= 0 && fd < QNX_EVENTFD_FDMAX && __atomic_load_n(&live, __ATOMIC_ACQUIRE) &&
           __atomic_load_n(&tab[fd].used, __ATOMIC_ACQUIRE);
}

int eventfd(unsigned int initval, int flags)
{
    if (flags & ~(EFD_SEMAPHORE | EFD_CLOEXEC | EFD_NONBLOCK)) { errno = EINVAL; return -1; }
    int p[2];
    if (pipe(p) == -1)
        return -1;
    if (p[0] >= QNX_EVENTFD_FDMAX) {
        real_close(p[0]); real_close(p[1]);
        errno = EMFILE;
        return -1;
    }
    for (int i = 0; i < 2; i++) {
        fcntl(p[i], F_SETFL, fcntl(p[i], F_GETFL) | O_NONBLOCK);
        if (i == 1 || (flags & EFD_CLOEXEC))
            fcntl(p[i], F_SETFD, FD_CLOEXEC);
    }
    pthread_mutex_lock(&lock);
    struct qnx_eventfd *e = &tab[p[0]];
    e->wfd = p[1];
    e->sem = (flags & EFD_SEMAPHORE) != 0;
    e->nonblock = (flags & EFD_NONBLOCK) != 0;
    e->count = initval;
    if (initval)
        (void)real_write(p[1], "e", 1);
    __atomic_store_n(&e->used, 1, __ATOMIC_RELEASE);
    __atomic_add_fetch(&live, 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&lock);
    return p[0];
}

ssize_t qnx_eventfd_read(int fd, void *buf, size_t n)
{
    if (!qnx_eventfd_owns(fd))
        return real_read(fd, buf, n);
    if (n < sizeof(uint64_t)) { errno = EINVAL; return -1; }
    for (;;) {
        pthread_mutex_lock(&lock);
        struct qnx_eventfd *e = &tab[fd];
        if (!e->used) { pthread_mutex_unlock(&lock); errno = EBADF; return -1; }
        if (e->count) {
            uint64_t v = e->sem ? 1 : e->count;
            e->count -= v;
            if (!e->count) {
                char c;
                (void)real_read(fd, &c, 1);    /* counter back to 0: take the marker byte */
            }
            pthread_cond_broadcast(&drained);
            pthread_mutex_unlock(&lock);
            memcpy(buf, &v, sizeof v);
            return (ssize_t)sizeof v;
        }
        int nonblock = e->nonblock;
        pthread_mutex_unlock(&lock);
        if (nonblock) { errno = EAGAIN; return -1; }
        struct pollfd p = {fd, POLLIN, 0};
        int pr = poll(&p, 1, -1), pe = errno;
        if (qnx_epoll_rearm_fd)
            qnx_epoll_rearm_fd(fd);             /* QNX keeps one notification per descriptor: this
                                                 * poll() took it from an epoll set watching fd */
        if (pr == -1 && pe == EINTR) {
            errno = EINTR;
            return -1;                          /* a signal interrupts a blocked read, as on Linux */
        }
    }
}

ssize_t qnx_eventfd_write(int fd, const void *buf, size_t n)
{
    if (!qnx_eventfd_owns(fd))
        return real_write(fd, buf, n);
    uint64_t v;
    if (n < sizeof v) { errno = EINVAL; return -1; }
    memcpy(&v, buf, sizeof v);
    if (v == UINT64_MAX) { errno = EINVAL; return -1; }
    pthread_mutex_lock(&lock);
    struct qnx_eventfd *e = &tab[fd];
    for (;;) {
        if (!e->used) { pthread_mutex_unlock(&lock); errno = EBADF; return -1; }
        if (UINT64_MAX - 1 - e->count >= v)
            break;
        if (e->nonblock) { pthread_mutex_unlock(&lock); errno = EAGAIN; return -1; }
        pthread_cond_wait(&drained, &lock);     /* Linux blocks the writer until a read */
    }
    if (v && !e->count)
        (void)real_write(e->wfd, "e", 1);       /* 0 -> above 0: the descriptor turns readable */
    e->count += v;
    pthread_mutex_unlock(&lock);
    return (ssize_t)sizeof v;
}

void qnx_eventfd_release(int fd)
{
    if (!qnx_eventfd_owns(fd))
        return;
    pthread_mutex_lock(&lock);
    struct qnx_eventfd *e = &tab[fd];
    if (e->used) {
        __atomic_store_n(&e->used, 0, __ATOMIC_RELEASE);
        real_close(e->wfd);
        e->count = 0;
        __atomic_sub_fetch(&live, 1, __ATOMIC_RELEASE);
        pthread_cond_broadcast(&drained);       /* a blocked writer sees EBADF */
    }
    pthread_mutex_unlock(&lock);
}

int qnx_eventfd_close(int fd)
{
    qnx_eventfd_release(fd);
    if (qnx_epoll_forget_fd)
        qnx_epoll_forget_fd(fd);
    return real_close(fd);
}

int eventfd_read(int fd, eventfd_t *value)
{
    return qnx_eventfd_read(fd, value, sizeof *value) == (ssize_t)sizeof *value ? 0 : -1;
}

int eventfd_write(int fd, eventfd_t value)
{
    return qnx_eventfd_write(fd, &value, sizeof value) == (ssize_t)sizeof value ? 0 : -1;
}

/* used only when the program is linked with -Wl,--wrap=read,--wrap=write,--wrap=close. read and
 * close are weak: when qnx_timerfd.c is linked too, its versions win and call these. */
__attribute__((weak)) int __wrap_close(int fd) { return qnx_eventfd_close(fd); }
__attribute__((weak)) ssize_t __wrap_read(int fd, void *buf, size_t n) { return qnx_eventfd_read(fd, buf, n); }
ssize_t __wrap_write(int fd, const void *buf, size_t n) { return qnx_eventfd_write(fd, buf, n); }
