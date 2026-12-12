/* Linux test program. gcc -static -DLINK='"static"' / gcc -DLINK='"dynamic"' */
#include <stdio.h>
#include <unistd.h>
#include <errno.h>
int main(int argc, char **argv) {
	errno = 0;   /* errno lives in TLS: exercises %fs */
	printf("hello from Linux x86_64 glibc (%s), argc=%d argv0=%s pid=%d\n", LINK, argc, argv[0], getpid());
	return 0;
}
