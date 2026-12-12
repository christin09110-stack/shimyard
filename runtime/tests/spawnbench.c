/* Process start cost: fork+execve+waitpid and posix_spawn+waitpid of a tiny static program.
 * The same source builds as a Linux program (run under shimx) and as a native QNX program.
 * usage: spawnbench PROGRAM [N] */
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include <sys/wait.h>
extern char **environ;
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
int main(int argc, char **argv)
{
	const char *prog = argv[1];
	int n = argc > 2 ? atoi(argv[2]) : 100;
	char *av[] = { (char *)prog, NULL };
	double t0 = now();
	for (int i = 0; i < n; i++) {
		pid_t p = fork();
		if (p == 0) { execve(prog, av, environ); _exit(127); }
		int st; waitpid(p, &st, 0);
		if (!WIFEXITED(st) || WEXITSTATUS(st)) { printf("child failed: %#x\n", st); return 1; }
	}
	double t1 = now();
	for (int i = 0; i < n; i++) {
		pid_t p;
		if (posix_spawn(&p, prog, NULL, NULL, av, environ)) { printf("posix_spawn failed\n"); return 1; }
		int st; waitpid(p, &st, 0);
		if (!WIFEXITED(st) || WEXITSTATUS(st)) { printf("child failed: %#x\n", st); return 1; }
	}
	double t2 = now();
	printf("%s: fork+exec+wait %.0f us, posix_spawn+wait %.0f us (n=%d)\n", prog, (t1 - t0) / n * 1e6, (t2 - t1) / n * 1e6, n);
	return 0;
}
