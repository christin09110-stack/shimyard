/* qnx_serial.h: serial-port setup without the Linux termios2 / serial_struct ABI (rules PS124, PS224).
 *
 * Written by portscout. On Linux, arbitrary and high baud rates need termios2 (TCSETS2 + BOTHER)
 * or serial_struct custom divisors, and hardware flow control is the single CRTSCTS flag.
 * On QNX 8.0, speed_t is the baud rate itself (B115200 is 115200), so cfsetispeed() and
 * cfsetospeed() take any rate the devc-ser* driver accepts, and flow control is two c_cflag bits,
 * IHFLOW (input, RTS) and OHFLOW (output, CTS).
 */
#ifndef PORTSCOUT_QNX_SERIAL_H
#define PORTSCOUT_QNX_SERIAL_H
#ifdef __QNX__

#include <errno.h>
#include <termios.h>

#ifndef CRTSCTS
#define CRTSCTS (IHFLOW | OHFLOW)
#endif
/* rates QNX's <termios.h> does not name: the numbers are valid speed_t values on QNX */
#ifndef B230400
#define B230400 230400
#endif
#ifndef B460800
#define B460800 460800
#endif
#ifndef B500000
#define B500000 500000
#endif
#ifndef B921600
#define B921600 921600
#endif
#ifndef B1000000
#define B1000000 1000000
#endif
#ifndef B2000000
#define B2000000 2000000
#endif
#ifndef B3000000
#define B3000000 3000000
#endif
#ifndef B4000000
#define B4000000 4000000
#endif

/* Set any baud rate: replaces ioctl(fd, TCSETS2, &t2) with t2.c_cflag |= BOTHER. */
static inline int qnx_serial_set_speed(int fd, unsigned long baud)
{
    struct termios t;
    if (tcgetattr(fd, &t) == -1)
        return -1;
    if (cfsetispeed(&t, (speed_t)baud) == -1 || cfsetospeed(&t, (speed_t)baud) == -1)
        return -1;
    return tcsetattr(fd, TCSANOW, &t);
}

/* Hardware (RTS/CTS) flow control on or off. */
static inline int qnx_serial_set_rtscts(int fd, int on)
{
    struct termios t;
    if (tcgetattr(fd, &t) == -1)
        return -1;
    if (on)
        t.c_cflag |= IHFLOW | OHFLOW;
    else
        t.c_cflag &= ~(tcflag_t)(IHFLOW | OHFLOW);
    return tcsetattr(fd, TCSANOW, &t);
}

#endif /* __QNX__ */
#endif /* PORTSCOUT_QNX_SERIAL_H */
