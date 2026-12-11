/* qnx_epoll.c, written by `shimyard shims` (PS101/PS102): level-triggered epoll on poll().
 * See qnx_include/sys/epoll.h for what is supported. An epoll descriptor is a real descriptor
 * (open of /dev/null), so its number is unique and close() needs no wrapper; if the number is
 * reused by a later epoll_create, the stale set is reset.
 * Closing a watched descriptor. Linux drops it from every set. Here, link with -Wl,--wrap=close
 * and close() does the same (qnx_epoll_forget_fd). Without the wrap a closed descriptor is
 * dropped at the next wait (poll reports POLLNVAL), but if its number is reused first, the old
 * entry reports the new file. fstat cannot tell the two apart on QNX 8.0: io-sock gives every UDP
 * socket the same st_ino, and a new pipe reuses a freed pipe's st_ino.
 * Each set has a wake pipe whose read end is in every wait, so an epoll_ctl() from another thread
 * wakes a wait already in progress and takes effect at once, as on Linux. The pipe is written only
 * when a thread is waiting on the set, at most one byte at a time: a loop that re-arms its own
 * descriptors between waits never touches it. The byte is drained as soon as no thread is inside
 * a wait that started before the last change, so several threads waiting on one set are each
 * woken once per change instead of polling the pipe until they all happen to be outside ppoll(). */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/socket.h>
#include "sys/epoll.h"

/* recv() lives in libsocket on QNX 8.0. A weak reference keeps this file free of that library:
 * programs that use sockets link -lsocket anyway, and only they need EPOLLRDHUP. */
#pragma weak recv

struct entry { int fd; uint32_t events; epoll_data_t data; int armed; };
/* waiters: threads inside ppoll() on this set; fresh: those of them whose snapshot has every change
 * so far (gen counts successful epoll_ctl calls); pending: a wake byte is in the pipe */
struct set { int epfd, used, n, cap, next, wake[2], waiters, fresh, pending; unsigned gen; struct entry *e; };
static struct set *sets;
static int nsets;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static struct set *find(int epfd)
{
    for (int i = 0; i < nsets; i++)
        if (sets[i].used && sets[i].epfd == epfd)
            return &sets[i];
    errno = EBADF;
    return NULL;
}

/* close() without going through a --wrap=close wrapper (and without re-entering this file) */
extern int __real_close(int fd) __attribute__((weak));
static void raw_close(int fd)
{
    if (fd >= 0)
        (void)(__real_close ? __real_close(fd) : close(fd));
}

/* the set's wake pipe: both ends non-blocking and close-on-exec, never seen by the program */
static int wake_pipe(int w[2])
{
    if (pipe(w) != 0)
        return -1;
    for (int k = 0; k < 2; k++) {
        fcntl(w[k], F_SETFD, FD_CLOEXEC);
        fcntl(w[k], F_SETFL, fcntl(w[k], F_GETFL) | O_NONBLOCK);
    }
    return 0;
}

/* write() without going through the eventfd shim's --wrap=write wrapper */
extern ssize_t __real_write(int fd, const void *buf, size_t n) __attribute__((weak));
static void wake(int w)
{
    int e = errno;
    /* called with the lock held, so `pending` and the pipe's contents always agree */
    (void)(__real_write ? __real_write(w, "w", 1) : write(w, "w", 1));
    errno = e;
}

static void drain(int r)
{
    char b[64];
    int e = errno;
    while (read(r, b, sizeof b) > 0)
        ;
    errno = e;
}

int epoll_create1(int flags)
{
    if (flags & ~EPOLL_CLOEXEC) { errno = EINVAL; return -1; }
    int w[2];
    if (wake_pipe(w) != 0)
        return -1;
    int fd = open("/dev/null", O_RDONLY | ((flags & EPOLL_CLOEXEC) ? O_CLOEXEC : 0));
    if (fd < 0) {
        int e = errno;
        raw_close(w[0]); raw_close(w[1]);
        errno = e;
        return -1;
    }
    int old[2] = {-1, -1};
    pthread_mutex_lock(&lock);
    struct set *s = find(fd);            /* number reused after close(): stale set */
    if (s) { old[0] = s->wake[0]; old[1] = s->wake[1]; }
    for (int i = 0; !s && i < nsets; i++)
        if (!sets[i].used)
            s = &sets[i];
    if (!s) {
        struct set *g = realloc(sets, (size_t)(nsets + 8) * sizeof *g);
        if (!g) {
            pthread_mutex_unlock(&lock);
            raw_close(fd); raw_close(w[0]); raw_close(w[1]);
            errno = ENOMEM;
            return -1;
        }
        memset(g + nsets, 0, 8 * sizeof *g);
        sets = g;
        s = &sets[nsets];
        nsets += 8;
    }
    s->epfd = fd; s->used = 1; s->n = s->next = 0;
    s->wake[0] = w[0]; s->wake[1] = w[1];
    s->waiters = s->fresh = s->pending = 0;
    pthread_mutex_unlock(&lock);
    raw_close(old[0]); raw_close(old[1]);
    return fd;
}

int epoll_create(int size)
{
    if (size <= 0) { errno = EINVAL; return -1; }
    return epoll_create1(0);
}

/* a stream socket whose peer shut down its writing side: readable with nothing to read */
static int peer_closed(int fd)
{
    char c;
    return recv && recv(fd, &c, 1, MSG_PEEK | MSG_DONTWAIT) == 0;
}

void qnx_epoll_forget_fd(int fd)
{
    if (__atomic_load_n(&nsets, __ATOMIC_ACQUIRE) == 0)
        return;
    int old[2] = {-1, -1};
    pthread_mutex_lock(&lock);
    for (int k = 0; k < nsets; k++) {
        struct set *s = &sets[k];
        if (!s->used)
            continue;
        if (s->epfd == fd) {          /* the epoll descriptor itself */
            s->used = 0;
            old[0] = s->wake[0]; old[1] = s->wake[1];
            continue;
        }
        for (int i = 0; i < s->n; i++)
            if (s->e[i].fd == fd)
                s->e[i--] = s->e[--s->n];
    }
    pthread_mutex_unlock(&lock);
    raw_close(old[0]); raw_close(old[1]);
}

/* With -Wl,--wrap=close. Weak: qnx_timerfd.c's __wrap_close takes precedence when both shims are
 * linked, and it calls qnx_epoll_forget_fd too. With qnx_eventfd.c (also weak) either one may be
 * kept, so each frees the other's state. */
extern void qnx_eventfd_release(int fd) __attribute__((weak));
__attribute__((weak)) int __wrap_close(int fd)
{
    qnx_epoll_forget_fd(fd);
    if (qnx_eventfd_release)
        qnx_eventfd_release(fd);
    return __real_close ? __real_close(fd) : close(fd);
}

static short to_poll(uint32_t ev)
{
    return (short)(((ev & EPOLLIN) ? POLLIN : 0) | ((ev & EPOLLPRI) ? POLLPRI : 0) |
                   ((ev & EPOLLOUT) ? POLLOUT : 0));
}

int epoll_ctl(int epfd, int op, int fd, struct epoll_event *ev)
{
    int rc = -1;
    /* EPOLLET is accepted and delivered level-triggered: an edge-triggered program reads or
     * writes until EAGAIN, so it sees the same data. A descriptor registered for
     * EPOLLOUT | EPOLLET without EPOLLONESHOT spins, since a writable socket stays ready
     * (shimyard's PS102 warns about that mask). */
    if (op != EPOLL_CTL_DEL && (!ev || (ev->events & EPOLLEXCLUSIVE))) {
        errno = ev ? EINVAL : EFAULT;
        return -1;
    }
    if (fd == epfd || fcntl(fd, F_GETFD) < 0) { errno = fd == epfd ? EINVAL : EBADF; return -1; }
    pthread_mutex_lock(&lock);
    struct set *s = find(epfd);
    if (!s)
        goto out;
    int i = 0;
    while (i < s->n && s->e[i].fd != fd)
        i++;
    if (op == EPOLL_CTL_ADD) {
        if (i < s->n) { errno = EEXIST; goto out; }
        if (s->n == s->cap) {
            int cap = s->cap ? 2 * s->cap : 16;
            struct entry *e = realloc(s->e, (size_t)cap * sizeof *e);
            if (!e) { errno = ENOMEM; goto out; }
            s->e = e; s->cap = cap;
        }
        s->e[s->n++] = (struct entry){fd, ev->events, ev->data, 1};
        rc = 0;
    } else if (i == s->n) {
        errno = ENOENT;
    } else if (op == EPOLL_CTL_MOD) {
        s->e[i].events = ev->events; s->e[i].data = ev->data; s->e[i].armed = 1;
        rc = 0;
    } else if (op == EPOLL_CTL_DEL) {
        s->e[i] = s->e[--s->n];
        rc = 0;
    } else {
        errno = EINVAL;
    }
out:
    if (rc == 0) {
        s->gen++;
        s->fresh = 0;                /* every wait in progress now has an old snapshot */
        if (s->waiters > 0 && !s->pending) {
            s->pending = 1;          /* a wait in progress picks the change up now */
            wake(s->wake[1]);
        }
    }
    pthread_mutex_unlock(&lock);
    return rc;
}

static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

int epoll_pwait(int epfd, struct epoll_event *events, int maxevents, int timeout, const sigset_t *mask)
{
    if (maxevents <= 0 || !events) { errno = EINVAL; return -1; }
    long long deadline = timeout > 0 ? now_ms() + timeout : 0;
    struct entry *snap = NULL;
    struct pollfd *p = NULL;
    int out = 0, r = 0;
    for (;;) {
        pthread_mutex_lock(&lock);
        struct set *s = find(epfd);
        if (!s) { pthread_mutex_unlock(&lock); r = -1; break; }
        int n = s->n, wr = s->wake[0];
        if (s->pending && s->waiters == s->fresh) {
            drain(wr);               /* no wait in progress has an old snapshot, and this one */
            s->pending = 0;          /* will take a new one: nobody needs the byte any more */
        }
        struct entry *sn = realloc(snap, (size_t)(n ? n : 1) * sizeof *sn);
        if (sn)
            snap = sn;
        struct pollfd *pn = sn ? realloc(p, (size_t)(n + 1) * sizeof *pn) : NULL;
        if (pn)
            p = pn;
        if (!sn || !pn) { pthread_mutex_unlock(&lock); errno = ENOMEM; r = -1; break; }
        memcpy(snap, s->e, (size_t)n * sizeof *snap);
        for (int i = 0; i < n; i++) {
            p[i].fd = snap[i].armed ? snap[i].fd : -1;     /* poll() skips negative fds */
            p[i].events = to_poll(snap[i].events);
            p[i].revents = 0;
        }
        p[n].fd = wr;                /* written by epoll_ctl() in another thread */
        p[n].events = POLLIN;
        p[n].revents = 0;
        int start = n ? s->next % n : 0;
        s->next++;                   /* rotate so one busy descriptor cannot starve the rest */
        s->waiters++;
        s->fresh++;
        unsigned gen = s->gen;
        pthread_mutex_unlock(&lock); /* poll without the lock: handlers call epoll_ctl */

        /* ppoll swaps in the caller's signal mask for the wait only, atomically, as epoll_pwait
         * does on Linux; with mask NULL it is plain poll. */
        struct timespec ts, *tsp = NULL;
        if (timeout >= 0) {
            long long left = timeout > 0 ? deadline - now_ms() : 0;
            if (left < 0)
                left = 0;
            ts.tv_sec = (time_t)(left / 1000);
            ts.tv_nsec = (long)(left % 1000) * 1000000L;
            tsp = &ts;
        }
        r = ppoll(p, (nfds_t)n + 1, tsp, mask);
        pthread_mutex_lock(&lock);
        s = find(epfd);
        if (s && s->waiters > 0) {
            s->waiters--;
            if (s->gen == gen && s->fresh > 0)
                s->fresh--;
        }
        if (r <= 0) {
            pthread_mutex_unlock(&lock);
            break;
        }
        for (int k = 0; s && k < n && out < maxevents; k++) {
            int i = (start + k) % n;
            short re = p[i].revents;
            if (!re)
                continue;
            int j = 0;               /* the entry may have moved, changed or gone since the snapshot */
            while (j < s->n && s->e[j].fd != snap[i].fd)
                j++;
            if (j == s->n || !s->e[j].armed)
                continue;
            if (re & POLLNVAL) {     /* closed descriptor: Linux drops it from the set */
                s->e[j] = s->e[--s->n];
                continue;
            }
            uint32_t rdhup = snap[i].events & EPOLLRDHUP;
            uint32_t ev = ((re & POLLIN) ? EPOLLIN : 0) | ((re & POLLPRI) ? EPOLLPRI : 0) |
                          ((re & POLLOUT) ? EPOLLOUT : 0) | ((re & POLLERR) ? EPOLLERR : 0) |
                          ((re & POLLHUP) ? (EPOLLHUP | rdhup) : 0) |
                          ((rdhup && (re & POLLIN) && !(re & POLLHUP) && peer_closed(snap[i].fd)) ? EPOLLRDHUP : 0);
            ev &= s->e[j].events | EPOLLERR | EPOLLHUP;   /* a MOD during the wait narrowed the mask */
            if (!ev)
                continue;
            events[out].events = ev;
            events[out].data = s->e[j].data;
            out++;
            if (s->e[j].events & EPOLLONESHOT)
                s->e[j].armed = 0;   /* until the next EPOLL_CTL_MOD */
        }
        pthread_mutex_unlock(&lock);
        if (!s) { errno = EBADF; r = -1; break; }
        /* only the wake pipe, or entries changed or removed meanwhile: wait again with the time
         * left, as Linux does (it never returns 0 before the timeout) */
        if (out > 0 || (timeout >= 0 && (timeout == 0 || now_ms() >= deadline)))
            break;
    }
    free(snap);
    free(p);
    return r < 0 ? -1 : out;
}

int epoll_wait(int epfd, struct epoll_event *events, int maxevents, int timeout)
{
    return epoll_pwait(epfd, events, maxevents, timeout, NULL);
}

/* poll() arms every descriptor on every wait, so a program's own poll() on a watched descriptor
 * takes nothing away from a set: nothing to do (the ionotify backend re-arms here) */
void qnx_epoll_rearm_fd(int fd)
{
    (void)fd;
}

const char *qnx_epoll_backend(void)
{
    return "poll";
}
