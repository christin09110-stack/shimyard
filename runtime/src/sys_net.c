/* sys_net.c - Linux sockets on io-sock.
 *
 * What differs between the two ABIs and is translated here: sockaddr (Linux: 16-bit family;
 * QNX/BSD: 8-bit length + 8-bit family, AF_INET6 = 10 vs 28), SOCK_NONBLOCK/SOCK_CLOEXEC bits,
 * the SOL_SOCKET level and its option numbers, MSG_* flags, struct msghdr (int vs size_t
 * lengths) and control messages (SCM_RIGHTS). Values, not layouts, are taken from the QNX
 * headers by name. */
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/uio.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include "shimx.h"

#define LX_AF_INET6 10
#define LX_SOCK_NONBLOCK 04000
#define LX_SOCK_CLOEXEC 02000000
#define LX_SOL_SOCKET 1
#define LX_IPPROTO_IPV6 41
#define LX_IPV6_V6ONLY 26

/* sockaddr: Linux <-> QNX. Returns the QNX length. */
static socklen_t sa_l2q(const void *lx, socklen_t len, struct sockaddr_storage *q)
{
	memset(q, 0, sizeof *q);
	if (len < 2) return 0;
	if (len > sizeof *q) len = sizeof *q;
	memcpy(q, lx, len);
	uint16_t fam = *(const uint16_t *)lx;
	struct sockaddr *s = (struct sockaddr *)q;
	s->sa_family = fam == LX_AF_INET6 ? AF_INET6 : fam;
	if (fam == AF_UNIX) {
		/* Linux counts the path without a terminating NUL; BSD wants room for it */
		socklen_t pl = len - 2;
		if (pl > 103) pl = 103;
		((struct sockaddr_un *)q)->sun_path[pl] = 0;
		len = 2 + pl + 1;
	}
	s->sa_len = len;
	return len;
}

static socklen_t sa_q2l(const struct sockaddr *q, socklen_t qlen, void *lx, socklen_t room)
{
	unsigned char tmp[sizeof(struct sockaddr_storage)];
	if (qlen > sizeof tmp) qlen = sizeof tmp;
	memcpy(tmp, q, qlen);
	uint16_t fam = q->sa_family == AF_INET6 ? LX_AF_INET6 : q->sa_family;
	memcpy(tmp, &fam, 2);
	socklen_t out = qlen;
	if (q->sa_family == AF_UNIX) out = 2 + strnlen(((const struct sockaddr_un *)q)->sun_path, qlen > 2 ? qlen - 2 : 0) + 1;
	if (q->sa_family == AF_INET) out = 16;
	if (q->sa_family == AF_INET6) out = 28;
	memcpy(lx, tmp, out < room ? out : room);
	return out;
}

static int msgflags_l2q(long f)
{
	int q = f & (MSG_OOB | MSG_PEEK | MSG_DONTROUTE | MSG_EOR);
	if (f & 0x40) q |= MSG_DONTWAIT;
	if (f & 0x100) q |= MSG_WAITALL;
	if (f & 0x4000) q |= MSG_NOSIGNAL;
	if (f & 0x40000000) q |= MSG_CMSG_CLOEXEC;
	return q;
}
static long msgflags_q2l(int q)
{
	long f = q & (MSG_OOB | MSG_PEEK | MSG_DONTROUTE | MSG_EOR);
	if (q & MSG_TRUNC) f |= 0x20;
	if (q & MSG_CTRUNC) f |= 0x8;
	return f;
}

static int sockflags(int fd, long type)
{
	if (type & LX_SOCK_NONBLOCK) fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
	if (type & LX_SOCK_CLOEXEC) fcntl(fd, F_SETFD, FD_CLOEXEC);
	return fd;
}

/* option level/name: Linux -> QNX. Returns 0 if unknown (the call then succeeds quietly). */
static int sockopt_l2q(int *level, int *name)
{
	if (*level == LX_SOL_SOCKET) {
		static const struct { int l, q; } so[] = {
			{ 1, SO_DEBUG }, { 2, SO_REUSEADDR }, { 3, SO_TYPE }, { 4, SO_ERROR }, { 5, SO_DONTROUTE },
			{ 6, SO_BROADCAST }, { 7, SO_SNDBUF }, { 8, SO_RCVBUF }, { 9, SO_KEEPALIVE },
			{ 10, SO_OOBINLINE }, { 13, SO_LINGER }, { 15, SO_REUSEPORT }, { 18, SO_RCVLOWAT },
			{ 19, SO_SNDLOWAT }, { 20, SO_RCVTIMEO }, { 21, SO_SNDTIMEO }, { 30, SO_ACCEPTCONN },
		};
		*level = SOL_SOCKET;
		for (unsigned i = 0; i < sizeof so / sizeof so[0]; i++) if (so[i].l == *name) { *name = so[i].q; return 1; }
		return 0;
	}
	if (*level == IPPROTO_TCP) return *name == TCP_NODELAY || *name == TCP_MAXSEG || *name == TCP_KEEPIDLE || *name == TCP_KEEPINTVL || *name == TCP_KEEPCNT;
	if (*level == LX_IPPROTO_IPV6) { if (*name == LX_IPV6_V6ONLY) { *name = IPV6_V6ONLY; return 1; } return 0; }
	if (*level == IPPROTO_IP) return *name == IP_TTL || *name == IP_TOS;
	return 0;
}

/* Linux struct msghdr / cmsghdr */
struct lx_msghdr { void *name; uint32_t namelen, pad1; struct iovec *iov; uint64_t iovlen; void *control; uint64_t controllen; int32_t flags, pad2; };
struct lx_cmsghdr { uint64_t len; int32_t level, type; };
#define LX_CMSG_ALIGN(n) (((n) + 7) & ~7UL)

static long do_sendmsg(struct tb *t, int fd, struct lx_msghdr *lm, long flags)
{
	struct sockaddr_storage ss;
	struct msghdr m;
	char ctl[256];
	(void)t;
	memset(&m, 0, sizeof m);
	if (lm->name && lm->namelen) { m.msg_namelen = sa_l2q(lm->name, lm->namelen, &ss); m.msg_name = &ss; }
	m.msg_iov = lm->iov; m.msg_iovlen = lm->iovlen;
	if (lm->control && lm->controllen >= sizeof(struct lx_cmsghdr)) {
		size_t off = 0, qoff = 0;
		while (off + sizeof(struct lx_cmsghdr) <= lm->controllen) {
			struct lx_cmsghdr *lc = (void *)((char *)lm->control + off);
			size_t dl = lc->len - sizeof *lc;
			struct cmsghdr *qc = (void *)(ctl + qoff);
			if (qoff + CMSG_SPACE(dl) > sizeof ctl) return -LX_ENOMEM;
			qc->cmsg_len = CMSG_LEN(dl);
			qc->cmsg_level = lc->level == LX_SOL_SOCKET ? SOL_SOCKET : lc->level;
			qc->cmsg_type = lc->type;
			memcpy(CMSG_DATA(qc), lc + 1, dl);
			qoff += CMSG_SPACE(dl);
			off += LX_CMSG_ALIGN(lc->len);
			if (!lc->len) break;
		}
		m.msg_control = ctl; m.msg_controllen = qoff;
	}
	return R(sendmsg(fd, &m, msgflags_l2q(flags)));
}

static long do_recvmsg(struct tb *t, int fd, struct lx_msghdr *lm, long flags)
{
	struct sockaddr_storage ss;
	struct msghdr m;
	char ctl[256];
	(void)t;
	memset(&m, 0, sizeof m);
	if (lm->name) { m.msg_name = &ss; m.msg_namelen = sizeof ss; }
	m.msg_iov = lm->iov; m.msg_iovlen = lm->iovlen;
	if (lm->control && lm->controllen) { m.msg_control = ctl; m.msg_controllen = sizeof ctl; }
	ssize_t n = recvmsg(fd, &m, msgflags_l2q(flags));
	if (n < 0) return lx_err(errno);
	if (lm->name) lm->namelen = m.msg_namelen ? sa_q2l((struct sockaddr *)&ss, m.msg_namelen, lm->name, lm->namelen) : 0;
	size_t out = 0;
	if (lm->control) {
		for (struct cmsghdr *qc = m.msg_controllen ? CMSG_FIRSTHDR(&m) : NULL; qc; qc = CMSG_NXTHDR(&m, qc)) {
			size_t dl = qc->cmsg_len - CMSG_LEN(0);
			if (out + LX_CMSG_ALIGN(sizeof(struct lx_cmsghdr) + dl) > lm->controllen) { lm->flags |= 0x8; break; }
			struct lx_cmsghdr *lc = (void *)((char *)lm->control + out);
			lc->len = sizeof *lc + dl;
			lc->level = qc->cmsg_level == SOL_SOCKET ? LX_SOL_SOCKET : qc->cmsg_level;
			lc->type = qc->cmsg_type;
			memcpy(lc + 1, CMSG_DATA(qc), dl);
			out += LX_CMSG_ALIGN(lc->len);
		}
		lm->controllen = out;
	}
	lm->flags = msgflags_q2l(m.msg_flags);
	return n;
}

long sys_net(long nr, regs_t *c, struct tb *t)
{
	unsigned long a0 = c->rdi, a1 = c->rsi, a2 = c->rdx, a3 = c->r10, a4 = c->r8, a5 = c->r9;
	struct sockaddr_storage ss;
	socklen_t sl;
	switch (nr) {
	case LX_socket: {
		int dom = a0 == LX_AF_INET6 ? AF_INET6 : (int)a0;
		if (dom != AF_INET && dom != AF_INET6 && dom != AF_UNIX) return -97 /* EAFNOSUPPORT */;
		int fd = socket(dom, a1 & 0xf, a2);
		return fd < 0 ? lx_err(errno) : sockflags(fd, a1);
	}
	case LX_socketpair: {
		int sv[2];
		if (socketpair(a0, a1 & 0xf, a2, sv) < 0) return lx_err(errno);
		sockflags(sv[0], a1); sockflags(sv[1], a1);
		((int *)a3)[0] = sv[0]; ((int *)a3)[1] = sv[1];
		return 0;
	}
	case LX_bind: sl = sa_l2q((void *)a1, a2, &ss); return R(bind(a0, (struct sockaddr *)&ss, sl));
	case LX_connect: sl = sa_l2q((void *)a1, a2, &ss); return R(connect(a0, (struct sockaddr *)&ss, sl));
	case LX_listen: return R(listen(a0, a1));
	case LX_accept: case LX_accept4: {
		sl = sizeof ss;
		int fd = accept(a0, (struct sockaddr *)&ss, &sl);
		if (fd < 0) return lx_err(errno);
		if (a1 && a2) *(uint32_t *)a2 = sa_q2l((struct sockaddr *)&ss, sl, (void *)a1, *(uint32_t *)a2);
		return nr == LX_accept4 ? sockflags(fd, a3) : fd;
	}
	case LX_getsockname: case LX_getpeername: {
		sl = sizeof ss;
		int r = nr == LX_getsockname ? getsockname(a0, (struct sockaddr *)&ss, &sl) : getpeername(a0, (struct sockaddr *)&ss, &sl);
		if (r < 0) return lx_err(errno);
		*(uint32_t *)a2 = sa_q2l((struct sockaddr *)&ss, sl, (void *)a1, *(uint32_t *)a2);
		return 0;
	}
	case LX_setsockopt: {
		int lv = a1, nm = a2;
		if (!sockopt_l2q(&lv, &nm)) return 0;
		return R(setsockopt(a0, lv, nm, (void *)a3, a4));
	}
	case LX_getsockopt: {
		int lv = a1, nm = a2;
		socklen_t l = *(uint32_t *)a4;
		if (lv == LX_SOL_SOCKET && (nm == 39 || nm == 38)) {   /* SO_DOMAIN, SO_PROTOCOL */
			sl = sizeof ss;
			if (getsockname(a0, (struct sockaddr *)&ss, &sl) < 0) return lx_err(errno);
			int v = nm == 39 ? (ss.ss_family == AF_INET6 ? LX_AF_INET6 : ss.ss_family) : 0;
			*(int *)a3 = v; *(uint32_t *)a4 = 4; return 0;
		}
		if (!sockopt_l2q(&lv, &nm)) { if (l >= 4) { *(int *)a3 = 0; *(uint32_t *)a4 = 4; } return 0; }
		int r = getsockopt(a0, lv, nm, (void *)a3, &l);
		if (r < 0) return lx_err(errno);
		if (lv == SOL_SOCKET && nm == SO_ERROR && l >= 4) *(int *)a3 = *(int *)a3 ? (int)-lx_err(*(int *)a3) : 0;
		*(uint32_t *)a4 = l;
		return 0;
	}
	case LX_sendto: {
		if (a4) { sl = sa_l2q((void *)a4, a5, &ss); return R(sendto(a0, (void *)a1, a2, msgflags_l2q(a3), (struct sockaddr *)&ss, sl)); }
		return R(send(a0, (void *)a1, a2, msgflags_l2q(a3)));
	}
	case LX_recvfrom: {
		sl = sizeof ss;
		ssize_t n = recvfrom(a0, (void *)a1, a2, msgflags_l2q(a3), a4 ? (struct sockaddr *)&ss : NULL, a4 ? &sl : NULL);
		if (n < 0) return lx_err(errno);
		if (a4 && a5) *(uint32_t *)a5 = sa_q2l((struct sockaddr *)&ss, sl, (void *)a4, *(uint32_t *)a5);
		return n;
	}
	case LX_sendmsg: return do_sendmsg(t, a0, (void *)a1, a2);
	case LX_recvmsg: return do_recvmsg(t, a0, (void *)a1, a2);
	case LX_shutdown: return R(shutdown(a0, a1));
	}
	return SC_NEXT;
}
