/*
 * shimctl: start a program (normally `shimx [-r ROOT] linux-program ...`) inside a QNX
 * resource and security envelope. The envelope is applied by one posix_spawn() with
 * POSIX_SPAWN_EXEC, so shimctl is replaced by the program: same pid, nothing left behind,
 * and every limit below is held by the QNX kernel or process manager, not by shimx.
 *
 *   --cpus MASK        runmask (hex). Set as runmask AND inherit mask: every thread the app
 *                      creates and every child it forks stays on these CPUs.
 *   --max-prio P       priority ceiling. Deny + lock the PRIORITY ability (inherited), so the
 *                      app can never go above procnto's unprivileged ceiling (-P, default 63);
 *                      if P is above that ceiling, PRIORITY is allowed only for the subrange 1..P.
 *                      The start priority is clamped to P as well.
 *   --prio P[f|r|o]    start priority and policy (FIFO, round robin, other). Default: 10o.
 *   --budget PCT       CPU budget: SCHED_SPORADIC. The app runs at its priority for PCT% of
 *                      each period and at --low-prio for the rest of the period.
 *   --period MS        sporadic replenishment period in ms (default 10).
 *   --low-prio P       priority once the budget is used up (default 1: only idle CPU).
 *   --uid U[:G]        run as this QNX user (and group).
 *   --type NAME        run as this secpol type (exact type name).
 *   --policy PATH      secpol policy file used to resolve --type (default /proc/boot/secpol.bin).
 *   --drop             deny + lock QNX abilities a Linux program never needs (IO, interrupts,
 *                      physical memory, clock set, reboot, pathspace, trace, cross-process
 *                      debug/memory read, ...). Inherited by all children.
 *   --show             print the envelope to stderr before starting.
 *   --pid PID          instead of starting a program, impose --cpus/--prio/--budget from outside on
 *                      every thread of the running process PID (SchedSet + ThreadCtlExt runmask).
 *   --watch MS         with --pid: re-check every MS ms and also catch threads created later,
 *                      until the process exits.
 *
 * Build: qcc -Vgcc_ntox86_64 -O2 -Wall -o shimctl shimctl.c -lsecpol
 */
#include <errno.h>
#include <limits.h>
#include <sched.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/neutrino.h>
#include <sys/procmgr.h>
#include <sys/syspage.h>
#include <secpol/secpol.h>
#include <devctl.h>
#include <fcntl.h>
#include <sys/procfs.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

static void usage(void)
{
	fprintf(stderr,
	    "usage: shimctl [--cpus MASK] [--max-prio P] [--prio P[f|r|o]] [--budget PCT [--period MS] [--low-prio P]]\n"
	    "               [--uid U[:G]] [--type NAME [--policy PATH]] [--drop] [--show] [--] program [args...]\n");
	exit(2);
}

/* Abilities a Linux program under shimx never needs (QNX names). Denied for root and
 * non-root, locked so the app cannot take them back, inherited by children. */
static const unsigned drop_list[] = {
	PROCMGR_AID_IO, PROCMGR_AID_INTERRUPT, PROCMGR_AID_MEM_PHYS, PROCMGR_AID_MEM_ADD,
	PROCMGR_AID_MEM_SPECIAL, PROCMGR_AID_MEM_PEER, PROCMGR_AID_CLOCKSET, PROCMGR_AID_REBOOT,
	PROCMGR_AID_POWER, PROCMGR_AID_CPUMODE, PROCMGR_AID_RUNSTATE, PROCMGR_AID_CONFSET,
	PROCMGR_AID_RSRCDBMGR, PROCMGR_AID_PATHSPACE, PROCMGR_AID_TRACE, PROCMGR_AID_XPROCESS_DEBUG,
	PROCMGR_AID_XPROCESS_MEM_READ, PROCMGR_AID_XPROCESS_ABLE, PROCMGR_AID_MOUNTIFS, PROCMGR_AID_SWAP,
	PROCMGR_AID_KPIPE_CREATE, PROCMGR_AID_PRIVREG, PROCMGR_AID_HYP, PROCMGR_AID_RUNSTATE_BURST,
};

/* Apply policy/params (and runmask) to every thread of pid; returns threads changed, -1 if gone. */
static int impose(pid_t pid, int policy, const struct sched_param *sp, uint64_t cpus, int verbose)
{
	char path[64]; snprintf(path, sizeof path, "/proc/%d/ctl", pid);
	int fd = open(path, O_RDONLY);
	if (fd < 0) return -1;
	int changed = 0;
	procfs_status st;
	for (int tid = 1;; tid = st.tid + 1) {
		memset(&st, 0, sizeof st); st.tid = tid;
		if (devctl(fd, DCMD_PROC_TIDSTATUS, &st, sizeof st, NULL) != EOK) break;
		int cur_pol; struct sched_param cur;
		if (SchedGet_r(pid, st.tid, &cur) >= 0) cur_pol = SchedGet(pid, st.tid, &cur); else cur_pol = -1;
		if (cur_pol != policy || cur.sched_priority != sp->sched_priority) {
			struct sched_param p = *sp;
			int r = SchedSet_r(pid, st.tid, policy, &p);
			if (verbose) fprintf(stderr, "shimctl: pid %d tid %d: policy %d prio %d -> policy %d prio %d: %s\n", pid, st.tid, cur_pol, cur.sched_priority, policy, sp->sched_priority, r == EOK ? "ok" : strerror(r));
			if (r == EOK) changed++;
		}
		if (cpus) ThreadCtlExt_r(pid, st.tid, _NTO_TCTL_RUNMASK, (void *)(uintptr_t)cpus);
	}
	close(fd);
	return changed;
}

static int parse_prio(const char *s, int *prio, int *policy)
{
	char *end;
	long p = strtol(s, &end, 10);
	if (end == s || p < 1 || p > 255) return -1;
	*prio = (int)p;
	switch (*end) {
	case 0: break;
	case 'f': *policy = SCHED_FIFO; break;
	case 'r': *policy = SCHED_RR; break;
	case 'o': *policy = SCHED_OTHER; break;
	default: return -1;
	}
	return 0;
}

int main(int argc, char **argv)
{
	uint64_t cpus = 0;
	int max_prio = 0, prio = 10, policy = SCHED_OTHER, low_prio = 1, show = 0, drop = 0;
	double budget = 0, period_ms = 10;
	long uid = -1, gid = -1;
	const char *type = NULL, *policy_file = NULL;
	pid_t target = 0; int watch_ms = 0;
	int i;

	for (i = 1; i < argc && argv[i][0] == '-'; i++) {
		const char *a = argv[i], *v = (i + 1 < argc) ? argv[i + 1] : NULL;
		if (!strcmp(a, "--")) { i++; break; }
		else if (!strcmp(a, "--show")) show = 1;
		else if (!strcmp(a, "--drop")) drop = 1;
		else if (!v) usage();
		else if (!strcmp(a, "--cpus")) { cpus = strtoull(v, NULL, 16); i++; }
		else if (!strcmp(a, "--max-prio")) { max_prio = atoi(v); i++; }
		else if (!strcmp(a, "--prio")) { if (parse_prio(v, &prio, &policy)) usage(); i++; }
		else if (!strcmp(a, "--budget")) { budget = atof(v); i++; }
		else if (!strcmp(a, "--period")) { period_ms = atof(v); i++; }
		else if (!strcmp(a, "--low-prio")) { low_prio = atoi(v); i++; }
		else if (!strcmp(a, "--type")) { type = v; i++; }
		else if (!strcmp(a, "--pid")) { target = atoi(v); i++; }
		else if (!strcmp(a, "--watch")) { watch_ms = atoi(v); i++; }
		else if (!strcmp(a, "--policy")) { policy_file = v; i++; }
		else if (!strcmp(a, "--uid")) {
			char *end; uid = strtol(v, &end, 10); gid = (*end == ':') ? strtol(end + 1, NULL, 10) : uid; i++;
		} else usage();
	}
	if (i >= argc && !target) usage();
	if (budget < 0 || budget > 100 || period_ms <= 0) usage();

	posix_spawnattr_t at;
	posix_spawnattr_init(&at);
	uint32_t xflags = POSIX_SPAWN_EXEC | POSIX_SPAWN_SEARCH_PATH;

	/* 1. CPUs: runmask + inherit mask for the new image (all threads, all children). */
	if (cpus) {
		uint64_t all = (_syspage_ptr->num_cpu >= 64) ? ~0ULL : ((1ULL << _syspage_ptr->num_cpu) - 1);
		if (!(cpus & all)) { fprintf(stderr, "shimctl: --cpus %llx names no CPU of this system (%d CPUs)\n", (unsigned long long)cpus, _syspage_ptr->num_cpu); return 2; }
		cpus &= all;
		pthread_spawnattr_setrunmask_np(&at, cpus);
		xflags |= POSIX_SPAWN_EXPLICIT_CPU;
	}

	/* 2. Priority ceiling: clamp the start priority, then lock the PRIORITY ability. */
	if (max_prio) {
		if (prio > max_prio) prio = max_prio;
		if (low_prio > max_prio) low_prio = max_prio;
	}

	/* 3. Scheduling: plain policy, or SCHED_SPORADIC for a budget. */
	struct sched_param sp;
	memset(&sp, 0, sizeof sp);
	sp.sched_priority = prio;
	if (budget > 0 && budget < 100) {
		uint64_t per_ns = (uint64_t)(period_ms * 1e6), bud_ns = (uint64_t)(period_ms * 1e6 * budget / 100.0);
		policy = SCHED_SPORADIC;
		sp.sched_ss_low_priority = low_prio < prio ? low_prio : prio - 1;
		sp.sched_ss_max_repl = 32;
		nsec2timespec(&sp.sched_ss_repl_period, per_ns);
		nsec2timespec(&sp.sched_ss_init_budget, bud_ns);
	}
	if (target) {
		/* From outside, on a running process: kernel-side the same budget, applied per thread. */
		int total = 0, r;
		do {
			r = impose(target, policy, &sp, cpus, show);
			if (r > 0) total += r;
			if (watch_ms) { struct timespec d = { watch_ms / 1000, (watch_ms % 1000) * 1000000L }; nanosleep(&d, NULL); }
		} while (watch_ms && r >= 0);
		if (r < 0 && !total) { fprintf(stderr, "shimctl: no process %d\n", target); return 1; }
		fprintf(stderr, "shimctl: pid %d: %d thread changes applied\n", target, total);
		return 0;
	}
	posix_spawnattr_setschedpolicy(&at, policy);
	posix_spawnattr_setschedparam(&at, &sp);
	xflags |= POSIX_SPAWN_SETSCHEDULER | POSIX_SPAWN_SETSCHEDPARAM;

	/* 4. Identity and security type, applied by procnto as part of the spawn. */
	if (uid >= 0) { posix_spawnattr_setcred(&at, (uid_t)uid, (gid_t)gid); xflags |= POSIX_SPAWN_SETCRED; }
	uint32_t type_id = SECPOL_INVALID_TYPE;
	if (type) {
		secpol_file_t *h = secpol_open(policy_file, 0);
		if (!h) { fprintf(stderr, "shimctl: cannot open security policy %s: %s\n", policy_file ? policy_file : SECPOL_DEFAULT_POLICY_FILE, strerror(errno)); return 3; }
		type_id = secpol_get_type_id(h, type);
		if (type_id == SECPOL_INVALID_TYPE) { fprintf(stderr, "shimctl: no type %s in the policy\n", type); return 3; }
		posix_spawnattr_settypeid(&at, type_id);
		xflags |= POSIX_SPAWN_SETTYPEID;
		secpol_close(h);
	}

	/* 5. Abilities (inherited across the exec and by every child, locked). */
	if (max_prio) {
		int r;
		if (max_prio < 64)
			r = procmgr_ability(0, PROCMGR_ADN_ROOT | PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AOP_INHERIT_YES | PROCMGR_AID_PRIORITY, PROCMGR_AID_EOL);
		else
			r = procmgr_ability(0, PROCMGR_ADN_ROOT | PROCMGR_ADN_NONROOT | PROCMGR_AOP_ALLOW | PROCMGR_AOP_SUBRANGE | PROCMGR_AOP_LOCK | PROCMGR_AOP_INHERIT_YES | PROCMGR_AID_PRIORITY,
			                    (uint64_t)1, (uint64_t)max_prio, PROCMGR_AID_EOL);
		if (r) { fprintf(stderr, "shimctl: priority ceiling: procmgr_ability: %s\n", strerror(r)); return 3; }
	}
	if (drop) {
		for (size_t k = 0; k < sizeof drop_list / sizeof drop_list[0]; k++) {
			int r = procmgr_ability(0, PROCMGR_ADN_ROOT | PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AOP_INHERIT_YES | drop_list[k], PROCMGR_AID_EOL);
			if (r) { fprintf(stderr, "shimctl: drop ability %u: %s\n", drop_list[k], strerror(r)); return 3; }
		}
	}

	if (show) {
		fprintf(stderr, "shimctl: cpus=%llx prio=%d policy=%s", (unsigned long long)cpus, prio,
		        policy == SCHED_SPORADIC ? "sporadic" : policy == SCHED_FIFO ? "fifo" : policy == SCHED_RR ? "rr" : "other");
		if (policy == SCHED_SPORADIC)
			fprintf(stderr, " budget=%.1f%% of %.1fms low=%d", budget, period_ms, sp.sched_ss_low_priority);
		if (max_prio) fprintf(stderr, " max-prio=%d", max_prio);
		if (uid >= 0) fprintf(stderr, " uid=%ld:%ld", uid, gid);
		if (type) fprintf(stderr, " type=%s(%u)", type, type_id);
		if (drop) fprintf(stderr, " abilities=dropped");
		fprintf(stderr, " exec=%s\n", argv[i]);
	}

	/* Tell shimx about the envelope: it must keep a
	 * Linux sched_setscheduler/setpriority inside it instead of trading SCHED_SPORADIC for FIFO. */
	{ char b[32];
	  if (max_prio) { snprintf(b, sizeof b, "%d", max_prio < 64 ? 63 : max_prio); setenv("SHIMX_PRIO_CEILING", b, 1); }
	  if (policy == SCHED_SPORADIC) setenv("SHIMX_SCHED_LOCKED", "sporadic", 1);
	  if (cpus) { snprintf(b, sizeof b, "%llx", (unsigned long long)cpus); setenv("SHIMX_RUNMASK", b, 1); } }

	posix_spawnattr_setxflags(&at, xflags);
	pid_t pid;
	int r = posix_spawnp(&pid, argv[i], NULL, &at, argv + i, environ);
	/* With POSIX_SPAWN_EXEC we only get here on failure. */
	fprintf(stderr, "shimctl: exec %s: %s\n", argv[i], strerror(r ? r : errno));
	return 127;
}
