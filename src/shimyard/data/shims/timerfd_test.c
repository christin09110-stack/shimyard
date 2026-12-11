/* timerfd_test.c: target test for the generated timerfd shim (qnx_timerfd.c). Prints PASS/FAIL per
 * check and exits non-zero on any failure.
 *   wrapped:   qcc -Vgcc_ntox86_64 -I<shims> timerfd_test.c qnx_timerfd.c -Wl,--wrap=read,--wrap=close
 *   no wrap:   the same with -DUSE_API and without the wraps (calls qnx_timerfd_read/_close)
 *   on Linux:  gcc timerfd_test.c (the same checks against the real timerfd) */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifdef __QNX__
#include "qnx_timerfd.h"
#else
#include <sys/timerfd.h>
#endif
#if defined(__QNX__) && defined(USE_API)
#define READ qnx_timerfd_read
#define CLOSE qnx_timerfd_close
#else
#define READ read
#define CLOSE close
#endif

static int fails;
#define CHECK(c, ...) do { int ok_ = (c); printf("%s ", ok_ ? "PASS" : "FAIL"); printf(__VA_ARGS__); \
                           printf("\n"); fails += !ok_; } while (0)

static void sleep_ms(long ms)
{
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR)
        ;
}

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static int arm(int fd, long first_ms, long period_ms)
{
    struct itimerspec its;
    memset(&its, 0, sizeof its);
    its.it_value.tv_sec = first_ms / 1000;
    its.it_value.tv_nsec = (first_ms % 1000) * 1000000L;
    its.it_interval.tv_sec = period_ms / 1000;
    its.it_interval.tv_nsec = (period_ms % 1000) * 1000000L;
    return timerfd_settime(fd, 0, &its, NULL);
}

static int readable(int fd)
{
    struct pollfd p = { fd, POLLIN, 0 };
    return poll(&p, 1, 0) == 1 && (p.revents & POLLIN);
}

int main(void)
{
    uint64_t v = 0;
    ssize_t r;

    /* 1. coalesced expiries come back as one summed count, as on Linux */
    int fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK);
    arm(fd, 10, 10);
    sleep_ms(105);
    CHECK(readable(fd), "105 ms of a 10 ms periodic timer: readable");
    r = READ(fd, &v, sizeof v);
    CHECK(r == 8 && v >= 9 && v <= 11, "first read returns the summed count: r=%zd value=%llu (Linux: 10)",
          r, (unsigned long long)v);
    r = READ(fd, &v, sizeof v);
    CHECK(r == -1 && errno == EAGAIN, "second read at once: EAGAIN (r=%zd, %s)", r, r == -1 ? strerror(errno) : "-");
    CHECK(!readable(fd), "no spurious readiness after the read");

    /* 2. a buffer shorter than 8 bytes is EINVAL */
    sleep_ms(15);
    char small[4];
    r = READ(fd, small, sizeof small);
    CHECK(r == -1 && errno == EINVAL, "4-byte read: EINVAL (r=%zd)", r);

    /* 3. re-arming forgets expiries not yet read */
    arm(fd, 5, 5);
    sleep_ms(30);
    arm(fd, 500, 0);
    r = READ(fd, &v, sizeof v);
    CHECK(r == -1 && errno == EAGAIN && !readable(fd), "re-arm drops unread expiries (r=%zd)", r);
    CLOSE(fd);

    /* 4. blocking one-shot read returns 1 */
    fd = timerfd_create(CLOCK_MONOTONIC, 0);
    arm(fd, 20, 0);
    double t0 = now_ms();
    r = READ(fd, &v, sizeof v);
    CHECK(r == 8 && v == 1, "blocking read of a 20 ms one-shot: value=%llu after %.1f ms",
          (unsigned long long)v, now_ms() - t0);
    CLOSE(fd);

    /* 5. no expiry is lost when the reader is slow: 10 ms timer, read every 35 ms for 2 s.
     * (10 ms, not 1 ms: on the QEMU target the kernel itself delivers ~955 raw pulses a second for
     * a 1 ms timer, so a 1 ms check measures the VM's tick, not the shim.) */
    fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK);
    uint64_t sum = 0;
    int reads = 0;
    t0 = now_ms();
    arm(fd, 10, 10);
    while (now_ms() - t0 < 2000) {
        sleep_ms(35);
        if (READ(fd, &v, sizeof v) == 8) {
            sum += v;
            reads++;
        }
    }
    double el = now_ms() - t0;
    struct itimerspec off;
    memset(&off, 0, sizeof off);
    timerfd_settime(fd, 0, &off, NULL);
    CHECK(sum >= (uint64_t)(el / 10 * 0.97) && sum <= (uint64_t)(el / 10) + 1,
          "10 ms timer, reader every 35 ms: %llu expiries in %d reads over %.0f ms (expected %.0f)",
          (unsigned long long)sum, reads, el, el / 10);
    CLOSE(fd);

    /* 6. read() of an ordinary pipe is untouched by the wrap */
    int p[2];
    char buf[8] = {0};
    if (pipe(p) == 0) {
        r = write(p[1], "abc", 3);
        r = READ(p[0], buf, sizeof buf);
        CHECK(r == 3 && memcmp(buf, "abc", 3) == 0, "plain pipe read through the same call: %zd bytes", r);
        close(p[0]);
        close(p[1]);
    }

    printf("%s: %d failed\n", fails ? "FAILED" : "ALL PASS", fails);
    return fails != 0;
}
