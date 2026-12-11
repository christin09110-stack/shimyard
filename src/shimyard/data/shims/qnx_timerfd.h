/* qnx_timerfd.h: Linux timerfd for QNX 8.0, built on a kernel timer that delivers pulses.
 *
 * Written by shimyard (rule PS104). QNX has no timerfd. This keeps the Linux calling code
 * unchanged: timerfd_create() returns a descriptor that poll()/select()/read() treat as usual.
 *
 * Two files: this header (declarations, include it instead of <sys/timerfd.h> under #ifdef
 * __QNX__) and qnx_timerfd.c (the one definition of the timer table; compile and link it once,
 * as C, into the program). Every translation unit then shares the same table, so a timerfd made
 * in one .c/.cpp file can be armed, read and closed from any other.
 *
 * How it works:
 *   timer_create(clock, SIGEV_PULSE)      the kernel sends a pulse on every expiry
 *   one private channel + one thread      for the whole process, in MsgReceivePulse(); each
 *                                         pulse names its timer; the thread adds it to the
 *                                         timer's expiry count and, if the timer's pipe is empty,
 *                                         writes an 8-byte record that makes it readable
 *   timerfd_create() returns the pipe's read end
 * The pulse carries the creating thread's priority (SIGEV_PULSE_PRIO_INHERIT) and the receiving
 * thread runs at it, so a high-priority loop gets its wake-ups at that priority.
 * Reading. Link with -Wl,--wrap=read and read() on a timer returns one 8-byte value, the number
 * of expiries since the last read (timer_getoverrun() included), exactly as Linux: after 105 ms of
 * a 10 ms periodic timer the first read() returns 10. A second read() blocks, or fails with EAGAIN
 * under TFD_NONBLOCK. Re-arming with timerfd_settime() forgets unread expiries, as on Linux.
 * qnx_timerfd_read(fd, buf, n) is the same call for builds that cannot add the wrap. A plain
 * unwrapped read() still works: it returns the expiries counted up to the moment the record was
 * written, and ones that arrive later go into the next record (same total, one wake-up later).
 * Every read() in the program then passes through a check; while no timer exists it is a single
 * atomic load, otherwise a table lookup for descriptor numbers below QNX_TIMERFD_FDMAP (4096).
 * Closing. Linux code calls plain close(). Two ways that frees the timer here:
 *   - link with -Wl,--wrap=close: every close() in the program's own objects goes through
 *     qnx_timerfd.c first, which stops the timer, thread and channel at once (recommended);
 *   - without the wrap, the timer thread notices the closed pipe (EPIPE) at the next expiry and
 *     frees itself. A timer that is closed while disarmed is then only freed by the wrap or by
 *     qnx_timerfd_close(fd).
 * A descriptor number reused by a later open() is never mistaken for a timer (the pipe's inode
 * is checked).
 *
 * Other differences from Linux, stated plainly:
 *   - TFD_TIMER_CANCEL_ON_SET is not supported (EINVAL).
 *   - at most QNX_TIMERFD_MAX (default 1024, -D to change when compiling qnx_timerfd.c) timers
 *     exist at once; the next timerfd_create() fails with EMFILE.
 *   - QNX's struct itimerspec is { it_value, it_interval }, the reverse of Linux. Use designated
 *     initializers (.it_value = ..., .it_interval = ...); a positional {{...}, {...}} initializer
 *     written for Linux swaps the two (shimyard rule PS229).
 * Link nothing extra (everything used is in libc).
 */
#ifndef SHIMYARD_QNX_TIMERFD_H
#define SHIMYARD_QNX_TIMERFD_H
#ifdef __QNX__

#include <fcntl.h>
#include <time.h>
#include <unistd.h>

#define TFD_NONBLOCK O_NONBLOCK
#define TFD_CLOEXEC O_CLOEXEC
#define TFD_TIMER_ABSTIME 1
#define TFD_TIMER_CANCEL_ON_SET 2

#ifdef __cplusplus
extern "C" {
#endif
int timerfd_create(int clockid, int flags);
int timerfd_settime(int fd, int flags, const struct itimerspec *nv, struct itimerspec *ov);
int timerfd_gettime(int fd, struct itimerspec *cur);
int qnx_timerfd_close(int fd);   /* close() that also frees the timer; plain close(fd) if not one */
ssize_t qnx_timerfd_read(int fd, void *buf, size_t n);   /* read() with the summed expiry count */
#ifdef __cplusplus
}
#endif

#endif /* __QNX__ */
#endif /* SHIMYARD_QNX_TIMERFD_H */
