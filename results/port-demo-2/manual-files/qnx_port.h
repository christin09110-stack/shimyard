/* qnx_port.h: hand-written additions for the mavlink-router QNX 8.0 port (not from portscout).
 * QNX 8.0 has no bzero() in any SDK header (and none in <strings.h>). */
#ifndef QNX_PORT_H
#define QNX_PORT_H
#ifdef __QNX__
#include <string.h>
#define bzero(p, n) memset((p), 0, (n))
#endif
#endif
