/*
 * ctlprobe: native QNX probe for the shimctl envelope. Run it directly, under shimctl, or from
 * inside a Linux program under shimx (shimx hands native QNX ELF files to QNX unchanged, so the
 * probe runs as a child of the Linux app with the app's uid, type, runmask and abilities).
 *
 *   ctlprobe show                 uid, secpol type, policy/priority (+sporadic), runmask of the
 *                                 main thread, of a new thread and of a forked child
 *   ctlprobe setprio P            pthread_setschedparam(FIFO, P)
 *   ctlprobe clockset             clock_settime(CLOCK_REALTIME, now)  (does not move the clock)
 *   ctlprobe kill PID             kill(PID, 0): permission check only, nothing is delivered
 *   ctlprobe open PATH [r|w]      open(PATH)
 *   ctlprobe ls DIR               opendir + count entries
 *   ctlprobe as PID [r|w]         open /proc/PID/as (the QNX debug interface, ptrace equivalent)
 *   ctlprobe hold PID             ThreadCtlExt(PID, 1, _NTO_TCTL_THREADS_HOLD) then CONT
 *   ctlprobe spin                 burn CPU forever
 * Each action prints "OK" or the errno name, and exits 0 on success, 1 on refusal.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>
#include <sys/wait.h>
#include <secpol/secpol.h>
#include <time.h>
#include <unistd.h>

static int report(const char *what, int err)
{
	if (!err) printf("%-34s OK\n", what);
	else printf("%-34s REFUSED %s (%s)\n", what, err == EPERM ? "EPERM" : err == EACCES ? "EACCES" : err == ESRCH ? "ESRCH" : "errno", strerror(err));
	fflush(stdout);
	return err ? 1 : 0;
}

static unsigned runmask_now(unsigned *inherit)
{
	int n = RMSK_SIZE(_syspage_ptr->num_cpu);
	struct { int size; unsigned m[2 * 8]; } r;
	memset(&r, 0, sizeof r);
	r.size = n;
	ThreadCtl(_NTO_TCTL_RUNMASK_GET_AND_SET_INHERIT, &r);
	if (inherit) *inherit = r.m[n];
	return r.m[0];
}

static void *thr(void *p) { *(unsigned *)p = runmask_now(NULL); return NULL; }

static void show(void)
{
	int pol; struct sched_param sp;
	pthread_getschedparam(pthread_self(), &pol, &sp);
	unsigned inh, rm = runmask_now(&inh), trm = 0;
	pthread_t t; pthread_create(&t, NULL, thr, &trm); pthread_join(t, NULL);
	int pfd[2]; pipe(pfd);
	pid_t c = fork();
	if (c == 0) { unsigned v = runmask_now(NULL); write(pfd[1], &v, sizeof v); _exit(0); }
	unsigned crm = 0; read(pfd[0], &crm, sizeof crm); waitpid(c, NULL, 0);
	uint32_t tid = secpol_type_id();
	const char *tname = NULL;
	secpol_file_t *h = secpol_open(getenv("SECPOL_FILE"), 0);
	if (h && tid != SECPOL_INVALID_TYPE) tname = secpol_get_type_name(h, tid);
	printf("pid=%d uid=%d euid=%d gid=%d type=%s(%d) policy=%s prio=%d", getpid(), getuid(), geteuid(), getgid(),
	       tname ? tname : "-", (int)tid,
	       pol == SCHED_SPORADIC ? "sporadic" : pol == SCHED_FIFO ? "fifo" : pol == SCHED_RR ? "rr" : "other", sp.sched_priority);
	if (pol == SCHED_SPORADIC)
		printf(" low=%d budget=%lldus period=%lldus", sp.sched_ss_low_priority,
		       (long long)timespec2nsec(&sp.sched_ss_init_budget) / 1000, (long long)timespec2nsec(&sp.sched_ss_repl_period) / 1000);
	printf(" runmask=%x inherit=%x newthread=%x forkchild=%x\n", rm, inh, trm, crm);
	fflush(stdout);
}

int main(int argc, char **argv)
{
	if (argc < 2) { fprintf(stderr, "usage: ctlprobe show|setprio P|clockset|kill PID|open PATH [r|w]|ls DIR|as PID [r|w]|hold PID|spin\n"); return 2; }
	const char *c = argv[1];
	char buf[300];
	if (!strcmp(c, "show")) { show(); return 0; }
	if (!strcmp(c, "napspin") && argc > 2) {
		/* napspin SECS: sleep 20 ms on a timer, then spin SECS of wall time from the wake */
		struct timespec d = { 0, 20000000 }; nanosleep(&d, NULL);
		struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
		uint64_t end = timespec2nsec(&t) + (uint64_t)(atof(argv[2]) * 1e9);
		do clock_gettime(CLOCK_MONOTONIC, &t); while (timespec2nsec(&t) < end);
		return 0;
	}
	if (!strcmp(c, "spin")) {
		if (argc < 3) for (volatile unsigned long i = 0;; i++);
		/* spin SECS: report priority, CPUs seen and the longest gap (time we were not running) */
		struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
		uint64_t start = timespec2nsec(&t), end = start + (uint64_t)(atof(argv[2]) * 1e9), last = start, gap = 0, gaps100 = 0, cpu[8] = {0};
		for (;;) {
			clock_gettime(CLOCK_MONOTONIC, &t); uint64_t n = timespec2nsec(&t);
			if (n - last > gap) gap = n - last;
			if (n - last > 2000) gaps100++;
			last = n; cpu[SchedGetCpuNum() & 7]++;
			if (n >= end) break;
		}
		int pol; struct sched_param sp; pthread_getschedparam(pthread_self(), &pol, &sp);
		printf("spin: policy %d prio %d samples cpu0 %llu cpu1 %llu, longest gap %llu us, gaps>2us %llu\n", pol, sp.sched_priority,
		       (unsigned long long)cpu[0], (unsigned long long)cpu[1], (unsigned long long)gap / 1000, (unsigned long long)gaps100);
		return 0;
	}
	if (!strcmp(c, "setprio") && argc > 2) {
		struct sched_param sp = { .sched_priority = atoi(argv[2]) };
		snprintf(buf, sizeof buf, "set priority FIFO %s", argv[2]);
		return report(buf, pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp));
	}
	if (!strcmp(c, "clockset")) {
		struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
		return report("set the clock (clock_settime)", clock_settime(CLOCK_REALTIME, &ts) ? errno : 0);
	}
	if (!strcmp(c, "kill") && argc > 2) {
		snprintf(buf, sizeof buf, "signal pid %s", argv[2]);
		return report(buf, kill(atoi(argv[2]), 0) ? errno : 0);
	}
	if (!strcmp(c, "open") && argc > 2) {
		int w = argc > 3 && argv[3][0] == 'w';
		snprintf(buf, sizeof buf, "open %s %s", argv[2], w ? "rw" : "r");
		int fd = open(argv[2], w ? O_RDWR : O_RDONLY);
		int e = fd < 0 ? errno : 0; if (fd >= 0) close(fd);
		return report(buf, e);
	}
	if (!strcmp(c, "ls") && argc > 2) {
		snprintf(buf, sizeof buf, "list %s", argv[2]);
		DIR *d = opendir(argv[2]);
		if (!d) return report(buf, errno);
		int n = 0; while (readdir(d)) n++; closedir(d);
		snprintf(buf, sizeof buf, "list %s (%d entries)", argv[2], n);
		return report(buf, 0);
	}
	if (!strcmp(c, "as") && argc > 2) {
		int w = argc > 3 && argv[3][0] == 'w';
		char p[64]; snprintf(p, sizeof p, "/proc/%s/as", argv[2]);
		snprintf(buf, sizeof buf, "debug-attach %s %s", p, w ? "rw" : "r");
		int fd = open(p, w ? O_RDWR : O_RDONLY);
		int e = fd < 0 ? errno : 0; if (fd >= 0) close(fd);
		return report(buf, e);
	}
	if (!strcmp(c, "hold") && argc > 2) {
		snprintf(buf, sizeof buf, "freeze threads of pid %s", argv[2]);
		int r = ThreadCtlExt_r(atoi(argv[2]), 1, _NTO_TCTL_THREADS_HOLD, NULL);
		if (r == EOK) ThreadCtlExt_r(atoi(argv[2]), 1, _NTO_TCTL_THREADS_CONT, NULL);
		return report(buf, r);
	}
	fprintf(stderr, "ctlprobe: bad command\n");
	return 2;
}
