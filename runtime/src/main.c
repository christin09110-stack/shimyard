/* main.c - shimx entry point: load a Linux x86_64 program and start it.
 *
 *   shimx [-v] [-r ROOT] program [args...]
 *
 * Loads the ELF (and its PT_INTERP dynamic linker), rewrites every syscall instruction
 * found at a decoded instruction boundary of an executable section (see patch.c, entry.c),
 * builds a Linux initial stack and jumps to the entry point. */
#include <stdarg.h>
#include <cpuid.h>
#include <sys/syspage.h>
#include <sys/elf.h>
#include "shimx.h"

int verbose;
const char *g_root = "";
char g_self[1024];
char g_exe[1024];
unsigned long n_traps, n_fast_calls;

void die(const char *fmt, ...)
{
	va_list ap; va_start(ap, fmt);
	fputs("shimx: ", stderr); vfprintf(stderr, fmt, ap); fputc('\n', stderr);
	va_end(ap); _exit(127);
}
static unsigned long push_str(unsigned long *sp, const char *s)
{
	size_t n = strlen(s) + 1; *sp -= n; memcpy((void *)*sp, s, n); return *sp;
}

static void __attribute__((noreturn)) enter(struct tb *t, unsigned long sp, unsigned long entry)
{
	rt_leave(t);
	register unsigned long r_entry __asm__("r15") = entry;
	register unsigned long r_sp __asm__("rdi") = sp;
	__asm__ volatile(
		"mov %0, %%rsp\n\t"
		"xor %%eax, %%eax\n\t xor %%ebx, %%ebx\n\t xor %%ecx, %%ecx\n\t xor %%edx, %%edx\n\t"
		"xor %%esi, %%esi\n\t xor %%edi, %%edi\n\t xor %%ebp, %%ebp\n\t"
		"xor %%r8d, %%r8d\n\t xor %%r9d, %%r9d\n\t xor %%r10d, %%r10d\n\t xor %%r11d, %%r11d\n\t"
		"xor %%r12d, %%r12d\n\t xor %%r13d, %%r13d\n\t xor %%r14d, %%r14d\n\t"
		"jmp *%1\n\t" :: "r"(r_sp), "r"(r_entry) : "memory");
	__builtin_unreachable();
}

static unsigned long long tick0;
static void mark(const char *what)
{
	static int on = -1;
	if (on < 0) on = getenv("SHIMX_TIMING") != NULL;
	if (on) fprintf(stderr, "shimx: %8.1f us %s\n", (double)(ClockCycles() - tick0) * 1e6 / SYSPAGE_ENTRY(qtime)->cycles_per_sec, what);
}

int main(int argc, char **argv, char **envp)
{
	tick0 = ClockCycles();
	int i = 1;
	const char *argv0 = NULL;
	for (; i < argc && argv[i][0] == '-'; i++) {
		if (!strcmp(argv[i], "-v")) verbose++;
		else if (!strcmp(argv[i], "-r") && i + 1 < argc) g_root = argv[++i];
		else if (!strcmp(argv[i], "-a") && i + 1 < argc) argv0 = argv[++i];
		else if (!strcmp(argv[i], "--")) { i++; break; }
		else die("usage: shimx [-v] [-r root] program [args...]");
	}
	if (i >= argc) die("usage: shimx [-v] [-r root] program [args...]");
	if (!realpath(argv[0], g_self)) snprintf(g_self, sizeof g_self, "%s", argv[0]);
	if (getenv("SHIMX_VERBOSE")) verbose = 1;
	if (getenv("SHIMX_TRAPONLY")) fast_enabled = 0;
	if (getenv("SHIMX_NARROW")) wide_enabled = 0;


	const char *prog = argv[i];
	char pb[1024];
	const char *hprog = gp(prog, pb);
	char hprog_buf[1024]; snprintf(hprog_buf, sizeof hprog_buf, "%s", hprog);

	/* #! scripts: run the interpreter (inside the guest) like the Linux kernel does */
	int fd = open(hprog_buf, O_RDONLY);
	if (fd < 0) die("%s: %s", prog, strerror(errno));
	char hdr[256] = {0}; ssize_t hn = read(fd, hdr, sizeof hdr - 1); close(fd);
	if (hn > 2 && hdr[0] == '#' && hdr[1] == '!') {
		char *nl = strchr(hdr, '\n'); if (nl) *nl = 0;
		char *ip = hdr + 2; while (*ip == ' ' || *ip == '\t') ip++;
		char *arg = ip; while (*arg && *arg != ' ' && *arg != '\t') arg++;
		if (*arg) { *arg++ = 0; while (*arg == ' ' || *arg == '\t') arg++; }
		char *nv[argc + 8]; int k = 0;
		nv[k++] = g_self; if (verbose) nv[k++] = "-v";
		if (g_root[0]) { nv[k++] = "-r"; nv[k++] = (char *)g_root; }
		nv[k++] = ip; if (*arg) nv[k++] = arg; nv[k++] = (char *)prog;
		for (int j = i + 1; j < argc; j++) nv[k++] = argv[j];
		nv[k] = NULL;
		execv(g_self, nv); die("exec %s: %s", ip, strerror(errno));
	}

	struct image im, in;
	mark("args");
	int r = load_elf(hprog_buf, &im, 0);
	mark("program loaded");
	if (r == -ENOEXEC) die("%s: not an x86_64 ELF", prog);
	if (r < 0) die("%s: %s", prog, strerror(-r));
	if (im.interp[0] && strstr(im.interp, "ldqnx")) {     /* a native QNX program: just run it */
		execve(hprog_buf, argv + i, envp); die("exec %s: %s", prog, strerror(errno));
	}
	unsigned long entry = im.entry, base = 0;
	if (im.interp[0]) {
		char ib[1024];
		r = load_elf(gp(im.interp, ib), &in, 1);
		if (r < 0) die("failed to load the interpreter %s (%s): use -r with a Linux root", im.interp, strerror(-r));
		entry = in.entry; base = in.bias;
	}
	if (prog[0] == '/') snprintf(g_exe, sizeof g_exe, "%s", prog);
	else { char cwd[512]; if (!getcwd(cwd, sizeof cwd)) cwd[0] = 0; snprintf(g_exe, sizeof g_exe, "%s/%s", cwd, prog); }

	mark("interpreter loaded");
	brk_init(im.end);
	futex_init();
	/* a Linux execve arrives here from inside our SIGILL handler: the trap signals are unblocked there */
	install_trap_handlers();
	struct tb *t = tb_new(getpid());
	sig_init();
	mark("brk, futex, traps, thread block, signals");
	unsigned long vdso = vdso_map();
	mark("vdso");

	/* Linux initial stack */
	size_t ssz = 8UL << 20;
	(void)t;
	unsigned char *stk = guest_alloc_stack(ssz);
	if (!stk) die("stack: %s", strerror(errno));
	unsigned long sp = (unsigned long)stk + ssz;
	int gargc = argc - i;
	unsigned long *av = alloca(sizeof(long) * (gargc + 1));
	int envc = 0; while (envp[envc]) envc++;
	unsigned long *ev = alloca(sizeof(long) * (envc + 1));
	unsigned long execfn = push_str(&sp, prog);
	unsigned long plat = push_str(&sp, "x86_64");
	for (int j = gargc - 1; j >= 0; j--) av[j] = push_str(&sp, (j == 0 && argv0) ? argv0 : argv[i + j]);
	int ek = 0;
	for (int j = 0; j < envc; j++) {
		const char *e = envp[j];
		if (!strncmp(e, "SHIMX_", 6) && strncmp(e, "SHIMX_STATS", 11)) continue;
		if (g_root[0] && !strncmp(e, "LD_LIBRARY_PATH=", 16)) continue;          /* the QNX loader's, not the program's */
		if (g_root[0] && !strncmp(e, "PATH=", 5) && strstr(e, "/proc/boot"))     /* QNX's default PATH */
			e = "PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin";
		ev[ek++] = push_str(&sp, e);
	}
	sp &= ~15UL; sp -= 16;
	unsigned long rnd = sp; { int u = open("/dev/urandom", O_RDONLY); if (u >= 0) { if (read(u, (void *)rnd, 16) < 0) {} close(u); } }
	unsigned a, b, c, d; __cpuid(1, a, b, c, d);
	unsigned long aux[] = {
		LX_AT_PHDR, im.phdr, LX_AT_PHENT, sizeof(Elf64_Phdr), LX_AT_PHNUM, im.phnum,
		LX_AT_PAGESZ, PG, LX_AT_BASE, base, LX_AT_FLAGS, 0, LX_AT_ENTRY, im.entry,
		LX_AT_UID, id_view(getuid()), LX_AT_EUID, id_view(geteuid()), LX_AT_GID, id_view(getgid()), LX_AT_EGID, id_view(getegid()),
		LX_AT_PLATFORM, plat, LX_AT_HWCAP, d, LX_AT_CLKTCK, 100, LX_AT_SECURE, 0,
		LX_AT_RANDOM, rnd, LX_AT_HWCAP2, 0, LX_AT_EXECFN, execfn, LX_AT_MINSIGSTKSZ, 4096,
		LX_AT_SYSINFO_EHDR, vdso,
		LX_AT_NULL, 0,
	};
	size_t words = 1 + gargc + 1 + ek + 1 + sizeof aux / sizeof aux[0];
	sp -= words * 8; sp &= ~15UL;
	unsigned long *w = (unsigned long *)sp;
	*w++ = gargc;
	for (int j = 0; j < gargc; j++) *w++ = av[j];
	*w++ = 0;
	for (int j = 0; j < ek; j++) *w++ = ev[j];
	*w++ = 0;
	memcpy(w, aux, sizeof aux);
	V("entry %#lx sp %#lx sites %ld\n", entry, sp, n_sites);
	mark("stack built, entering");
	enter(t, sp, entry);
}
