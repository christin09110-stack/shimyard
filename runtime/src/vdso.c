/* vdso.c - map shimx's vDSO (vdso/vdso.c, built on the host and embedded as vdso_blob) into the
 * Linux program and connect its table to the runtime's clock functions.
 *
 * The clock functions run on the program's thread with the program's FS: they must not read %fs.
 * QNX's clock_gettime() reads the system page (no kernel call) and touches errno only when it
 * fails, so only the clock ids it always serves are passed to it; anything else returns 1 and the
 * vDSO makes the real (patched) system call. */
#include <time.h>
#include <sys/elf.h>
#include "shimx.h"
#include "vdso_blob.h"

struct shimx_vdso_tab {
	long (*clock_gettime)(int clk, struct timespec *ts);
	long (*clock_getres)(int clk, struct timespec *ts);
};

static long rt_clock_gettime(int clk, struct timespec *ts)
{
	clockid_t q;
	switch (clk) {
	case 0: case 5: q = CLOCK_REALTIME; break;                 /* REALTIME, REALTIME_COARSE */
	case 1: case 4: case 6: case 7: q = CLOCK_MONOTONIC; break; /* MONOTONIC, _RAW, _COARSE, BOOTTIME */
	default: return 1;
	}
	return clock_gettime(q, ts) == 0 ? 0 : 1;
}

static long rt_clock_getres(int clk, struct timespec *ts)
{
	if (clk != 0 && clk != 1 && clk != 4 && clk != 5 && clk != 6 && clk != 7) return 1;
	if (ts) { ts->tv_sec = 0; ts->tv_nsec = 1; }
	return 0;
}

static unsigned long symtab_lookup(const unsigned char *f, const char *name)
{
	const Elf64_Ehdr *eh = (const void *)f;
	const Elf64_Shdr *sh = (const void *)(f + eh->e_shoff);
	for (int i = 0; i < eh->e_shnum; i++) {
		if (sh[i].sh_type != SHT_SYMTAB) continue;
		const Elf64_Sym *sym = (const void *)(f + sh[i].sh_offset);
		const char *str = (const char *)(f + sh[sh[i].sh_link].sh_offset);
		for (size_t k = 0; k < sh[i].sh_size / sizeof *sym; k++)
			if (!strcmp(str + sym[k].st_name, name)) return sym[k].st_value;
	}
	return 0;
}

unsigned long vdso_map(void)
{
	if (getenv("SHIMX_NOVDSO")) return 0;
	struct image im;
	if (load_elf_buf("[vdso]", vdso_blob, sizeof vdso_blob, &im, 1) < 0) return 0;
	unsigned long off = symtab_lookup(vdso_blob, "__shimx_vdso_tab");
	if (!off) return 0;
	struct shimx_vdso_tab *tab = (void *)(im.bias + off);
	mprotect((void *)PGDN((unsigned long)tab), PG, PROT_READ | PROT_WRITE);
	tab->clock_gettime = rt_clock_gettime;
	tab->clock_getres = rt_clock_getres;
	mprotect((void *)PGDN((unsigned long)tab), PG, PROT_READ);
	V("vdso at %#lx\n", im.bias);
	return im.bias;
}
