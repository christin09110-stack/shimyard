/* sys_fs.c - files, directories, descriptors, terminals, poll. */
#include <dirent.h>
#include <poll.h>
#include <termios.h>
#include <sys/uio.h>
#include <sys/ioctl.h>
#include <sys/file.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <time.h>
#include "shimx.h"

/* Directory streams: QNX hands out entries through readdir() on a DIR, so each guest
 * directory fd gets a DIR over a dup of it, kept until the guest closes the fd. */
static DIR *g_dirs[1024];
static long pipe_sz[1024];
static unsigned char lease[1024];
static void dir_forget(int fd) { if (fd >= 0 && fd < 1024 && g_dirs[fd]) { closedir(g_dirs[fd]); g_dirs[fd] = NULL; } }

static long sys_getdents64(int fd, char *buf, size_t len)
{
	if (fd < 0 || fd >= 1024) return -LX_EBADF;
	if (!g_dirs[fd]) {
		int d = dup(fd);
		if (d < 0) return lx_err(errno);
		g_dirs[fd] = fdopendir(d);
		if (!g_dirs[fd]) { int e = errno; close(d); return e == ENOTDIR ? -LX_ENOTDIR : lx_err(e); }
	}
	DIR *dir = g_dirs[fd];
	size_t out = 0;
	for (;;) {
		long pos = telldir(dir);
		errno = 0;
		struct dirent *d = readdir(dir);
		if (!d) { if (errno && !out) return lx_err(errno); break; }
		size_t nl = strlen(d->d_name);
		size_t rl = (sizeof(struct lx_dirent64) + nl + 1 + 7) & ~7UL;
		if (out + rl > len) { seekdir(dir, pos); if (!out) return -LX_EINVAL; break; }
		struct lx_dirent64 *l = (void *)(buf + out);
		l->d_ino = d->d_ino ? d->d_ino : 1; l->d_off = out + rl; l->d_reclen = rl; l->d_type = 0;
		memcpy(l->d_name, d->d_name, nl + 1);
		out += rl;
	}
	return out;
}

static long sys_ioctl(int fd, unsigned long req, unsigned long arg)
{
	switch (req) {
	case LX_TIOCGWINSZ: {
		struct winsize ws;
		if (ioctl(fd, TIOCGWINSZ, &ws) < 0) return lx_err(errno == EINVAL ? ENOTTY : errno);
		memcpy((void *)arg, &ws, sizeof ws);
		return 0;
	}
	case LX_TCGETS: {
		struct termios t;
		if (tcgetattr(fd, &t) < 0) return -LX_ENOTTY;
		struct lx_termios *l = (void *)arg; memset(l, 0, sizeof *l);
		l->c_iflag = 0x500;       /* ICRNL|IXON */
		l->c_oflag = 0x5;         /* OPOST|ONLCR */
		l->c_cflag = 0xbf;        /* B38400|CS8|CREAD */
		l->c_lflag = (t.c_lflag & ICANON ? 0x2 : 0) | (t.c_lflag & ECHO ? 0x8 : 0) | (t.c_lflag & ISIG ? 0x1 : 0);
		l->c_cc[0] = 3; l->c_cc[1] = 28; l->c_cc[2] = 127; l->c_cc[3] = 21; l->c_cc[4] = 4; l->c_cc[6] = 1;
		return 0;
	}
	case LX_TCSETS: case LX_TCSETSW: case LX_TCSETSF:
		return isatty(fd) ? 0 : -LX_ENOTTY;
	case LX_TIOCGPGRP: { pid_t p = tcgetpgrp(fd); if (p < 0) return lx_err(errno); *(int *)arg = p; return 0; }
	case LX_TIOCSPGRP: return R(tcsetpgrp(fd, *(int *)arg));
	case 0x5452 /* FIOASYNC */: return 0;   /* SIGIO on I/O: not provided; nginx and others only use it as a hint */
	case 0x5451 /* FIOCLEX */: return R(fcntl(fd, F_SETFD, FD_CLOEXEC));
	case 0x5450 /* FIONCLEX */: return R(fcntl(fd, F_SETFD, 0));
	case 0x541B /* FIONREAD */: { int n = 0; if (ioctl(fd, FIONREAD, &n) < 0) return lx_err(errno); *(int *)arg = n; return 0; }
	case LX_FIONBIO: { int fl = fcntl(fd, F_GETFL); if (fl < 0) return lx_err(errno); return R(fcntl(fd, F_SETFL, *(int *)arg ? fl | O_NONBLOCK : fl & ~O_NONBLOCK)); }
	}
	return -LX_ENOTTY;
}

static long sys_readlink(int dfd, const char *path, char *buf, size_t sz)
{
	char pb[1024];
	if (!strcmp(path, "/proc/self/exe")) {
		size_t n = strlen(g_exe); if (n > sz) n = sz; memcpy(buf, g_exe, n); return n;
	}
	return R(readlinkat(dfd, gpl(path, pb), buf, sz));
}

static long sys_fstatat(int dfd, const char *path, struct lx_stat *ls, long flags)
{
	struct stat st; char pb[1024]; int r;
	if ((flags & LX_AT_EMPTY_PATH) && (!path || !*path)) r = fstat(dfd, &st);
	else r = fstatat(dfd, (flags & LX_AT_SYMLINK_NOFOLLOW) ? gpl(path, pb) : gp(path, pb), &st, (flags & LX_AT_SYMLINK_NOFOLLOW) ? AT_SYMLINK_NOFOLLOW : 0);
	if (r < 0) return lx_err(errno);
	stat_q2l(&st, ls);
	return 0;
}

/* poll with Linux event bits; descriptors watched by an epoll set are re-armed afterwards */
static long do_poll(struct pollfd *p, unsigned long n, int ms)
{
	if (!n) {   /* a pure sleep (glibc's pause() is ppoll(NULL, 0, NULL)): wait for a signal or the timeout */
		if (ms == 0) return 0;
		struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
		int r = ms < 0 ? pause() : nanosleep(&ts, NULL);
		return r < 0 ? lx_err(errno) : 0;
	}
	for (unsigned long i = 0; i < n; i++) {
		short e = p[i].events, q = 0;
		if (e & 1) q |= POLLIN; if (e & 2) q |= POLLPRI; if (e & 4) q |= POLLOUT;
		if (e & 0x40) q |= POLLRDNORM; if (e & 0x100) q |= POLLWRNORM;
		p[i].events = q;
	}
	int r = poll(p, n, ms);
	int e = errno;
	for (unsigned long i = 0; i < n; i++) {
		short q = p[i].revents, l = 0, ev = p[i].events;
		if (q & (POLLIN | POLLRDNORM)) l |= 1; if (q & POLLPRI) l |= 2; if (q & POLLOUT) l |= 4;
		if (q & POLLERR) l |= 8; if (q & POLLHUP) l |= 0x10; if (q & POLLNVAL) l |= 0x20;
		if ((q & POLLRDNORM) && (ev & POLLRDNORM)) l |= 0x40;
		p[i].revents = l;
		p[i].events = ((ev & POLLIN) ? 1 : 0) | ((ev & POLLPRI) ? 2 : 0) | ((ev & POLLOUT) ? 4 : 0);
		if (p[i].fd >= 0) ev_rearm(p[i].fd);
	}
	errno = e;
	return R(r);
}

static long do_select(int nfds, uint64_t *rd, uint64_t *wr, uint64_t *ex, int ms)
{
	if (nfds < 0 || nfds > 1024) return -LX_EINVAL;
	struct pollfd pf[nfds > 0 ? nfds : 1];
	int n = 0;
	for (int fd = 0; fd < nfds; fd++) {
		uint64_t bit = 1ULL << (fd & 63);
		short ev = 0;
		if (rd && (rd[fd / 64] & bit)) ev |= 1;
		if (wr && (wr[fd / 64] & bit)) ev |= 4;
		if (ex && (ex[fd / 64] & bit)) ev |= 2;
		if (ev) { pf[n].fd = fd; pf[n].events = ev; pf[n].revents = 0; n++; }
	}
	long r = do_poll(pf, n, ms);
	if (r < 0) return r;
	size_t words = (nfds + 63) / 64;
	if (rd) memset(rd, 0, words * 8);
	if (wr) memset(wr, 0, words * 8);
	if (ex) memset(ex, 0, words * 8);
	long cnt = 0;
	for (int i = 0; i < n; i++) {
		int fd = pf[i].fd; uint64_t bit = 1ULL << (fd & 63);
		if (pf[i].revents & 0x20) return -LX_EBADF;
		if (rd && (pf[i].revents & (1 | 0x10 | 8)) && (pf[i].events & 1)) { rd[fd / 64] |= bit; cnt++; }
		if (wr && (pf[i].revents & (4 | 8)) && (pf[i].events & 4)) { wr[fd / 64] |= bit; cnt++; }
		if (ex && (pf[i].revents & 2) && (pf[i].events & 2)) { ex[fd / 64] |= bit; cnt++; }
	}
	return cnt;
}

/* struct statx from fstatat */
static long do_statx(int dfd, const char *path, long flags, unsigned char *sx)
{
	struct stat st; char pb[1024]; int r;
	if ((flags & LX_AT_EMPTY_PATH) && (!path || !*path)) r = fstat(dfd, &st);
	else r = fstatat(dfd, (flags & LX_AT_SYMLINK_NOFOLLOW) ? gpl(path, pb) : gp(path, pb), &st, (flags & LX_AT_SYMLINK_NOFOLLOW) ? AT_SYMLINK_NOFOLLOW : 0);
	if (r < 0) return lx_err(errno);
	memset(sx, 0, 256);
	uint32_t u32; uint64_t u64; uint16_t u16;
#define PUT(off, v, T) do { T _v = (T)(v); memcpy(sx + (off), &_v, sizeof _v); } while (0)
	PUT(0, 0x7ff, uint32_t);                       /* STATX_BASIC_STATS */
	PUT(4, st.st_blksize, uint32_t);
	PUT(16, st.st_nlink, uint32_t); PUT(20, st.st_uid, uint32_t); PUT(24, st.st_gid, uint32_t);
	PUT(28, st.st_mode, uint16_t);
	PUT(32, st.st_ino, uint64_t); PUT(40, st.st_size, uint64_t);
	PUT(48, (uint64_t)st.st_nblocks * st.st_blocksize / 512, uint64_t);
	PUT(64, st.st_atim.tv_sec, int64_t); PUT(72, st.st_atim.tv_nsec, uint32_t);
	PUT(96, st.st_ctim.tv_sec, int64_t); PUT(104, st.st_ctim.tv_nsec, uint32_t);
	PUT(112, st.st_mtim.tv_sec, int64_t); PUT(120, st.st_mtim.tv_nsec, uint32_t);
	PUT(128, major(st.st_rdev), uint32_t); PUT(132, minor(st.st_rdev), uint32_t);
	PUT(136, major(st.st_dev), uint32_t); PUT(140, minor(st.st_dev), uint32_t);
#undef PUT
	(void)u32; (void)u64; (void)u16;
	return 0;
}

/* open/openat. QNX's *at() calls want a directory descriptor opened with O_DIRECTORY, and it has no
 * O_PATH: an O_PATH open (a handle for *at() and fstat) becomes a read-only open, with O_DIRECTORY
 * added when the target is a directory. */
static long do_openat(int dfd, const char *path, long lflags, long mode)
{
	char pb[1024];
	int nofollow = (lflags & LX_O_NOFOLLOW) != 0;
	const char *hp = nofollow ? gpl(path, pb) : gp(path, pb);
	int q = oflags_l2q(lflags);
	if (lflags & LX_O_PATH) {
		struct stat st;
		q = O_RDONLY | (q & (O_CLOEXEC | O_NOFOLLOW));
		if (fstatat(dfd, hp, &st, nofollow ? AT_SYMLINK_NOFOLLOW : 0) == 0 && S_ISDIR(st.st_mode)) q |= O_DIRECTORY;
	}
	int fd = openat(dfd, hp, q, (mode_t)mode);
	if (fd < 0 && errno == EACCES && (lflags & LX_O_PATH)) fd = openat(dfd, hp, q | O_DIRECTORY, 0);
	return fd < 0 ? lx_err(errno) : fd;
}

/* sendfile: copy through a buffer (QNX has no sendfile); honours the offset pointer like Linux */
static long do_sendfile(int out, int in, int64_t *offp, size_t count)
{
	char buf[16 << 10];   /* the runtime runs on 64 KiB stacks */
	size_t done = 0;
	off_t off = offp ? *offp : 0;
	while (done < count) {
		size_t want = count - done < sizeof buf ? count - done : sizeof buf;
		ssize_t n = offp ? pread(in, buf, want, off) : read(in, buf, want);
		if (n < 0) { if (done) break; return lx_err(errno); }
		if (n == 0) break;
		ssize_t w = 0;
		while (w < n) {
			ssize_t k = write(out, buf + w, n - w);
			if (k < 0) {
				if (!offp && w < n) lseek(in, w - n, SEEK_CUR);   /* give back what was not sent */
				if (done + w) { done += w; goto out; }
				return lx_err(errno);
			}
			w += k;
		}
		done += n; off += n;
		if ((size_t)n < want) break;
	}
out:
	if (offp) *offp += done;
	return done;
}

long sys_fs(long nr, regs_t *c, struct tb *t)
{
	unsigned long a0 = c->rdi, a1 = c->rsi, a2 = c->rdx, a3 = c->r10, a4 = c->r8, a5 = c->r9;
	char pb[1024], pb2[1024];
	(void)a3; (void)a4; (void)a5; (void)pb2; (void)t;
	switch (nr) {
	case LX_read: return ev_read(a0, (void *)a1, a2);
	case LX_write: return ev_write(a0, (void *)a1, a2);
	case LX_readv: return R(readv(a0, (void *)a1, a2));
	case 295 /* preadv */: case 327 /* preadv2 */: case 296 /* pwritev */: case 328 /* pwritev2 */: {
		int wr = nr == 296 || nr == 328;
		long off = (long)a3;
		if ((int)a2 < 0 || a2 > 1024) return -LX_EINVAL;
		if ((nr == 327 || nr == 328) && (a5 & ~0x1fUL)) return -LX_EOPNOTSUPP;
		if ((nr == 327 || nr == 328) && off == -1) return wr ? R(writev(a0, (void *)a1, a2)) : R(readv(a0, (void *)a1, a2));
		if (off < 0) return -LX_EINVAL;
		struct iovec *iov = (void *)a1;
		long done = 0;
		for (unsigned long i = 0; i < a2; i++) {
			if ((long)iov[i].iov_len < 0) return -LX_EINVAL;
			if (!iov[i].iov_len) continue;
			ssize_t n = wr ? pwrite(a0, iov[i].iov_base, iov[i].iov_len, off + done) : pread(a0, iov[i].iov_base, iov[i].iov_len, off + done);
			if (n < 0) return done ? done : lx_err(errno);
			done += n;
			if ((size_t)n < iov[i].iov_len) break;
		}
		return done;
	}
	case 133 /* mknod */: case 259 /* mknodat */: {
		int dfd = nr == 133 ? AT_FDCWD : dirfd_l2q(a0);
		const char *p = (const char *)(nr == 133 ? a0 : a1);
		unsigned mode = nr == 133 ? a1 : a2;
		const char *hp = gpl(p, pb);
		switch (mode & 0170000) {
		case 0010000: return R(mkfifoat(dfd, hp, mode & 07777));
		case 0: case 0100000: { int fd = openat(dfd, hp, O_CREAT | O_EXCL | O_WRONLY, mode & 07777); if (fd < 0) return lx_err(errno); close(fd); return 0; }
		case 0140000: return -LX_EOPNOTSUPP;
		case 0020000: case 0060000: return id_view(geteuid()) == 0 ? -LX_EPERM : -LX_EPERM;   /* device nodes: refused, as in a container */
		}
		return -LX_EINVAL;
	}
	case LX_writev: return R(writev(a0, (void *)a1, a2));
	case LX_pread64: return R(pread(a0, (void *)a1, a2, a3));
	case LX_pwrite64: return R(pwrite(a0, (void *)a1, a2, a3));
	case LX_open: { int v = vfile_open((char *)a0); if (v > -10000) return v < 0 ? lx_err(-v) : v; }
		return do_openat(AT_FDCWD, (char *)a0, a1, a2);
	case LX_creat: return R(open(gp((char *)a0, pb), O_CREAT | O_WRONLY | O_TRUNC, (mode_t)a1));
	case LX_openat: { int v = vfile_open((char *)a1); if (v > -10000) return v < 0 ? lx_err(-v) : v; }
		return do_openat(dirfd_l2q(a0), (char *)a1, a2, a3);
	case LX_close: dir_forget(a0); return ev_close(a0);
	case LX_lseek: if (a0 < 1024 && g_dirs[a0] && a1 == 0 && a2 == 0) { rewinddir(g_dirs[a0]); return 0; } return R(lseek(a0, a1, a2));
	case LX_stat: return sys_fstatat(AT_FDCWD, (char *)a0, (void *)a1, 0);
	case LX_lstat: return sys_fstatat(AT_FDCWD, (char *)a0, (void *)a1, LX_AT_SYMLINK_NOFOLLOW);
	case LX_fstat: return sys_fstatat(a0, "", (void *)a1, LX_AT_EMPTY_PATH);
	case LX_newfstatat: return sys_fstatat(dirfd_l2q(a0), (char *)a1, (void *)a2, a3);
		case LX_access: return R(access(gp((char *)a0, pb), a1));
	case LX_faccessat: case LX_faccessat2: return R(faccessat(dirfd_l2q(a0), gp((char *)a1, pb), a2, 0));
	case LX_poll: return do_poll((void *)a0, a1, (int)a2);
	case LX_ppoll: {
		int ms = -1;
		if (a2) { struct timespec *ts = (void *)a2; ms = ts->tv_sec * 1000 + (ts->tv_nsec + 999999) / 1000000; }
		return do_poll((void *)a0, a1, ms);
	}
	case LX_select: case LX_pselect6: {
		int ms = -1;
		if (a4 && nr == LX_select) { long *tv = (long *)a4; ms = tv[0] * 1000 + (tv[1] + 999) / 1000; }
		if (a4 && nr == LX_pselect6) { struct timespec *ts = (void *)a4; ms = ts->tv_sec * 1000 + (ts->tv_nsec + 999999) / 1000000; }
		return do_select(a0, (uint64_t *)a1, (uint64_t *)a2, (uint64_t *)a3, ms);
	}
	case LX_statx: return do_statx(dirfd_l2q(a0), (char *)a1, a2, (void *)a4);
	case LX_close_range: {
		unsigned long hi = a1 > 4096 ? 4096 : a1;
		for (unsigned long fd = a0; fd <= hi; fd++) {
			if (a2 & 4 /* CLOSE_RANGE_CLOEXEC */) fcntl(fd, F_SETFD, FD_CLOEXEC);
			else { dir_forget(fd); ev_close(fd); }
		}
		return 0;
	}
	case LX_renameat2:
		if (a4 & ~1UL) return -LX_EINVAL;             /* RENAME_EXCHANGE / WHITEOUT: not provided */
		if (a4 & 1) { struct stat st; if (fstatat(dirfd_l2q(a2), gpl((char *)a3, pb2), &st, AT_SYMLINK_NOFOLLOW) == 0) return -LX_EEXIST; } return R(renameat(dirfd_l2q(a0), gpl((char *)a1, pb), dirfd_l2q(a2), gpl((char *)a3, pb2)));
	case LX_statfs: case LX_fstatfs: {
		struct statvfs sv;
		if ((nr == LX_statfs ? statvfs(gp((char *)a0, pb), &sv) : fstatvfs(a0, &sv)) < 0) return lx_err(errno);
		long *f = (long *)a1;
		memset(f, 0, 120);
		f[0] = 0xEF53;                                 /* reported as ext2/3/4 */
		f[1] = sv.f_bsize; f[2] = sv.f_blocks * (sv.f_frsize ? sv.f_frsize : sv.f_bsize) / sv.f_bsize;
		f[3] = sv.f_bfree; f[4] = sv.f_bavail; f[5] = sv.f_files; f[6] = sv.f_ffree;
		f[8] = sv.f_namemax ? sv.f_namemax : 255; f[9] = sv.f_frsize ? sv.f_frsize : sv.f_bsize;
		return 0;
	}
	case 221 /* fadvise64 */: {
		struct stat st;
		if (fstat(a0, &st) < 0) return -LX_EBADF;
		if (S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode)) return -LX_ESPIPE;
		if (a3 > 5 || (long)a2 < 0) return -LX_EINVAL;
		return 0;
	}
	case 303 /* name_to_handle_at */: case 304 /* open_by_handle_at */: return -LX_EOPNOTSUPP;
	case 437 /* openat2 */: {
		uint64_t *how = (uint64_t *)a2;
		if (a3 < 24) return -LX_EINVAL;
		if (how[2] & ~0x1fULL) return -LX_EINVAL;
		if (how[2]) return -LX_EOPNOTSUPP;           /* RESOLVE_* restrictions: not provided */
		if ((how[0] & ~0x7fffffffULL) || (!(how[0] & (LX_O_CREAT | 020000000)) && how[1])) return -LX_EINVAL;
		return do_openat(dirfd_l2q(a0), (char *)a1, how[0], how[1]);
	}
	case LX_ioctl: return sys_ioctl(a0, a1, a2);
	case LX_pipe: case LX_pipe2: {
		int fds[2]; if (pipe(fds) < 0) return lx_err(errno);
		if (nr == LX_pipe2 && (a1 & LX_O_CLOEXEC)) { fcntl(fds[0], F_SETFD, FD_CLOEXEC); fcntl(fds[1], F_SETFD, FD_CLOEXEC); }
		if (nr == LX_pipe2 && (a1 & LX_O_NONBLOCK)) { fcntl(fds[0], F_SETFL, O_NONBLOCK); fcntl(fds[1], F_SETFL, O_NONBLOCK); }
		((int *)a0)[0] = fds[0]; ((int *)a0)[1] = fds[1];
		return 0;
	}
	case LX_dup: return R(dup(a0));
	case LX_dup2: dir_forget(a1); return R(dup2(a0, a1));
	case LX_dup3: { if (a2 & ~LX_O_CLOEXEC || a0 == a1) return -LX_EINVAL; int r = dup2(a0, a1); if (r >= 0 && (a2 & LX_O_CLOEXEC)) fcntl(r, F_SETFD, FD_CLOEXEC); return R(r); }
	case LX_fcntl:
		switch (a1) {
		case LX_F_DUPFD: return R(fcntl(a0, F_DUPFD, (int)a2));
		case LX_F_DUPFD_CLOEXEC: return R(fcntl(a0, F_DUPFD_CLOEXEC, (int)a2));
		case LX_F_GETFD: return R(fcntl(a0, F_GETFD));
		case LX_F_SETFD: return R(fcntl(a0, F_SETFD, (int)a2 & 1));
		case LX_F_GETFL: { int r = fcntl(a0, F_GETFL); return r < 0 ? lx_err(errno) : oflags_q2l(r); }
		case LX_F_SETFL: return R(fcntl(a0, F_SETFL, oflags_l2q(a2) & (O_APPEND | O_NONBLOCK)));
		case 5: case 6: case 7: case 36: case 37: case 38: {   /* F_GETLK/SETLK/SETLKW, OFD variants */
			struct { int16_t type, whence; int32_t pad; int64_t start, len; int32_t pid, pad2; } *l = (void *)a2;
			struct flock f; memset(&f, 0, sizeof f);
			f.l_type = l->type == 0 ? F_RDLCK : l->type == 1 ? F_WRLCK : F_UNLCK;
			f.l_whence = l->whence; f.l_start = l->start; f.l_len = l->len;
			int cmd = (a1 == 5 || a1 == 36) ? F_GETLK : (a1 == 6 || a1 == 37) ? F_SETLK : F_SETLKW;
			if (fcntl(a0, cmd, &f) < 0) return lx_err(errno);
			if (cmd == F_GETLK) {
				l->type = f.l_type == F_RDLCK ? 0 : f.l_type == F_WRLCK ? 1 : 2;
				l->whence = f.l_whence; l->start = f.l_start; l->len = f.l_len; l->pid = a1 == 36 ? -1 : f.l_pid;
			}
			return 0;
		}
		case 1033 /* F_GETPIPE_SZ */: { struct stat st; if (fstat(a0, &st) < 0) return -LX_EBADF; if (!S_ISFIFO(st.st_mode)) return -LX_EBADF; return (a0 < 1024 && pipe_sz[a0]) ? pipe_sz[a0] : 65536; }
		case 1024 /* F_SETLEASE */: {
			struct stat st;
			if (fstat(a0, &st) < 0) return -LX_EBADF;
			if (!S_ISREG(st.st_mode)) return -LX_EINVAL;
			if (a2 > 2) return -LX_EINVAL;
			int acc = fcntl(a0, F_GETFL) & O_ACCMODE;
			if (a2 == 0 && acc != O_RDONLY) return -LX_EAGAIN;   /* read lease needs a read-only open */
			if (a0 < 1024) lease[a0] = a2 + 1;
			return 0;
		}
		case 1025 /* F_GETLEASE */: return (a0 < 1024 && lease[a0]) ? lease[a0] - 1 : 2 /* F_UNLCK */;
		case 8 /* F_SETOWN */: case 15 /* F_SETOWN_EX */: return 0;
		case 9 /* F_GETOWN */: return 0;
		case 10 /* F_SETSIG */: case 11 /* F_GETSIG */: return 0;
		case 1031 /* F_SETPIPE_SZ */: {
			struct stat st; if (fstat(a0, &st) < 0) return -LX_EBADF;
			if (!S_ISFIFO(st.st_mode)) return -LX_EBADF;
			if ((long)a2 > (1L << 20) && id_view(geteuid()) != 0) return -LX_EPERM;
			if ((long)a2 > (1L << 31)) return -LX_EINVAL;
			long sz = a2 < PG ? PG : 1L << (64 - __builtin_clzl(a2 - 1));
			if (a0 < 1024) pipe_sz[a0] = sz;
			return sz;   /* recorded: QNX pipes keep their own buffer size */
		}
		}
		return -LX_EINVAL;
	case LX_umask: return umask(a0);
	case LX_getcwd: {
		char cwd[1024];
		if (!getcwd(cwd, sizeof cwd)) return lx_err(errno);
		const char *g = cwd;
		size_t rl = strlen(g_root);
		if (rl && !strncmp(cwd, g_root, rl) && (cwd[rl] == '/' || !cwd[rl])) g = cwd[rl] ? cwd + rl : "/";
		size_t n = strlen(g) + 1;
		if (n > a1) return -LX_ERANGE;
		memcpy((void *)a0, g, n);
		return n;
	}
	case LX_chdir: return R(chdir(gp((char *)a0, pb)));
	case LX_fchdir: return R(fchdir(a0));
	case LX_mkdir: return R(mkdir(gpl((char *)a0, pb), a1));
	case LX_mkdirat: return R(mkdirat(dirfd_l2q(a0), gpl((char *)a1, pb), a2));
	case LX_rmdir: return R(rmdir(gpl((char *)a0, pb)));
	case LX_unlink: return R(unlink(gpl((char *)a0, pb)));
	case LX_unlinkat: return R(unlinkat(dirfd_l2q(a0), gpl((char *)a1, pb), (a2 & LX_AT_REMOVEDIR) ? AT_REMOVEDIR : 0));
	case LX_rename: return R(rename(gpl((char *)a0, pb), gpl((char *)a1, pb2)));
	case LX_renameat: return R(renameat(dirfd_l2q(a0), gpl((char *)a1, pb), dirfd_l2q(a2), gpl((char *)a3, pb2)));
	case LX_link: return R(link(gpl((char *)a0, pb), gpl((char *)a1, pb2)));
	case LX_symlink: return R(symlink((char *)a0, gpl((char *)a1, pb)));
	case LX_symlinkat: return R(symlinkat((char *)a0, dirfd_l2q(a1), gpl((char *)a2, pb)));
	case LX_readlink: return sys_readlink(AT_FDCWD, (char *)a0, (char *)a1, a2);
	case LX_readlinkat: return sys_readlink(dirfd_l2q(a0), (char *)a1, (char *)a2, a3);
	case LX_chmod: return R(chmod(gp((char *)a0, pb), a1));
	case LX_fchmod: return R(fchmod(a0, a1));
	case LX_fchmodat: return R(fchmodat(dirfd_l2q(a0), gp((char *)a1, pb), a2, 0));
	case LX_chown: return R(chown(gp((char *)a0, pb), (int)a1, (int)a2));
	case LX_lchown: return R(lchown(gpl((char *)a0, pb), (int)a1, (int)a2));
	case LX_fchown: return R(fchown(a0, (int)a1, (int)a2));
	case LX_fchownat:
		if ((a4 & LX_AT_EMPTY_PATH) && !*(char *)a1) return R(fchown(a0, (int)a2, (int)a3));
		return R(fchownat(dirfd_l2q(a0), (a4 & LX_AT_SYMLINK_NOFOLLOW) ? gpl((char *)a1, pb) : gp((char *)a1, pb), (int)a2, (int)a3, (a4 & LX_AT_SYMLINK_NOFOLLOW) ? AT_SYMLINK_NOFOLLOW : 0));
	case LX_utimensat: case LX_utimes: return 0;
	case LX_fsync: case LX_fdatasync: return R(fsync(a0));
	case 40 /* sendfile */: return do_sendfile(a0, a1, (int64_t *)a2, a3);
	case LX_memfd_create: {
		if (a1 & ~0xfUL) return -LX_EINVAL;
		int fd = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0600);   /* an anonymous QNX shared memory object */
		if (fd < 0) return lx_err(errno);
		if (a1 & 1 /* MFD_CLOEXEC */) fcntl(fd, F_SETFD, FD_CLOEXEC);
		return fd;
	}
	case 326 /* copy_file_range */: {
		if (a5) return -LX_EINVAL;
		int64_t *in_off = (int64_t *)a1, *out_off = (int64_t *)a3;
		if (out_off) {   /* write at an offset: through pwrite */
			char buf[16 << 10]; long done = 0;
			while ((unsigned long)done < a4) {
				size_t w = a4 - done < sizeof buf ? a4 - done : sizeof buf;
				ssize_t n = in_off ? pread(a0, buf, w, *in_off + done) : read(a0, buf, w);
				if (n <= 0) { if (n < 0 && !done) return lx_err(errno); break; }
				if (pwrite(a2, buf, n, *out_off + done) != n) return done ? done : lx_err(errno);
				done += n;
			}
			if (in_off) *in_off += done;
			*out_off += done;
			return done;
		}
		return do_sendfile(a2, a0, in_off, a4);
	}
	case 285 /* fallocate */: {
		if (a1 & ~0x7fUL) return -LX_EOPNOTSUPP;
		if (a1) return -LX_EOPNOTSUPP;                 /* KEEP_SIZE, PUNCH_HOLE, ...: not provided */
		if ((long)a2 < 0 || (long)a3 <= 0) return -LX_EINVAL;
		int e = posix_fallocate(a0, a2, a3);
		return e ? lx_err(e) : 0;
	}
	case LX_flock: {
		int op = (a1 & 1 ? LOCK_SH : 0) | (a1 & 2 ? LOCK_EX : 0) | (a1 & 4 ? LOCK_NB : 0) | (a1 & 8 ? LOCK_UN : 0);
		return R(flock(a0, op));
	}
	case LX_sync: sync(); return 0;
	case LX_truncate: return R(truncate(gp((char *)a0, pb), a1));
	case LX_ftruncate: return R(ftruncate(a0, a1));
	case LX_getdents64: return sys_getdents64(a0, (char *)a1, a2);
	}
	return SC_NEXT;
}
