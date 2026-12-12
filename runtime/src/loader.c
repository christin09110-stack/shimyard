/* loader.c - map a Linux ELF image and patch its syscall sites. */
#include <sys/elf.h>
#include "shimx.h"
#include "x86len.h"

struct seg_scan { const unsigned char *file; size_t fsz; unsigned long bias; const Elf64_Phdr *seg; };
static const struct stat *cur_stat;   /* the file load_elf is loading (key of the site cache) */

static void scan_segment(void *ctx, site_cb cb, void *cbarg)
{
	struct seg_scan *x = ctx;
	const unsigned char *file = x->file; size_t fsz = x->fsz; unsigned long bias = x->bias; const Elf64_Phdr *seg = x->seg;
	const Elf64_Ehdr *eh = (const void *)file;
	long nsec = 0;
	/* Scan only sections that hold instructions (an R+X segment can also carry .rodata). */
	if (eh->e_shoff && eh->e_shnum && eh->e_shoff + eh->e_shnum * sizeof(Elf64_Shdr) <= fsz) {
		const Elf64_Shdr *sh = (const void *)(file + eh->e_shoff);
		for (int i = 0; i < eh->e_shnum; i++) {
			if (sh[i].sh_type != SHT_PROGBITS || !(sh[i].sh_flags & SHF_EXECINSTR)) continue;
			if (sh[i].sh_addr < seg->p_vaddr || sh[i].sh_addr + sh[i].sh_size > seg->p_vaddr + seg->p_filesz) continue;
			long bad = 0;
			x86_find_syscalls((const uint8_t *)(bias + sh[i].sh_addr), sh[i].sh_size, bias + sh[i].sh_addr, cb, cbarg, &bad);
			nsec++;
			if (bad) V("%ld undecodable bytes in section %d\n", bad, i);
		}
	}
	if (!nsec) {
		long bad = 0;
		x86_find_syscalls((const uint8_t *)(bias + seg->p_vaddr), seg->p_filesz, bias + seg->p_vaddr, cb, cbarg, &bad);
	}
}

static void scan_and_patch(const unsigned char *file, size_t fsz, unsigned long bias, const Elf64_Phdr *seg)
{
	struct seg_scan x = { file, fsz, bias, seg };
	int hit;
	sites_cached(cur_stat, seg->p_offset, seg->p_filesz, (unsigned char *)(bias + seg->p_vaddr), scan_segment, &x, &hit);
}

int load_elf(const char *path, struct image *im, int is_interp)
{
	int fd = open(path, O_RDONLY);
	if (fd < 0) return -errno;
	struct stat st; fstat(fd, &st);
	unsigned char *file = malloc(st.st_size);
	if (!file || pread(fd, file, st.st_size, 0) != st.st_size) { close(fd); free(file); return -EIO; }
	close(fd);
	cur_stat = &st;
	int r = load_elf_buf(path, file, st.st_size, im, is_interp);
	cur_stat = NULL;
	free(file);
	return r;
}

int load_elf_buf(const char *path, const unsigned char *file, size_t fsize, struct image *im, int is_interp)
{
	struct { off_t st_size; } st = { (off_t)fsize };
	Elf64_Ehdr *eh = (void *)file;
	if (st.st_size < (off_t)sizeof *eh || memcmp(eh->e_ident, ELFMAG, SELFMAG) || eh->e_ident[EI_CLASS] != ELFCLASS64 || eh->e_machine != EM_X86_64)
		return -ENOEXEC;
	Elf64_Phdr *ph = (void *)(file + eh->e_phoff);
	unsigned long lo = ~0UL, hi = 0;
	memset(im, 0, sizeof *im);
	for (int i = 0; i < eh->e_phnum; i++) {
		if (ph[i].p_type == PT_LOAD) {
			if (ph[i].p_vaddr < lo) lo = ph[i].p_vaddr;
			if (ph[i].p_vaddr + ph[i].p_memsz > hi) hi = ph[i].p_vaddr + ph[i].p_memsz;
		} else if (ph[i].p_type == PT_INTERP && !is_interp) {
			snprintf(im->interp, sizeof im->interp, "%.*s", (int)ph[i].p_filesz, (char *)file + ph[i].p_offset);
		}
	}
	lo = PGDN(lo); hi = PGUP(hi);
	/* Reserve the whole span read-write (QNX has no MAP_FIXED_NOREPLACE: use a hint and verify). */
	void *want = eh->e_type == ET_EXEC ? (void *)lo : NULL;
	unsigned char *base = mmap(want, hi - lo, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	if (base == MAP_FAILED) return -ENOMEM;
	if (eh->e_type == ET_EXEC && base != want) die("cannot place %s at %#lx (got %p)", path, lo, base);
	unsigned long bias = (unsigned long)base - lo;
	for (int i = 0; i < eh->e_phnum; i++)
		if (ph[i].p_type == PT_LOAD)
			memcpy((void *)(bias + ph[i].p_vaddr), file + ph[i].p_offset, ph[i].p_filesz);
	long before = n_sites;
	for (int i = 0; i < eh->e_phnum; i++)
		if (ph[i].p_type == PT_LOAD && (ph[i].p_flags & PF_X))
			scan_and_patch(file, st.st_size, bias, &ph[i]);
	V("%s: %ld syscall sites patched\n", path, n_sites - before);
	/* final protections, page by page as the union of the segments touching each page */
	for (unsigned long pg = lo; pg < hi; pg += PG) {
		int prot = 0;
		for (int i = 0; i < eh->e_phnum; i++) {
			if (ph[i].p_type != PT_LOAD) continue;
			if (pg + PG <= PGDN(ph[i].p_vaddr) || pg >= PGUP(ph[i].p_vaddr + ph[i].p_memsz)) continue;
			if (ph[i].p_flags & PF_R) prot |= PROT_READ;
			if (ph[i].p_flags & PF_W) prot |= PROT_WRITE;
			if (ph[i].p_flags & PF_X) prot |= PROT_EXEC;
		}
		if (prot != (PROT_READ | PROT_WRITE)) mprotect((void *)(bias + pg), PG, prot ? prot : PROT_NONE);
	}
	im->bias = bias; im->entry = bias + eh->e_entry; im->phnum = eh->e_phnum; im->end = bias + hi;
	for (int i = 0; i < eh->e_phnum; i++) {
		if (ph[i].p_type == PT_PHDR) im->phdr = bias + ph[i].p_vaddr;
		if (!im->phdr && ph[i].p_type == PT_LOAD && ph[i].p_offset == 0) im->phdr = bias + ph[i].p_vaddr + eh->e_phoff;
	}
	return 0;
}

/* Patch syscall sites in a private executable file mapping at p (file offset off, length len).
 * Only bytes that belong to executable sections are scanned (the read-only data that shares
 * the R+X segment can contain 0F 05 byte pairs that are not instructions). */
struct map_scan { int fd; unsigned char *p; unsigned long len; long off; long nsec; };

static void scan_mapping(void *ctx, site_cb cb, void *cbarg)
{
	struct map_scan *x = ctx;
	Elf64_Ehdr eh;
	long bad = 0;
	if (pread(x->fd, &eh, sizeof eh, 0) == sizeof eh && !memcmp(eh.e_ident, ELFMAG, SELFMAG) && eh.e_shoff && eh.e_shnum < 4096) {
		Elf64_Shdr *sh = malloc(eh.e_shnum * sizeof *sh);
		if (sh && pread(x->fd, sh, eh.e_shnum * sizeof *sh, eh.e_shoff) == (ssize_t)(eh.e_shnum * sizeof *sh)) {
			for (int i = 0; i < eh.e_shnum; i++) {
				if (sh[i].sh_type != SHT_PROGBITS || !(sh[i].sh_flags & SHF_EXECINSTR)) continue;
				unsigned long s0 = sh[i].sh_offset, s1 = s0 + sh[i].sh_size;
				if (s0 < (unsigned long)x->off) s0 = x->off;
				if (s1 > x->off + x->len) s1 = x->off + x->len;
				if (s0 >= s1) continue;
				x86_find_syscalls(x->p + (s0 - x->off), s1 - s0, (uint64_t)(x->p + (s0 - x->off)), cb, cbarg, &bad);
				x->nsec++;
			}
		}
		free(sh);
	}
	if (!x->nsec) x86_find_syscalls(x->p, x->len, (uint64_t)x->p, cb, cbarg, &bad);
}

void patch_file_mapping(int fd, unsigned char *p, unsigned long len, long off)
{
	struct map_scan x = { fd, p, len, off, 0 };
	struct stat st;
	int hit;
	long n = sites_cached(fstat(fd, &st) == 0 ? &st : NULL, off, len, p, scan_mapping, &x, &hit);
	V("mmap exec fd=%d off=%ld len=%lu at %p: %ld sites (%s)\n", fd, off, len, p, n, hit ? "cached" : "decoded");
}

