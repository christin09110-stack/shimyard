#ifndef SHIMX_X86LEN_H
#define SHIMX_X86LEN_H
#include <stddef.h>
#include <stdint.h>
int x86_insn_len(const uint8_t *code, size_t avail);
/* Linear sweep of [code, code+len) (loaded at vaddr). Calls cb for every
 * instruction start holding 0F 05 (syscall). Returns number of sites, or -1. */
/* prev[0..7]: lengths of the instructions just before the site, nearest first (0 = unknown) */
typedef void (*site_cb)(uint64_t vaddr, const uint8_t *prev, void *arg);
long x86_find_syscalls(const uint8_t *code, size_t len, uint64_t vaddr, site_cb cb, void *arg, long *undecoded);
#endif
