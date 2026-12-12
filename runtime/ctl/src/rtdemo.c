/*
 * rtdemo: does a Linux program under shimx disturb a QNX real-time loop?
 *
 *   rtdemo [--secs S] [--period-us P] [--work-us W] [--rt-prio 70] [--rt-cpu 1]
 *          [--worker-prio 20] [--worker-cpu 0] [--instances N] [--label TEXT] [--live] [-- command args...]
 *
 * Every part is its own QNX process, placed by posix_spawn attributes (runmask with
 * POSIX_SPAWN_EXPLICIT_CPU, policy and priority), the same mechanism shimctl uses:
 *   - RT loop (FIFO rt-prio on rt-cpu): a periodic high-resolution timer (tolerance 1 ns) every P us;
 *     each period does W us of computation (a fixed loop count calibrated before anything else
 *     runs). Response = work finished - period start. A period is missed when its work is not
 *     finished within the period.
 *   - QNX worker (RR worker-prio on worker-cpu, 0 = none): ordinary QNX work; its CPU share is reported.
 *   - idle keepers (FIFO 1, one per CPU): take only idle time; they stop the VM's vCPUs from halting,
 *     which otherwise drops the host core's clock and makes every wake slow.
 *   - the command (normally `shimctl ... -- shimx busybox sh -c 'while :; do :; done'`), N copies
 *     (default one per CPU), each in its own process group, started at priority 10; "{mask}" in its
 *     arguments becomes copy k's own CPU mask (1<<k, hex). Its CPU use is summed over every process
 *     of those groups (procfs DCMD_PROC_INFO), so forks are counted.
 * The supervisor (rtdemo itself, FIFO 120) kills everything after S seconds.
 * --live: the RT loop also stores its running counts in a shared-memory page (two plain stores per
 * period, no I/O); the supervisor, kept off the RT CPU, prints them once a second. In an unprotected
 * run the terminal lines can arrive late: ssh and io-sock run below the Linux program's FIFO 99.
 */
#include <sys/mman.h>
#include <devctl.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <sched.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/neutrino.h>
#include <sys/procfs.h>
#include <sys/syspage.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;
static char self[PATH_MAX];

static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return timespec2nsec(&t); }
static void burn(uint64_t n) { for (volatile uint64_t i = 0; i < n; i++) ; }

/* ---- child modes ---- */

static int child_spin(void) { for (;;) ; return 0; }

#define HBUCKETS 100000
static uint32_t hist[HBUCKETS + 1];

static volatile uint64_t *live_map(const char *name, int create)
{
	int fd = shm_open(name, create ? O_RDWR | O_CREAT : O_RDWR, 0600);
	if (fd < 0) return NULL;
	if (create && ftruncate(fd, 4096)) { close(fd); return NULL; }
	void *m = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	close(fd);
	return m == MAP_FAILED ? NULL : m;
}

static int child_rt(int secs, int period_us, uint64_t loops, uint64_t start, const char *live_name)
{
	volatile uint64_t *live = live_name ? live_map(live_name, 0) : NULL;
	uint64_t per = (uint64_t)period_us * 1000, end = start + (uint64_t)secs * 1000000000ull;
	struct sigevent ev; SIGEV_SIGNAL_THREAD_INIT(&ev, SIGUSR1, 0, 0);
	sigset_t set; sigemptyset(&set); sigaddset(&set, SIGUSR1); sigprocmask(SIG_BLOCK, &set, NULL);
	timer_t tm; timer_create(CLOCK_MONOTONIC, &ev, &tm);
	struct itimerspec tol = { .it_value = { 0, 1 } }, its;
	int hrt = timer_settime(tm, TIMER_TOLERANCE, &tol, NULL) == 0;
	nsec2timespec(&its.it_value, start); nsec2timespec(&its.it_interval, per);
	timer_settime(tm, TIMER_ABSTIME, &its, NULL);
	uint64_t wakes = 0, ontime = 0, sum = 0, mx = 0, cpu[8] = { 0 };
	for (;;) {
		siginfo_t si; if (sigwaitinfo(&set, &si) < 0) continue;
		uint64_t n0 = now_ns();
		if (n0 >= end) break;
		uint64_t t = start + (n0 - start) / per * per;
		cpu[SchedGetCpuNum() & 7]++;
		burn(loops);
		uint64_t lat = now_ns() - t;
		wakes++; sum += lat; if (lat > mx) mx = lat; if (lat <= per) ontime++;
		uint64_t us = lat / 1000; hist[us > HBUCKETS ? HBUCKETS : us]++;
		if (live) { live[0] = wakes; live[1] = ontime; live[2] = mx; }
	}
	uint64_t p99 = 0, p999 = 0, acc = 0;
	for (int i = 0; i <= HBUCKETS; i++) { acc += hist[i]; if (!p99 && acc > wakes * 99 / 100) p99 = i; if (!p999 && acc > wakes * 999 / 1000) { p999 = i; break; } }
	struct sched_param sp; sched_getparam(0, &sp); int pol = sched_getscheduler(0);
	printf("%llu %llu %llu %llu %llu %llu %d %d %d %llu %llu\n", (unsigned long long)wakes, (unsigned long long)ontime,
	       (unsigned long long)sum, (unsigned long long)mx, (unsigned long long)p99, (unsigned long long)p999, hrt, pol, sp.sched_priority,
	       (unsigned long long)cpu[0], (unsigned long long)cpu[1]);
	return 0;
}

/* ---- supervisor ---- */

static pid_t spawn_on(uint64_t mask, int policy, int prio, int newpg, char **av, int outfd)
{
	posix_spawnattr_t at; posix_spawnattr_init(&at);
	struct sched_param sp = { .sched_priority = prio };
	posix_spawnattr_setschedpolicy(&at, policy);
	posix_spawnattr_setschedparam(&at, &sp);
	uint32_t fl = POSIX_SPAWN_SETSCHEDULER | POSIX_SPAWN_SETSCHEDPARAM | POSIX_SPAWN_SEARCH_PATH;
	if (mask) { pthread_spawnattr_setrunmask_np(&at, mask); fl |= POSIX_SPAWN_EXPLICIT_CPU; }
	if (newpg) { posix_spawnattr_setpgroup(&at, 0); fl |= POSIX_SPAWN_SETPGROUP; }
	posix_spawnattr_setxflags(&at, fl);
	posix_spawn_file_actions_t fa; posix_spawn_file_actions_init(&fa);
	if (outfd >= 0) posix_spawn_file_actions_adddup2(&fa, outfd, 1);
	pid_t p; int r = posix_spawnp(&p, av[0], &fa, &at, av, environ);
	if (r) { fprintf(stderr, "rtdemo: spawn %s: %s\n", av[0], strerror(r)); exit(1); }
	return p;
}

static uint64_t pid_cpu(pid_t pid)
{
	clockid_t c; struct timespec ts;
	if (clock_getcpuclockid(pid, &c) || clock_gettime(c, &ts)) return 0;
	return timespec2nsec(&ts);
}

static uint64_t group_cpu(pid_t *pg, int n)
{
	uint64_t sum = 0;
	DIR *d = opendir("/proc");
	struct dirent *e;
	if (!d) return 0;
	while ((e = readdir(d))) {
		if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
		char p[64]; snprintf(p, sizeof p, "/proc/%s/ctl", e->d_name);
		int fd = open(p, O_RDONLY);
		if (fd < 0) continue;
		procfs_info info;
		if (devctl(fd, DCMD_PROC_INFO, &info, sizeof info, NULL) == EOK)
			for (int i = 0; i < n; i++) if (info.pgrp == pg[i]) { sum += info.utime + info.stime; break; }
		close(fd);
	}
	closedir(d);
	return sum;
}

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "--spin")) return child_spin();
	if (argc > 5 && !strcmp(argv[1], "--rt-child")) return child_rt(atoi(argv[2]), atoi(argv[3]), strtoull(argv[4], NULL, 10), strtoull(argv[5], NULL, 10), argc > 6 ? argv[6] : NULL);

	int secs = 10, period_us = 1000, work_us = 300, rt_prio = 70, rt_cpu = 1, worker_prio = 20, worker_cpu = 0;
	int ncpu = _syspage_ptr->num_cpu, instances = ncpu, i;
	const char *label = ""; int want_live = 0;
	for (i = 1; i < argc; i++) {
		const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : "0";
		if (!strcmp(a, "--")) { i++; break; }
		else if (!strcmp(a, "--secs")) { secs = atoi(v); i++; }
		else if (!strcmp(a, "--period-us")) { period_us = atoi(v); i++; }
		else if (!strcmp(a, "--work-us")) { work_us = atoi(v); i++; }
		else if (!strcmp(a, "--rt-prio")) { rt_prio = atoi(v); i++; }
		else if (!strcmp(a, "--rt-cpu")) { rt_cpu = atoi(v); i++; }
		else if (!strcmp(a, "--worker-prio")) { worker_prio = atoi(v); i++; }
		else if (!strcmp(a, "--worker-cpu")) { worker_cpu = atoi(v); i++; }
		else if (!strcmp(a, "--instances")) { instances = atoi(v); i++; }
		else if (!strcmp(a, "--label")) { label = v; i++; }
		else if (!strcmp(a, "--live")) want_live = 1;
		else { fprintf(stderr, "rtdemo: unknown option %s\n", a); return 2; }
	}
	char **cmd = i < argc ? argv + i : NULL;
	if (!cmd) instances = 0;
	if (!realpath(argv[0], self)) snprintf(self, sizeof self, "%s", argv[0]);

	struct sched_param sp = { .sched_priority = 120 };
	if (sched_setscheduler(0, SCHED_FIFO, &sp) == -1) { fprintf(stderr, "rtdemo: needs root (FIFO 120)\n"); return 1; }

	/* keepers first (vCPUs awake), then calibrate the work on the RT CPU */
	char *spin_av[] = { self, "--spin", NULL };
	pid_t keep[8]; int nk = getenv("RTDEMO_NOKEEP") ? 0 : (ncpu < 8 ? ncpu : 8);
	for (int k = 0; k < nk; k++) keep[k] = spawn_on(1ull << k, SCHED_FIFO, 1, 0, spin_av, -1);
	ThreadCtl(_NTO_TCTL_RUNMASK, (void *)(uintptr_t)(1u << rt_cpu));
	uint64_t n = 3000000, best = ~0ull;
	for (int r = 0; r < 7; r++) { uint64_t t0 = now_ns(); burn(n); uint64_t d = now_ns() - t0; if (d < best) best = d; }
	ThreadCtl(_NTO_TCTL_RUNMASK, (void *)(uintptr_t)((1u << ncpu) - 1));
	uint64_t loops = (uint64_t)((double)n * work_us * 1000 / best);

	pid_t worker = -1;
	if (worker_prio > 0) worker = spawn_on(1ull << worker_cpu, SCHED_RR, worker_prio, 0, spin_av, -1);

	/* The RT loop is spawned before any Linux program: QNX posix_spawn waits until the child has
	 * loaded, and a hog started first could keep a FIFO 70 child from ever loading. It starts its
	 * periods at an absolute time, after the Linux program has had 0.5 s to get going. */
	uint64_t w0 = now_ns() + 700000000ull;
	int pfd[2]; pipe(pfd);
	char s_secs[16], s_per[16], s_loops[32], s_start[32];
	snprintf(s_secs, sizeof s_secs, "%d", secs); snprintf(s_per, sizeof s_per, "%d", period_us);
	snprintf(s_loops, sizeof s_loops, "%llu", (unsigned long long)loops); snprintf(s_start, sizeof s_start, "%llu", (unsigned long long)w0);
	char live_name[48]; volatile uint64_t *live = NULL;
	snprintf(live_name, sizeof live_name, "/rtdemo-live-%d", getpid());
	if (want_live && !(live = live_map(live_name, 1))) { fprintf(stderr, "rtdemo: --live: shm_open: %s\n", strerror(errno)); return 1; }
	char *rt_av[] = { self, "--rt-child", s_secs, s_per, s_loops, s_start, live ? live_name : NULL, NULL };
	pid_t rt = spawn_on(1ull << rt_cpu, SCHED_FIFO, rt_prio, 0, rt_av, pfd[1]);
	close(pfd[1]);

	pid_t pg[64]; int npg = 0;
	for (int k = 0; k < instances && k < 64; k++) {
		char *av[64], mask[24]; int m = 0;
		snprintf(mask, sizeof mask, "%x", 1u << (k % ncpu));
		for (char **c = cmd; *c && m < 63; c++) av[m++] = strcmp(*c, "{mask}") ? *c : mask;
		av[m] = NULL;
		pg[npg++] = spawn_on(0, SCHED_OTHER, 10, 1, av, -1);
	}

	struct timespec at0; nsec2timespec(&at0, w0);
	while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &at0, NULL) == EINTR) ;
	uint64_t lin0 = group_cpu(pg, npg), wk0 = worker > 0 ? pid_cpu(worker) : 0;

	if (live) {	/* print from a CPU other than the RT loop's */
		ThreadCtl(_NTO_TCTL_RUNMASK, (void *)(uintptr_t)(((1u << ncpu) - 1) & ~(1u << rt_cpu)));
		for (int s = 1; s < secs; s++) {
			struct timespec at; nsec2timespec(&at, w0 + (uint64_t)s * 1000000000ull);
			while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &at, NULL) == EINTR) ;
			unsigned long long due = (unsigned long long)s * 1000000ull / period_us, ok = live[1];
			printf("live %3d s: loop missed %6llu of %6llu periods, worst %9.1f us\n", s, due > ok ? due - ok : 0, due, live[2] / 1e3);
			fflush(stdout);
		}
	}
	struct timespec until; nsec2timespec(&until, w0 + (uint64_t)secs * 1000000000ull + 25000000ull);
	while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, NULL) == EINTR) ;
	uint64_t w1 = now_ns(), lin1 = group_cpu(pg, npg), wk1 = worker > 0 ? pid_cpu(worker) : 0;
	for (int k = 0; k < npg; k++) killpg(pg[k], SIGKILL);
	for (int k = 0; k < npg; k++) waitpid(pg[k], NULL, 0);
	char buf[512] = ""; ssize_t got = 0, r;
	while ((r = read(pfd[0], buf + got, sizeof buf - 1 - got)) > 0) got += r;
	buf[got > 0 ? got : 0] = 0;
	waitpid(rt, NULL, 0);
	if (live) shm_unlink(live_name);
	if (worker > 0) { kill(worker, SIGKILL); waitpid(worker, NULL, 0); }
	for (int k = 0; k < nk; k++) { kill(keep[k], SIGKILL); waitpid(keep[k], NULL, 0); }

	unsigned long long wakes = 0, ontime = 0, sum = 0, mx = 0, p99 = 0, p999 = 0, c0 = 0, c1 = 0; int hrt = 0, pol = 0, prio = 0;
	sscanf(buf, "%llu %llu %llu %llu %llu %llu %d %d %d %llu %llu", &wakes, &ontime, &sum, &mx, &p99, &p999, &hrt, &pol, &prio, &c0, &c1);
	unsigned long long periods = (unsigned long long)secs * 1000000ull / period_us, missed = periods - ontime;
	double wall = (w1 - w0) / 1e9, lin = (lin1 - lin0) / 1e9 / wall * 100, wk = (wk1 - wk0) / 1e9 / wall * 100;

	printf("== %s\n", label);
	if (cmd) { printf("linux command (x%d):", npg); for (char **c = cmd; *c; c++) printf(" %s", *c); printf("\n"); }
	printf("rt loop  : process, policy %d prio %d, high-resolution timer %s, ran on cpu0 %llu / cpu1 %llu times\n", pol, prio, hrt ? "yes" : "NO", c0, c1);
	printf("           period %d us, %d us of work per period, %llu periods, %llu wakes\n", period_us, work_us, periods, wakes);
	printf("response : mean %.1f us, p99 %llu us, p99.9 %llu us, worst %.1f us\n", wakes ? sum / 1e3 / wakes : 0, p99, p999, mx / 1e3);
	printf("missed   : %llu of %llu periods (%.2f%%) not done within their period\n", missed, periods, 100.0 * missed / periods);
	printf("linux    : %.0f%% of one CPU\n", lin);
	if (worker > 0) printf("qnx work : RR %d on CPU %d got %.0f%% of its CPU\n", worker_prio, worker_cpu, wk);
	printf("RESULT label=\"%s\" periods=%llu missed=%llu mean_us=%.1f p99_us=%llu worst_us=%.1f linux_cpu_pct=%.0f worker_cpu_pct=%.0f\n",
	       label, periods, missed, wakes ? sum / 1e3 / wakes : 0, p99, mx / 1e3, lin, wk);
	return 0;
}
