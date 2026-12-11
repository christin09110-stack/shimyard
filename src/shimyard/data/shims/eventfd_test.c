/* eventfd_test.c: target test for the generated eventfd shim (qnx_eventfd.c). Prints PASS/FAIL per
 * check. Link with qnx_eventfd.c, qnx_epoll.c and -Wl,--wrap=read,--wrap=write,--wrap=close. */
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>
#include "sys/epoll.h"
#include "sys/eventfd.h"

static int fails;
#define CHECK(c, ...) do { int ok_ = (c); printf("%s ", ok_ ? "PASS" : "FAIL"); printf(__VA_ARGS__); printf("\n"); fails += !ok_; } while (0)

static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static int readable(int fd) { struct pollfd p = {fd, POLLIN, 0}; return poll(&p, 1, 0) == 1 && (p.revents & POLLIN); }

static int wake_fd;
static void *waker(void *arg)
{
    (void)arg;
    struct timespec d = {0, 200 * 1000000L};
    nanosleep(&d, NULL);
    uint64_t one = 1;
    (void)write(wake_fd, &one, sizeof one);
    return NULL;
}

#define N_THREADS 4
#define N_WRITES 25000
static int sum_fd;
static void *adder(void *arg)
{
    (void)arg;
    for (int i = 0; i < N_WRITES; i++)
        eventfd_write(sum_fd, 1);
    return NULL;
}

int main(void)
{
    uint64_t v = 0;
    int fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    CHECK(fd >= 0, "eventfd(0, EFD_NONBLOCK|EFD_CLOEXEC)");
    CHECK(!readable(fd), "counter 0: not readable");
    CHECK(read(fd, &v, sizeof v) == -1 && errno == EAGAIN, "counter 0: read -> EAGAIN");
    v = 3; (void)write(fd, &v, sizeof v);
    v = 4; (void)write(fd, &v, sizeof v);
    CHECK(readable(fd), "after writes: readable");
    v = 0;
    CHECK(read(fd, &v, sizeof v) == 8 && v == 7, "read returns the sum, 7 (got %llu)", (unsigned long long)v);
    CHECK(!readable(fd) && read(fd, &v, sizeof v) == -1 && errno == EAGAIN, "read resets to 0");
    char small[4];
    CHECK(read(fd, small, sizeof small) == -1 && errno == EINVAL, "read of 4 bytes -> EINVAL");
    v = UINT64_MAX;
    CHECK(write(fd, &v, sizeof v) == -1 && errno == EINVAL, "write of 2^64-1 -> EINVAL");

    int sem = eventfd(2, EFD_SEMAPHORE | EFD_NONBLOCK);
    CHECK(sem >= 0 && readable(sem), "EFD_SEMAPHORE with initval 2: readable");
    uint64_t a = 0, b = 0;
    CHECK(read(sem, &a, 8) == 8 && read(sem, &b, 8) == 8 && a == 1 && b == 1 && read(sem, &a, 8) == -1 && errno == EAGAIN,
          "semaphore: 1, 1, then EAGAIN");

    int blk = eventfd(0, 0);
    wake_fd = blk;
    pthread_t th;
    pthread_create(&th, NULL, waker, NULL);
    double t0 = now_s();
    v = 0;
    ssize_t r = read(blk, &v, sizeof v);
    double dt = now_s() - t0;
    pthread_join(th, NULL);
    CHECK(r == 8 && v == 1 && dt > 0.15 && dt < 2.0, "blocking read wakes on another thread's write (%.3f s)", dt);

    int ep = epoll_create1(0);
    struct epoll_event ev = {EPOLLIN | EPOLLET, {.fd = fd}}, out[2];
    CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev) == 0 && epoll_wait(ep, out, 2, 0) == 0, "epoll: idle eventfd -> 0 events");
    CHECK(eventfd_write(fd, 1) == 0 && epoll_wait(ep, out, 2, 1000) == 1 && out[0].data.fd == fd, "epoll: write -> EPOLLIN");
    eventfd_t ev_v = 0;
    CHECK(eventfd_read(fd, &ev_v) == 0 && ev_v == 1 && epoll_wait(ep, out, 2, 0) == 0, "epoll: after eventfd_read -> 0 events");

    /* a blocking read() waits in poll() on the descriptor an epoll set is watching; on QNX that
     * poll() replaces the set's notification, so the shim re-arms the set afterwards */
    int shared = eventfd(0, 0);
    int ep2 = epoll_create1(0);
    struct epoll_event sev = {EPOLLIN, {.fd = shared}};
    wake_fd = shared;
    CHECK(epoll_ctl(ep2, EPOLL_CTL_ADD, shared, &sev) == 0 && epoll_wait(ep2, out, 2, 0) == 0, "shared: idle eventfd in a set");
    pthread_create(&th, NULL, waker, NULL);
    v = 0;
    r = read(shared, &v, sizeof v);             /* blocks in poll() until the waker writes */
    pthread_join(th, NULL);
    CHECK(r == 8 && v == 1 && epoll_wait(ep2, out, 2, 0) == 0, "shared: blocking read took the value, set sees nothing");
    CHECK(eventfd_write(shared, 5) == 0 && epoll_wait(ep2, out, 2, 1000) == 1 && out[0].data.fd == shared,
          "shared: the set still sees a later write after the blocking read's poll()");
    close(shared);
    close(ep2);

    sum_fd = eventfd(0, EFD_NONBLOCK);
    pthread_t t[N_THREADS];
    for (int i = 0; i < N_THREADS; i++)
        pthread_create(&t[i], NULL, adder, NULL);
    for (int i = 0; i < N_THREADS; i++)
        pthread_join(t[i], NULL);
    v = 0;
    CHECK(read(sum_fd, &v, 8) == 8 && v == (uint64_t)N_THREADS * N_WRITES, "%d threads x %d writes: read %llu",
          N_THREADS, N_WRITES, (unsigned long long)v);

    int ofd = fd;
    CHECK(close(fd) == 0 && !qnx_eventfd_owns(ofd), "close frees the eventfd");
    int p[2];
    CHECK(pipe(p) == 0, "pipe after close");
    CHECK(write(p[1], "hi", 2) == 2 && read(p[0], small, 2) == 2 && small[0] == 'h', "plain pipe read/write still plain");
    printf("%s: %d failed\n", fails ? "FAIL" : "ALL PASS", fails);
    return fails != 0;
}
