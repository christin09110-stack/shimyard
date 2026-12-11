/* epoll_test.c: target test for the generated epoll shim (qnx_epoll.c). Prints PASS/FAIL per check.
 * Link with -lsocket (the EPOLLRDHUP check uses a socket pair) and -Wl,--wrap=close (close() of a
 * watched descriptor drops it from the set, checked with a reused descriptor number). */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <signal.h>
#include <time.h>
#include <sys/socket.h>
#include "sys/epoll.h"

static int fails;
#define CHECK(c, ...) do { int ok_ = (c); printf("%s ", ok_ ? "PASS" : "FAIL"); printf(__VA_ARGS__); printf("\n"); fails += !ok_; } while (0)

static int wfd;
static volatile sig_atomic_t got_usr1;
static void on_usr1(int sig) { (void)sig; got_usr1 = 1; }
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

/* epoll_pwait must install its mask for the wait only: a SIGUSR1 blocked outside and pending is
 * delivered inside the wait (EINTR at once, not after the timeout), and is blocked again after. */
static void check_pwait_mask(int ep)
{
    struct epoll_event out[1];
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_usr1;
    sigaction(SIGUSR1, &sa, NULL);
    sigset_t block, open_, pend;
    sigemptyset(&block); sigaddset(&block, SIGUSR1); sigemptyset(&open_);
    pthread_sigmask(SIG_BLOCK, &block, NULL);
    pthread_kill(pthread_self(), SIGUSR1);
    CHECK(!got_usr1, "pwait: SIGUSR1 blocked and pending before the wait");
    double t0 = now_s();
    int n = epoll_pwait(ep, out, 1, 2000, &open_);
    double dt = now_s() - t0;
    printf("     pwait: n=%d errno=%d handler=%d %.3f s\n", n, n < 0 ? errno : 0, (int)got_usr1, dt);
    CHECK(n == -1 && errno == EINTR && got_usr1 && dt < 1.0, "pwait: mask applied, pending signal interrupts the wait");
    got_usr1 = 0;
    pthread_kill(pthread_self(), SIGUSR1);
    sigpending(&pend);
    CHECK(!got_usr1 && sigismember(&pend, SIGUSR1), "pwait: caller's mask restored after the wait");
    n = epoll_pwait(ep, out, 1, 2000, &open_);
    CHECK(n == -1 && errno == EINTR && got_usr1, "pwait: second pending signal also delivered");
    t0 = now_s();
    n = epoll_pwait(ep, out, 1, 150, NULL);
    dt = now_s() - t0;
    CHECK(n == 0 && dt >= 0.1, "pwait NULL mask: plain timeout");
    pthread_sigmask(SIG_UNBLOCK, &block, NULL);
}
static void *writer(void *a) { (void)a; usleep(100000); (void)write(wfd, "x", 1); return NULL; }

/* a descriptor closed without EPOLL_CTL_DEL whose number is reused for another file: the old
 * entry must not report the new file, and the new file can be added (Linux: not EEXIST) */
static void check_reused_fd(int ep)
{
    int p[2], q[2];
    struct epoll_event ev, out[4];
    if (pipe(p) != 0)
        return;
    ev.events = EPOLLIN; ev.data.u64 = 0xdead;
    epoll_ctl(ep, EPOLL_CTL_ADD, p[0], &ev);
    int old = p[0];
    close(p[0]);
    close(p[1]);
    if (pipe(q) != 0)
        return;
    (void)write(q[1], "n", 1);
    int n = epoll_wait(ep, out, 4, 0);
    CHECK(q[0] == old, "reused number: new pipe got fd %d (old %d)", q[0], old);
    CHECK(n == 0, "reused number: stale entry not reported for the new file (n=%d)", n);
    ev.events = EPOLLIN; ev.data.u64 = 0xbeef;
    CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, q[0], &ev) == 0, "reused number: ADD of the new file succeeds");
    n = epoll_wait(ep, out, 4, 0);
    CHECK(n == 1 && out[0].data.u64 == 0xbeef, "reused number: new entry reported with its own data");
    epoll_ctl(ep, EPOLL_CTL_DEL, q[0], NULL);
    close(q[0]);
    close(q[1]);
}

/* the peer shuts down its writing side: EPOLLRDHUP, as Linux reports for stream sockets */
static void check_rdhup(int ep)
{
    int sv[2];
    struct epoll_event ev, out[4];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "socketpair");
    ev.events = EPOLLIN | EPOLLRDHUP; ev.data.fd = sv[0];
    epoll_ctl(ep, EPOLL_CTL_ADD, sv[0], &ev);
    CHECK(epoll_wait(ep, out, 4, 0) == 0, "rdhup: nothing before the shutdown");
    (void)write(sv[1], "d", 1);
    int n = epoll_wait(ep, out, 4, 100);
    CHECK(n == 1 && out[0].events == EPOLLIN, "rdhup: data alone is EPOLLIN only (0x%x)", n > 0 ? (unsigned)out[0].events : 0u);
    char c;
    (void)read(sv[0], &c, 1);
    shutdown(sv[1], SHUT_WR);
    n = epoll_wait(ep, out, 4, 1000);
    CHECK(n == 1 && (out[0].events & EPOLLRDHUP) && (out[0].events & EPOLLIN),
          "rdhup: peer SHUT_WR -> EPOLLIN|EPOLLRDHUP (0x%x)", n > 0 ? (unsigned)out[0].events : 0u);
    epoll_ctl(ep, EPOLL_CTL_DEL, sv[0], NULL);
    close(sv[0]);
    close(sv[1]);
}

/* epoll_ctl() from another thread while this one is in epoll_wait(..., -1): Linux applies the
 * change to the wait in progress. ADD of a ready pipe and MOD re-arming a one-shot entry must end
 * the wait within 500 ms; a pipe removed by DEL that turns ready later must not end the wait. */
struct xt { int ep, op, fd; uint32_t events; int delay_ms, then_write; };
static void *ctl_later(void *a)
{
    struct xt *x = a;
    struct epoll_event ev;
    ev.events = x->events; ev.data.fd = x->fd;
    usleep((useconds_t)x->delay_ms * 1000);
    epoll_ctl(x->ep, x->op, x->fd, &ev);
    if (x->then_write >= 0) {                      /* the removed pipe turns ready afterwards */
        usleep(50000);
        (void)write(x->then_write, "s", 1);
    }
    return NULL;
}
static void check_cross_thread(void)
{
    int p[2], ep = epoll_create1(0);
    struct epoll_event ev, out[2];
    CHECK(pipe(p) == 0 && ep >= 0, "xthread: pipe and set");
    (void)write(p[1], "r", 1);                     /* ready before anyone adds it */
    struct xt x = {ep, EPOLL_CTL_ADD, p[0], EPOLLIN | EPOLLONESHOT, 50, -1};
    pthread_t t;
    pthread_create(&t, NULL, ctl_later, &x);
    double t0 = now_s();
    int n = epoll_wait(ep, out, 2, -1);
    double dt = now_s() - t0;
    pthread_join(t, NULL);
    printf("     xthread add: n=%d %.3f s\n", n, dt);
    CHECK(n == 1 && out[0].data.fd == p[0] && dt < 0.5, "xthread: ADD from another thread wakes a wait with timeout -1");
    CHECK(epoll_wait(ep, out, 2, 0) == 0, "xthread: one-shot entry now disarmed");
    x.op = EPOLL_CTL_MOD;
    pthread_create(&t, NULL, ctl_later, &x);
    t0 = now_s();
    n = epoll_wait(ep, out, 2, -1);
    dt = now_s() - t0;
    pthread_join(t, NULL);
    printf("     xthread mod: n=%d %.3f s\n", n, dt);
    CHECK(n == 1 && out[0].data.fd == p[0] && dt < 0.5, "xthread: MOD re-arm from another thread wakes a wait with timeout -1");
    char c;
    (void)read(p[0], &c, 1);                       /* empty: the entry is not ready */
    ev.events = EPOLLIN; ev.data.fd = p[0];
    epoll_ctl(ep, EPOLL_CTL_MOD, p[0], &ev);
    x.op = EPOLL_CTL_DEL; x.then_write = p[1];     /* DEL at 50 ms, the pipe turns ready at 100 ms */
    pthread_create(&t, NULL, ctl_later, &x);
    t0 = now_s();
    n = epoll_wait(ep, out, 2, 400);
    dt = now_s() - t0;
    pthread_join(t, NULL);
    printf("     xthread del: n=%d %.3f s\n", n, dt);
    CHECK(n == 0 && dt >= 0.38, "xthread: DEL from another thread, the removed pipe is not reported and the wait runs to its timeout");
    close(p[0]); close(p[1]); close(ep);
}

/* Several threads waiting on one set: a change that leaves nothing to report wakes each of them
 * once, and they go back to sleep. Measured as process CPU time in the 500 ms after one ADD of a
 * pipe that is not ready (a waiter that keeps re-polling the wake pipe would use most of it). */
#define MANY 16
static int many_ep, many_n[MANY];
static void *many_wait(void *a)
{
    struct epoll_event out[1];
    int *n = a;
    *n = epoll_wait(many_ep, out, 1, 3000);
    return NULL;
}
static double cpu_s(void) { struct timespec t; clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static void check_many_waiters(void)
{
    int p[2];
    pthread_t t[MANY];
    many_ep = epoll_create1(0);
    CHECK(pipe(p) == 0 && many_ep >= 0, "waiters: pipe and set");
    for (int i = 0; i < MANY; i++)
        pthread_create(&t[i], NULL, many_wait, &many_n[i]);
    usleep(200000);                                /* all of them inside epoll_wait */
    struct epoll_event ev;
    ev.events = EPOLLIN; ev.data.fd = p[0];
    double c0 = cpu_s();
    epoll_ctl(many_ep, EPOLL_CTL_ADD, p[0], &ev);  /* not ready: nothing to report */
    usleep(500000);
    double cpu = cpu_s() - c0;
    (void)write(p[1], "m", 1);                     /* now ready: every waiter returns it */
    int all = 1;
    for (int i = 0; i < MANY; i++) {
        pthread_join(t[i], NULL);
        all &= many_n[i] == 1;
    }
    printf("     %d waiters: %.3f s CPU in the 500 ms after the ADD\n", MANY, cpu);
    CHECK(cpu < 0.1, "waiters: %d threads on one set go back to sleep after a change", MANY);
    CHECK(all, "waiters: all %d see the pipe once it is ready", MANY);
    close(p[0]); close(p[1]); close(many_ep);
}

/* EPOLLET|EPOLLONESHOT, the way edge-triggered servers arm a connection: one event, silence
 * until EPOLL_CTL_MOD re-arms it, and after draining to EAGAIN nothing is reported. */
static void check_et_oneshot(void)
{
    int p[2], ep = epoll_create1(0);
    struct epoll_event ev, out[2];
    CHECK(pipe(p) == 0 && ep >= 0, "et: pipe and set");
    fcntl(p[0], F_SETFL, O_NONBLOCK);
    ev.events = EPOLLIN | EPOLLET | EPOLLONESHOT; ev.data.fd = p[0];
    CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, p[0], &ev) == 0, "et: EPOLLIN|EPOLLET|EPOLLONESHOT accepted");
    (void)write(p[1], "abc", 3);
    CHECK(epoll_wait(ep, out, 2, 1000) == 1 && out[0].data.fd == p[0] && (out[0].events & EPOLLIN), "et: one event");
    CHECK(epoll_wait(ep, out, 2, 0) == 0, "et: oneshot silent until re-armed");
    CHECK(epoll_ctl(ep, EPOLL_CTL_MOD, p[0], &ev) == 0 && epoll_wait(ep, out, 2, 0) == 1, "et: MOD re-arms, data still there");
    char b[8];
    int got = 0;
    ssize_t r;
    while ((r = read(p[0], b, sizeof b)) > 0)
        got += (int)r;
    CHECK(got == 3 && r == -1 && errno == EAGAIN, "et: drained to EAGAIN, 3 bytes");
    CHECK(epoll_ctl(ep, EPOLL_CTL_MOD, p[0], &ev) == 0 && epoll_wait(ep, out, 2, 0) == 0, "et: drained -> no event");
    close(p[0]); close(p[1]); close(ep);
}

/* Cases the ionotify backend has to handle on top of the above (they hold on the poll backend
 * too, except the edge-triggered ones, which the poll backend delivers level-triggered). */
static int is_ionotify(void) { return strcmp(qnx_epoll_backend(), "ionotify") == 0; }

/* one descriptor in two sets: QNX keeps one notification per connection, so the second set arms a
 * private dup(); both must see the pipe, and close() must not leave the dup holding it open */
static void check_two_sets(void)
{
    int p[2], a = epoll_create1(0), b = epoll_create1(0);
    struct epoll_event ev, out[2];
    CHECK(pipe(p) == 0 && a >= 0 && b >= 0, "two sets: pipe and sets");
    ev.events = EPOLLIN; ev.data.u32 = 7;
    CHECK(epoll_ctl(a, EPOLL_CTL_ADD, p[0], &ev) == 0 && epoll_ctl(b, EPOLL_CTL_ADD, p[0], &ev) == 0,
          "two sets: the same pipe added to both");
    (void)write(p[1], "t", 1);
    int na = epoll_wait(a, out, 2, 1000), nb = epoll_wait(b, out, 2, 1000);
    CHECK(na == 1 && nb == 1 && out[0].data.u32 == 7, "two sets: both report it (a=%d b=%d)", na, nb);
    char c;
    (void)read(p[0], &c, 1);
    CHECK(epoll_wait(a, out, 2, 0) == 0 && epoll_wait(b, out, 2, 0) == 0, "two sets: both idle after the read");
    (void)write(p[1], "u", 1);
    na = epoll_wait(a, out, 2, 1000); nb = epoll_wait(b, out, 2, 1000);
    CHECK(na == 1 && nb == 1, "two sets: both re-armed for the next write (a=%d b=%d)", na, nb);
    close(p[0]);
    struct sigaction sa, old;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = SIG_IGN;
    sigaction(SIGPIPE, &sa, &old);
    errno = 0;
    CHECK(write(p[1], "v", 1) == -1 && errno == EPIPE, "two sets: close() leaves no reader behind (EPIPE)");
    sigaction(SIGPIPE, &old, NULL);
    CHECK(epoll_wait(a, out, 2, 0) == 0 && epoll_wait(b, out, 2, 0) == 0, "two sets: closed pipe gone from both");
    close(p[1]); close(a); close(b);
}

/* more watched descriptors than QNX lets a process register events (RLIMIT_SIGEVENT_NP, 256) */
#define LOTS 300
static void check_many_fds(void)
{
    static int r[LOTS], w[LOTS];
    int ep = epoll_create1(0), ok = ep >= 0, made = 0;
    struct epoll_event ev, out[4];
    for (int i = 0; i < LOTS && ok; i++) {
        int p[2];
        ok = pipe(p) == 0;
        if (!ok)
            break;
        r[i] = p[0]; w[i] = p[1]; made++;
        ev.events = EPOLLIN; ev.data.u32 = (uint32_t)i;
        ok = epoll_ctl(ep, EPOLL_CTL_ADD, p[0], &ev) == 0;
    }
    CHECK(ok && made == LOTS, "many: %d pipes in one set (%d added)", LOTS, made);
    CHECK(epoll_wait(ep, out, 4, 0) == 0, "many: all idle -> 0");
    if (ok) {
        (void)write(w[LOTS - 1], "l", 1);
        (void)write(w[0], "f", 1);
        int n = epoll_wait(ep, out, 4, 1000);
        int saw0 = 0, sawl = 0;
        for (int i = 0; i < n; i++) {
            saw0 |= out[i].data.u32 == 0;
            sawl |= out[i].data.u32 == LOTS - 1;
        }
        CHECK(n == 2 && saw0 && sawl, "many: the first and the last pipe reported (n=%d)", n);
    }
    for (int i = 0; i < made; i++) { close(r[i]); close(w[i]); }
    close(ep);
}

/* sets opened and closed in a loop: each holds a channel on QNX (100 per process by default) */
static void check_set_churn(void)
{
    int ok = 1, i;
    for (i = 0; i < 300 && ok; i++) {
        int ep = epoll_create1(0);
        ok = ep >= 0;
        if (ok)
            close(ep);
    }
    CHECK(ok, "churn: 300 sets created and closed (%d)", i);
}

/* a pipe DEL'd while armed, its slot reused by another pipe: a late notification for the old one
 * must not report the new entry */
static void check_stale_slot(void)
{
    int p[2], q[2], ep = epoll_create1(0);
    struct epoll_event ev, out[2];
    CHECK(pipe(p) == 0 && pipe(q) == 0 && ep >= 0, "stale: pipes and set");
    ev.events = EPOLLIN; ev.data.u32 = 1;
    epoll_ctl(ep, EPOLL_CTL_ADD, p[0], &ev);
    CHECK(epoll_wait(ep, out, 2, 0) == 0, "stale: first pipe armed");
    epoll_ctl(ep, EPOLL_CTL_DEL, p[0], NULL);
    ev.data.u32 = 2;
    epoll_ctl(ep, EPOLL_CTL_ADD, q[0], &ev);
    (void)write(p[1], "o", 1);                     /* the removed pipe turns ready */
    int n = epoll_wait(ep, out, 2, 200);
    CHECK(n == 0, "stale: removed pipe's readiness does not report the new entry (n=%d)", n);
    (void)write(q[1], "n", 1);
    n = epoll_wait(ep, out, 2, 1000);
    CHECK(n == 1 && out[0].data.u32 == 2, "stale: the new entry reports its own pipe");
    close(p[0]); close(p[1]); close(q[0]); close(q[1]); close(ep);
}

/* the program's own poll() on a watched descriptor (QNX: it replaces the set's notification);
 * qnx_epoll_rearm_fd() after it gives the set its notification back */
static void check_own_poll(void)
{
    int p[2], ep = epoll_create1(0);
    struct epoll_event ev, out[2];
    CHECK(pipe(p) == 0 && ep >= 0, "own poll: pipe and set");
    ev.events = EPOLLIN; ev.data.fd = p[0];
    epoll_ctl(ep, EPOLL_CTL_ADD, p[0], &ev);
    struct pollfd pf = {p[0], POLLIN, 0};
    CHECK(poll(&pf, 1, 20) == 0, "own poll: the program polls the watched pipe itself");
    qnx_epoll_rearm_fd(p[0]);
    wfd = p[1];
    pthread_t t;
    pthread_create(&t, NULL, writer, NULL);
    int n = epoll_wait(ep, out, 2, 2000);
    pthread_join(t, NULL);
    CHECK(n == 1 && out[0].data.fd == p[0], "own poll: after qnx_epoll_rearm_fd() the set sees the next write");
    close(p[0]); close(p[1]); close(ep);
}

/* a loop that only ever polls with timeout 0 (a game loop, uv_run(NOWAIT)): an idle, armed
 * descriptor that turns ready is reported by the next epoll_wait(..., 0), and so is a second one
 * while a level-triggered entry stays ready */
static void check_timeout0(void)
{
    int p[2], q[2], ep = epoll_create1(0);
    struct epoll_event ev, out[4];
    CHECK(pipe(p) == 0 && pipe(q) == 0 && ep >= 0, "timeout 0: pipes and set");
    ev.events = EPOLLIN; ev.data.fd = p[0];
    epoll_ctl(ep, EPOLL_CTL_ADD, p[0], &ev);
    ev.data.fd = q[0];
    epoll_ctl(ep, EPOLL_CTL_ADD, q[0], &ev);
    CHECK(epoll_wait(ep, out, 4, 0) == 0, "timeout 0: both idle");
    (void)write(p[1], "p", 1);
    usleep(20000);
    int n = epoll_wait(ep, out, 4, 0);
    CHECK(n == 1 && out[0].data.fd == p[0], "timeout 0: the written pipe is reported (n=%d)", n);
    (void)write(q[1], "q", 1);                     /* p stays readable (level-triggered) */
    usleep(20000);
    n = epoll_wait(ep, out, 4, 0);
    CHECK(n == 2, "timeout 0: a second pipe is reported next to the one still ready (n=%d)", n);
    close(p[0]); close(p[1]); close(q[0]); close(q[1]); close(ep);
}

/* EPOLLET without EPOLLONESHOT: one report per change (ionotify backend: _NOTIFY_ACTION_EDGEARM) */
static void check_edge(void)
{
    int p[2], sv[2], ep = epoll_create1(0);
    struct epoll_event ev, out[2];
    CHECK(pipe(p) == 0 && ep >= 0, "edge: pipe and set");
    fcntl(p[0], F_SETFL, O_NONBLOCK);
    ev.events = EPOLLIN | EPOLLET; ev.data.fd = p[0];
    epoll_ctl(ep, EPOLL_CTL_ADD, p[0], &ev);
    (void)write(p[1], "ab", 2);
    CHECK(epoll_wait(ep, out, 2, 1000) == 1, "edge: write -> one event");
    CHECK(epoll_wait(ep, out, 2, 50) == 0, "edge: unread data, no new write -> no second event");
    char b[8];
    while (read(p[0], b, sizeof b) > 0)
        ;
    (void)write(p[1], "c", 1);
    CHECK(epoll_wait(ep, out, 2, 1000) == 1, "edge: drained, new write -> one event");
    CHECK(epoll_wait(ep, out, 2, 0) == 0, "edge: and silent again");
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "edge: socketpair");
    ev.events = EPOLLOUT | EPOLLET; ev.data.fd = sv[0];
    epoll_ctl(ep, EPOLL_CTL_ADD, sv[0], &ev);
    CHECK(epoll_wait(ep, out, 2, 1000) == 1 && out[0].events == EPOLLOUT, "edge: EPOLLOUT|EPOLLET on a writable socket -> one event");
    double t0 = now_s();
    int spins = 0;
    while (now_s() - t0 < 0.2)
        spins += epoll_wait(ep, out, 2, 20) > 0;
    CHECK(spins == 0, "edge: EPOLLOUT|EPOLLET without EPOLLONESHOT does not spin (%d events in 200 ms)", spins);
    close(sv[0]); close(sv[1]); close(p[0]); close(p[1]); close(ep);
}

/* several threads waiting on an edge-triggered descriptor: one change wakes one of them */
#define EDGE_WAITERS 4
static int edge_ep, edge_n[EDGE_WAITERS];
static void *edge_wait(void *a)
{
    struct epoll_event out[1];
    *(int *)a = epoll_wait(edge_ep, out, 1, 400);
    return NULL;
}
static void check_edge_waiters(void)
{
    int p[2];
    pthread_t t[EDGE_WAITERS];
    edge_ep = epoll_create1(0);
    CHECK(pipe(p) == 0 && edge_ep >= 0, "edge waiters: pipe and set");
    struct epoll_event ev = {EPOLLIN | EPOLLET, {.fd = p[0]}};
    epoll_ctl(edge_ep, EPOLL_CTL_ADD, p[0], &ev);
    for (int i = 0; i < EDGE_WAITERS; i++)
        pthread_create(&t[i], NULL, edge_wait, &edge_n[i]);
    usleep(100000);
    (void)write(p[1], "e", 1);
    int woke = 0;
    for (int i = 0; i < EDGE_WAITERS; i++) {
        pthread_join(t[i], NULL);
        woke += edge_n[i] == 1;
    }
    CHECK(woke == 1, "edge waiters: one write wakes one of %d waiters (%d woke)", EDGE_WAITERS, woke);
    close(p[0]); close(p[1]); close(edge_ep);
}

/* a signal sent while epoll_pwait() sleeps with that signal unblocked by its mask: EINTR */
static void *kill_later(void *a)
{
    usleep(100000);
    pthread_kill(*(pthread_t *)a, SIGUSR1);
    return NULL;
}
static void check_pwait_signal_during_wait(void)
{
    int ep = epoll_create1(0);
    struct epoll_event out[1];
    sigset_t block, open_;
    sigemptyset(&block); sigaddset(&block, SIGUSR1); sigemptyset(&open_);
    pthread_sigmask(SIG_BLOCK, &block, NULL);
    got_usr1 = 0;
    pthread_t self = pthread_self(), t;
    pthread_create(&t, NULL, kill_later, &self);
    double t0 = now_s();
    int n = epoll_pwait(ep, out, 1, 2000, &open_);
    double dt = now_s() - t0;
    pthread_join(t, NULL);
    CHECK(n == -1 && errno == EINTR && got_usr1 && dt < 1.0, "pwait: signal sent during the wait -> EINTR (%.3f s)", dt);
    pthread_sigmask(SIG_UNBLOCK, &block, NULL);
    close(ep);
}

int main(void)
{
    int a[2], b[2];
    struct epoll_event ev, out[8];
    CHECK(pipe(a) == 0 && pipe(b) == 0, "pipes");
    int ep = epoll_create1(EPOLL_CLOEXEC);
    CHECK(ep >= 0, "epoll_create1");
    ev.events = EPOLLIN; ev.data.u64 = 0x1122334455667788ull;
    CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, a[0], &ev) == 0, "ctl add a");
    CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, a[0], &ev) == -1 && errno == EEXIST, "add twice -> EEXIST");
    ev.events = EPOLLIN | EPOLLEXCLUSIVE;
    CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, b[0], &ev) == -1 && errno == EINVAL, "EPOLLEXCLUSIVE -> EINVAL");
    check_et_oneshot();
    check_cross_thread();
    check_many_waiters();
    ev.events = EPOLLIN | EPOLLONESHOT; ev.data.fd = b[0];
    CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, b[0], &ev) == 0, "ctl add b oneshot");
    CHECK(epoll_wait(ep, out, 8, 0) == 0, "nothing ready -> 0");
    (void)write(a[1], "y", 1);
    int n = epoll_wait(ep, out, 8, 1000);
    CHECK(n == 1 && out[0].events == EPOLLIN && out[0].data.u64 == 0x1122334455667788ull, "a readable, data.u64 kept");
    CHECK(epoll_wait(ep, out, 8, 0) == 1, "level-triggered: still readable");
    char c; (void)read(a[0], &c, 1);
    (void)write(b[1], "z", 1);
    n = epoll_wait(ep, out, 8, 1000);
    CHECK(n == 1 && out[0].data.fd == b[0], "b readable");
    CHECK(epoll_wait(ep, out, 8, 0) == 0, "oneshot: disarmed after one report");
    ev.events = EPOLLIN | EPOLLONESHOT; ev.data.fd = b[0];
    CHECK(epoll_ctl(ep, EPOLL_CTL_MOD, b[0], &ev) == 0 && epoll_wait(ep, out, 8, 0) == 1, "MOD re-arms");
    CHECK(epoll_ctl(ep, EPOLL_CTL_DEL, b[0], NULL) == 0 && epoll_wait(ep, out, 8, 0) == 0, "DEL removes");
    CHECK(epoll_ctl(ep, EPOLL_CTL_DEL, b[0], NULL) == -1 && errno == ENOENT, "DEL again -> ENOENT");
    check_pwait_mask(ep);
    wfd = a[1];
    pthread_t t; pthread_create(&t, NULL, writer, NULL);
    n = epoll_wait(ep, out, 8, 2000);
    pthread_join(t, NULL);
    CHECK(n == 1, "blocks until another thread writes");
    (void)read(a[0], &c, 1);
    ev.events = EPOLLOUT; ev.data.fd = a[1];
    CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, a[1], &ev) == 0 && epoll_wait(ep, out, 8, 0) == 1 && out[0].events == EPOLLOUT, "EPOLLOUT on pipe write end");
    close(a[1]);
    n = epoll_wait(ep, out, 8, 100);
    printf("     after close: n=%d events=0x%x\n", n, n > 0 ? (unsigned)out[0].events : 0u);
    CHECK(n == 1 && out[0].data.u64 == 0x1122334455667788ull && (out[0].events & (EPOLLHUP | EPOLLIN)),
          "writer closed -> read end reported (HUP or EOF), closed write end dropped from the set");
    CHECK(epoll_ctl(ep, EPOLL_CTL_DEL, a[1], NULL) == -1, "DEL of a closed fd -> -1 (EBADF)");
    int ep2 = epoll_create(1);
    CHECK(ep2 >= 0 && ep2 != ep && epoll_wait(ep2, out, 8, 0) == 0, "second set independent");
    close(ep);
    int ep3 = epoll_create1(0);
    CHECK(ep3 >= 0 && epoll_wait(ep3, out, 8, 0) == 0, "reused epfd number starts empty");
    check_reused_fd(ep3);
    check_rdhup(ep3);
    check_two_sets();
    check_many_fds();
    check_set_churn();
    check_stale_slot();
    check_own_poll();
    check_timeout0();
    check_pwait_signal_during_wait();
    if (is_ionotify()) {                           /* the poll backend is level-triggered */
        check_edge();
        check_edge_waiters();
    }
    printf("%s: %d failed\n", fails ? "FAIL" : "ALL PASS", fails);
    return fails != 0;
}
