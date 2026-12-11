/* qnx_epoll.c, written by `shimyard shims` (PS101/PS102): epoll on QNX's ionotify() and pulses.
 *
 * Each epoll set owns a private channel. epoll_ctl(ADD) arms the descriptor once with
 * ionotify(_NOTIFY_ACTION_POLLARM) (EDGEARM for EPOLLET) and the set's registered pulse, whose
 * value names the entry; the resource manager (pipe, io-sock, devc-*) sends that pulse when the
 * descriptor turns ready. epoll_wait() sleeps in MsgReceivePulse() on the set's channel, so a
 * descriptor that stays idle costs nothing per wait: the work is proportional to the descriptors
 * that became ready, not to the size of the set (the poll() backend re-arms every descriptor on
 * every wait).
 *
 * The ready list. A pulse, or an ADD/MOD that finds the descriptor ready, puts its entry on the
 * set's ready list. A wait checks each listed entry: ionotify() again (it returns the conditions
 * that are met and arms only when none are), then poll(fd, 0) for the exact revents (POLLHUP,
 * POLLERR, POLLNVAL). Level-triggered entries that were reported stay listed and are checked
 * again at the next wait, as Linux re-checks its ready list; an entry found idle is armed and
 * leaves the list. EPOLLET entries use _NOTIFY_ACTION_EDGEARM: reported once per change, then
 * armed for the next one, so EPOLLOUT|EPOLLET does not spin on a writable socket.
 * EPOLLONESHOT entries are disarmed after one report until EPOLL_CTL_MOD.
 *
 * QNX keeps one notification per connection. So: (1) this file calls poll() on a descriptor only
 * while it is not armed; (2) a descriptor already watched by another set is armed through a
 * private dup() of it (closed with the entry); (3) a program that calls poll()/select() itself on
 * a descriptor in a set cancels its arm: call qnx_epoll_rearm_fd(fd) after that poll (the
 * generated eventfd shim does this after a blocking read).
 *
 * Several threads waiting on one set receive from the same channel: a pulse wakes one of them.
 * A thread that reports level-triggered entries while others wait sends one wake pulse, so the
 * next waiter checks them too (Linux wakes the next waiter the same way). epoll_ctl() from another
 * thread takes effect in a wait in progress: ADD/MOD of a ready descriptor sends a wake pulse; an
 * idle one is armed and its own pulse wakes the wait later; DEL disarms it, and a pulse already
 * queued is dropped (each pulse carries the entry's slot and generation).
 *
 * Closing a watched descriptor: link with -Wl,--wrap=close (close() drops it from every set, as
 * Linux does). Without the wrap call qnx_epoll_forget_fd(fd) before close(): the resource manager
 * drops the arm silently when the descriptor closes, so this backend cannot notice by itself.
 *
 * epoll_pwait(): the caller's mask is installed around MsgReceivePulse(). A signal that is
 * already pending and unblocked by the mask ends the call with EINTR at once; one that arrives in
 * the few instructions between the mask swap and MsgReceivePulse() runs its handler but does not
 * end the wait (ppoll() swaps the mask in the kernel; MsgReceivePulse() has no mask argument). */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/iomgr.h>
#include <sys/neutrino.h>
#include <sys/socket.h>
#include "sys/epoll.h"

/* recv() lives in libsocket on QNX 8.0. A weak reference keeps this file free of that library:
 * programs that use sockets link -lsocket anyway, and only they need EPOLLRDHUP. */
#pragma weak recv

#define CODE_FD (_PULSE_CODE_MINAVAIL + 1)     /* a watched descriptor turned ready */
#define CODE_WAKE (_PULSE_CODE_MINAVAIL + 2)   /* look at the ready list again */
#define SLOT_MAX 0x10000                       /* pulse value: slot in bits 0-15, generation in 16-27 */
#define GEN_MASK 0xfffu

struct entry {
    int fd, conn;              /* conn: fd, or a private dup() when another set arms fd itself */
    uint32_t events;
    epoll_data_t data;
    unsigned gen;              /* bumped when the slot is freed: queued pulses for it go stale */
    int used, armed, fresh, edge, pulsed;   /* pulsed: its arm fired, so it is not armed now */
    int prev, next, listed;    /* ready list (doubly linked by slot), or free list (next) */
    struct sigevent ev;        /* the set's registered pulse, with this entry's value */
};
struct set {
    pthread_mutex_t mu;
    int epfd, used, chid, coid, waiters, wakes;
    unsigned id;               /* incarnation: a wait notices its set was closed and reused */
    int cap, freeh, head, tail;
    struct entry *e;
    int nbyfd, *byfd;          /* fd -> slot + 1 */
    struct sigevent ev;        /* one registered, updateable pulse per set: each arm sets its value */
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;   /* the table of sets and `raw` */
static struct set **sets;
static int nsets;
static unsigned incarnations;
static int nraw, *raw;         /* fd -> id of the set that arms fd itself (0: none) */

extern int __real_close(int fd) __attribute__((weak));
static void raw_close(int fd)
{
    if (fd >= 0)
        (void)(__real_close ? __real_close(fd) : close(fd));
}

static int grow(int **a, int *n, int fd)
{
    if (fd < *n)
        return 0;
    int m = *n ? *n : 64;
    while (m <= fd)
        m *= 2;
    int *b = realloc(*a, (size_t)m * sizeof *b);
    if (!b)
        return -1;
    memset(b + *n, 0, (size_t)(m - *n) * sizeof *b);
    *a = b;
    *n = m;
    return 0;
}

/* ---- the ready list ---- */
static void push(struct set *s, int k)
{
    struct entry *e = &s->e[k];
    if (e->listed)
        return;
    e->listed = 1;
    e->next = -1;
    e->prev = s->tail;
    if (s->tail >= 0)
        s->e[s->tail].next = k;
    else
        s->head = k;
    s->tail = k;
}
static void unlist(struct set *s, int k)
{
    struct entry *e = &s->e[k];
    if (!e->listed)
        return;
    if (e->prev >= 0) s->e[e->prev].next = e->next; else s->head = e->next;
    if (e->next >= 0) s->e[e->next].prev = e->prev; else s->tail = e->prev;
    e->listed = 0;
    e->prev = e->next = -1;
}

/* a waiter blocked in MsgReceivePulse() on this set looks at the ready list again */
static void wake_one(struct set *s)
{
    if (s->waiters > s->wakes) {
        s->wakes++;
        MsgSendPulse(s->coid, -1, CODE_WAKE, 0);
    }
}

static int find_slot(struct set *s, int fd)
{
    return fd >= 0 && fd < s->nbyfd ? s->byfd[fd] - 1 : -1;
}

/* free slot k; disarm: ask the resource manager to drop the arm (EPOLL_CTL_DEL; not needed when
 * the descriptor is being closed) */
static void release(struct set *s, int k, int disarm)
{
    struct entry *e = &s->e[k];
    unlist(s, k);
    if (disarm)
        (void)ionotify(e->conn, _NOTIFY_ACTION_POLL, _NOTIFY_COND_INPUT | _NOTIFY_COND_OUTPUT | _NOTIFY_COND_OBAND, NULL);
    if (e->conn != e->fd)
        raw_close(e->conn);
    else {
        pthread_mutex_lock(&lock);
        if (e->fd < nraw && raw[e->fd] == (int)s->id)
            raw[e->fd] = 0;
        pthread_mutex_unlock(&lock);
    }
    if (e->fd < s->nbyfd)
        s->byfd[e->fd] = 0;
    e->used = 0;
    e->gen++;
    e->next = s->freeh;
    s->freeh = k;
}

static void clear_set(struct set *s)
{
    for (int k = 0; k < s->cap; k++)
        if (s->e[k].used)
            release(s, k, 0);
    if (s->coid >= 0) {
        MsgUnregisterEvent(&s->ev);
        ConnectDetach(s->coid);
    }
    if (s->chid >= 0)
        ChannelDestroy(s->chid);
    s->coid = s->chid = -1;
    s->used = 0;
}

/* the set for epfd, locked; NULL and EBADF if there is none */
static struct set *get(int epfd)
{
    struct set *s = NULL;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < nsets; i++)
        if (sets[i]->used && sets[i]->epfd == epfd) {
            s = sets[i];
            break;
        }
    pthread_mutex_unlock(&lock);
    if (!s) {
        errno = EBADF;
        return NULL;
    }
    pthread_mutex_lock(&s->mu);
    if (!s->used || s->epfd != epfd) {
        pthread_mutex_unlock(&s->mu);
        errno = EBADF;
        return NULL;
    }
    return s;
}

int epoll_create1(int flags)
{
    if (flags & ~EPOLL_CLOEXEC) { errno = EINVAL; return -1; }
    int chid = ChannelCreate(_NTO_CHF_PRIVATE);
    if (chid < 0) {
        errno = EMFILE;                /* RLIMIT_CHANNELS_NP: 100 channels per process by default */
        return -1;
    }
    int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    /* QNX 8.0 delivers only registered events, and a process may register 256 (RLIMIT_SIGEVENT_NP):
     * one updateable event per set, which every resource manager may deliver; each arm passes its
     * own value (slot and generation), which the kernel keeps because the event is updateable */
    struct sigevent sev;
    SIGEV_PULSE_INIT(&sev, coid, SIGEV_PULSE_PRIO_INHERIT, CODE_FD, 0);
    SIGEV_MAKE_UPDATEABLE(&sev);
    if (coid >= 0 && MsgRegisterEvent(&sev, _NTO_REGEVENT_ALLOW_ANY_SERVER) != 0) {
        int e = errno;
        ConnectDetach(coid);
        ChannelDestroy(chid);
        errno = e;
        return -1;
    }
    int fd = coid < 0 ? -1 : open("/dev/null", O_RDONLY | ((flags & EPOLL_CLOEXEC) ? O_CLOEXEC : 0));
    if (fd < 0) {
        int e = errno;
        if (coid >= 0) {
            MsgUnregisterEvent(&sev);
            ConnectDetach(coid);
        }
        ChannelDestroy(chid);
        errno = e;
        return -1;
    }
    struct set *s = NULL, *stale = NULL;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < nsets; i++)
        if (sets[i]->used && sets[i]->epfd == fd)
            stale = sets[i];           /* number reused after an unwrapped close(): reset it */
    for (int i = 0; !stale && !s && i < nsets; i++)
        if (!sets[i]->used)
            s = sets[i];
    if (!stale && !s) {
        struct set **g = realloc(sets, (size_t)(nsets + 1) * sizeof *g);
        struct set *n = g ? calloc(1, sizeof *n) : NULL;
        if (g)
            sets = g;
        if (!n) {
            pthread_mutex_unlock(&lock);
            raw_close(fd);
            MsgUnregisterEvent(&sev);
            ConnectDetach(coid);
            ChannelDestroy(chid);
            errno = ENOMEM;
            return -1;
        }
        pthread_mutex_init(&n->mu, NULL);
        n->chid = n->coid = -1;
        sets[nsets++] = n;
        s = n;
    }
    if (stale)
        s = stale;
    s->used = 2;                       /* reserved: not yet visible to get() under this epfd */
    s->epfd = -1;
    unsigned id = ++incarnations;
    pthread_mutex_unlock(&lock);

    pthread_mutex_lock(&s->mu);
    if (stale)
        clear_set(s);
    for (int k = 0; k < s->cap; k++)
        s->e[k].used = 0;
    s->freeh = -1;
    for (int k = s->cap - 1; k >= 0; k--) {
        s->e[k].next = s->freeh;
        s->freeh = k;
        s->e[k].listed = 0;
    }
    if (s->byfd)
        memset(s->byfd, 0, (size_t)s->nbyfd * sizeof *s->byfd);
    s->head = s->tail = -1;
    s->waiters = s->wakes = 0;
    s->chid = chid;
    s->coid = coid;
    s->ev = sev;
    s->id = id;
    s->epfd = fd;
    s->used = 1;
    pthread_mutex_unlock(&s->mu);
    return fd;
}

int epoll_create(int size)
{
    if (size <= 0) { errno = EINVAL; return -1; }
    return epoll_create1(0);
}

static unsigned conds(uint32_t ev)
{
    unsigned c = ((ev & (EPOLLIN | EPOLLRDHUP)) ? _NOTIFY_COND_INPUT : 0) |
                 ((ev & EPOLLOUT) ? _NOTIFY_COND_OUTPUT : 0) | ((ev & EPOLLPRI) ? _NOTIFY_COND_OBAND : 0);
    return c ? c : _NOTIFY_COND_INPUT;   /* events 0: a hang-up still reads as input on QNX */
}

static short to_poll(uint32_t ev)
{
    return (short)(((ev & (EPOLLIN | EPOLLRDHUP)) ? POLLIN : 0) | ((ev & EPOLLPRI) ? POLLPRI : 0) |
                   ((ev & EPOLLOUT) ? POLLOUT : 0));
}

/* a stream socket whose peer shut down its writing side: readable with nothing to read */
static int peer_closed(int fd)
{
    char c;
    return recv && recv(fd, &c, 1, MSG_PEEK | MSG_DONTWAIT) == 0;
}

/* Check entry k: the events to report now (0: none). Afterwards the entry is either armed (off
 * the ready list: its pulse brings it back) or still listed (checked again at the next wait).
 * *gone is set when the descriptor turned out closed (the entry is released). */
static uint32_t check(struct set *s, int k, int *gone)
{
    struct entry *e = &s->e[k];
    unsigned c = conds(e->events);
    int r;
    int pulsed = e->pulsed;
    *gone = 0;
    e->pulsed = 0;
    if (!e->armed) {
        unlist(s, k);
        return 0;
    }
    if (!e->fresh && !(pulsed && !e->edge)) {   /* level and pulsed: it was ready, poll() at once */
        r = ionotify(e->conn, e->edge ? _NOTIFY_ACTION_EDGEARM : _NOTIFY_ACTION_POLLARM, (int)c, &e->ev);
        if (r == -1)
            goto closed;
        if (!((unsigned)r & c)) {      /* nothing met: armed, wait for the pulse */
            unlist(s, k);
            return 0;
        }
    } else if (e->edge) {
        /* added or modified: report the level now (Linux does), and start counting changes */
        (void)ionotify(e->conn, _NOTIFY_ACTION_EDGEARM, (int)c, &e->ev);
    }
    e->fresh = 0;
    /* poll() cancels this connection's arm, so it runs while the entry is not armed */
    struct pollfd p = {e->conn, to_poll(e->events), 0};
    short re = poll(&p, 1, 0) > 0 ? p.revents : 0;
    if (re & POLLNVAL)
        goto closed;
    uint32_t rdhup = e->events & EPOLLRDHUP;
    uint32_t ev = ((re & POLLIN) ? EPOLLIN : 0) | ((re & POLLPRI) ? EPOLLPRI : 0) |
                  ((re & POLLOUT) ? EPOLLOUT : 0) | ((re & POLLERR) ? EPOLLERR : 0) |
                  ((re & POLLHUP) ? (EPOLLHUP | rdhup) : 0) |
                  ((rdhup && (re & POLLIN) && !(re & POLLHUP) && peer_closed(e->conn)) ? EPOLLRDHUP : 0);
    ev &= e->events | EPOLLERR | EPOLLHUP;
    if (ev && (e->events & EPOLLONESHOT)) {
        e->armed = 0;                  /* silent until the next EPOLL_CTL_MOD */
        unlist(s, k);
        return ev;
    }
    if (e->edge || !ev) {
        /* arm for the next change (edge), or nothing to report after all (level): arm again */
        r = ionotify(e->conn, e->edge ? _NOTIFY_ACTION_EDGEARM : _NOTIFY_ACTION_POLLARM, (int)c, &e->ev);
        if (r == -1)
            goto closed;
        if (!((unsigned)r & c))
            unlist(s, k);
        else {
            /* met again already: look at it at the next wait. An edge entry checks the level then
             * (this EDGEARM consumed the change, and nothing armed the met condition) */
            e->fresh = e->edge;
            push(s, k);
        }
        return ev;
    }
    push(s, k);                        /* level-triggered and reported: check again next time */
    return ev;
closed:
    release(s, k, 0);
    *gone = 1;
    return 0;
}

int epoll_ctl(int epfd, int op, int fd, struct epoll_event *ev)
{
    if (op != EPOLL_CTL_DEL && (!ev || (ev->events & EPOLLEXCLUSIVE))) {
        errno = ev ? EINVAL : EFAULT;
        return -1;
    }
    if (fd == epfd || fcntl(fd, F_GETFD) < 0) { errno = fd == epfd ? EINVAL : EBADF; return -1; }
    struct set *s = get(epfd);
    if (!s)
        return -1;
    int rc = -1, k = find_slot(s, fd);
    if (op == EPOLL_CTL_ADD) {
        if (k >= 0) { errno = EEXIST; goto out; }
        if (s->freeh < 0) {
            int cap = s->cap ? 2 * s->cap : 16;
            if (cap > SLOT_MAX) { errno = ENOSPC; goto out; }
            struct entry *g = realloc(s->e, (size_t)cap * sizeof *g);
            if (!g) { errno = ENOMEM; goto out; }
            memset(g + s->cap, 0, (size_t)(cap - s->cap) * sizeof *g);
            for (int i = cap - 1; i >= s->cap; i--) {
                g[i].next = s->freeh;
                s->freeh = i;
            }
            s->e = g;
            s->cap = cap;
        }
        if (grow(&s->byfd, &s->nbyfd, fd) != 0) { errno = ENOMEM; goto out; }
        /* one arm per connection: the first set to watch fd arms it, others arm a private dup */
        int conn = fd;
        pthread_mutex_lock(&lock);
        int mine = grow(&raw, &nraw, fd) == 0 && raw[fd] == 0;
        if (mine)
            raw[fd] = (int)s->id;
        pthread_mutex_unlock(&lock);
        if (!mine && (conn = fcntl(fd, F_DUPFD_CLOEXEC, 0)) < 0)
            goto out;
        k = s->freeh;
        struct entry *e = &s->e[k];
        e->ev = s->ev;
        e->ev.sigev_value.sival_int = (int)((unsigned)k | ((e->gen & GEN_MASK) << 16));
        /* a descriptor whose manager has no notification (/dev/null, an epoll descriptor): EPERM,
         * as Linux answers for descriptors it cannot watch */
        int r = ionotify(conn, _NOTIFY_ACTION_POLL, _NOTIFY_COND_INPUT, NULL);
        if (r == -1) {
            int er = errno == EBADF ? EBADF : EPERM;
            if (conn != fd)
                raw_close(conn);
            else {
                pthread_mutex_lock(&lock);
                raw[fd] = 0;
                pthread_mutex_unlock(&lock);
            }
            errno = er;
            goto out;
        }
        s->freeh = e->next;
        e->fd = fd;
        e->conn = conn;
        e->used = 1;
        e->listed = 0;
        e->prev = e->next = -1;
        s->byfd[fd] = k + 1;
    } else if (k < 0) {
        errno = ENOENT;
        goto out;
    } else if (op == EPOLL_CTL_DEL) {
        release(s, k, 1);
        rc = 0;
        goto out;
    } else if (op != EPOLL_CTL_MOD) {
        errno = EINVAL;
        goto out;
    }
    /* ADD or MOD: check the level now; an idle descriptor is armed, a ready one is listed and a
     * waiting thread is woken to report it */
    struct entry *e = &s->e[k];
    e->events = ev->events;
    e->data = ev->data;
    e->armed = 1;
    /* EPOLLET|EPOLLONESHOT reports once per EPOLL_CTL_MOD whether edge- or level-triggered, so it
     * is armed like a level entry: one ionotify() per MOD and one poll() per event, the cheapest path
     * for a server that re-arms every connection after each request */
    e->edge = (ev->events & EPOLLET) && !(ev->events & EPOLLONESHOT);
    e->fresh = 1;
    e->pulsed = 0;
    unsigned c = conds(e->events);
    int r;
    if (e->edge) {
        r = ionotify(e->conn, _NOTIFY_ACTION_EDGEARM, (int)c, &e->ev);
        if (r == -1 && errno != EBADF)
            e->edge = 0;               /* this manager has no EDGEARM: deliver level-triggered */
    }
    if (!e->edge)
        r = ionotify(e->conn, _NOTIFY_ACTION_POLLARM, (int)c, &e->ev);
    else {
        struct pollfd p = {e->conn, to_poll(e->events), 0};
        r = poll(&p, 1, 0) > 0 ? (int)c : ionotify(e->conn, _NOTIFY_ACTION_EDGEARM, (int)c, &e->ev);
    }
    if (r != -1 && ((unsigned)r & c)) {
        push(s, k);
        wake_one(s);
    } else {
        unlist(s, k);
        if (r != -1)
            e->fresh = 0;              /* armed and idle: its pulse will bring it back */
    }
    rc = 0;
out:
    pthread_mutex_unlock(&s->mu);
    return rc;
}

/* drop fd from every set (what the close() wrap does); fd may also be an epoll descriptor */
void qnx_epoll_forget_fd(int fd)
{
    if (__atomic_load_n(&nsets, __ATOMIC_ACQUIRE) == 0 || fd < 0)
        return;
    pthread_mutex_lock(&lock);
    int n = nsets;
    struct set **all = malloc((size_t)n * sizeof *all);
    if (all)
        memcpy(all, sets, (size_t)n * sizeof *all);
    pthread_mutex_unlock(&lock);
    if (!all)
        return;
    for (int i = 0; i < n; i++) {
        struct set *s = all[i];
        pthread_mutex_lock(&s->mu);
        if (s->used == 1 && s->epfd == fd) {
            clear_set(s);              /* the epoll descriptor itself */
            s->epfd = -1;
        } else if (s->used == 1) {
            int k = find_slot(s, fd);
            if (k >= 0)
                release(s, k, 0);
        }
        pthread_mutex_unlock(&s->mu);
    }
    free(all);
}

/* After the program's own poll()/select() on fd (which cancels this connection's arm): check fd
 * again in every set that arms it directly. */
void qnx_epoll_rearm_fd(int fd)
{
    if (__atomic_load_n(&nsets, __ATOMIC_ACQUIRE) == 0 || fd < 0)
        return;
    pthread_mutex_lock(&lock);
    int n = nsets;
    struct set **all = malloc((size_t)n * sizeof *all);
    if (all)
        memcpy(all, sets, (size_t)n * sizeof *all);
    pthread_mutex_unlock(&lock);
    if (!all)
        return;
    for (int i = 0; i < n; i++) {
        struct set *s = all[i];
        pthread_mutex_lock(&s->mu);
        int k = s->used == 1 ? find_slot(s, fd) : -1;
        if (k >= 0 && s->e[k].conn == fd && s->e[k].armed) {
            s->e[k].fresh = 1;
            push(s, k);
            wake_one(s);
        }
        pthread_mutex_unlock(&s->mu);
    }
    free(all);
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

/* the set's pulse: mark the entry it names for checking */
static void take(struct set *s, const struct _pulse *p)
{
    if (p->code == CODE_WAKE) {
        if (s->wakes > 0)
            s->wakes--;
        return;
    }
    if (p->code != CODE_FD)
        return;
    unsigned v = (unsigned)p->value.sival_int & _NOTIFY_DATA_MASK;
    int k = (int)(v & 0xffffu);
    if (k < s->cap && s->e[k].used && s->e[k].armed && (s->e[k].gen & GEN_MASK) == (v >> 16)) {
        s->e[k].pulsed = 1;
        push(s, k);
    }                    /* else: a pulse for an entry since removed or disarmed */
}

/* take the pulses already queued on the set's channel, without blocking */
static void drain(struct set *s)
{
    struct _pulse p;
    for (;;) {
        uint64_t zero = 0;
        TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_RECEIVE, NULL, &zero, NULL);
        if (MsgReceivePulse(s->chid, &p, sizeof p, NULL) != 0)
            break;
        take(s, &p);
    }
}

/* report up to max events from the ready list, oldest first */
static int collect(struct set *s, struct epoll_event *events, int max)
{
    int out = 0, n = 0;
    for (int k = s->head; k >= 0; k = s->e[k].next)
        n++;
    for (int k = s->head; n-- > 0 && k >= 0 && out < max;) {
        int next = s->e[k].next, gone;
        unlist(s, k);                  /* a reported level-triggered entry goes back to the tail */
        uint32_t ev = check(s, k, &gone);
        if (ev) {
            events[out].events = ev;
            events[out].data = s->e[k].data;
            out++;
        }
        k = next;
    }
    return out;
}

static long long now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000000000LL + t.tv_nsec;
}

/* a signal pending now that `mask` would unblock */
static int pending_in(const sigset_t *mask)
{
    sigset_t p;
    if (sigpending(&p) != 0)
        return 0;
    for (int sig = 1; sig <= _SIGMAX; sig++)
        if (sigismember(&p, sig) == 1 && sigismember(mask, sig) != 1)
            return 1;
    return 0;
}

int epoll_pwait(int epfd, struct epoll_event *events, int maxevents, int timeout, const sigset_t *mask)
{
    if (maxevents <= 0 || !events) { errno = EINVAL; return -1; }
    long long deadline = timeout > 0 ? now_ns() + (long long)timeout * 1000000LL : 0;
    struct set *s = get(epfd);
    if (!s)
        return -1;
    unsigned id = s->id;
    /* Pulses queued while nobody waited: take them before answering without blocking (timeout 0,
     * or entries already listed), so a descriptor that turned ready is never left in the channel
     * behind an entry that stays ready. A wait that blocks takes them in MsgReceivePulse(). */
    if (timeout == 0 || s->head >= 0)
        drain(s);
    int out = collect(s, events, maxevents);
    if (out > 0 || timeout == 0) {
        if (out > 0 && s->head >= 0)
            wake_one(s);
        pthread_mutex_unlock(&s->mu);
        return out;
    }
    sigset_t old;
    if (mask) {
        /* swap the mask without the set's lock: a handler that runs now may call close() or
         * epoll_ctl() on this set */
        pthread_mutex_unlock(&s->mu);
        int intr = pending_in(mask);
        pthread_sigmask(SIG_SETMASK, mask, &old);  /* a pending signal it unblocks runs here */
        if (intr) {
            pthread_sigmask(SIG_SETMASK, &old, NULL);
            errno = EINTR;
            return -1;
        }
        pthread_mutex_lock(&s->mu);
        if (!s->used || s->id != id) {
            pthread_mutex_unlock(&s->mu);
            pthread_sigmask(SIG_SETMASK, &old, NULL);
            errno = EBADF;
            return -1;
        }
    }
    int rc = 0, err = 0;
    for (;;) {
        int chid = s->chid;
        s->waiters++;
        pthread_mutex_unlock(&s->mu);
        struct _pulse p;
        int r;
        err = 0;
        if (timeout > 0) {
            long long left = deadline - now_ns();
            uint64_t ns = left > 0 ? (uint64_t)left : 0;
            if (ns == 0)
                ns = 1;
            TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_RECEIVE, NULL, &ns, NULL);
        }
        r = MsgReceivePulse(chid, &p, sizeof p, NULL);
        if (r == -1)
            err = errno;
        pthread_mutex_lock(&s->mu);
        if (!s->used || s->id != id) { rc = -1; err = EBADF; break; }   /* closed meanwhile */
        s->waiters--;
        if (r == 0) {
            take(s, &p);
            drain(s);                  /* several descriptors turned ready: report them together */
        } else if (err == EINTR) {
            rc = -1;
            break;
        } else if (err != ETIMEDOUT) {
            rc = -1;
            break;
        }
        out = collect(s, events, maxevents);
        if (out > 0) {
            if (s->head >= 0)
                wake_one(s);           /* level-triggered entries left: the next waiter checks them */
            rc = out;
            break;
        }
        if (timeout > 0 && now_ns() >= deadline)
            break;                     /* rc 0: timed out */
    }
    pthread_mutex_unlock(&s->mu);
    if (mask)
        pthread_sigmask(SIG_SETMASK, &old, NULL);
    if (rc < 0)
        errno = err;
    return rc;
}

int epoll_wait(int epfd, struct epoll_event *events, int maxevents, int timeout)
{
    return epoll_pwait(epfd, events, maxevents, timeout, NULL);
}

const char *qnx_epoll_backend(void)
{
    return "ionotify";
}
