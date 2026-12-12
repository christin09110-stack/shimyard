/* sitecache.c - remember where the syscall sites of a library are.
 *
 * Finding sites means decoding every instruction of the executable sections (libpython,
 * onnxruntime: tens of MB). The result only depends on the file, so it is kept in
 * /dev/shmem (RAM, until reboot) under a name made of the file's device, inode, mtime and
 * size plus the mapped range. The next process that maps the same range re-applies the list
 * instead of decoding. SHIMX_NOCACHE=1 disables it. */
#include "shimx.h"
#include "x86len.h"
#include <time.h>

struct rec { uint32_t off; uint8_t prev[8]; };
struct coll { unsigned long base; struct rec *v; size_t n, cap; };
static int disabled = -1;
long sc_ns_spent, sc_hits, sc_misses;
static long ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000000L + t.tv_nsec; }

static void name_of(char *b, size_t n, const struct stat *st, long off, unsigned long len)
{
	snprintf(b, n, "/dev/shmem/shimx-sites2.%lx.%lx.%lx.%lx.%lx.%lx", (unsigned long)st->st_dev, (unsigned long)st->st_ino,
		 (unsigned long)st->st_mtime, (unsigned long)st->st_size, (unsigned long)off, len);
}

static void collect(uint64_t va, const uint8_t *prev, void *arg)
{
	struct coll *c = arg;
	if (c->n == c->cap) { c->cap = c->cap ? c->cap * 2 : 256; c->v = realloc(c->v, c->cap * sizeof *c->v); }
	c->v[c->n].off = (uint32_t)(va - c->base);
	memcpy(c->v[c->n].prev, prev, 8);
	c->n++;
	site_add(va, prev, NULL);
}

/* Patch [base, base+len) whose bytes come from `st` at file offset `off`. `scan` decodes the
 * range and reports each site through the callback it is given. Returns the number of sites. */
long sites_cached(const struct stat *st, long off, unsigned long len, unsigned char *base,
		  void (*scan)(void *ctx, site_cb cb, void *cbarg), void *ctx, int *hit)
{
	long t0 = ns();
	if (disabled < 0) disabled = getenv("SHIMX_NOCACHE") != NULL;
	char name[160];
	*hit = 0;
	if (!disabled && st) {
		name_of(name, sizeof name, st, off, len);
		int fd = open(name, O_RDONLY);
		if (fd >= 0) {
			struct stat cs; fstat(fd, &cs);
			struct rec *v = malloc(cs.st_size + 1);
			ssize_t r = read(fd, v, cs.st_size);
			close(fd);
			if (r == cs.st_size && r % sizeof *v == 0) {
				size_t n = r / sizeof *v;
				for (size_t i = 0; i < n; i++)
					if (base[v[i].off] == 0x0f && base[v[i].off + 1] == 0x05) site_add((uint64_t)base + v[i].off, v[i].prev, NULL);
				free(v);
				*hit = 1;
				sc_hits++; sc_ns_spent += ns() - t0;
				return n;
			}
			free(v);
		}
	}
	struct coll c = { (unsigned long)base, NULL, 0, 0 };
	scan(ctx, collect, &c);
	if (!disabled && st) {
		/* one write() into a new object (rename is not available on /dev/shmem) */
		int fd = open(name, O_WRONLY | O_CREAT | O_EXCL, 0644);
		if (fd >= 0) {
			ssize_t want = c.n * sizeof *c.v;
			if (write(fd, c.v, want) != want) unlink(name);
			close(fd);
		}
	}
	free(c.v);
	sc_misses++; sc_ns_spent += ns() - t0;
	return c.n;
}
