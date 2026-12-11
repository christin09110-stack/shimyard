/* wake_bench.c: what does a wake-up through shimyard's generated eventfd + epoll cost, next to
 * the loop a hand port would write (a pipe and poll())?
 *
 * Two threads ping-pong 20,000 times. Each waits on its own set, which holds its wake descriptor
 * plus `idle` pipes that never become ready, and the other thread wakes it. One round trip is two
 * wake-ups; the program prints the round trip in microseconds (median, p99, max).
 *
 *   shim build:     wake descriptor = eventfd(0, EFD_NONBLOCK), wait = epoll_wait() (generated shims;
 *                   -DBACKEND='"ionotify"' or '"poll"' names the epoll backend linked in)
 *   baseline build: wake descriptor = read end of a pipe,       wait = poll() over the same set
 *   -DPIPEWAKE:     wake descriptor = read end of a pipe,       wait = epoll_wait() (compares epoll
 *                   libraries alone, e.g. qnx-ports/epoll, which has no eventfd)
 *
 * Build (as tools/wake_bench_on_qnx.sh does):
 *   qcc -O2 -I<inc> -DBACKEND='"ionotify"' wake_bench.c qnx_eventfd.c qnx_epoll_ionotify.c -Wl,--wrap=read,--wrap=write,--wrap=close
 *   qcc -O2 -DBASELINE wake_bench.c
 * usage: wake_bench <idle descriptors> */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifndef BASELINE
#include <sys/epoll.h>
#ifndef PIPEWAKE
#include <sys/eventfd.h>
#endif
#endif

#define ITERS 20000
#define WARMUP 1000

static int idle;
static int *idle_fds;

struct side {
    int wake_r, wake_w;      /* shim: both the eventfd; baseline: pipe ends */
#ifndef BASELINE
    int ep;
#else
    struct pollfd *p;
#endif
};
static struct side side[2];

static void die(const char *what)
{
    perror(what);
    exit(2);
}

static void setup(struct side *s)
{
#ifndef BASELINE
#ifdef PIPEWAKE
    int w[2];
    if (pipe(w)) die("pipe");
    fcntl(w[0], F_SETFL, O_NONBLOCK);
    s->wake_r = w[0]; s->wake_w = w[1];
#else
    s->wake_r = s->wake_w = eventfd(0, EFD_NONBLOCK);
    if (s->wake_r < 0) die("eventfd");
#endif
    s->ep = epoll_create1(0);
    if (s->ep < 0) die("epoll_create1");
    struct epoll_event ev = {.events = EPOLLIN, .data.fd = s->wake_r};
    if (epoll_ctl(s->ep, EPOLL_CTL_ADD, s->wake_r, &ev)) die("epoll_ctl");
    for (int i = 0; i < idle; i++) {
        struct epoll_event e = {.events = EPOLLIN, .data.fd = idle_fds[i]};
        if (epoll_ctl(s->ep, EPOLL_CTL_ADD, idle_fds[i], &e)) die("epoll_ctl idle");
    }
#else
    int w[2];
    if (pipe(w)) die("pipe");
    fcntl(w[0], F_SETFL, O_NONBLOCK);
    s->wake_r = w[0]; s->wake_w = w[1];
    s->p = calloc((size_t)idle + 1, sizeof *s->p);
    if (!s->p) die("calloc");
    s->p[0].fd = s->wake_r; s->p[0].events = POLLIN;
    for (int i = 0; i < idle; i++) { s->p[i + 1].fd = idle_fds[i]; s->p[i + 1].events = POLLIN; }
#endif
}

static void wake(struct side *s)
{
#if !defined(BASELINE) && !defined(PIPEWAKE)
    if (eventfd_write(s->wake_w, 1)) die("eventfd_write");
#else
    if (write(s->wake_w, "x", 1) != 1) die("write");
#endif
}

static void wait_for(struct side *s)
{
#ifndef BASELINE
    struct epoll_event ev[8];
    for (;;) {
        int n = epoll_wait(s->ep, ev, 8, -1);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) die("epoll_wait");
        for (int i = 0; i < n; i++)
            if (ev[i].data.fd == s->wake_r) {
#ifdef PIPEWAKE
                char b[16];
                if (read(s->wake_r, b, sizeof b) <= 0) die("read");
#else
                eventfd_t v;
                if (eventfd_read(s->wake_r, &v)) die("eventfd_read");
#endif
                return;
            }
    }
#else
    for (;;) {
        int n = poll(s->p, (nfds_t)idle + 1, -1);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) die("poll");
        if (s->p[0].revents & POLLIN) {
            char b[16];
            if (read(s->wake_r, b, sizeof b) <= 0) die("read");
            return;
        }
    }
#endif
}

static void *echo(void *arg)
{
    (void)arg;
    for (int i = 0; i < ITERS + WARMUP; i++) {
        wait_for(&side[1]);
        wake(&side[0]);
    }
    return NULL;
}

static double now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

static int cmp(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

int main(int argc, char **argv)
{
    idle = argc > 1 ? atoi(argv[1]) : 0;
    idle_fds = calloc((size_t)idle + 1, sizeof *idle_fds);
    for (int i = 0; i < idle; i++) {
        int p[2];
        if (pipe(p)) die("pipe (idle)");
        idle_fds[i] = p[0];          /* the write end stays open and silent: never readable */
    }
    setup(&side[0]);
    setup(&side[1]);
    pthread_t t;
    if (pthread_create(&t, NULL, echo, NULL)) die("pthread_create");
    double *rtt = malloc(ITERS * sizeof *rtt);
    for (int i = 0; i < ITERS + WARMUP; i++) {
        double t0 = now_us();
        wake(&side[1]);
        wait_for(&side[0]);
        if (i >= WARMUP)
            rtt[i - WARMUP] = now_us() - t0;
    }
    pthread_join(t, NULL);
    qsort(rtt, ITERS, sizeof *rtt, cmp);
#ifndef BASELINE
#ifndef BACKEND
#define BACKEND "poll"
#endif
#ifdef PIPEWAKE
    const char *mode = "pipe+epoll " BACKEND;
#else
    const char *mode = "shim eventfd+epoll " BACKEND;
#endif
#else
    const char *mode = "baseline pipe+poll";
#endif
    printf("%-27s idle=%-4d round trips=%d  median %.1f us  p99 %.1f us  max %.1f us\n", mode, idle,
           ITERS, rtt[ITERS / 2], rtt[ITERS * 99 / 100], rtt[ITERS - 1]);
    return 0;
}
