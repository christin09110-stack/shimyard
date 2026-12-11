/* already-ported code: nothing here should be reported */
#ifdef __linux__
#include <sys/epoll.h>
static int a(void) { return epoll_create1(0); }
#elif defined(__QNX__)
#include <poll.h>
static int a(void) { return 0; }
#endif
#ifndef __QNX__
#include <sys/prctl.h>
static void b(void) { prctl(15, "x"); }
#endif
