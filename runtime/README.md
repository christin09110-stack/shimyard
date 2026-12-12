# shimx: unmodified x86_64 Linux programs as QNX 8.0 processes

shimx loads a Linux x86_64 ELF program (static, or dynamic with its own `ld-linux` and libraries
from a Linux root folder) into an ordinary QNX process and runs it natively. Every Linux system
call is caught and carried out with QNX calls. No VM, no QNX changes.

What runs today on QNX 8.0 x86_64 (outputs in `tests/*.out`):

| Program | Result |
| --- | --- |
| static glibc hello, static musl busybox (sh, pipes, fork+exec, ls, cat, ...) | pass (`tests/milestones.out`) |
| dynamic glibc programs with their own ld-linux + libc from a root (`-r`) | pass |
| pthreads: 8 threads, mutex contention, condvar, barrier, semaphores, TLS, join | PASS (`tests/phase2.out`) |
| process-shared mutex + semaphore across fork (shared futexes) | PASS |
| signals: SA_SIGINFO, blocked/pending, SA_ONSTACK, SA_RESTART vs EINTR, SIGSEGV handler + siglongjmp, EFAULT on a bad pointer, pthread_kill, SIGCHLD, sigsuspend, default actions | PASS (12 checks) |
| memory: 3 GiB mapping on a 1 GiB guest, guard pages, read() into untouched memory, mremap, MAP_SHARED anon across fork, 2 GiB of malloc | PASS |
| sockets + epoll/eventfd/timerfd + select + statx (TCP echo, accept4, SCM_RIGHTS) | PASS |
| **CPython 3.12.16** (python-build-standalone, glibc build, unmodified): threads, sockets, json, hashlib, tempfile | pass, `python -c pass` in 0.10 s |
| **Threaded HTTP server in CPython**, reached from the host (QEMU port forward 18080 -> 8080) | 200/200 requests in 1.12 s, 8 parallel OK (`tests/http.out`) |
| **Official onnxruntime 1.32.0 manylinux wheel + numpy + Pillow, YOLOX-nano** (`demos/onnx`) | raw outputs **bit-identical** to the same wheel on the Linux host; 10.3 ms vs 10.1 ms per 416x416 inference (2 threads each) |

Every test also passes with `SHIMX_TRAPONLY=1` (no fast path).

## Usage

```
shimx [-v] [-r ROOT] program [args...]
  -r ROOT   the program sees ROOT as "/" (except /dev and /proc, which stay the host's)
  -v        log loading; -v -v logs every trapped system call
  SHIMX_TRAPONLY=1   every call through the SIGILL trap path (for bisecting fast-path bugs)
  SHIMX_STATS=1      print site and call counts at exit
  SHIMX_NOVDSO=1     no vDSO;  SHIMX_NOCACHE=1  decode every library (no site cache)
```

Python on the guest: `shimx -r /lx /opt/python/bin/python3 script.py` where `/lx` is the Linux root
disk (see "VM" below).

## Design

| Piece | File | How |
| --- | --- | --- |
| Loader | `loader.c`, `main.c` | ELF + PT_INTERP, `#!` scripts, native QNX programs exec'd as-is; Linux initial stack and auxv |
| Site finder | `x86len.c` | x86-64 length decoder, linear sweep of executable sections only; equal to objdump on 638,560 boundaries |
| Trap path | `entry.c` | every site `syscall` -> `ud2`; SIGILL handler with the full context |
| Fast path | `patch.c`, `entry.c` | `mov $nr,%eax; syscall` -> `jmp` to a per-site stub (red zone skipped, flags saved), per-thread runtime stack, XSAVE |
| Thread pointer | `entry.c` | the program owns FS for real via `ThreadCtl(_NTO_TCTL_TLS_SET_TP)`; each entry finds its thread block by RDFSBASE in a hash table, switches TP to the runtime's and back |
| Threads | `sys_thread.c` | clone(CLONE_THREAD) = a QNX pthread that installs the guest TLS and jumps in with the parent's registers; CHILD_SETTID/CLEARTID, exit |
| Futex | `futex.c` | wait/wake/requeue/cmp_requeue/wake_op/bitset; private table keyed by address, shared table in /dev/shmem keyed by physical address (mem_offset64) |
| Signals | `sys_sig.c` | dispositions, mask, sigaltstack emulated per thread; host handler queues, delivery writes a real Linux rt_sigframe (ucontext + FXSAVE image); rt_sigreturn; self-sent signals queued directly + a private "kick" (SIGRTMAX) to wake a sleeping thread |
| EFAULT | `dispatch.c`, `entry.c` | every call runs under a recovery point; a fault on a guest pointer inside the runtime returns -EFAULT |
| Memory | `sys_mem.c` | anonymous private maps >= 1 MiB reserved PROT_NONE and committed per 64 KiB on first touch; per-page protections; EFAULT from QNX on uncommitted pages -> commit args and retry; mremap; MAP_SHARED anon |
| Files | `sys_fs.c`, `xlate.c` | path root, stat/statx, getdents64 via fdopendir, open flags, poll/ppoll/select, ioctl (termios approx.) |
| Sockets | `sys_net.c` | sockaddr (len+family vs family), AF_INET6 10 vs 28, SOCK_* flags, SOL_SOCKET options, MSG_* flags, msghdr + SCM_RIGHTS |
| /proc, /sys | `procfs.c` | /proc/cpuinfo (from CPUID + system page), /proc/meminfo, /sys/devices/system/cpu/{possible,present,online} generated on open |
| vDSO | `vdso/vdso.c`, `src/vdso.c` | a relocation-free shared object built on the host, embedded, mapped per program (AT_SYSINFO_EHDR); clock_gettime/gettimeofday/time call the runtime, which reads the QNX system page (no kernel call, no %fs) |
| Site cache | `sitecache.c` | site lists per (dev, inode, mtime, size, range) in /dev/shmem; a cached library is patched without decoding |
| epoll/eventfd/timerfd | `sys_event.c` | Shimyard's own shims (`../src/shimyard/data/shims/qnx_epoll_ionotify.c`, `qnx_eventfd.c`, `qnx_timerfd.c`) compiled in unchanged; packed epoll_event and swapped itimerspec converted |

### QNX behaviours found on the way (and what shimx does)

- FS base: user writes are reverted at the next kernel exit; `ThreadCtl(_NTO_TCTL_TLS_SET_TP)` changes the value QNX restores (130 ns). GS base is zeroed at every interrupt.
- A thread created from inside a signal handler inherits the handler's mask (SIGILL blocked): new threads and exec'd runtimes unblock 1..SIGRTMAX first.
- QNX sends no SIGCHLD for a child reaped by a blocked `waitpid()` (native QNX test: 20 of 20 missed). Linux always sends it: shimx queues it after wait4 if the program handles SIGCHLD.
- `setjmp` saves the signal mask (a kernel call): recovery points use `sigsetjmp(jb, 0)`.
- QNX reports `getrlimit(RLIMIT_STACK)` as 0; glibc then fails to size thread stacks. shimx reports 8 MiB.
- Anonymous memory is committed at mmap and kernel calls on uncommitted pages fail with EFAULT rather than faulting.

## Per-call cost (getpid, `tests/sysbench.c`, QNX guest under KVM)

| Path | ns/call |
| --- | --- |
| fast path (stub + XSAVE + 2x TLS_SET_TP + thread lookup) | 364-431 |
| trap path (ud2 + SIGILL) | 3270-3580 |
| Linux native on the host | 62.5 |

clock_gettime(MONOTONIC) (`tests/clockbench.out`): 24 ns through the vDSO, 420 ns as a system call
(`SHIMX_NOVDSO=1`), 11.9 ns natively on the host. Startup of `import numpy, onnxruntime, PIL.Image`:
0.59 s decoding every library, 0.44 s with the site cache (`tests/sitecache.out`; decoding 179 ms -> 1.3 ms).

## Build, VM, tests

```
./build.sh                                   # build/shimx for QNX (links Shimyard's shims, -lsocket)
$SHIMYARD_VM/../shimx-rt/vm.sh boot                # the runtime VM: ssh 2291, guest :8080 -> host :18080,
                                             # second disk linuxroot.img mounted at /lx
./guest.sh put build/shimx <test binaries>   # -> /data/rt
./guest.sh run 'sh /data/rt/run_phase2.sh'   # tests/phase2.out
```
`/lx` (linuxroot.img, qnx6, 512 MiB) is built on the host with `mkqnx6fsimg` from a folder holding
`/opt/python` (cpython-3.12.16+20261211-x86_64-unknown-linux-gnu-install_only_stripped.tar.gz,
sha256 cd332a11067f6b347839bc5f88a350b0bc00437a1e1db7629d66e03a7d4fba56, matching the release's
SHA256SUMS) and Ubuntu's ld-linux-x86-64.so.2, libc, libm, libpthread, libdl, libutil.
Test programs (`tests/*.c`) are built on the host with `gcc -static -O2 -pthread`.

# Appendix: the feasibility spike (2026-12-12)

Status: **GO** (2026-12-12). Milestones 1, 2 and 3 pass on the QNX guest; fast path measured. Everything here was measured on the VM
copy `$SHIMYARD_VM/../shimx-rt` (QNX 8.0.0 x86_64, QEMU/KVM `-cpu host`, 2 vCPU, 1 GiB, Intel host at ~3 GHz).

## Verdict

**Go.** Unmodified x86_64 Linux ELF programs run on QNX 8.0 x86_64 as plain QNX processes:
a static glibc program, the official static musl busybox (shell, pipes, fork + execve, ls, cat,
uname, tr, wc, sort, find, sha256sum, date) and a dynamically linked glibc program loaded by its
own `ld-linux-x86-64.so.2` from a guest root. Nothing in QNX had to change and no VM is involved.

- Interception that works: `syscall` -> `ud2` in place, emulated in a SIGILL handler, **3.0 µs/call**;
  plus a detour fast path for the `mov $nr,%eax; syscall` form, **~345 ns/call**. Host Linux native
  getpid: 62.5 ns. Native QNX kernel call (sched_yield / ThreadCtl): 130-139 ns.
- The x86_64 TLS problem is solved by a QNX kernel call: `ThreadCtl(_NTO_TCTL_TLS_SET_TP)` sets the
  thread pointer QNX restores into FS, so the guest owns FS for real (no code rewriting for TLS).
- The site finder (x86-64 length decoder + linear sweep of executable sections) agrees with objdump
  on every one of 638,560 instruction boundaries of glibc's libc.so.6 and busybox.

## Layout

| File | What |
| --- | --- |
| `src/shimx.c` | loader (ELF, PT_INTERP, `#!`), initial stack + auxv, SIGILL trap path, fast-path stubs + entry, ~110 Linux syscalls |
| `src/x86len.c`, `src/x86len.h` | x86-64 instruction length decoder, syscall-site sweep |
| `src/linux_abi.h` | Linux x86_64 numbers and struct layouts |
| `tools/sitecheck.c` | host tool: prints sites for diffing against objdump |
| `probe/qnxfacts.c`, `probe/tpfacts.c` | QNX facts probes (step 0) |
| `tests/hello.c`, `tests/sysbench.c`, `tests/milestones.sh`, `tests/milestones.out` | test programs, the guest run script, its captured output |
| `build.sh`, `guest.sh` | build; copy to / run on the guest |

## How to reproduce

```
$SHIMYARD_VM/../shimx-rt/vm.sh boot          # a copy of the Shimyard VM, ssh on 127.0.0.1:2291
cd runtime && ./build.sh                # build/shimx (QNX) and build/sitecheck (host)
gcc -static -O2 -DLINK='"static"'  -o /tmp/x/hello tests/hello.c
gcc         -O2 -DLINK='"dynamic"' -o /tmp/x/hello-dyn tests/hello.c
gcc -static -O2 -o /tmp/x/sysbench tests/sysbench.c
./guest.sh put build/shimx /tmp/x/hello /tmp/x/sysbench busybox tests/milestones.sh   # -> /data/rt
# guest root for milestone 3 (paths as the Linux program sees them):
#   /data/rt/root/lib64/ld-linux-x86-64.so.2, /data/rt/root/lib/x86_64-linux-gnu/libc.so.6,
#   /data/rt/root/bin/hello (= hello-dyn), all copied from the Ubuntu host
./guest.sh run 'sh /data/rt/milestones.sh'
# probes
source ~/qnx800/qnxsdp-env.sh
qcc -Vgcc_ntox86_64 -O2 -o probe/qnxfacts probe/qnxfacts.c
qcc -Vgcc_ntox86_64 -O2 -mfsgsbase -o probe/tpfacts probe/tpfacts.c
./guest.sh put probe/qnxfacts probe/tpfacts && ./guest.sh run 'cd /data/rt && chmod +x qnxfacts tpfacts && ./qnxfacts && ./tpfacts'
```

Guest notes: `/tmp` is on the nearly full `/data` partition; `/dev/shmem` is not executable.
Files go to `/data/rt` (a 52 MB benchmark log was deleted from the private copy to make room).

## Step 0: QNX facts (probe/qnxfacts.c, probe/tpfacts.c)

### Thread pointer (the question that decides the x86_64 design)

| Question | Answer on the guest |
| --- | --- |
| Which segment does QNX libc use for TLS? | **FS**. `__tls()` is `mov %fs:0x10,%rax`; 47 `%fs:` uses and zero `%gs:` uses in libc.so.6. fs:0 is a self pointer, fs:0x10 points at `struct _thread_local_storage` (fs base + 0x40). |
| Are RDFSBASE/WRFSBASE/RDGSBASE/WRGSBASE usable from user mode? | **Yes** (CR4.FSGSBASE is on). A wrfsbase pair costs 8.5 ns. |
| Does a user-written GS base survive? | **No.** It reads back right after the write, but is 0 after a 1 s pure spin (any interrupt/kernel exit). GS cannot carry guest state. |
| Does a user-written FS base survive? | **No, not reliably.** After a 1 s spin or sched_yield it is back to QNX's value (restored from the kernel's per-thread TP on context switch). |
| Is there a call that changes the TP the kernel restores? | **Yes: `ThreadCtl(_NTO_TCTL_TLS_SET_TP, tp)`** (in sys/neutrino.h, undocumented in the HTML docs). After it, FS base = tp survives 1 s spin, sched_yield, usleep, signal delivery, and the signal handler itself runs with FS = tp. Cost **130 ns/call**. |
| Does QNX's signal stub touch FS before calling the handler? | No. `__signalstub` only saves/restores GPRs and calls the handler, then `SignalReturn` (kernel call 0x1b). |

Design consequence (brief's decision table row 1): **the guest owns FS for real.** `arch_prctl(ARCH_SET_FS)`
becomes `ThreadCtl(TLS_SET_TP, guest_tp)`. Every runtime entry (SIGILL handler) first does
`ThreadCtl(TLS_SET_TP, runtime_tp)` (the wrapper uses no FS on its success path) and the exit path does
`ThreadCtl(TLS_SET_TP, guest_tp)` as the last call before returning. No guest code needs rewriting for TLS.

### Syscall trap path (ud2)

- `ud2` raises SIGILL with si_code=1 (ILL_ILLOPC), si_addr = rip = the ud2 address.
- QNX x86_64 `ucontext_t`: `uc_mcontext.cpu` is `X86_64_CPU_REGISTERS` {rdi, rsi, rdx, r10, r8, r9, rax, rbx, rbp, rcx, r11, r12..r15, rip, cs, rflags, rsp, ss}; then `uc_mcontext.fpu` (1024-byte FXSAVE/XSAVE area). No FS/GS base in the context.
- Editing rax and rip += 2 in the handler and returning resumes correctly (emulated result 1012 = expected).
- Round trip: **2829 ns/call** (2900 ns with SA_ONSTACK), 200k calls.
- Native QNX references: getpid 0.5 ns (cached in libc, not a kernel call), clock_gettime 23.8 ns (no kernel call), sched_yield kernel call 138.6 ns.

### CPU state

- CPUID: XSAVE, OSXSAVE, AVX, AVX2, FSGSBASE present; no AVX-512. XCR0 = 0x207 (x87, SSE, AVX, PKRU): every component the CPU offers is enabled by QNX, so guests that pick AVX2 paths from CPUID are safe. XSAVE size 2696 bytes.

### Memory

- `mmap` MAP_FIXED at address 0, 0x10000 and 0x400000: **all allowed** (zpoline-style `call *%rax` trampolines at page 0 are possible; non-PIE ET_EXEC at 0x400000 can be placed at its link address).
- An address hint 256 MiB below main is honoured exactly (stub pages near code are possible).
- 3 GiB RW anonymous on a 1 GiB guest: **ENOMEM**, also with MAP_LAZY. QNX commits anonymous memory at mmap time.
  3 GiB PROT_NONE: ok, then mprotect of 1 MiB to RW: ok. So reserve with PROT_NONE and commit on demand (or in chunks) in the runtime.
- NX enforced: executing a RW page raises SIGSEGV.

## Site finder (src/x86len.c)

Length-only decoder (prefixes, REX, one-byte/0F/0F38/0F3A maps, VEX, EVEX, XOP). Linear sweep of
each SHF_EXECINSTR section (falls back to the whole R+X segment when there are no section headers).
Validation on the host against `objdump -d` (`tools/sitecheck.c` + an all-boundaries variant):

| Binary | syscall sites (ours / objdump) | instruction boundaries (ours / objdump / differing) |
| --- | --- | --- |
| busybox 1.35.0 x86_64 musl static | 250 / 250 | 245,687 / 245,687 / 0 |
| static glibc hello | 135 / 135 | |
| Ubuntu libc.so.6 | 450 / 450 | 392,873 / 392,873 / 0 |
| Ubuntu ld-linux-x86-64.so.2 | 60 / 60 | |

## Milestones (exact output: tests/milestones.out)

Busybox: `https://busybox.net/downloads/binaries/1.35.0-x86_64-linux-musl/busybox`, sha256
`6e123e7f3202a8c1e9b1f94d8941580a25135382b99e8d3e34fb858bba311348` (same hash on the guest).
busybox.net publishes no checksum file for its binaries (busybox.sha256 and SHA256SUMS are 404),
so the hash above is pinned from this download. The binary was never run on the host.

1. **Static glibc hello: PASS.**
   ```
   $ ./shimx ./hello a b
   hello from Linux x86_64 glibc (static), argc=3 argv0=./hello pid=3547158
   ```
   Syscalls made: brk, arch_prctl(SET_FS), set_tid_address, set_robust_list, rseq (ENOSYS),
   prlimit64, getrandom, readlinkat, mprotect, getpid, fstat, write, exit_group.
2. **Static busybox: PASS.**
   ```
   $ ./shimx ./busybox echo hello from busybox
   hello from busybox
   $ ./shimx ./busybox ls /
   bin boot data dev etc proc system tmp usr var        (one per line)
   $ ./shimx ./busybox sh -c 'echo $((6*7))'
   42
   $ ./shimx ./busybox cat t.txt
   line one
   $ ./shimx ./busybox sh -c './busybox echo piped through busybox | ./busybox tr a-z A-Z'
   PIPED THROUGH BUSYBOX
   $ ./shimx ./busybox uname -a
   Linux <hostname> 6.1.0-shimx #1 SMP shimx on QNX 8.0.0 x86_64 GNU/Linux
   $ ./shimx ./busybox sh -c 'false; echo $?; (exit 3); echo $?'
   1
   3
   ```
   Also checked by hand: `date`, `find`, `sort`, `grep -c`, `sha256sum`, `wc`, `head | od`, `env`,
   `cd && pwd`, a `while` loop, and `ls /data/rt | ./busybox wc -l` where the shell's `ls` resolves to
   QNX's native `/bin/ls` and shimx hands it to QNX unchanged (PT_INTERP is `ldqnx-64.so.2`).
   Ten `fork + execve` of `busybox true` from the shell: 0.18 s.
3. **Dynamic glibc hello with its own ld-linux + libc in a guest root: PASS.**
   ```
   $ ./shimx -r /data/rt/root /bin/hello dyn
   hello from Linux x86_64 glibc (dynamic), argc=2 argv0=/bin/hello pid=3633174
   ```
   shimx maps `/lib64/ld-linux-x86-64.so.2` (60 sites), ld.so maps libc.so.6 itself through the
   emulated mmap; the executable mapping is patched before it can run (450 sites in 4 exec sections).
   510 sites total, 403 on the fast path; 7 trapped + 28 fast calls for the whole run.

## Per-syscall cost (getpid in a loop, raw `syscall` instruction, tests/sysbench.c)

| Where | ns/call |
| --- | --- |
| Linux native on the host (Ubuntu, same machine, bare metal) | 62.5, 64.1 |
| shimx trap path (`ud2` + SIGILL + 2x ThreadCtl), QNX guest | 3024, 3147, 2977, 3089, 3053, 3104 |
| shimx fast path (detour stub + XSAVE + 2x ThreadCtl), QNX guest | 345, 349, 349, 357, 359, 346 |
| bare `ud2` + SIGILL round trip, no emulation (qnxfacts) | 2829 (2900 on sigaltstack) |
| native QNX kernel call: sched_yield / ThreadCtl(TLS_SET_TP) | 139 / 130 |
| native QNX getpid (cached in libc, no kernel call) | 0.5 |

About 260 ns of the fast path is the two ThreadCtl(TLS_SET_TP) kernel calls (2 x 130 ns, measured
separately); the stub, XSAVE/XRSTOR and dispatch are the remaining ~85 ns.
Fast-path coverage: 96/135 sites in static glibc hello, 403/510 for dynamic glibc,
122/250 in busybox (musl often loads the number from a register, which keeps those sites on the
trap path).

## How the pieces work (as built)

- **Loader.** Reads the ELF, reserves the span read-write (ET_EXEC at its link address via a hint
  that is verified; QNX has no MAP_FIXED_NOREPLACE), copies segments, patches executable sections,
  then applies final protections page by page (union of segments on shared pages). PT_INTERP is
  loaded as a second image; AT_BASE points at it. `#!` scripts re-exec shimx on the interpreter.
  A program whose interpreter is `ldqnx-64.so.2` is a native QNX program and is exec'd directly.
- **Initial stack.** argc/argv/envp/auxv: AT_PHDR, PHENT, PHNUM, PAGESZ, BASE, FLAGS, ENTRY,
  UID/EUID/GID/EGID, PLATFORM, HWCAP (CPUID.1:EDX), CLKTCK, SECURE, RANDOM, HWCAP2, EXECFN,
  MINSIGSTKSZ; no AT_SYSINFO_EHDR (no vDSO yet). Entry with all GPRs zero (rdx = 0: no rtld_fini).
- **Trap path.** SIGILL handler on a sigaltstack (SA_SIGINFO|SA_ONSTACK). It first switches the TP
  back to the runtime's, checks that rip is a patched site (else: a genuine guest SIGILL), dispatches
  on rax with args rdi, rsi, rdx, r10, r8, r9, writes rax, sets rip += 2 and rcx/r11 like `syscall`,
  then sets the TP to the guest's. QNX's `__signalstub` uses no FS, and ThreadCtl is a bare kernel
  call, so nothing reads FS between the switches. Built with -fno-stack-protector and -z now (no lazy
  PLT resolution inside the handler).
- **Fast path.** For a site preceded by `mov $imm32,%eax` (5 bytes, at a decoded boundary), the mov is
  replaced by `jmp rel32` to a per-site stub in a chunk mapped within +/-2 GiB of the code; the
  `syscall` itself stays as `ud2`, so a branch that lands directly on it still traps correctly.
  The stub skips the 128-byte red zone, saves rflags, loads the number and calls the entry, which
  switches to a runtime stack, saves the GPRs into an `X86_64_CPU_REGISTERS` block, XSAVEs x87/SSE/AVX,
  calls the same dispatcher, restores everything except rax/rcx/r11 and returns. clone, clone3,
  vfork and rt_sigreturn always stay on the trap path. `SHIMX_TRAPONLY=1` disables the fast path.
- **fork / execve.** fork runs inside the handler (QNX fork is async-signal-safe); the child returns
  0 through the same path. execve re-executes shimx on the new program (`-a` carries argv[0], `-r`
  the root); the new shimx unblocks SIGILL first, because the exec happened inside the SIGILL handler.
- **Files.** Paths starting with `/` are prefixed with the guest root (`-r`). Private file mappings
  are anonymous memory filled with pread, which covers ld.so's whole-library first mapping past EOF
  (QNX refuses those) and lets code be patched before it runs; executable ones are scanned using the
  file's section headers. getdents64 goes through fdopendir on a dup of the fd (QNX hands out
  entries through readdir). struct stat, open flags, poll bits, errno, signals, wait status, clock
  ids and rlimit numbers are translated.

