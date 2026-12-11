/* qnx_timerfd.c: the one definition of shimyard's timerfd table for QNX 8.0 (see qnx_timerfd.h).
 * Compile once, as C, and link into the program:
 *     qcc -Vgcc_ntox86_64 -c qnx_timerfd.c
 *     ... -Wl,--wrap=read,--wrap=close   (recommended: read() returns the summed expiry count and
 *                                         plain close() frees timers at once)
 * Written by shimyard (rule PS104). Everything it uses is in libc.
 *
 * One private channel and one receiving thread serve every timer of the process (QNX 8.0 allows
 * about 100 channels per process, so a channel per timer would cap the program at ~100 timers).
 * Each timer_create(SIGEV_PULSE) pulse carries the timer's slot and a generation number, so a
 * pulse still queued for a timer that was just closed is recognised and dropped. The receiving
 * thread runs at the priority of the pulse it is handling (SIGEV_PULSE_PRIO_INHERIT records the
 * priority of the thread that created the timer).
 *
 * Expiry counting. Each timer keeps the number of expiries not yet read (`pending`, plus
 * timer_getoverrun() for expiries the kernel coalesced). The pipe holds at most one 8-byte record:
 * the thread writes one only when the pipe is empty, so the pipe never fills and no expiry is lost.
 * The wrapped read() consumes the record and returns `pending` as one 8-byte value, as Linux does.
 * An unwrapped read() gets the record itself, whose value is the expiries counted since the last
 * record; expiries that arrive while it sits unread go into the next record. */
#ifdef __QNX__
#include "qnx_timerfd.h"

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <unistd.h>
#include <string.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>
#include <sys/stat.h>

#ifndef QNX_TIMERFD_MAX
#define QNX_TIMERFD_MAX 1024
#endif
#define QNX_TIMERFD_PULSE_CODE (_PULSE_CODE_MINAVAIL + 7)
#define SLOT_BITS 16
#ifndef QNX_TIMERFD_FDMAP
#define QNX_TIMERFD_FDMAP 4096     /* descriptors below this are found by index, above by a scan */
#endif

struct qnx_timerfd {
    int used;              /* slot taken; changed only under the lock */
    int gen;               /* bumped on every reuse; stale pulses carry the old value */
    int rfd, wfd;
    dev_t dev;             /* the pipe's identity, so a reused descriptor number is not ours */
    ino_t ino;
    timer_t timer;
    uint64_t pending;      /* expiries not yet returned by the wrapped read() */
    uint64_t unrec;        /* expiries not yet written into a pipe record */
};
static struct qnx_timerfd qnx_timerfd_tab[QNX_TIMERFD_MAX];
static unsigned short qnx_timerfd_slot_of[QNX_TIMERFD_FDMAP];   /* fd -> slot + 1, 0 = none */
static int qnx_timerfd_live;   /* timers in use; read() and close() skip the lock while it is 0 */
static pthread_mutex_t qnx_timerfd_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t qnx_timerfd_once = PTHREAD_ONCE_INIT;
static int qnx_timerfd_chid = -1, qnx_timerfd_coid = -1;

/* With -Wl,--wrap=close the linker points __real_close at libc's close(); without it the weak
 * reference stays NULL and close() here is libc's anyway. */
extern int __real_close(int fd) __attribute__((weak));
extern ssize_t __real_read(int fd, void *buf, size_t n) __attribute__((weak));
static int real_close(int fd)
{
    return __real_close ? __real_close(fd) : close(fd);
}
static ssize_t real_read(int fd, void *buf, size_t n)
{
    return __real_read ? __real_read(fd, buf, n) : read(fd, buf, n);
}

/* bytes waiting in the timer's pipe; fstat of the write end reports them on QNX 8.0 */
static off_t pipe_bytes(const struct qnx_timerfd *t)
{
    struct stat st;
    return fstat(t->wfd, &st) == -1 ? 0 : st.st_size;
}

/* caller holds the lock. A slot matches when it holds this descriptor number AND the descriptor
 * still names the slot's pipe: a number freed by a plain close() (no wrap) and reused by open() is
 * not taken for the timer. */
static int is_ours(const struct qnx_timerfd *t, int fd, const struct stat *st)
{
    return t->used && t->rfd == fd && t->dev == st->st_dev && t->ino == st->st_ino;
}

static struct qnx_timerfd *find_locked(int fd)
{
    struct stat st;
    if (fd < 0 || qnx_timerfd_live == 0)
        return NULL;
    if (fd < QNX_TIMERFD_FDMAP) {
        int s = qnx_timerfd_slot_of[fd];
        if (s == 0 || fstat(fd, &st) == -1)
            return NULL;
        return is_ours(&qnx_timerfd_tab[s - 1], fd, &st) ? &qnx_timerfd_tab[s - 1] : NULL;
    }
    if (fstat(fd, &st) == -1)
        return NULL;
    for (int i = 0; i < QNX_TIMERFD_MAX; i++)
        if (is_ours(&qnx_timerfd_tab[i], fd, &st))
            return &qnx_timerfd_tab[i];
    return NULL;
}

/* caller holds the lock; the read end is the caller's to close */
static void release_locked(struct qnx_timerfd *t)
{
    timer_delete(t->timer);
    real_close(t->wfd);
    if (t->rfd >= 0 && t->rfd < QNX_TIMERFD_FDMAP && qnx_timerfd_slot_of[t->rfd] == t - qnx_timerfd_tab + 1)
        qnx_timerfd_slot_of[t->rfd] = 0;
    __atomic_sub_fetch(&qnx_timerfd_live, 1, __ATOMIC_RELEASE);
    t->rfd = t->wfd = -1;
    t->gen = (t->gen + 1) & 0x7fff;
    t->used = 0;
}

/* caller holds the lock: forget unread expiries and take the record out of the pipe (it is there,
 * so reading it cannot block) */
static void discard_locked(struct qnx_timerfd *t)
{
    uint64_t rec;
    t->pending = t->unrec = 0;
    if (pipe_bytes(t) >= (off_t)sizeof rec)
        (void)real_read(t->rfd, &rec, sizeof rec);
}

static void *pulse_thread(void *arg)
{
    struct _pulse p;
    sigset_t all;
    (void)arg;
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, NULL);   /* a closed reader gives EPIPE, not SIGPIPE */
    for (;;) {
        if (MsgReceivePulse(qnx_timerfd_chid, &p, sizeof p, NULL) == -1) {
            if (errno == EINTR)
                continue;
            return NULL;
        }
        if (p.code != QNX_TIMERFD_PULSE_CODE)
            continue;
        int slot = p.value.sival_int & ((1 << SLOT_BITS) - 1);
        int gen = p.value.sival_int >> SLOT_BITS;
        pthread_mutex_lock(&qnx_timerfd_lock);
        struct qnx_timerfd *t = slot < QNX_TIMERFD_MAX ? &qnx_timerfd_tab[slot] : NULL;
        if (t && t->used && t->gen == gen) {
            int over = timer_getoverrun(t->timer);
            uint64_t n = 1 + (over > 0 ? (uint64_t)over : 0);
            t->pending += n;
            t->unrec += n;
            /* at most one record in the pipe: write only when the last one was read */
            ssize_t w = pipe_bytes(t) == 0 ? write(t->wfd, &t->unrec, sizeof t->unrec)
                                           : write(t->wfd, &t->unrec, 0);   /* reader still there? */
            if (w == (ssize_t)sizeof t->unrec)
                t->unrec = 0;
            else if (w == -1 && errno == EPIPE)
                release_locked(t);  /* plain close() of the read end without the wrap */
        }
        pthread_mutex_unlock(&qnx_timerfd_lock);
    }
}

static void start_once(void)
{
    pthread_attr_t attr;
    pthread_t th;
    qnx_timerfd_chid = ChannelCreate(_NTO_CHF_PRIVATE);
    if (qnx_timerfd_chid == -1)
        return;
    qnx_timerfd_coid = ConnectAttach(0, 0, qnx_timerfd_chid, _NTO_SIDE_CHANNEL, 0);
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (qnx_timerfd_coid == -1 || pthread_create(&th, &attr, pulse_thread, NULL) != 0) {
        if (qnx_timerfd_coid != -1)
            ConnectDetach(qnx_timerfd_coid);
        ChannelDestroy(qnx_timerfd_chid);
        qnx_timerfd_chid = qnx_timerfd_coid = -1;
    } else {
        pthread_setname_np(th, "qnx_timerfd");
    }
    pthread_attr_destroy(&attr);
}

int timerfd_create(int clockid, int flags)
{
    int pfd[2], slot = -1, e;
    struct sigevent ev;
    struct stat st;

    pthread_once(&qnx_timerfd_once, start_once);
    if (qnx_timerfd_coid == -1) {
        errno = EAGAIN;
        return -1;
    }
    if (pipe(pfd) == -1)
        return -1;
    fcntl(pfd[1], F_SETFL, O_NONBLOCK);
    if (flags & TFD_NONBLOCK)
        fcntl(pfd[0], F_SETFL, O_NONBLOCK);
    if (flags & TFD_CLOEXEC) {
        fcntl(pfd[0], F_SETFD, FD_CLOEXEC);
        fcntl(pfd[1], F_SETFD, FD_CLOEXEC);
    }
    if (fstat(pfd[0], &st) == -1)
        goto fail;
    pthread_mutex_lock(&qnx_timerfd_lock);   /* find, mark and fill the slot in one critical section */
    for (int i = 0; i < QNX_TIMERFD_MAX; i++)
        if (!qnx_timerfd_tab[i].used) {
            slot = i;
            break;
        }
    if (slot == -1) {
        pthread_mutex_unlock(&qnx_timerfd_lock);
        errno = EMFILE;
        goto fail;
    }
    struct qnx_timerfd *t = &qnx_timerfd_tab[slot];
    SIGEV_PULSE_INIT(&ev, qnx_timerfd_coid, SIGEV_PULSE_PRIO_INHERIT, QNX_TIMERFD_PULSE_CODE,
                     slot | (t->gen << SLOT_BITS));
    if (timer_create(clockid, &ev, &t->timer) == -1) {
        pthread_mutex_unlock(&qnx_timerfd_lock);
        goto fail;
    }
    t->used = 1;
    t->rfd = pfd[0];
    t->wfd = pfd[1];
    t->dev = st.st_dev;
    t->ino = st.st_ino;
    t->pending = t->unrec = 0;
    if (pfd[0] < QNX_TIMERFD_FDMAP)
        qnx_timerfd_slot_of[pfd[0]] = (unsigned short)(slot + 1);
    __atomic_add_fetch(&qnx_timerfd_live, 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&qnx_timerfd_lock);
    return pfd[0];
fail:
    e = errno;
    real_close(pfd[0]);
    real_close(pfd[1]);
    errno = e;
    return -1;
}

int timerfd_settime(int fd, int flags, const struct itimerspec *nv, struct itimerspec *ov)
{
    int rc = -1;
    if (flags & TFD_TIMER_CANCEL_ON_SET) {
        errno = EINVAL;
        return -1;
    }
    pthread_mutex_lock(&qnx_timerfd_lock);
    struct qnx_timerfd *t = find_locked(fd);
    if (t) {
        rc = timer_settime(t->timer, (flags & TFD_TIMER_ABSTIME) ? TIMER_ABSTIME : 0, nv, ov);
        if (rc == 0)
            discard_locked(t);   /* as on Linux, re-arming forgets expiries not yet read */
    }
    pthread_mutex_unlock(&qnx_timerfd_lock);
    if (!t)
        errno = EBADF;
    return rc;
}

int timerfd_gettime(int fd, struct itimerspec *cur)
{
    int rc = -1;
    pthread_mutex_lock(&qnx_timerfd_lock);
    struct qnx_timerfd *t = find_locked(fd);
    if (t)
        rc = timer_gettime(t->timer, cur);
    pthread_mutex_unlock(&qnx_timerfd_lock);
    if (!t)
        errno = EBADF;
    return rc;
}

ssize_t qnx_timerfd_read(int fd, void *buf, size_t n)
{
    if (__atomic_load_n(&qnx_timerfd_live, __ATOMIC_ACQUIRE) == 0)
        return real_read(fd, buf, n);
    pthread_mutex_lock(&qnx_timerfd_lock);
    struct qnx_timerfd *t = find_locked(fd);
    pthread_mutex_unlock(&qnx_timerfd_lock);
    if (!t)
        return real_read(fd, buf, n);
    if (n < sizeof(uint64_t)) {
        errno = EINVAL;
        return -1;
    }
    for (;;) {
        uint64_t rec, v = 0;
        /* wait for the record without the lock (blocks unless the fd is O_NONBLOCK) */
        ssize_t r = real_read(fd, &rec, sizeof rec);
        if (r != (ssize_t)sizeof rec)
            return r;
        pthread_mutex_lock(&qnx_timerfd_lock);
        t = find_locked(fd);
        if (t) {
            v = t->pending;
            discard_locked(t);   /* a record written after ours counts expiries in v: drop it */
        }
        pthread_mutex_unlock(&qnx_timerfd_lock);
        if (v) {
            memcpy(buf, &v, sizeof v);
            return sizeof v;
        }
        /* nothing pending (the timer was re-armed or closed meanwhile): as Linux, no 0 count */
        if (!t) {
            errno = EBADF;
            return -1;
        }
        if (fcntl(fd, F_GETFL) & O_NONBLOCK) {
            errno = EAGAIN;
            return -1;
        }
    }
}

/* qnx_epoll.c, when linked, drops a closed descriptor from its epoll sets; qnx_eventfd.c, when
 * linked, frees an eventfd's counter (both shims' own wraps are weak, so these win) */
extern void qnx_epoll_forget_fd(int fd) __attribute__((weak));
extern void qnx_eventfd_release(int fd) __attribute__((weak));
extern int qnx_eventfd_owns(int fd) __attribute__((weak));
extern ssize_t qnx_eventfd_read(int fd, void *buf, size_t n) __attribute__((weak));

int qnx_timerfd_close(int fd)
{
    if (qnx_epoll_forget_fd)
        qnx_epoll_forget_fd(fd);
    if (qnx_eventfd_release)
        qnx_eventfd_release(fd);
    if (__atomic_load_n(&qnx_timerfd_live, __ATOMIC_ACQUIRE) == 0)
        return real_close(fd);
    pthread_mutex_lock(&qnx_timerfd_lock);
    struct qnx_timerfd *t = find_locked(fd);
    if (t)
        release_locked(t);   /* timer gone, generation bumped: a queued pulse is dropped */
    pthread_mutex_unlock(&qnx_timerfd_lock);
    return real_close(fd);
}

/* used only when the program is linked with -Wl,--wrap=close / -Wl,--wrap=read */
int __wrap_close(int fd)
{
    return qnx_timerfd_close(fd);
}

ssize_t __wrap_read(int fd, void *buf, size_t n)
{
    if (qnx_eventfd_owns && qnx_eventfd_read && qnx_eventfd_owns(fd))
        return qnx_eventfd_read(fd, buf, n);
    return qnx_timerfd_read(fd, buf, n);
}
#endif /* __QNX__ */
