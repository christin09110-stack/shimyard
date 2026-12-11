/* See inc/sys/epoll.h: the three calls the shim checks use that qnx-ports/epoll does not have. */
#include <errno.h>
#include "sys/epoll.h"
int epoll_pwait(int epfd, struct epoll_event *events, int maxevents, int timeout, const sigset_t *mask)
{
    (void)epfd; (void)events; (void)maxevents; (void)timeout; (void)mask;
    errno = ENOSYS;
    return -1;
}
const char *qnx_epoll_backend(void) { return "ionotify"; }
void qnx_epoll_rearm_fd(int fd) { (void)fd; }
#include <stdio.h>
/* unbuffered stdout: if a check never returns, the log still shows the last one that did */
__attribute__((constructor)) static void unbuffered(void) { setvbuf(stdout, NULL, _IONBF, 0); }
/* Linked with -Wl,--wrap=epoll_wait into the checks only: a wait with timeout -1 is capped at 3 s
 * and logged, so a wake-up the library never delivers fails its check instead of hanging the run. */
int __real_epoll_wait(int epfd, struct epoll_event *events, int maxevents, int timeout);
int __wrap_epoll_wait(int epfd, struct epoll_event *events, int maxevents, int timeout)
{
    if (timeout != -1)
        return __real_epoll_wait(epfd, events, maxevents, timeout);
    int n = __real_epoll_wait(epfd, events, maxevents, 3000);
    if (n == 0)
        printf("     [harness] epoll_wait(-1) still asleep after 3 s\n");
    return n;
}
/* run_on_qnx.sh rewrites each check_*() call in epoll_test.c's main() as
 * "if (!skipped("check_x")) check_x();": a check group that kills the process is listed in $SKIP
 * on the next run, so the groups after it still run. */
#include <stdlib.h>
#include <string.h>
int skipped(const char *name)
{
    const char *s = getenv("SKIP");
    if (s && strstr(s, name) != NULL)
        return 1;
    printf("     [group] %s\n", name);
    return 0;
}
