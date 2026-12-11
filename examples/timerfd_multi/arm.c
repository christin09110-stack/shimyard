/* The second translation unit: arms and reads timers that main.c created. */
#include <poll.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#ifdef __QNX__
#include "qnx_timerfd.h"
#else
#include <sys/timerfd.h>
#endif

int arm_ms(int fd, long ms, int periodic)
{
    struct itimerspec its;
    memset(&its, 0, sizeof its);
    its.it_value.tv_sec = ms / 1000;
    its.it_value.tv_nsec = (ms % 1000) * 1000000L;
    if (periodic)
        its.it_interval = its.it_value;
    return timerfd_settime(fd, 0, &its, NULL);
}

/* waits up to timeout_ms; returns expiries read, 0 on timeout, -1 on error */
long wait_expiry(int fd, int timeout_ms)
{
    struct pollfd p = {fd, POLLIN, 0};
    uint64_t n;
    int r = poll(&p, 1, timeout_ms);
    if (r <= 0)
        return r;
    return read(fd, &n, sizeof n) == (ssize_t)sizeof n ? (long)n : -1;
}
