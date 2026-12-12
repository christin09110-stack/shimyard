/* sysbench: Linux program. Times raw getpid syscalls (no libc caching). Build: gcc -static -O2 */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
static long raw_getpid(void) { long r; __asm__ volatile("syscall" : "=a"(r) : "a"(39L) : "rcx", "r11", "memory"); return r; }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
int main(int argc, char **argv) {
	long n = argc > 1 ? atol(argv[1]) : 200000;
	long s = 0;
	for (int i = 0; i < 1000; i++) s += raw_getpid();
	double t0 = now();
	for (long i = 0; i < n; i++) s += raw_getpid();
	double t1 = now();
	printf("getpid x %ld: %.1f ns/call (pid %ld)\n", n, (t1 - t0) / n * 1e9, raw_getpid());
	return s == 0;
}
