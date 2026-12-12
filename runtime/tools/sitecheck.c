/* sitecheck: host tool. Prints the syscall sites x86len finds in the
 * executable sections of an ELF, so they can be diffed against objdump. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <elf.h>
#include "../src/x86len.h"
static void pr(uint64_t va, const uint8_t *pl, void *a) { (void)a; (void)pl; printf("%lx\n", (unsigned long)va); }
int main(int argc, char **argv) {
	FILE *f = fopen(argv[1], "rb"); if (!f) return 1;
	fseek(f, 0, SEEK_END); long sz = ftell(f); rewind(f);
	uint8_t *b = malloc(sz); if (fread(b, 1, sz, f) != (size_t)sz) return 1;
	Elf64_Ehdr *eh = (void*)b; Elf64_Shdr *sh = (void*)(b + eh->e_shoff);
	long total = 0, bad = 0;
	for (int i = 0; i < eh->e_shnum; i++) {
		if (sh[i].sh_type != SHT_PROGBITS || !(sh[i].sh_flags & SHF_EXECINSTR)) continue;
		long u = 0; total += x86_find_syscalls(b + sh[i].sh_offset, sh[i].sh_size, sh[i].sh_addr, pr, NULL, &u); bad += u;
	}
	fprintf(stderr, "sites=%ld undecoded_bytes=%ld\n", total, bad);
	return 0;
}
