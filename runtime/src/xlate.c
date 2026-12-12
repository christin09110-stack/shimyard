/* xlate.c - Linux <-> QNX numbers, flags, structures and paths. */
#include <time.h>
#include <sys/wait.h>
#include <sys/resource.h>
#include "shimx.h"

long lx_err(int e)
{
	switch (e) {
	case ENOSYS: return -LX_ENOSYS;
	case ENOTEMPTY: return -LX_ENOTEMPTY;
	case ELOOP: return -LX_ELOOP;
	case ENAMETOOLONG: return -LX_ENAMETOOLONG;
	case EOVERFLOW: return -LX_EOVERFLOW;
	case EDEADLK: return -LX_EDEADLK;
	case ENOLCK: return -LX_ENOLCK;
	case EILSEQ: return -LX_EILSEQ;
	case ENOTSUP: return -LX_EOPNOTSUPP;
	case ENOTSOCK: return -LX_ENOTSOCK;
	case EADDRINUSE: return -LX_EADDRINUSE;
	case ECONNREFUSED: return -LX_ECONNREFUSED;
	case ETIMEDOUT: return -LX_ETIMEDOUT;
	case EALREADY: return -LX_EALREADY;
	case EINPROGRESS: return -LX_EINPROGRESS;
	case ENODATA: return -LX_ENODATA;
	case EAFNOSUPPORT: return -97;
	case ECONNRESET: return -104;
	case ENOTCONN: return -107;
	case EISCONN: return -106;
	case ENETUNREACH: return -101;
	case EHOSTUNREACH: return -113;
	case EPROTONOSUPPORT: return -93;
	case EADDRNOTAVAIL: return -99;
	case EMSGSIZE: return -90;
	case ECONNABORTED: return -103;
	case ENOBUFS: return -105;
	case EPROTOTYPE: return -91;
	case ENOPROTOOPT: return -92;
	case EDESTADDRREQ: return -89;
	case ENETDOWN: return -100;
	case ESHUTDOWN: return -108;
	case EHOSTDOWN: return -112;
	case ESTALE: return -116;
	case ECANCELED: return -125;
	case EOWNERDEAD: return -130;
	case ENOTRECOVERABLE: return -131;
	case ENOMSG: return -42;
	case EIDRM: return -43;
	case EPROTO: return -71;
	case EBADMSG: return -74;
	case ETIME: return -62;
	case EOPNOTSUPP: return -LX_EOPNOTSUPP;
	}
	if (e > 0 && e <= 34) return -e;      /* classic numbers agree */
	return -LX_EINVAL;
}

/* Linux signal number <-> QNX signal number */
static const int sig_tab[32] = {
	0, SIGHUP, SIGINT, SIGQUIT, SIGILL, SIGTRAP, SIGABRT, SIGBUS, SIGFPE, SIGKILL,
	SIGUSR1, SIGSEGV, SIGUSR2, SIGPIPE, SIGALRM, SIGTERM, 0 /*STKFLT*/, SIGCHLD, SIGCONT,
	SIGSTOP, SIGTSTP, SIGTTIN, SIGTTOU, SIGURG, SIGXCPU, SIGXFSZ, SIGVTALRM, SIGPROF,
	SIGWINCH, SIGIO, SIGPWR, SIGSYS,
};
/* Linux real-time signals 34..64 map onto QNX's SIGRTMIN.. (QNX has 16; 57-64 belong to libc) */
int sig_l2q(int lx)
{
	if (lx > 0 && lx < 32) return sig_tab[lx];
	/* Linux 32, 33 (used by glibc: timers/cancellation, setxid) and 34.. map onto QNX's SIGRTMIN..SIGRTMAX-1;
	 * SIGRTMAX is the runtime's kick */
	if (lx >= 32 && lx < 32 + (SIGRTMAX - SIGRTMIN)) return SIGRTMIN + (lx - 32);
	return 0;
}
int sig_q2l(int q)
{
	for (int i = 1; i < 32; i++) if (sig_tab[i] == q) return i;
	if (q >= SIGRTMIN && q < SIGRTMAX) return 32 + (q - SIGRTMIN);
	return q;
}
int wstatus_q2l(int st)
{
	/* QNX and Linux share the classic wait-status encoding; only the signal numbers differ */
	if (WIFSIGNALED(st)) return (st & ~0x7f) | sig_q2l(WTERMSIG(st));
	if (WIFSTOPPED(st)) return (sig_q2l(WSTOPSIG(st)) << 8) | 0x7f;
	return st;
}

int oflags_l2q(long f)
{
	int q = f & LX_O_ACCMODE;
	if (f & LX_O_CREAT) q |= O_CREAT;
	if (f & LX_O_EXCL) q |= O_EXCL;
	if (f & LX_O_NOCTTY) q |= O_NOCTTY;
	if (f & LX_O_TRUNC) q |= O_TRUNC;
	if (f & LX_O_APPEND) q |= O_APPEND;
	if (f & LX_O_NONBLOCK) q |= O_NONBLOCK;
	if ((f & LX_O_SYNC) == LX_O_SYNC) q |= O_SYNC; else if (f & LX_O_DSYNC) q |= O_DSYNC;
	if (f & LX_O_DIRECTORY) q |= O_DIRECTORY;
	if (f & LX_O_NOFOLLOW) q |= O_NOFOLLOW;
	if (f & LX_O_CLOEXEC) q |= O_CLOEXEC;
	return q;
}
long oflags_q2l(int q)
{
	long f = q & O_ACCMODE;
	if (q & O_APPEND) f |= LX_O_APPEND;
	if (q & O_NONBLOCK) f |= LX_O_NONBLOCK;
	if (q & O_DSYNC) f |= LX_O_DSYNC;
	if (q & O_SYNC) f |= LX_O_SYNC;
	return f | LX_O_LARGEFILE;
}
int prot_l2q(long p)
{
	int q = 0;
	if (p & LX_PROT_READ) q |= PROT_READ;
	if (p & LX_PROT_WRITE) q |= PROT_WRITE;
	if (p & LX_PROT_EXEC) q |= PROT_EXEC;
	return q;
}
int dirfd_l2q(long fd) { return (int)fd == LX_AT_FDCWD ? AT_FDCWD : (int)fd; }

/* guest path -> host path */
/* Guest path -> host path. With a root (-r), absolute paths live under it and every symlink met on
 * the way is resolved inside the root too, as a chroot would: "/bin/sh -> /bin/busybox" must not
 * land on the host's /bin/busybox. /dev and /proc stay the host's; /dev/shm is QNX's /dev/shmem. */
static const char *passthrough(const char *p, char *buf)
{
	if (!strncmp(p, "/dev/shm", 8) && (p[8] == 0 || p[8] == '/')) { snprintf(buf, 1024, "/dev/shmem%s", p + 8); return buf; }
	if (!strncmp(p, "/dev", 4) && (p[4] == 0 || p[4] == '/')) return p;
	if (!strncmp(p, "/proc", 5) && (p[5] == 0 || p[5] == '/')) return p;
	return NULL;
}

static const char *resolve(const char *p, char *buf, int follow_last)
{
	char work[1024], rest[1024];
	size_t rl = strlen(g_root);
	snprintf(work, sizeof work, "%s", p);
	int links = 0;
restart:
	snprintf(buf, 1024, "%s", g_root);
	size_t len = rl;
	const char *c = work;
	while (*c) {
		while (*c == '/') c++;
		if (!*c) break;
		const char *e = strchr(c, '/');
		size_t n = e ? (size_t)(e - c) : strlen(c);
		int last = !e || !e[strspn(e, "/")];
		if (n == 1 && c[0] == '.') { c += n; continue; }
		if (n == 2 && c[0] == '.' && c[1] == '.') {
			while (len > rl && buf[len - 1] != '/') len--;
			if (len > rl) len--;
			buf[len] = 0;
			c += n;
			continue;
		}
		if (len + 1 + n >= 1024) return p;
		buf[len++] = '/'; memcpy(buf + len, c, n); len += n; buf[len] = 0;
		c += n;
		if (last && !follow_last) break;
		struct stat st;
		if (lstat(buf, &st) < 0 || !S_ISLNK(st.st_mode)) continue;
		char tgt[1024];
		ssize_t tl = readlink(buf, tgt, sizeof tgt - 1);
		if (tl < 0 || ++links > 40) continue;
		tgt[tl] = 0;
		snprintf(rest, sizeof rest, "%s", c);
		if (tgt[0] == '/') {
			snprintf(work, sizeof work, "%s%s", tgt, rest);
		} else {
			while (len > rl && buf[len - 1] != '/') len--;   /* drop the link's own name */
			buf[len] = 0;
			snprintf(work, sizeof work, "%s/%s%s", buf + rl, tgt, rest);
		}
		const char *pt = passthrough(work, rest);
		if (pt) { snprintf(buf, 1024, "%s", pt); return buf; }
		goto restart;
	}
	if (len == rl) { buf[len++] = '/'; buf[len] = 0; }
	return buf;
}

const char *gp(const char *p, char *buf)
{
	if (!p) return p;
	const char *pt = passthrough(p, buf);
	if (pt) return pt;
	if (p[0] == '/' && g_root[0]) return resolve(p, buf, 1);
	return p;
}

/* the same, without following a symlink in the last component (lstat, readlink, unlink, ...) */
const char *gpl(const char *p, char *buf)
{
	if (!p) return p;
	const char *pt = passthrough(p, buf);
	if (pt) return pt;
	if (p[0] == '/' && g_root[0]) return resolve(p, buf, 0);
	return p;
}

void stat_q2l(const struct stat *s, struct lx_stat *l)
{
	memset(l, 0, sizeof *l);
	l->st_dev = s->st_dev; l->st_ino = s->st_ino; l->st_nlink = s->st_nlink;
	l->st_mode = s->st_mode; l->st_uid = s->st_uid; l->st_gid = s->st_gid;
	l->st_rdev = s->st_rdev; l->st_size = s->st_size; l->st_blksize = s->st_blksize;
	l->st_blocks = (int64_t)s->st_nblocks * s->st_blocksize / 512;
	l->st_atime_ = s->st_atim.tv_sec; l->st_atime_nsec = s->st_atim.tv_nsec;
	l->st_mtime_ = s->st_mtim.tv_sec; l->st_mtime_nsec = s->st_mtim.tv_nsec;
	l->st_ctime_ = s->st_ctim.tv_sec; l->st_ctime_nsec = s->st_ctim.tv_nsec;
}

clockid_t clk_l2q(long c)
{
	switch (c) {
	case 0: case 5: return CLOCK_REALTIME;
	case 2: return CLOCK_PROCESS_CPUTIME_ID;
	case 3: return CLOCK_THREAD_CPUTIME_ID;
	default: return CLOCK_MONOTONIC;
	}
}

int rlim_l2q(long r)
{
	static const int t[] = { RLIMIT_CPU, RLIMIT_FSIZE, RLIMIT_DATA, RLIMIT_STACK, RLIMIT_CORE,
		RLIMIT_AS /*RSS*/, RLIMIT_NPROC, RLIMIT_NOFILE, RLIMIT_MEMLOCK, RLIMIT_AS };
	return (r >= 0 && r < 10) ? t[r] : -1;
}

