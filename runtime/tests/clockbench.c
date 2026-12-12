/* clock_gettime cost (Linux program). Static glibc uses the vDSO when AT_SYSINFO_EHDR is set. */
#include <stdio.h>
#include <time.h>
#include <sys/time.h>
int main(void)
{
	struct timespec a, b, t; long n = 1000000;
	clock_gettime(CLOCK_MONOTONIC, &a);
	for (long i = 0; i < n; i++) clock_gettime(CLOCK_MONOTONIC, &t);
	clock_gettime(CLOCK_MONOTONIC, &b);
	double ns = ((b.tv_sec - a.tv_sec) * 1e9 + (b.tv_nsec - a.tv_nsec)) / n;
	struct timeval tv; gettimeofday(&tv, NULL);
	printf("clock_gettime(MONOTONIC): %.1f ns/call; gettimeofday %ld; time %ld\n", ns, (long)tv.tv_sec, (long)time(NULL));
	return 0;
}
