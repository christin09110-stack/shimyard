/* sys_mem.c - mmap, mprotect, munmap, mremap, brk, and the lazy-commit layer.
 *
 * QNX commits anonymous memory when it is mapped; Linux programs reserve far more than
 * they touch (thread stacks, malloc arenas, GC heaps). A large private anonymous mapping
 * is therefore reserved PROT_NONE and its pages are committed on first touch: the SIGSEGV
 * handler calls lazy_fault(), which mprotects a 64 KiB chunk to the protection the program
 * asked for. Each region keeps a protection byte per page so mprotect/munmap by the program
 * stay exact. A QNX call that hits an uncommitted page fails with EFAULT instead of faulting;
 * the dispatcher then commits the argument buffers and retries (lazy_commit_range). */
#include "shimx.h"

#define LAZY_MIN (1UL << 20)          /* anonymous private mappings from 1 MiB up are lazy */
#define CHUNK (16 * PG)
#define P_GONE 0x80                   /* page unmapped by the program */
#define P_COMMIT 0x40                 /* page committed */

struct lazy { unsigned long a, len; unsigned char *pp; struct lazy *next; };
static struct lazy *lazies;
static pthread_mutex_t lz_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned long brk_start, brk_cur, brk_end;

static int lxprot_q(int lp) { return prot_l2q(lp); }

static struct lazy *lazy_find(unsigned long addr)
{
	for (struct lazy *z = lazies; z; z = z->next)
		if (addr >= z->a && addr < z->a + z->len) return z;
	return NULL;
}

static void *lazy_reserve(void *hint, unsigned long len, int lprot, int fixed)
{
	void *p = mmap(hint, len, PROT_NONE, MAP_PRIVATE | MAP_ANON | (fixed ? MAP_FIXED : 0), -1, 0);
	if (p == MAP_FAILED) return p;
	struct lazy *z = malloc(sizeof *z);
	z->a = (unsigned long)p; z->len = len;
	z->pp = malloc(len / PG);
	memset(z->pp, lprot & 7, len / PG);
	pthread_mutex_lock(&lz_lock);
	z->next = lazies; lazies = z;
	pthread_mutex_unlock(&lz_lock);
	return p;
}

/* commit pages [i, j) of z with their own protections (lock held) */
static void commit_pages(struct lazy *z, unsigned long i, unsigned long j)
{
	while (i < j) {
		if ((z->pp[i] & (P_GONE | P_COMMIT)) || !(z->pp[i] & 7)) { i++; continue; }
		unsigned long k = i;
		while (k < j && !(z->pp[k] & (P_GONE | P_COMMIT)) && (z->pp[k] & 7) == (z->pp[i] & 7)) k++;
		mprotect((void *)(z->a + i * PG), (k - i) * PG, lxprot_q(z->pp[i] & 7));
		for (unsigned long m = i; m < k; m++) z->pp[m] |= P_COMMIT;
		i = k;
	}
}

int lazy_fault(unsigned long addr)
{
	int ok = 0;
	pthread_mutex_lock(&lz_lock);
	struct lazy *z = lazy_find(addr);
	if (z) {
		unsigned long pg = (addr - z->a) / PG;
		if ((z->pp[pg] & P_COMMIT) && (z->pp[pg] & 7)) ok = 2;   /* another thread committed it meanwhile */
		else if (!(z->pp[pg] & (P_GONE | P_COMMIT)) && (z->pp[pg] & 7)) {
			unsigned long c0 = (PGDN(addr) & ~(CHUNK - 1)), c1 = c0 + CHUNK;
			if (c0 < z->a) c0 = z->a;
			if (c1 > z->a + z->len) c1 = z->a + z->len;
			commit_pages(z, (c0 - z->a) / PG, (c1 - z->a) / PG);
			ok = 1;
		}
	}
	pthread_mutex_unlock(&lz_lock);
	return ok;
}

void lazy_describe(unsigned long addr)
{
	struct lazy *z = lazy_find(addr);
	if (!z) { fprintf(stderr, "shimx:   %#lx is in no lazy region\n", addr); return; }
	unsigned long pg = (addr - z->a) / PG;
	fprintf(stderr, "shimx:   %#lx in lazy region %#lx+%#lx, page %lu state %#x (prev %#x next %#x)\n", addr, z->a, z->len, pg,
		z->pp[pg], pg ? z->pp[pg - 1] : 0xff, pg + 1 < z->len / PG ? z->pp[pg + 1] : 0xff);
}

int lazy_commit_range(unsigned long a, unsigned long len)
{
	int n = 0;
	pthread_mutex_lock(&lz_lock);
	for (struct lazy *z = lazies; z; z = z->next) {
		unsigned long s = a > z->a ? a : z->a, e = a + len < z->a + z->len ? a + len : z->a + z->len;
		if (s >= e) continue;
		commit_pages(z, (PGDN(s) - z->a) / PG, (PGUP(e) - z->a) / PG);
		n++;
	}
	pthread_mutex_unlock(&lz_lock);
	return n;
}

/* the program changed protections or unmapped: keep the per-page view exact */
static void lazy_update(unsigned long a, unsigned long len, int lprot, int gone)
{
	pthread_mutex_lock(&lz_lock);
	for (struct lazy *z = lazies; z; z = z->next) {
		unsigned long s = a > z->a ? a : z->a, e = a + len < z->a + z->len ? a + len : z->a + z->len;
		if (s >= e) continue;
		for (unsigned long i = (PGDN(s) - z->a) / PG; i < (PGUP(e) - z->a) / PG; i++) {
			if (gone) z->pp[i] = P_GONE;
			else if (!(z->pp[i] & P_GONE)) z->pp[i] = (z->pp[i] & P_COMMIT) | (lprot & 7);
		}
	}
	pthread_mutex_unlock(&lz_lock);
}

/* mprotect for the program: committed pages change now, the rest when touched. The range may
 * cover several lazy regions and ordinary mappings: each page is handled by what it belongs to. */
static long guest_mprotect(unsigned long a, unsigned long len, int lprot)
{
	if (a & (PG - 1)) return -LX_EINVAL;
	len = PGUP(len);
	int q = lprot & 7 ? prot_l2q(lprot) : PROT_NONE;
	unsigned long p = a, end = a + len;
	pthread_mutex_lock(&lz_lock);
	while (p < end) {
		struct lazy *z = lazy_find(p);
		if (!z) {   /* run of ordinary pages up to the next lazy region */
			unsigned long stop = end;
			for (struct lazy *y = lazies; y; y = y->next) if (y->a > p && y->a < stop) stop = y->a;
			if (mprotect((void *)p, stop - p, q) < 0) { int e = errno; pthread_mutex_unlock(&lz_lock); return lx_err(e); }
			p = stop;
			continue;
		}
		unsigned long stop = end < z->a + z->len ? end : z->a + z->len;
		for (; p < stop; p += PG) {
			unsigned long i = (p - z->a) / PG;
			if (z->pp[i] & P_GONE) continue;
			z->pp[i] = (z->pp[i] & P_COMMIT) | (lprot & 7);
			if (z->pp[i] & P_COMMIT) mprotect((void *)p, PG, q);
		}
	}
	pthread_mutex_unlock(&lz_lock);
	return 0;
}

static long guest_munmap(unsigned long a, unsigned long len)
{
	if (munmap((void *)a, len) < 0) return lx_err(errno);
	lazy_update(a, PGUP(len), 0, 1);
	return 0;
}

static long sys_mmap(unsigned long addr, unsigned long len, long prot, long flags, long fd, long off)
{
	int qp = prot_l2q(prot);
	int fixed = (flags & LX_MAP_FIXED) ? MAP_FIXED : 0;
	void *p;
	if (!len) return -LX_EINVAL;
	len = PGUP(len);
	if ((flags & LX_MAP_32BIT) && !addr) addr = 0x40000000;
	if (fixed) lazy_update(addr, len, 0, 1);      /* MAP_FIXED replaces whatever was there */
	if (!(flags & LX_MAP_ANONYMOUS) && !(flags & LX_MAP_SHARED)) {
		/* Private file mapping: anonymous memory filled with pread. Handles mappings that run
		 * past EOF (QNX refuses those; ld.so maps a whole library span from its first segment)
		 * and lets executable code be patched before it can run. */
		struct stat st;
		if (fstat(fd, &st) < 0) return lx_err(errno);
		p = mmap((void *)addr, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | fixed, -1, 0);
		if (p == MAP_FAILED) return lx_err(errno);
		long avail = st.st_size - off;
		if (avail > (long)len) avail = len;
		if (avail > 0 && pread(fd, p, avail, off) < 0) { int e = errno; munmap(p, len); return lx_err(e); }
		if (prot & LX_PROT_EXEC) patch_file_mapping(fd, p, len, off);
		if (qp != (PROT_READ | PROT_WRITE)) mprotect(p, len, qp ? qp : PROT_NONE);
	} else if ((flags & LX_MAP_ANONYMOUS) && !(flags & LX_MAP_SHARED) && len >= LAZY_MIN) {
		p = lazy_reserve((void *)addr, len, prot, fixed);
		if (p == MAP_FAILED) return lx_err(errno);
	} else {
		int qf = ((flags & LX_MAP_SHARED) ? MAP_SHARED : MAP_PRIVATE) | fixed;
		if (flags & LX_MAP_ANONYMOUS) qf |= MAP_ANON;
		p = mmap((void *)addr, len, qp, qf, (flags & LX_MAP_ANONYMOUS) ? -1 : (int)fd, off);
		if (p == MAP_FAILED) return lx_err(errno);
	}
	if ((flags & LX_MAP_FIXED_NOREPLACE) && p != (void *)addr) { guest_munmap((unsigned long)p, len); return -LX_EEXIST; }
	return (long)p;
}

#define LX_MREMAP_MAYMOVE 1
#define LX_MREMAP_FIXED 2

static long sys_mremap(unsigned long old, unsigned long osz, unsigned long nsz, long flags, unsigned long naddr)
{
	osz = PGUP(osz); nsz = PGUP(nsz);
	if (old & (PG - 1) || !nsz) return -LX_EINVAL;
	if (flags & LX_MREMAP_FIXED) return -LX_EINVAL;
	(void)naddr;
	if (nsz <= osz) { if (nsz < osz) guest_munmap(old + nsz, osz - nsz); return old; }
	struct lazy *z;
	pthread_mutex_lock(&lz_lock);
	z = lazy_find(old);
	pthread_mutex_unlock(&lz_lock);
	int lp = 3;
	if (z) lp = z->pp[(old - z->a) / PG] & 7;
	/* grow in place if the next range is free */
	void *p = mmap((void *)(old + osz), nsz - osz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	if (p == (void *)(old + osz)) {
		if (lp != 3) mprotect(p, nsz - osz, prot_l2q(lp));
		return old;
	}
	if (p != MAP_FAILED) munmap(p, nsz - osz);
	if (!(flags & LX_MREMAP_MAYMOVE)) return -LX_ENOMEM;
	long n = sys_mmap(0, nsz, lp, LX_MAP_PRIVATE | LX_MAP_ANONYMOUS, -1, 0);
	if (n < 0) return n;
	if (z) lazy_commit_range(n, osz);
	memcpy((void *)n, (void *)old, osz);
	guest_munmap(old, osz);
	return n;
}

static long sys_brk(unsigned long want)
{
	if (!want || want < brk_start) return brk_cur;
	if (want > brk_end) return brk_cur;
	unsigned long have = PGUP(brk_cur), need = PGUP(want);
	if (need > have && mprotect((void *)have, need - have, PROT_READ | PROT_WRITE) < 0) return brk_cur;
	if (want < brk_cur) {
		/* Linux drops the pages of a shrinking heap and a later grow gets zero pages; glibc's
		 * calloc relies on it (found by the runtime/gpu work with moderngl). */
		if (need < have) mmap((void *)need, have - need, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
		memset((void *)want, 0, need - want);
	}
	brk_cur = want;
	return brk_cur;
}

void brk_init(unsigned long end)
{
	brk_start = brk_cur = PGUP(end);
	void *br = mmap((void *)brk_start, 256UL << 20, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
	if (br != (void *)brk_start && br != MAP_FAILED) brk_start = brk_cur = (unsigned long)br;   /* the heap may start anywhere: programs ask brk(0) */
	brk_end = br == MAP_FAILED ? brk_start : brk_start + (256UL << 20);
}

/* stack for a Linux program: reserved lazily, the top 64 KiB committed */
void *guest_alloc_stack(size_t sz)
{
	void *p = lazy_reserve(NULL, sz, LX_PROT_READ | LX_PROT_WRITE, 0);
	if (p == MAP_FAILED) return NULL;
	lazy_commit_range((unsigned long)p + sz - (64 << 10), 64 << 10);
	return p;
}

long sys_mem(long nr, regs_t *c, struct tb *t)
{
	unsigned long a0 = c->rdi, a1 = c->rsi, a2 = c->rdx, a3 = c->r10, a4 = c->r8, a5 = c->r9;
	(void)t;
	switch (nr) {
	case LX_mmap: return sys_mmap(a0, a1, a2, a3, a4, a5);
	case LX_munmap: return guest_munmap(a0, a1);
	case LX_mprotect: return guest_mprotect(a0, a1, a2);
	case LX_madvise:
		if (a0 & (PG - 1)) return -LX_EINVAL;
		if (a2 > 25 && a2 != 100 && a2 != 101) return -LX_EINVAL;
		if (a2 == 12 || a2 == 13) return -LX_EINVAL;   /* MADV_MERGEABLE/UNMERGEABLE: no KSM */
		if (a2 == 4 /* MADV_DONTNEED */) {   /* private anonymous memory reads back as zero */
			struct lazy *z; pthread_mutex_lock(&lz_lock); z = lazy_find(a0); pthread_mutex_unlock(&lz_lock);
			if (z) return GUARD(t, (memset((void *)a0, 0, PGUP(a1)), 0L));
		}
		return 0;
	case LX_mremap: return sys_mremap(a0, a1, a2, a3, a4);
	case LX_brk: return sys_brk(a0);
	case 27 /* mincore */: {
		if (a0 & (PG - 1)) return -LX_EINVAL;
		unsigned long pages = PGUP(a1) / PG;
		for (unsigned long i = 0; i < pages; i++) ((unsigned char *)a2)[i] = 1;   /* reported resident */
		return 0;
	}
	case 26 /* msync */:
		if ((a0 & (PG - 1)) || (a2 & ~7UL) || ((a2 & 1) && (a2 & 4))) return -LX_EINVAL;   /* MS_ASYNC|MS_SYNC together */
		return R(msync((void *)a0, a1, (a2 & 4) ? MS_SYNC : (a2 & 1) ? MS_ASYNC : MS_SYNC));
	case 149 /* mlock */: case 150 /* munlock */: return 0;
	}
	return SC_NEXT;
}
