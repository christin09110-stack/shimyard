/* qspawn N PROG [ARGS]: native QNX, N times posix_spawn + waitpid. Measures the path the proposed
 * shimx vfork+execve fast path would take (QNX posix_spawn of shimx, no fork copy). */
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <time.h>
extern char **environ;
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
int main(int argc, char **argv)
{
	int n = atoi(argv[1]);
	double t0 = now();
	for (int i = 0; i < n; i++) {
		pid_t p; int st;
		if (posix_spawn(&p, argv[2], NULL, NULL, argv + 2, environ) || waitpid(p, &st, 0) < 0 || !WIFEXITED(st) || WEXITSTATUS(st)) { fprintf(stderr, "round %d failed\n", i); return 1; }
	}
	double dt = now() - t0;
	printf("posix_spawn+wait of %s: %d rounds, %.1f us each\n", argv[2], n, dt / n * 1e6);
	return 0;
}
