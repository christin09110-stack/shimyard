/* sys/eventfd.h for QNX 8.0, written by `shimyard shims` (PS103). QNX 8.0 has no eventfd.
 *
 * Put the directory holding this sys/ on the include path, compile qnx_eventfd.c into the program
 * once, and link with -Wl,--wrap=read,--wrap=write,--wrap=close. The calling code stays as it is:
 *   eventfd(initval, flags)       returns a descriptor that poll()/select()/epoll treat as usual
 *   write(fd, &u64, 8)            adds u64 to the counter; the descriptor turns readable
 *   read(fd, &u64, 8)             returns the counter and resets it (EFD_SEMAPHORE: returns 1 and
 *                                 subtracts 1); blocks while it is 0, or EAGAIN with EFD_NONBLOCK
 *   close(fd)                     frees it (and drops it from every generated epoll set)
 * How: the descriptor is the read end of a pipe. The counter lives in a table in this process;
 * while it is above zero, the pipe holds one byte, so readiness is the pipe's readiness.
 * Supported: EFD_SEMAPHORE, EFD_NONBLOCK, EFD_CLOEXEC, eventfd_read(), eventfd_write(), any thread.
 * qnx_eventfd_read/write/close are the same calls for builds that cannot add the wraps.
 * Descriptor numbers below QNX_EVENTFD_FDMAX (4096); eventfd() fails with EMFILE above that.
 * Not supported: sharing the descriptor with another process (the counter is per process), and
 * polling it for POLLOUT (a write never blocks unless the counter would pass 2^64 - 2). */
#ifndef SHIMYARD_QNX_SYS_EVENTFD_H
#define SHIMYARD_QNX_SYS_EVENTFD_H
#include <fcntl.h>
#include <stdint.h>
#include <sys/types.h>

#define EFD_SEMAPHORE 1
#define EFD_CLOEXEC O_CLOEXEC
#define EFD_NONBLOCK O_NONBLOCK
#define QNX_EVENTFD_FDMAX 4096

typedef uint64_t eventfd_t;

#ifdef __cplusplus
extern "C" {
#endif
int eventfd(unsigned int initval, int flags);
int eventfd_read(int fd, eventfd_t *value);
int eventfd_write(int fd, eventfd_t value);
ssize_t qnx_eventfd_read(int fd, void *buf, size_t n);
ssize_t qnx_eventfd_write(int fd, const void *buf, size_t n);
int qnx_eventfd_close(int fd);
int qnx_eventfd_owns(int fd);        /* 1 if fd is one of this process's eventfds */
void qnx_eventfd_release(int fd);    /* free the counter and the pipe's write end, not fd itself */
#ifdef __cplusplus
}
#endif
#endif
