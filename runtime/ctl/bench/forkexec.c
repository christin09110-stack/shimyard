/* forkexec N PROG: N times fork + execve(PROG) + waitpid; prints us per round trip.
 * Built twice from this one file: for Linux (gcc -static, runs under shimx) and for QNX (qcc). */
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef USE_VFORK
#define FORK vfork
#define WHAT "vfork"
#else
#define FORK fork
#define WHAT "fork"
#endif
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
int main(int argc, char **argv)
{
	int n = argc > 1 ? atoi(argv[1]) : 100;
	char *prog = argc > 2 ? argv[2] : "./ltiny";
	char *av[] = { prog, NULL }, *ev[] = { NULL };
	double t0 = now();
	for (int i = 0; i < n; i++) {
		pid_t p = FORK();
		if (p == 0) { execve(prog, av, ev); _exit(127); }
		int st; if (p < 0 || waitpid(p, &st, 0) < 0 || !WIFEXITED(st) || WEXITSTATUS(st)) { fprintf(stderr, "round %d failed\n", i); return 1; }
	}
	double dt = now() - t0;
	printf("%s+exec+wait of %s: %d rounds, %.1f us each\n", WHAT, prog, n, dt / n * 1e6);
	return 0;
}
