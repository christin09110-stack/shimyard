/* patch.c - syscall-site set, fast-path stubs. */
#include "shimx.h"

/* ---------- patched-site set (open addressing) ---------- */
/* Grows by doubling; readers (the SIGILL handler) never take the lock: a new table is published
 * with one pointer store and old tables are never freed. */
struct siteset { unsigned bits; uint64_t slot[]; };
static struct siteset *volatile sites;
static pthread_mutex_t site_lock = PTHREAD_MUTEX_INITIALIZER;
long n_sites;

static unsigned site_hash(uint64_t va, unsigned bits) { return (unsigned)((va * 0x9E3779B97F4A7C15ull) >> (64 - bits)); }

static void put(struct siteset *t, uint64_t va)
{
	unsigned m = (1u << t->bits) - 1, h = site_hash(va, t->bits);
	while (t->slot[h] && t->slot[h] != va) h = (h + 1) & m;
	t->slot[h] = va;
}

static void site_insert(uint64_t va)
{
	pthread_mutex_lock(&site_lock);
	struct siteset *t = sites;
	if (!t || (unsigned long)(n_sites + 1) * 2 > (1ul << t->bits)) {
		unsigned bits = t ? t->bits + 1 : 11;
		struct siteset *n = calloc(1, sizeof *n + (sizeof(uint64_t) << bits));
		n->bits = bits;
		if (t) for (unsigned i = 0; i < (1u << t->bits); i++) if (t->slot[i]) put(n, t->slot[i]);
		__atomic_store_n(&sites, n, __ATOMIC_RELEASE);
		t = n;
	}
	unsigned m = (1u << t->bits) - 1, h = site_hash(va, t->bits);
	while (t->slot[h] && t->slot[h] != va) h = (h + 1) & m;
	if (!t->slot[h]) { __atomic_store_n(&t->slot[h], va, __ATOMIC_RELEASE); n_sites++; }
	pthread_mutex_unlock(&site_lock);
}

/* ---------- fast path: detour "mov $nr,%eax; syscall" to a per-site stub ---------- */
int fast_enabled = 1, wide_enabled = 1;
long n_fast_sites, n_wide_sites;
struct chunk { unsigned char *base, *cur, *end; };
#define CHUNK_SZ (64 << 10)
static struct chunk chunks[256];
static int n_chunks;

static int near32(unsigned long a, unsigned long b) { long d = (long)(a - b); return d > -0x7ff00000L && d < 0x7ff00000L; }

static unsigned char *stub_alloc(unsigned long site, size_t sz)
{
	for (int i = 0; i < n_chunks; i++)
		if (chunks[i].cur + sz <= chunks[i].end && near32((unsigned long)chunks[i].base, site) && near32((unsigned long)chunks[i].end, site)) {
			unsigned char *p = chunks[i].cur; chunks[i].cur += sz; return p;
		}
	if (n_chunks == 256) return NULL;
	static const long tries[] = { -(64L << 20), -(512L << 20), (512L << 20), (1024L << 20), -(1024L << 20) };
	for (unsigned t = 0; t < sizeof tries / sizeof tries[0]; t++) {
		unsigned long hint = PGDN(site + tries[t]);
		if ((long)hint < 0x10000) continue;
		void *m = mmap((void *)hint, CHUNK_SZ, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON, -1, 0);
		if (m == MAP_FAILED) continue;
		if (!near32((unsigned long)m, site) || !near32((unsigned long)m + CHUNK_SZ, site)) { munmap(m, CHUNK_SZ); continue; }
		struct chunk *c = &chunks[n_chunks++];
		c->base = c->cur = m; c->end = c->base + CHUNK_SZ;
		V("stub chunk %p for code near %#lx\n", m, site);
		unsigned char *p = c->cur; c->cur += sz; return p;
	}
	return NULL;
}

/* May this instruction run from a stub instead of in place? Register/memory moves, lea and
 * integer ALU ops only: no control flow, no rip-relative operand, no rsp as a register operand,
 * no prefix other than REX. */
static int copyable(const unsigned char *ins, int len)
{
	int i = 0, rex = 0;
	if ((ins[0] & 0xf0) == 0x40) { rex = ins[0]; i++; }
	unsigned char op = ins[i++];
	int modrm = 0;
	switch (op) {
	case 0x90: return len == i;
	case 0xb8: case 0xb9: case 0xba: case 0xbb: case 0xbc: case 0xbd: case 0xbe: case 0xbf:
		return (op & 7) != 4 || (rex & 1);                  /* not mov $imm,%esp */
	case 0x89: case 0x8b: case 0x8d: case 0x01: case 0x03: case 0x09: case 0x0b: case 0x21: case 0x23:
	case 0x29: case 0x2b: case 0x31: case 0x33: case 0x39: case 0x3b: case 0x85: case 0x63:
	case 0x81: case 0x83: case 0xc7:
		modrm = 1; break;
	case 0x0f:
		if (ins[i] == 0xb6 || ins[i] == 0xb7 || ins[i] == 0xbe || ins[i] == 0xbf) { i++; modrm = 1; break; }
		return 0;
	default: return 0;
	}
	if (!modrm || i >= len) return 0;
	unsigned char m = ins[i];
	int mod = m >> 6, reg = (m >> 3) & 7, rm = m & 7;
	if (mod == 0 && rm == 5) return 0;                                      /* rip-relative */
	if (reg == 4 && !(rex & 4) && op != 0x81 && op != 0x83 && op != 0xc7) return 0;   /* rsp as reg operand */
	if (mod == 3 && rm == 4 && !(rex & 1)) return 0;                        /* rsp as r/m register */
	if (op == 0xc7 && reg != 0) return 0;
	return 1;
}

void site_add(uint64_t va, const uint8_t *prev, void *arg)
{
	(void)arg;
	unsigned char *p = (unsigned char *)va;
	site_insert(va);
	p[1] = 0x0b;                          /* 0F 05 -> 0F 0B (ud2): the trap path, always correct */
	if (!fast_enabled) return;
	/* Take the straight run of copyable instructions just before the syscall, at least 5 bytes:
	 * its first 5 bytes become `jmp stub`, the stub runs a copy of the run and then the call. */
	unsigned long start = va;
	int total = 0;
	for (int k = 0; k < 8 && prev[k] && total < 5; k++) {
		if (!copyable((unsigned char *)start - prev[k], prev[k])) break;
		start -= prev[k];
		total += prev[k];
		if (!wide_enabled && !(prev[k] == 5 && *(unsigned char *)start == 0xb8)) { total = 0; break; }
	}
	if (total < 5) return;
	if (total == 5 && *(unsigned char *)start == 0xb8) {
		uint32_t nr; memcpy(&nr, (void *)(start + 1), 4);   /* known number: keep context calls trapping */
		if (nr == LX_clone || nr == LX_clone3 || nr == LX_rt_sigreturn || nr == LX_vfork || nr > 512) return;
	} else {
		n_wide_sites++;
	}
	unsigned char *s = stub_alloc(va, total + 40);
	if (!s) return;
	unsigned char *q = s;
	memcpy(q, (void *)start, total); q += total;                           /* the run, relocated */
	*q++ = 0x48; *q++ = 0x8d; *q++ = 0x64; *q++ = 0x24; *q++ = 0x80;        /* lea -128(%rsp),%rsp (red zone) */
	*q++ = 0x9c;                                                            /* pushfq */
	*q++ = 0x49; *q++ = 0xbb; uint64_t fe = (uint64_t)shimx_fast_entry; memcpy(q, &fe, 8); q += 8; /* movabs $entry,%r11 */
	*q++ = 0x41; *q++ = 0xff; *q++ = 0xd3;                                  /* call *%r11 */
	*q++ = 0x9d;                                                            /* popfq */
	*q++ = 0x48; *q++ = 0x8d; *q++ = 0xa4; *q++ = 0x24; *q++ = 0x80; *q++ = 0; *q++ = 0; *q++ = 0; /* lea 128(%rsp),%rsp */
	*q++ = 0xe9; int32_t back = (int32_t)((long)(va + 2) - (long)(q + 4)); memcpy(q, &back, 4); q += 4; /* jmp site+2 */
	/* start: jmp stub. The rest of the run stays in place, and the syscall stays ud2, so a branch
	 * into the run or onto the syscall still ends on the trap path with the right registers. */
	int32_t rel = (int32_t)((long)s - (long)(start + 5));
	unsigned char *w = (unsigned char *)start;
	memcpy(w + 1, &rel, 4);
	__atomic_store_n(w, 0xe9, __ATOMIC_RELEASE);
	n_fast_sites++;
}
int site_has(uint64_t va)
{
	struct siteset *t = __atomic_load_n(&sites, __ATOMIC_ACQUIRE);
	if (!t) return 0;
	unsigned m = (1u << t->bits) - 1, h = site_hash(va, t->bits);
	while (t->slot[h]) { if (t->slot[h] == va) return 1; h = (h + 1) & m; }
	return 0;
}


/* The stub ends "popfq; lea 128(%rsp),%rsp; jmp site+2": from the return address into the
 * stub (pointing at popfq) recover where the guest resumes. */
unsigned long stub_resume_ip(unsigned long ra)
{
	int32_t rel; memcpy(&rel, (void *)(ra + 10), 4);
	return ra + 14 + rel;
}
