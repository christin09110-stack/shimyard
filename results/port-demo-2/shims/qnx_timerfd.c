/* qnx_timerfd.c: the one definition of portscout's timerfd table for QNX 8.0 (see qnx_timerfd.h).
 * Compile once, as C, and link into the program:
 *     qcc -Vgcc_ntox86_64 -c qnx_timerfd.c
 *     ... -Wl,--wrap=close        (optional, recommended: plain close() frees timers at once)
 * Written by portscout (rule PS104). Everything it uses is in libc.
 *
 * One private channel and one receiving thread serve every timer of the process (QNX 8.0 allows
 * about 100 channels per process, so a channel per timer would cap the program at ~100 timers).
 * Each timer_create(SIGEV_PULSE) pulse carries the timer's slot and a generation number, so a
 * pulse still queued for a timer that was just closed is recognised and dropped. The receiving
 * thread runs at the priority of the pulse it is handling (SIGEV_PULSE_PRIO_INHERIT records the
 * priority of the thread that created the timer). */
#ifdef __QNX__
#include "qnx_timerfd.h"

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>
#include <sys/stat.h>

#ifndef QNX_TIMERFD_MAX
#define QNX_TIMERFD_MAX 1024
#endif
#define QNX_TIMERFD_PULSE_CODE (_PULSE_CODE_MINAVAIL + 7)
#define SLOT_BITS 16

struct qnx_timerfd {
    int used;              /* slot taken; changed only under the lock */
    int gen;               /* bumped on every reuse; stale pulses carry the old value */
    int rfd, wfd;
    dev_t dev;             /* the pipe's identity, so a reused descriptor number is not ours */
    ino_t ino;
    timer_t timer;
};
static struct qnx_timerfd qnx_timerfd_tab[QNX_TIMERFD_MAX];
static pthread_mutex_t qnx_timerfd_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t qnx_timerfd_once = PTHREAD_ONCE_INIT;
static int qnx_timerfd_chid = -1, qnx_timerfd_coid = -1;

/* With -Wl,--wrap=close the linker points __real_close at libc's close(); without it the weak
 * reference stays NULL and close() here is libc's anyway. */
extern int __real_close(int fd) __attribute__((weak));
static int real_close(int fd)
{
    return __real_close ? __real_close(fd) : close(fd);
}

/* caller holds the lock */
static struct qnx_timerfd *find_locked(int fd)
{
    struct stat st;
    int have = 0;
    if (fd < 0)
        return NULL;
    for (int i = 0; i < QNX_TIMERFD_MAX; i++) {
        struct qnx_timerfd *t = &qnx_timerfd_tab[i];
        /* fstat only for a candidate (close() runs through here). Two slots can hold the same
         * number: one whose reader was closed without the wrap and is not freed yet, and the new
         * timer that got the number back; the pipe's inode tells them apart. */
        if (t->used && t->rfd == fd) {
            if (!have && fstat(fd, &st) == -1)
                return NULL;
            have = 1;
            if (t->dev == st.st_dev && t->ino == st.st_ino)
                return t;
        }
    }
    return NULL;
}

/* caller holds the lock; the read end is the caller's to close */
static void release_locked(struct qnx_timerfd *t)
{
    timer_delete(t->timer);
    real_close(t->wfd);
    t->rfd = t->wfd = -1;
    t->gen = (t->gen + 1) & 0x7fff;
    t->used = 0;
}

static void *pulse_thread(void *arg)
{
    struct _pulse p;
    const uint64_t one = 1;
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
        if (t && t->used && t->gen == gen && write(t->wfd, &one, sizeof one) == -1 && errno == EPIPE)
            release_locked(t);  /* plain close() of the read end without the wrap: free the slot */
        /* EAGAIN: pipe full, the reader is far behind; the expiry is dropped */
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
    if (t)
        rc = timer_settime(t->timer, (flags & TFD_TIMER_ABSTIME) ? TIMER_ABSTIME : 0, nv, ov);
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

int qnx_timerfd_close(int fd)
{
    pthread_mutex_lock(&qnx_timerfd_lock);
    struct qnx_timerfd *t = find_locked(fd);
    if (t)
        release_locked(t);   /* timer gone, generation bumped: a queued pulse is dropped */
    pthread_mutex_unlock(&qnx_timerfd_lock);
    return real_close(fd);
}

/* used only when the program is linked with -Wl,--wrap=close */
int __wrap_close(int fd)
{
    return qnx_timerfd_close(fd);
}
#endif /* __QNX__ */
