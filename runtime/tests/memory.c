/* Memory test (Linux program): lazy commit, mprotect guard pages, mremap, MAP_SHARED across fork,
 * read() into untouched memory, malloc of many large blocks. Prints "memory: PASS". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/wait.h>

static int failures;
static sigjmp_buf jb;
#define CHECK(name, cond) do { int _ok = (cond); printf("%-38s %s\n", name, _ok ? "ok" : "FAIL"); if (!_ok) failures++; } while (0)
static void on_segv(int s) { (void)s; siglongjmp(jb, 1); }

int main(void)
{
	size_t big = 3UL << 30;                       /* 3 GiB on a 1 GiB machine */
	char *p = mmap(NULL, big, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	CHECK("mmap 3 GiB anonymous", p != MAP_FAILED);
	int ok = 1;
	for (size_t off = 0; off < big; off += 256UL << 20) { p[off] = 1; if (p[off + 4096] != 0) ok = 0; }
	p[big - 1] = 7;
	CHECK("touch 13 spots, zero-filled", ok && p[big - 1] == 7);

	mprotect(p, 4096, PROT_NONE);
	signal(SIGSEGV, on_segv);
	int caught = 0;
	if (sigsetjmp(jb, 1) == 0) { volatile char c = p[10]; (void)c; } else caught = 1;
	CHECK("PROT_NONE guard page faults", caught);
	munmap(p, big);

	int fd = open("/proc/self/exe", O_RDONLY);
	if (fd < 0) fd = open("/dev/zero", O_RDONLY);
	char *q = mmap(NULL, 4UL << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	ssize_t n = read(fd, q + (2UL << 20), 100000);
	CHECK("read() into untouched lazy memory", n > 0);
	close(fd);

	char *r = mmap(NULL, 1UL << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	strcpy(r, "kept across mremap");
	char *r2 = mremap(r, 1UL << 20, 64UL << 20, MREMAP_MAYMOVE);
	r2[(64UL << 20) - 1] = 1;
	CHECK("mremap 1 MiB -> 64 MiB keeps data", r2 != MAP_FAILED && !strcmp(r2, "kept across mremap"));

	long *sh = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	*sh = 1;
	pid_t c = fork();
	if (c == 0) { *sh = 42; _exit(0); }
	waitpid(c, NULL, 0);
	CHECK("MAP_SHARED anonymous seen across fork", *sh == 42);

	void *blocks[64]; ok = 1;
	for (int i = 0; i < 64; i++) { blocks[i] = malloc(32UL << 20); if (!blocks[i]) ok = 0; else ((char *)blocks[i])[0] = 1; }
	for (int i = 0; i < 64; i++) free(blocks[i]);
	CHECK("malloc 64 x 32 MiB (2 GiB) touched once", ok);

	printf("memory: %s\n", failures ? "FAIL" : "PASS");
	return failures != 0;
}
