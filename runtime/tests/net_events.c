/* Sockets + epoll/eventfd/timerfd + statx test (Linux program). Prints "net_events: PASS". */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <unistd.h>

static int failures;
#define CHECK(name, cond) do { int _ok = (cond); printf("%-40s %s\n", name, _ok ? "ok" : "FAIL"); if (!_ok) failures++; } while (0)
static int port;

static void *client(void *a)
{
	(void)a;
	int s = socket(AF_INET, SOCK_STREAM, 0);
	struct sockaddr_in sin = { .sin_family = AF_INET, .sin_port = htons(port) };
	inet_pton(AF_INET, "127.0.0.1", &sin.sin_addr);
	if (connect(s, (void *)&sin, sizeof sin) < 0) { perror("connect"); return NULL; }
	write(s, "ping", 4);
	char buf[16] = {0};
	read(s, buf, sizeof buf);
	close(s);
	return strcmp(buf, "PING") == 0 ? (void *)1 : NULL;
}

int main(void)
{
	int ls = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	int one = 1;
	CHECK("setsockopt SO_REUSEADDR", setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) == 0);
	struct sockaddr_in sin = { .sin_family = AF_INET };
	inet_pton(AF_INET, "127.0.0.1", &sin.sin_addr);
	CHECK("bind 127.0.0.1:0", bind(ls, (void *)&sin, sizeof sin) == 0);
	socklen_t sl = sizeof sin;
	getsockname(ls, (void *)&sin, &sl);
	port = ntohs(sin.sin_port);
	CHECK("getsockname gives a port", sin.sin_family == AF_INET && port > 0 && sl == sizeof sin);
	listen(ls, 8);

	int ep = epoll_create1(EPOLL_CLOEXEC);
	int efd = eventfd(0, EFD_NONBLOCK);
	int tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK);
	struct epoll_event ev = { .events = EPOLLIN, .data.u64 = 0x1111 };
	epoll_ctl(ep, EPOLL_CTL_ADD, ls, &ev);
	ev.data.u64 = 0x2222; epoll_ctl(ep, EPOLL_CTL_ADD, efd, &ev);
	ev.data.u64 = 0x3333; epoll_ctl(ep, EPOLL_CTL_ADD, tfd, &ev);

	struct itimerspec its = { .it_value = { 0, 50 * 1000000 } };
	timerfd_settime(tfd, 0, &its, NULL);
	struct epoll_event out[4];
	int n = epoll_wait(ep, out, 4, 2000);
	uint64_t cnt = 0;
	CHECK("timerfd fires through epoll", n == 1 && out[0].data.u64 == 0x3333 && read(tfd, &cnt, 8) == 8 && cnt == 1);

	eventfd_write(efd, 5);
	n = epoll_wait(ep, out, 4, 2000);
	eventfd_t v = 0;
	CHECK("eventfd through epoll", n == 1 && out[0].data.u64 == 0x2222 && eventfd_read(efd, &v) == 0 && v == 5);

	pthread_t th; pthread_create(&th, NULL, client, NULL);
	n = epoll_wait(ep, out, 4, 5000);
	CHECK("listening socket ready in epoll", n == 1 && out[0].data.u64 == 0x1111);
	struct sockaddr_in peer; sl = sizeof peer;
	int cs = accept4(ls, (void *)&peer, &sl, SOCK_CLOEXEC);
	CHECK("accept4 + peer address", cs >= 0 && peer.sin_family == AF_INET && peer.sin_addr.s_addr == htonl(0x7f000001));
	setsockopt(cs, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
	char buf[16] = {0};
	struct pollfd pf = { .fd = cs, .events = POLLIN };
	poll(&pf, 1, 5000);
	ssize_t r = recv(cs, buf, sizeof buf, 0);
	for (int i = 0; i < r; i++) buf[i] -= 32;
	send(cs, buf, r, MSG_NOSIGNAL);
	void *res; pthread_join(th, &res);
	CHECK("TCP echo round trip", r == 4 && res == (void *)1);
	close(cs);

	int sv[2];
	socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
	struct msghdr m = {0}; struct iovec io = { "x", 1 };
	char cbuf[CMSG_SPACE(sizeof(int))] = {0};
	m.msg_iov = &io; m.msg_iovlen = 1; m.msg_control = cbuf; m.msg_controllen = sizeof cbuf;
	struct cmsghdr *cm = CMSG_FIRSTHDR(&m);
	cm->cmsg_level = SOL_SOCKET; cm->cmsg_type = SCM_RIGHTS; cm->cmsg_len = CMSG_LEN(sizeof(int));
	memcpy(CMSG_DATA(cm), &efd, sizeof(int));
	sendmsg(sv[0], &m, 0);
	char c2; struct iovec io2 = { &c2, 1 }; char cbuf2[CMSG_SPACE(sizeof(int))];
	struct msghdr m2 = { .msg_iov = &io2, .msg_iovlen = 1, .msg_control = cbuf2, .msg_controllen = sizeof cbuf2 };
	ssize_t got = recvmsg(sv[1], &m2, 0);
	struct cmsghdr *cm2 = CMSG_FIRSTHDR(&m2);
	CHECK("AF_UNIX socketpair + SCM_RIGHTS", got == 1 && cm2 && cm2->cmsg_type == SCM_RIGHTS);

	fd_set rs; FD_ZERO(&rs); FD_SET(sv[1], &rs);
	struct timeval tv = { 0, 100000 };
	write(sv[0], "y", 1);
	CHECK("select on a socketpair", select(sv[1] + 1, &rs, NULL, NULL, &tv) == 1 && FD_ISSET(sv[1], &rs));

	struct statx sx;
	CHECK("statx", statx(AT_FDCWD, "/proc/self/exe", 0, STATX_BASIC_STATS, &sx) == 0 || statx(AT_FDCWD, ".", 0, STATX_BASIC_STATS, &sx) == 0);
	printf("net_events: %s\n", failures ? "FAIL" : "PASS");
	return failures != 0;
}
