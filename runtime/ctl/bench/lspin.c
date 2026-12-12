/* lspin SECS [NAME]: Linux x86_64 program (static). Counts loop iterations for SECS seconds of wall
 * time and prints the rate: the Linux program's own throughput inside its CPU budget. */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
int main(int argc, char **argv)
{
	double secs = argc > 1 ? atof(argv[1]) : 5, t0 = now(), t;
	unsigned long n = 0;
	do { for (volatile int i = 0; i < 100000; i++) ; n++; t = now(); } while (t - t0 < secs);
	printf("lspin %s: %.1f Mloops/s over %.2f s\n", argc > 2 ? argv[2] : "", n * 0.1 / (t - t0), t - t0);
	fflush(stdout);
	return 0;
}
