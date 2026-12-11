/* timerfd shim checks across two translation units and two threads (shimyard PS104).
 * Build for QNX, wrap mode:  qcc -Vgcc_ntox86_64 -I<shims> main.c arm.c <shims>/qnx_timerfd.c -Wl,--wrap=read,--wrap=close -o tfd_wrap
 *                no wrap:    the same without the wraps, -DNOWRAP, -o tfd_nowrap
 * Build on Linux: gcc main.c arm.c -o tfd_linux (the same checks against the real timerfd)
 * Prints one line per check, "PASS"/"FAIL", and exits non-zero on any failure. */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifdef __QNX__
#include "qnx_timerfd.h"
#else
#include <sys/timerfd.h>
#endif

int arm_ms(int fd, long ms, int periodic);

/* Without the close() wrap, a disarmed timer must be closed with qnx_timerfd_close() (see the
 * header); with it, or on Linux, plain close() is right. Check 3 always uses plain close(). */
#if defined(__QNX__) && defined(NOWRAP)
#define CLOSE_DISARMED qnx_timerfd_close
#else
#define CLOSE_DISARMED close
#endif
long wait_expiry(int fd, int timeout_ms);

static int failures;
static void check(int ok, const char *what)
{
    printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
    failures += !ok;
}

#define PER_THREAD 40
struct job { int fds[PER_THREAD]; int ok; };

static void *creator(void *arg)
{
    struct job *j = (struct job *)arg;
    j->ok = 1;
    for (int i = 0; i < PER_THREAD; i++) {
        j->fds[i] = timerfd_create(CLOCK_MONOTONIC, 0);
        if (j->fds[i] == -1 || arm_ms(j->fds[i], 5 + i % 7, 0) == -1)
            j->ok = 0;
    }
    return NULL;
}

int main(void)
{
    char msg[160];
    /* 1. created here, armed and read in arm.c */
    int fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC);
    check(fd >= 0 && arm_ms(fd, 20, 0) == 0, "create in main.c, arm in arm.c");
    check(wait_expiry(fd, 1000) == 1, "one-shot 20 ms fires, read from arm.c");
    struct itimerspec cur;
    check(timerfd_gettime(fd, &cur) == 0 && cur.it_value.tv_sec == 0 && cur.it_value.tv_nsec == 0,
          "gettime after the one-shot: disarmed");
    CLOSE_DISARMED(fd);

    /* 2. two threads create and arm 40 timers each at the same time */
    pthread_t th[2];
    struct job jobs[2];
    for (int i = 0; i < 2; i++)
        pthread_create(&th[i], NULL, creator, &jobs[i]);
    for (int i = 0; i < 2; i++)
        pthread_join(th[i], NULL);
    int distinct = 1, fired = 0;
    for (int a = 0; a < PER_THREAD; a++)
        for (int b = 0; b < PER_THREAD; b++)
            distinct &= jobs[0].fds[a] != jobs[1].fds[b];
    for (int t = 0; t < 2; t++)
        for (int i = 0; i < PER_THREAD; i++)
            fired += wait_expiry(jobs[t].fds[i], 1000) == 1;
    snprintf(msg, sizeof msg, "two threads x %d creates: all ok=%d, fds distinct=%d, %d/%d fired",
             PER_THREAD, jobs[0].ok && jobs[1].ok, distinct, fired, 2 * PER_THREAD);
    check(jobs[0].ok && jobs[1].ok && distinct && fired == 2 * PER_THREAD, msg);
    for (int t = 0; t < 2; t++)
        for (int i = 0; i < PER_THREAD; i++)
            CLOSE_DISARMED(jobs[t].fds[i]);

    /* 3. many create / arm / plain close() cycles: no slot may leak */
    int cycles = 0;
    for (; cycles < 300; cycles++) {
        int f = timerfd_create(CLOCK_MONOTONIC, 0);
        if (f == -1)
            break;
        arm_ms(f, 1, 1);
#ifdef NOWRAP
        usleep(3000);     /* without the wrap the timer thread frees the slot at the next expiry */
#endif
        close(f);
    }
#ifdef NOWRAP
    usleep(20000);
#endif
    snprintf(msg, sizeof msg, "300 create/arm/close() cycles: %d done (errno %s)", cycles,
             cycles == 300 ? "-" : strerror(errno));
    check(cycles == 300, msg);
    fd = timerfd_create(CLOCK_MONOTONIC, 0);
    check(fd >= 0 && arm_ms(fd, 10, 0) == 0 && wait_expiry(fd, 1000) == 1, "a timer still works after them");
    CLOSE_DISARMED(fd);

    /* 4. a descriptor number reused by open() is not taken for the closed timer */
    fd = timerfd_create(CLOCK_MONOTONIC, 0);
    CLOSE_DISARMED(fd);
    int other = open("/dev/null", O_RDONLY);
    struct itimerspec its;
    memset(&its, 0, sizeof its);
    its.it_value.tv_nsec = 1000000;
    int rc = timerfd_settime(other, 0, &its, NULL);
    snprintf(msg, sizeof msg, "reused fd %d (was %d): settime fails with EBADF/EINVAL (rc %d, %s)",
             other, fd, rc, rc == -1 ? strerror(errno) : "-");
    check(rc == -1 && (errno == EBADF || errno == EINVAL), msg);
    close(other);

    /* 5. 400 timers at once (800 pipe ends; the default limit is 1000 descriptors), all armed at
     * 50 ms, all fire: more than QNX's ~100 channels per process */
    static int many[400];
    int made = 0, got = 0;
    for (; made < 400; made++)
        if ((many[made] = timerfd_create(CLOCK_MONOTONIC, 0)) == -1 || arm_ms(many[made], 50, 0) == -1)
            break;
    for (int i = 0; i < made; i++) {
        got += wait_expiry(many[i], 1000) == 1;
        CLOSE_DISARMED(many[i]);
    }
    snprintf(msg, sizeof msg, "400 timers at once: %d created, %d fired", made, got);
    check(made == 400 && got == 400, msg);
    printf("%s\n", failures ? "FAILED" : "ALL PASS");
    return failures != 0;
}
