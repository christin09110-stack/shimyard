#include <sys/epoll.h>
#include <stdio.h>
#ifdef __linux__
#include <sys/prctl.h>
static void only_linux(void) { prctl(0); }
#endif
#ifdef __QNX__
static void q(void) { epoll_wait(0,0,0,0); }
#endif
int main(void) {
    int fd = epoll_create1(0);
    struct timeval tv; gettimeofday(&tv, 0);
    FILE *f = fopen("/proc/self/exe", "r");
    char big[131072];
    while (1) { usleep(1000); }
#if defined(__linux__) || defined(__APPLE__)
    fast_path();
#else
    slow_path();
#endif
    return fd;
}
