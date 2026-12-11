/* A Linux-style timerfd + poll() loop, unchanged except for the include: on QNX the
 * descriptor comes from shimyard's qnx_timerfd.h (timer_create(SIGEV_PULSE) + a channel).
 * Build for QNX:  qcc -Vgcc_ntox86_64 -I<shims> timerfd_poll.c <shims>/qnx_timerfd.c -o timerfd_poll
 * Build on Linux: gcc timerfd_poll.c -o timerfd_poll
 * Prints each expiry's lateness against the ideal 10 ms grid, then a summary. */
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#ifdef __QNX__
#include "qnx_timerfd.h"
#else
#include <sys/timerfd.h>
#endif

static int64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

int main(int argc, char **argv)
{
    int n = argc > 1 ? atoi(argv[1]) : 50;
    const int64_t period = 10 * 1000000;
    int fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC);
    if (fd == -1) {
        perror("timerfd_create");
        return 1;
    }
    struct itimerspec its = {{0, period}, {0, period}};
    int64_t start = now_ns();
    if (timerfd_settime(fd, 0, &its, NULL) == -1) {
        perror("timerfd_settime");
        return 1;
    }
    uint64_t total = 0;
    int64_t worst = 0, sum = 0;
    struct pollfd p = {fd, POLLIN, 0};
    while (total < (uint64_t)n) {
        if (poll(&p, 1, 1000) != 1) {
            fprintf(stderr, "poll: no expiry within 1 s\n");
            return 1;
        }
        uint64_t exp;
        if (read(fd, &exp, sizeof exp) != sizeof exp) {
            perror("read");
            return 1;
        }
        total += exp;
        int64_t late = now_ns() - (start + (int64_t)total * period);
        sum += late;
        if (late > worst)
            worst = late;
    }
    printf("timerfd: %llu expiries of 10 ms in %.1f ms; lateness mean %.1f us, worst %.1f us\n",
           (unsigned long long)total, (now_ns() - start) / 1e6, sum / 1e3 / n, worst / 1e3);
#ifdef __QNX__
    qnx_timerfd_close(fd);
#else
    close(fd);
#endif
    return 0;
}
