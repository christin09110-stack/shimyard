/* procfs.c - the Linux /proc and /sys files that programs read to learn about the machine,
 * generated from CPUID and the QNX system page. Opening one returns an anonymous shared
 * memory object holding the text (read-only for the program). */
#include <cpuid.h>
#include <time.h>
#include <sys/syspage.h>
#include "shimx.h"

static int ncpu(void) { return _syspage_ptr->num_cpu; }

static size_t gen_cpuinfo(char *b, size_t n)
{
	unsigned a, bx, c, d, vend[3], brand[12];
	__cpuid(0, a, vend[0], vend[2], vend[1]);
	char vendor[13]; memcpy(vendor, vend, 12); vendor[12] = 0;
	for (unsigned i = 0; i < 3; i++) __cpuid(0x80000002 + i, brand[i * 4], brand[i * 4 + 1], brand[i * 4 + 2], brand[i * 4 + 3]);
	char model[49]; memcpy(model, brand, 48); model[48] = 0;
	char *m = model; while (*m == ' ') m++;
	__cpuid(1, a, bx, c, d);
	unsigned fam = (a >> 8) & 15, mod = (a >> 4) & 15, step = a & 15;
	if (fam == 15) fam += (a >> 20) & 0xff;
	if (fam >= 6) mod |= ((a >> 16) & 15) << 4;
	unsigned b7, c7, d7, a7; __cpuid_count(7, 0, a7, b7, c7, d7);
	struct { int reg, bit; const char *name; } fl[] = {
		{3,0,"fpu"},{3,4,"tsc"},{3,5,"msr"},{3,8,"cx8"},{3,15,"cmov"},{3,23,"mmx"},{3,24,"fxsr"},{3,25,"sse"},{3,26,"sse2"},{3,28,"ht"},
		{2,0,"pni"},{2,1,"pclmulqdq"},{2,9,"ssse3"},{2,12,"fma"},{2,13,"cx16"},{2,19,"sse4_1"},{2,20,"sse4_2"},{2,22,"movbe"},
		{2,23,"popcnt"},{2,25,"aes"},{2,26,"xsave"},{2,27,"osxsave"},{2,28,"avx"},{2,29,"f16c"},{2,30,"rdrand"},
		{7,0,"fsgsbase"},{7,3,"bmi1"},{7,5,"avx2"},{7,8,"bmi2"},{7,9,"erms"},{7,16,"avx512f"},{7,18,"rdseed"},{7,19,"adx"},{7,29,"sha_ni"},
	};
	char flags[512] = ""; size_t fo = 0;
	for (unsigned i = 0; i < sizeof fl / sizeof fl[0]; i++) {
		unsigned v = fl[i].reg == 3 ? d : fl[i].reg == 2 ? c : b7;
		if (v & (1u << fl[i].bit)) fo += snprintf(flags + fo, sizeof flags - fo, "%s%s", fo ? " " : "", fl[i].name);
	}
	double mhz = (double)SYSPAGE_ENTRY(qtime)->cycles_per_sec / 1e6;
	size_t o = 0;
	for (int i = 0; i < ncpu(); i++)
		o += snprintf(b + o, n - o,
			"processor\t: %d\nvendor_id\t: %s\ncpu family\t: %u\nmodel\t\t: %u\nmodel name\t: %s\nstepping\t: %u\n"
			"cpu MHz\t\t: %.3f\nphysical id\t: 0\nsiblings\t: %d\ncore id\t\t: %d\ncpu cores\t: %d\napicid\t\t: %d\n"
			"initial apicid\t: %d\nfpu\t\t: yes\ncpuid level\t: %u\nflags\t\t: %s\nbogomips\t: %.2f\nclflush size\t: 64\n"
			"cache_alignment\t: 64\naddress sizes\t: 46 bits physical, 48 bits virtual\n\n",
			i, vendor, fam, mod, m, step, mhz, ncpu(), i, ncpu(), i, i, a7 ? 7u : 1u, flags, mhz * 2);
	return o;
}

static size_t gen_meminfo(char *b, size_t n)
{
	unsigned long total = (unsigned long)sysconf(_SC_PHYS_PAGES) * 4;
	unsigned long avail = (unsigned long)sysconf(_SC_AVPHYS_PAGES) * 4;
	return snprintf(b, n, "MemTotal:       %lu kB\nMemFree:        %lu kB\nMemAvailable:   %lu kB\nBuffers:               0 kB\n"
			"Cached:                0 kB\nSwapTotal:             0 kB\nSwapFree:              0 kB\n", total, avail, avail);
}

static size_t gen_cpulist(char *b, size_t n) { return ncpu() > 1 ? (size_t)snprintf(b, n, "0-%d\n", ncpu() - 1) : (size_t)snprintf(b, n, "0\n"); }

static size_t gen_zero(char *b, size_t n) { return snprintf(b, n, "0\n"); }
static size_t gen_cmdline(char *b, size_t n) { return snprintf(b, n, "shimx\n"); }
static size_t gen_pidmax(char *b, size_t n) { return snprintf(b, n, "4194304\n"); }
static size_t gen_mounts(char *b, size_t n)
{
	return snprintf(b, n, "rootfs / ext4 rw,relatime 0 0\nproc /proc proc rw,nosuid,nodev,noexec 0 0\n"
			"devtmpfs /dev devtmpfs rw,nosuid 0 0\ntmpfs /dev/shm tmpfs rw,nosuid,nodev 0 0\ntmpfs /tmp tmpfs rw 0 0\n");
}
static size_t gen_status(char *b, size_t n)
{
	const char *e = strrchr(g_exe, '/');
	int u = id_view(getuid()), g = id_view(getgid());
	return snprintf(b, n, "Name:\t%.15s\nUmask:\t0022\nState:\tR (running)\nTgid:\t%d\nPid:\t%d\nPPid:\t%d\n"
			"Uid:\t%d\t%d\t%d\t%d\nGid:\t%d\t%d\t%d\t%d\nThreads:\t%d\nVmRSS:\t0 kB\nSigQ:\t0/4096\n"
			"CapEff:\t000001ffffffffff\nSeccomp:\t0\nCpus_allowed_list:\t0-%d\n",
			e ? e + 1 : g_exe, getpid(), getpid(), getppid(), u, u, u, u, g, g, g, g, tb_count(), _syspage_ptr->num_cpu - 1);
}

/* /proc/<pid>/stat for this process or any process QNX knows: enough for ps-like readers and LTP's
 * process-state waits (state is reported as S: sleeping). */
static int stat_pid;
static size_t gen_pidstat(char *b, size_t n)
{
	int pid = stat_pid;
	char comm[64] = "shimx";
	if (pid == getpid()) { const char *e = strrchr(g_exe, '/'); snprintf(comm, sizeof comm, "%.15s", e ? e + 1 : g_exe); }
	int ppid = pid == getpid() ? getppid() : 1;
	unsigned long ut = 0, st = 0;
	if (pid == getpid()) {   /* CPU time in clock ticks (100 Hz); QNX does not split user/system */
		struct timespec cpu; clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &cpu);
		ut = cpu.tv_sec * 100 + cpu.tv_nsec / 10000000;
	}
	return snprintf(b, n, "%d (%s) S %d %d %d 0 -1 4194304 0 0 0 0 %lu %lu 0 0 20 0 %d 0 0 0 0 "
			"18446744073709551615 0 0 0 0 0 0 0 0 0 0 0 0 17 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n",
			pid, comm, ppid, getpgid(pid) > 0 ? getpgid(pid) : pid, getsid(pid) > 0 ? getsid(pid) : pid, ut, st,
			pid == getpid() ? tb_count() : 1);
}

int vfile_open(const char *path)
{
	int pid = 0; char rest[32];
	if (sscanf(path, "/proc/%d/%31s", &pid, rest) == 2 && !strcmp(rest, "stat")) {
		if (kill(pid, 0) < 0 && errno == ESRCH) return -ENOENT;
		stat_pid = pid;
		static char sb[1024];
		size_t len = gen_pidstat(sb, sizeof sb);
		int fd = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0400);
		if (fd < 0) return -errno;
		if (write(fd, sb, len) != (ssize_t)len) { close(fd); return -EIO; }
		lseek(fd, 0, SEEK_SET);
		return fd;
	}
	if (!strcmp(path, "/proc/self/stat")) { char p2[32]; snprintf(p2, sizeof p2, "/proc/%d/stat", getpid()); return vfile_open(p2); }
	static const struct { const char *path; size_t (*gen)(char *, size_t); } tab[] = {
		{ "/proc/cpuinfo", gen_cpuinfo }, { "/proc/meminfo", gen_meminfo },
		{ "/sys/devices/system/cpu/possible", gen_cpulist }, { "/sys/devices/system/cpu/present", gen_cpulist },
		{ "/sys/devices/system/cpu/online", gen_cpulist },
		{ "/proc/sys/kernel/tainted", gen_zero }, { "/proc/sys/kernel/pid_max", gen_pidmax },
		{ "/proc/self/mounts", gen_mounts }, { "/proc/cmdline", gen_cmdline }, { "/proc/mounts", gen_mounts }, { "/proc/self/status", gen_status },
	};
	for (unsigned i = 0; i < sizeof tab / sizeof tab[0]; i++) {
		if (strcmp(path, tab[i].path)) continue;
		static char buf[64 << 10];
		size_t len = tab[i].gen(buf, sizeof buf);
		int fd = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0400);
		if (fd < 0) return -errno;
		if (write(fd, buf, len) != (ssize_t)len) { close(fd); return -EIO; }
		lseek(fd, 0, SEEK_SET);
		return fd;
	}
	return -ENOENT - 10000;   /* not a virtual file */
}
