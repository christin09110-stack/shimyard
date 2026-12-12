/* linux_abi.h - Linux x86_64 ABI numbers and layouts used by shimx.
 * Values written from the Linux x86_64 UAPI as documented (man pages / ABI). */
#ifndef SHIMX_LINUX_ABI_H
#define SHIMX_LINUX_ABI_H
#include <stdint.h>

/* syscall numbers (x86_64) */
enum {
	LX_read = 0, LX_write = 1, LX_open = 2, LX_close = 3, LX_stat = 4, LX_fstat = 5,
	LX_lstat = 6, LX_poll = 7, LX_lseek = 8, LX_mmap = 9, LX_mprotect = 10, LX_munmap = 11,
	LX_brk = 12, LX_rt_sigaction = 13, LX_rt_sigprocmask = 14, LX_rt_sigreturn = 15,
	LX_ioctl = 16, LX_pread64 = 17, LX_pwrite64 = 18, LX_readv = 19, LX_writev = 20,
	LX_access = 21, LX_pipe = 22, LX_select = 23, LX_sched_yield = 24, LX_mremap = 25,
	LX_madvise = 28, LX_dup = 32, LX_dup2 = 33, LX_pause = 34, LX_nanosleep = 35,
	LX_alarm = 37, LX_getpid = 39, LX_socket = 41, LX_clone = 56, LX_fork = 57, LX_vfork = 58,
	LX_execve = 59, LX_exit = 60, LX_wait4 = 61, LX_kill = 62, LX_uname = 63, LX_fcntl = 72,
	LX_flock = 73, LX_fsync = 74, LX_fdatasync = 75, LX_truncate = 76, LX_ftruncate = 77,
	LX_getdents = 78, LX_getcwd = 79, LX_chdir = 80, LX_fchdir = 81, LX_rename = 82,
	LX_mkdir = 83, LX_rmdir = 84, LX_creat = 85, LX_link = 86, LX_unlink = 87,
	LX_symlink = 88, LX_readlink = 89, LX_chmod = 90, LX_fchmod = 91, LX_chown = 92,
	LX_fchown = 93, LX_lchown = 94, LX_umask = 95, LX_gettimeofday = 96, LX_getrlimit = 97,
	LX_getrusage = 98, LX_sysinfo = 99, LX_times = 100, LX_getuid = 102, LX_getgid = 104,
	LX_setuid = 105, LX_setgid = 106, LX_geteuid = 107, LX_getegid = 108, LX_setpgid = 109,
	LX_getppid = 110, LX_getpgrp = 111, LX_setsid = 112, LX_getgroups = 115,
	LX_getpgid = 121, LX_getsid = 124, LX_rt_sigsuspend = 130, LX_sigaltstack = 131,
	LX_statfs = 137, LX_fstatfs = 138, LX_prctl = 157, LX_arch_prctl = 158,
	LX_setrlimit = 160, LX_sync = 162, LX_gettid = 186, LX_time = 201, LX_futex = 202,
	LX_sched_getaffinity = 204, LX_getdents64 = 217, LX_set_tid_address = 218,
	LX_clock_gettime = 228, LX_clock_getres = 229, LX_clock_nanosleep = 230,
	LX_exit_group = 231, LX_tgkill = 234, LX_utimes = 235, LX_openat = 257, LX_mkdirat = 258,
	LX_fchownat = 260, LX_newfstatat = 262, LX_unlinkat = 263, LX_renameat = 264,
	LX_linkat = 265, LX_symlinkat = 266, LX_readlinkat = 267, LX_fchmodat = 268,
	LX_faccessat = 269, LX_pselect6 = 270, LX_ppoll = 271, LX_set_robust_list = 273,
	LX_utimensat = 280, LX_dup3 = 292, LX_pipe2 = 293, LX_prlimit64 = 302,
	LX_getrandom = 318, LX_rt_sigpending = 127, LX_tkill = 200,
	LX_connect = 42, LX_accept = 43, LX_sendto = 44, LX_recvfrom = 45, LX_sendmsg = 46,
	LX_recvmsg = 47, LX_shutdown = 48, LX_bind = 49, LX_listen = 50, LX_getsockname = 51,
	LX_getpeername = 52, LX_socketpair = 53, LX_setsockopt = 54, LX_getsockopt = 55, LX_accept4 = 288,
	LX_epoll_create = 213, LX_epoll_wait = 232, LX_epoll_ctl = 233, LX_epoll_pwait = 281,
	LX_eventfd = 284, LX_eventfd2 = 290, LX_epoll_create1 = 291, LX_timerfd_create = 283,
	LX_timerfd_settime = 286, LX_timerfd_gettime = 287, LX_close_range = 436, LX_renameat2 = 316,
	LX_sched_setaffinity = 203, LX_getitimer = 36, LX_setitimer = 38, LX_memfd_create = 319, LX_statx = 332, LX_rseq = 334, LX_clone3 = 435, LX_faccessat2 = 439,
};

/* open flags */
#define LX_O_ACCMODE    03
#define LX_O_CREAT      0100
#define LX_O_EXCL       0200
#define LX_O_NOCTTY     0400
#define LX_O_TRUNC      01000
#define LX_O_APPEND     02000
#define LX_O_NONBLOCK   04000
#define LX_O_DSYNC      010000
#define LX_O_DIRECT     040000
#define LX_O_LARGEFILE  0100000
#define LX_O_DIRECTORY  0200000
#define LX_O_NOFOLLOW   0400000
#define LX_O_CLOEXEC    02000000
#define LX_O_SYNC       04010000
#define LX_O_PATH       010000000

#define LX_AT_FDCWD            (-100)
#define LX_AT_SYMLINK_NOFOLLOW 0x100
#define LX_AT_REMOVEDIR        0x200
#define LX_AT_EACCESS          0x200
#define LX_AT_SYMLINK_FOLLOW   0x400
#define LX_AT_EMPTY_PATH       0x1000

#define LX_PROT_READ  1
#define LX_PROT_WRITE 2
#define LX_PROT_EXEC  4
#define LX_MAP_SHARED    0x01
#define LX_MAP_PRIVATE   0x02
#define LX_MAP_FIXED     0x10
#define LX_MAP_ANONYMOUS 0x20
#define LX_MAP_32BIT     0x40
#define LX_MAP_FIXED_NOREPLACE 0x100000

#define LX_ARCH_SET_GS 0x1001
#define LX_ARCH_SET_FS 0x1002
#define LX_ARCH_GET_FS 0x1003
#define LX_ARCH_GET_GS 0x1004

#define LX_CLONE_VM      0x00000100
#define LX_CLONE_VFORK   0x00004000
#define LX_CLONE_THREAD  0x00010000
#define LX_CLONE_SETTLS  0x00080000
#define LX_CLONE_PARENT_SETTID  0x00100000
#define LX_CLONE_CHILD_CLEARTID 0x00200000
#define LX_CLONE_CHILD_SETTID   0x01000000

#define LX_F_DUPFD 0
#define LX_F_GETFD 1
#define LX_F_SETFD 2
#define LX_F_GETFL 3
#define LX_F_SETFL 4
#define LX_F_DUPFD_CLOEXEC 1030

#define LX_TCGETS     0x5401
#define LX_TCSETS     0x5402
#define LX_TCSETSW    0x5403
#define LX_TCSETSF    0x5404
#define LX_TIOCGPGRP  0x540F
#define LX_TIOCSPGRP  0x5410
#define LX_TIOCGWINSZ 0x5413
#define LX_FIONBIO    0x5421

#define LX_WNOHANG    1
#define LX_WUNTRACED  2

/* errno values (x86_64 = asm-generic) */
#define LX_EPERM 1
#define LX_ENOENT 2
#define LX_EINTR 4
#define LX_EBADF 9
#define LX_ECHILD 10
#define LX_EAGAIN 11
#define LX_ENOMEM 12
#define LX_EACCES 13
#define LX_EFAULT 14
#define LX_EEXIST 17
#define LX_ENOTDIR 20
#define LX_EISDIR 21
#define LX_EINVAL 22
#define LX_ENOTTY 25
#define LX_ESPIPE 29
#define LX_ERANGE 34
#define LX_EDEADLK 35
#define LX_ENAMETOOLONG 36
#define LX_ENOLCK 37
#define LX_ENOSYS 38
#define LX_ENOTEMPTY 39
#define LX_ELOOP 40
#define LX_ENODATA 61
#define LX_EOVERFLOW 75
#define LX_EILSEQ 84
#define LX_ENOTSOCK 88
#define LX_EOPNOTSUPP 95
#define LX_EADDRINUSE 98
#define LX_ECONNREFUSED 111
#define LX_ETIMEDOUT 110
#define LX_EALREADY 114
#define LX_EINPROGRESS 115

struct lx_stat {
	uint64_t st_dev, st_ino, st_nlink;
	uint32_t st_mode, st_uid, st_gid, __pad0;
	uint64_t st_rdev;
	int64_t st_size, st_blksize, st_blocks;
	uint64_t st_atime_, st_atime_nsec, st_mtime_, st_mtime_nsec, st_ctime_, st_ctime_nsec;
	int64_t __unused[3];
};

struct lx_dirent64 {
	uint64_t d_ino;
	int64_t d_off;
	uint16_t d_reclen;
	uint8_t d_type;
	char d_name[];
};

struct lx_utsname { char sysname[65], nodename[65], release[65], version[65], machine[65], domainname[65]; };

struct lx_sysinfo {
	int64_t uptime;
	uint64_t loads[3], totalram, freeram, sharedram, bufferram, totalswap, freeswap;
	uint16_t procs, pad;
	uint64_t totalhigh, freehigh;
	uint32_t mem_unit;
	char _f[4];
};

struct lx_termios {
	uint32_t c_iflag, c_oflag, c_cflag, c_lflag;
	uint8_t c_line;
	uint8_t c_cc[19];
};

struct lx_sigaction { uint64_t handler, flags, restorer, mask; };

/* auxv */
#define LX_AT_NULL 0
#define LX_AT_PHDR 3
#define LX_AT_PHENT 4
#define LX_AT_PHNUM 5
#define LX_AT_PAGESZ 6
#define LX_AT_BASE 7
#define LX_AT_FLAGS 8
#define LX_AT_ENTRY 9
#define LX_AT_UID 11
#define LX_AT_EUID 12
#define LX_AT_GID 13
#define LX_AT_EGID 14
#define LX_AT_PLATFORM 15
#define LX_AT_HWCAP 16
#define LX_AT_CLKTCK 17
#define LX_AT_SECURE 23
#define LX_AT_RANDOM 25
#define LX_AT_HWCAP2 26
#define LX_AT_EXECFN 31
#define LX_AT_MINSIGSTKSZ 51
#define LX_AT_SYSINFO_EHDR 33

#endif
