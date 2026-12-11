/* qnx_timerfd.h: Linux timerfd for QNX 8.0, built on a kernel timer that delivers pulses.
 *
 * Written by portscout (rule PS104). QNX has no timerfd. This keeps the Linux calling code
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
 *                                         pulse names its timer, and the thread writes 8 bytes
 *                                         to that timer's pipe
 *   timerfd_create() returns the pipe's read end
 * The pulse carries the creating thread's priority (SIGEV_PULSE_PRIO_INHERIT) and the receiving
 * thread runs at it, so a high-priority loop gets its wake-ups at that priority.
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
 *   - read() returns one 8-byte record with value 1 per expiry, instead of one record with the
 *     summed count; a loop that reads once per wake-up sees the rest on its next poll(), so the
 *     total is the same. TFD_NONBLOCK makes read() return EAGAIN when nothing is pending.
 *   - TFD_TIMER_CANCEL_ON_SET is not supported (EINVAL).
 *   - at most QNX_TIMERFD_MAX (default 1024, -D to change when compiling qnx_timerfd.c) timers
 *     exist at once; the next timerfd_create() fails with EMFILE.
 *   - QNX's struct itimerspec is { it_value, it_interval }, the reverse of Linux. Use designated
 *     initializers (.it_value = ..., .it_interval = ...); a positional {{...}, {...}} initializer
 *     written for Linux swaps the two (portscout rule PS229).
 * Link nothing extra (everything used is in libc).
 */
#ifndef PORTSCOUT_QNX_TIMERFD_H
#define PORTSCOUT_QNX_TIMERFD_H
#ifdef __QNX__

#include <fcntl.h>
#include <time.h>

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
#ifdef __cplusplus
}
#endif

#endif /* __QNX__ */
#endif /* PORTSCOUT_QNX_TIMERFD_H */
