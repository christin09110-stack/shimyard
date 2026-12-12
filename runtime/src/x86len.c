/* x86len.c - x86-64 instruction length decoder for finding syscall sites.
 *
 * Only lengths are decoded, not semantics. Covers legacy prefixes, REX, the
 * one-byte map, 0F, 0F38, 0F3A, VEX (C4/C5), EVEX (62) and XOP (8F) forms.
 * Returns the instruction length (1..15), or 0 if the bytes do not decode
 * (the caller then resynchronises).  Written for shimx; original work. */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "x86len.h"

/* one-byte map: bit 0 = has ModRM */
static const uint8_t modrm1[256] = {
	/*        0 1 2 3 4 5 6 7 8 9 A B C D E F */
	/* 0 */   1,1,1,1,0,0,0,0,1,1,1,1,0,0,0,0,
	/* 1 */   1,1,1,1,0,0,0,0,1,1,1,1,0,0,0,0,
	/* 2 */   1,1,1,1,0,0,0,0,1,1,1,1,0,0,0,0,
	/* 3 */   1,1,1,1,0,0,0,0,1,1,1,1,0,0,0,0,
	/* 4 */   0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
	/* 5 */   0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
	/* 6 */   0,0,1,1,0,0,0,0,0,1,0,1,0,0,0,0,
	/* 7 */   0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
	/* 8 */   1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
	/* 9 */   0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
	/* A */   0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
	/* B */   0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
	/* C */   1,1,0,0,1,1,1,1,0,0,0,0,0,0,0,0,
	/* D */   1,1,1,1,0,0,0,0,1,1,1,1,1,1,1,1,
	/* E */   0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
	/* F */   0,0,0,0,0,0,1,1,0,0,0,0,0,0,1,1,
};

/* immediate size class for the one-byte map:
 * 0 none, 1 imm8, 2 imm16, 3 imm32 (imm16 with 66), 4 imm16+imm8,
 * 5 mov r,imm (imm32 / imm64 with REX.W / imm16 with 66), 6 moffs (8 bytes, 4 with 67),
 * 7 group 3 (F6: imm8 if reg<2, F7: imm32 if reg<2) */
static const uint8_t imm1[256] = {
	/*        0 1 2 3 4 5 6 7 8 9 A B C D E F */
	/* 0 */   0,0,0,0,1,3,0,0,0,0,0,0,1,3,0,0,
	/* 1 */   0,0,0,0,1,3,0,0,0,0,0,0,1,3,0,0,
	/* 2 */   0,0,0,0,1,3,0,0,0,0,0,0,1,3,0,0,
	/* 3 */   0,0,0,0,1,3,0,0,0,0,0,0,1,3,0,0,
	/* 4 */   0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
	/* 5 */   0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
	/* 6 */   0,0,0,0,0,0,0,0,3,3,1,1,0,0,0,0,
	/* 7 */   1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
	/* 8 */   1,3,1,1,0,0,0,0,0,0,0,0,0,0,0,0,
	/* 9 */   0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
	/* A */   6,6,6,6,0,0,0,0,1,3,0,0,0,0,0,0,
	/* B */   1,1,1,1,1,1,1,1,5,5,5,5,5,5,5,5,
	/* C */   1,1,2,0,0,0,1,3,4,0,2,0,0,1,0,0,
	/* D */   0,0,0,0,1,1,0,0,0,0,0,0,0,0,0,0,
	/* E */   1,1,1,1,1,1,1,1,3,3,0,1,0,0,0,0,
	/* F */   0,0,0,0,0,0,7,7,0,0,0,0,0,0,0,0,
};
/* E8/E9 are rel32 regardless of 66 in 64-bit code (Intel); handled below. */

/* 0F map: has ModRM? (1) */
static int modrm_0f(uint8_t op)
{
	switch (op) {
	case 0x05: case 0x06: case 0x07: case 0x08: case 0x09: case 0x0b: case 0x0e:
	case 0x30: case 0x31: case 0x32: case 0x33: case 0x34: case 0x35: case 0x37:
	case 0x77: case 0xa0: case 0xa1: case 0xa2: case 0xa8: case 0xa9: case 0xaa:
		return 0;
	}
	if (op >= 0x80 && op <= 0x8f) return 0;    /* jcc rel32 */
	if (op >= 0xc8 && op <= 0xcf) return 0;    /* bswap */
	return 1;
}

/* 0F map: imm8 present? */
static int imm8_0f(uint8_t op)
{
	switch (op) {
	case 0x70: case 0x71: case 0x72: case 0x73: case 0xa4: case 0xac:
	case 0xba: case 0xc2: case 0xc4: case 0xc5: case 0xc6: case 0x0f:
		return 1;
	}
	return 0;
}

/* length of ModRM + SIB + displacement starting at p (p points at ModRM) */
static int modrm_len(const uint8_t *p, const uint8_t *end)
{
	if (p >= end) return -1;
	uint8_t m = p[0];
	int mod = m >> 6, rm = m & 7, n = 1;
	if (mod == 3) return 1;
	if (rm == 4) {
		if (p + 1 >= end) return -1;
		n++;
		if (mod == 0 && (p[1] & 7) == 5) n += 4;
	} else if (mod == 0 && rm == 5) {
		n += 4;                              /* rip-relative */
	}
	if (mod == 1) n += 1;
	else if (mod == 2) n += 4;
	return n;
}

int x86_insn_len(const uint8_t *code, size_t avail)
{
	const uint8_t *p = code, *end = code + (avail < 15 ? avail : 15);
	int opsize16 = 0, addr32 = 0, rexw = 0;

	/* legacy prefixes */
	for (;;) {
		if (p >= end) return 0;
		uint8_t b = *p;
		if (b == 0x66) { opsize16 = 1; p++; continue; }
		if (b == 0x67) { addr32 = 1; p++; continue; }
		if (b == 0xf0 || b == 0xf2 || b == 0xf3 || b == 0x2e || b == 0x36 ||
		    b == 0x3e || b == 0x26 || b == 0x64 || b == 0x65) { p++; continue; }
		break;
	}
	/* REX */
	if ((*p & 0xf0) == 0x40) { rexw = (*p >> 3) & 1; p++; if (p >= end) return 0; }

	uint8_t op = *p++;
	int n;

	if (op == 0xc4 || op == 0xc5 || op == 0x62 || (op == 0x8f && p < end && (p[0] & 0x1f) >= 8)) {
		/* VEX / EVEX / XOP */
		int map, vexlen;
		if (op == 0xc5) { map = 1; vexlen = 1; }
		else if (op == 0x62) { if (p >= end) return 0; map = p[0] & 7; vexlen = 3; }
		else { if (p >= end) return 0; map = p[0] & 0x1f; vexlen = 2; }
		p += vexlen;
		if (p >= end) return 0;
		uint8_t vop = *p++;
		if (op == 0x8f) {                    /* XOP: map 8 has imm8, 9 none, A imm32 */
			n = modrm_len(p, end); if (n < 0) return 0; p += n;
			if (map == 8) p += 1; else if (map == 0xa) p += 4;
		} else {
			if (map == 1 && vop == 0x77) { /* vzeroupper / vzeroall */ }
			else { n = modrm_len(p, end); if (n < 0) return 0; p += n; }
			if (map == 3) p += 1;
			else if (map == 1 && imm8_0f(vop) && vop != 0x0f) p += 1;
		}
		return p <= code + 15 && p <= code + avail ? (int)(p - code) : 0;
	}

	if (op == 0x0f) {
		if (p >= end) return 0;
		uint8_t op2 = *p++;
		if (op2 == 0x38) {                   /* 0F38: ModRM, no imm */
			if (p >= end) return 0;
			p++;
			n = modrm_len(p, end); if (n < 0) return 0; p += n;
		} else if (op2 == 0x3a) {            /* 0F3A: ModRM + imm8 */
			if (p >= end) return 0;
			p++;
			n = modrm_len(p, end); if (n < 0) return 0; p += n + 1;
		} else {
			if (modrm_0f(op2)) { n = modrm_len(p, end); if (n < 0) return 0; p += n; }
			if (op2 >= 0x80 && op2 <= 0x8f) p += 4;
			else if (imm8_0f(op2)) p += 1;
		}
		return p <= code + avail ? (int)(p - code) : 0;
	}

	const uint8_t *mr = p;
	if (modrm1[op]) { n = modrm_len(p, end); if (n < 0) return 0; p += n; }
	switch (imm1[op]) {
	case 1: p += 1; break;
	case 2: p += 2; break;
	case 3: p += (op == 0xe8 || op == 0xe9) ? 4 : (opsize16 ? 2 : 4); break;
	case 4: p += 3; break;
	case 5: p += rexw ? 8 : (opsize16 ? 2 : 4); break;
	case 6: p += addr32 ? 4 : 8; break;
	case 7: if (((mr[0] >> 3) & 7) < 2) p += (op == 0xf6) ? 1 : (opsize16 ? 2 : 4); break;
	}
	return p <= code + avail ? (int)(p - code) : 0;
}

long x86_find_syscalls(const uint8_t *code, size_t len, uint64_t vaddr, site_cb cb, void *arg, long *undecoded)
{
	size_t i = 0;
	long sites = 0, bad = 0;
	uint8_t prev[8] = { 0 };
	while (i < len) {
		int n = x86_insn_len(code + i, len - i);
		if (n <= 0) { bad++; i++; memset(prev, 0, sizeof prev); continue; }
		if (n == 2 && code[i] == 0x0f && code[i + 1] == 0x05) {
			sites++;
			if (cb) cb(vaddr + i, prev, arg);
		}
		memmove(prev + 1, prev, 7);
		prev[0] = (uint8_t)n;
		i += n;
	}
	if (undecoded) *undecoded = bad;
	return sites;
}
