# runtime/ctl: CPU budgets, security types and process start for Linux programs under shimx

`shimctl` starts a Linux program (normally `shimx [-r ROOT] program ...`) inside a QNX envelope:
CPUs, a priority ceiling, a CPU budget, its own QNX uid and its own secpol type. The QNX kernel and
process manager hold all of it, not shimx, so it carries through every Linux fork, every Linux
execve (a re-exec of shimx) and every thread.

All numbers below come from QNX 8.0.0 x86_64 guests under QEMU/KVM with 2 vCPUs and QEMU pinned to
two P-cores of the host (`vm-boot.sh`). The raw output of every run, with its command and the guest
`uname`, is in `results/`.

```
shimctl [--cpus MASK] [--max-prio P] [--prio P[f|r|o]] [--budget PCT [--period MS] [--low-prio P]]
        [--uid U[:G]] [--type NAME [--policy PATH]] [--drop] [--show] [--] program [args...]
shimctl --pid PID [--watch MS] [--cpus MASK] [--prio P] [--budget PCT ...]   # impose on a running process
```

## What shimctl uses (all kernel-enforced)

QNX 8.0 has no adaptive partitioning (`SchedCtl()` only offers `SCHED_PROCESSOR_ONLINE/OFFLINE`), so
the envelope is built from what 8.0 does have:

1. **SCHED_SPORADIC** (POSIX sporadic server): each thread runs at its priority for `budget` of every
   `period`, then at `low priority` until replenished. Set at spawn
   (`posix_spawnattr_setschedpolicy`), or imposed later from outside on every thread of a running
   process with `SchedSet` (`shimctl --pid PID [--watch MS]`).
2. **Runmask + inherit mask** (`pthread_spawnattr_setrunmask_np` + `POSIX_SPAWN_EXPLICIT_CPU`): the
   app, its threads and its children stay on the given CPUs.
3. **Priority ceiling**: the PRIORITY ability is denied and locked (inherited), so the kernel holds
   the app at the unprivileged ceiling set by `procnto -P` (63 by default). For a ceiling of 64 or
   more the ability is allowed for the subrange 1..P only. Measured: `--max-prio 40`: setprio 63 OK,
   64 EPERM; `--max-prio 70`: 70 OK, 71 EPERM. shimctl also exports `SHIMX_PRIO_CEILING` and
   `SHIMX_SCHED_LOCKED`, which shimx applies to the Linux scheduling calls themselves.
4. `--drop`: deny and lock the abilities a Linux program never needs (IO, interrupts, physical
   memory, clock set, reboot, pathspace, trace, cross-process debug and memory read, ...).

## 1. The AI detector beside a 1 ms QNX control loop

`rtdemo` (`src/rtdemo.c`) runs every part as its own QNX process, placed with spawn attributes:

- the control loop: FIFO 70 on CPU 1, a high-resolution timer (tolerance 1 ns) every 1 ms, then
  300 us of computation (a fixed loop count calibrated before anything else runs). A period is
  missed when its work is not finished within the period;
- a QNX worker: RR 20 on CPU 0;
- idle keepers at priority 1 on each CPU, which keep the vCPUs from halting.

`--live` prints the loop's running count once a second. The loop keeps its counters in a shared
memory page (two plain stores per period, no I/O) and rtdemo prints them from the other CPU.

The detector is YOLOX-nano on the official, unmodified onnxruntime 1.32 wheel and CPython 3.12,
all Linux builds, under shimx (`../demos/onnx`). `bench/onnx_loop.py` runs inference flat out and
prints frames per second. It asks for FIFO 99 on every CPU, as a careless Linux service would.
`rt-onnx.sh`, 20 s per row (20,000 periods), `results/rt-onnx.txt`:

| run | detector envelope | missed periods | worst response | detector |
| --- | --- | ---: | ---: | ---: |
| O1 | no detector | 4 | 1101 us | - |
| O2 | normal priority 10, no envelope | 82 | 1501 us | ~24 frames/s |
| **O3 OFF** | asks FIFO 99, every CPU, no envelope | **18,972** | **5.9 s** | ~116 frames/s |
| **O4 ON** | same request, ceiling 63 + budget 50% of 10 ms, every CPU | **3** | **1097 us** | **~50 frames/s** |
| O5 ON | CPU 0 only, ceiling 63 + budget 50% | 1 | 1134 us | ~30 frames/s |

With the budget on, the loop does as well as with no detector at all (3 vs 4 missed periods, worst
1097 vs 1101 us), and the detector still delivers about 50 frames a second inside its budget.

The same pair recorded with `--live`, 12 s each (`results/rt-onnx-live.txt`): OFF missed 10,351 of
12,000 periods, worst response 10.3 s; ON missed 3 of 12,000, worst 1120 us, while the detector ran
at about 33 frames a second. In the OFF run the terminal itself stops for the whole run: ssh and
io-sock run below the detector's FIFO 99, so the per-second lines arrive together at the end.

## 2. A Linux busy loop at FIFO 99, and its throughput inside a budget

The Linux program here is `shimx busybox sh -c 'while :; do :; done'`, one copy per CPU, asking for
FIFO 99. `rt-budget.sh`, 10 s per row, `results/rt-budget.txt`:

| run | Linux envelope | missed periods (of 10,000) | worst response | Linux CPU | QNX worker |
| --- | --- | ---: | ---: | ---: | ---: |
| A | no Linux program | 5 | 1047 us | - | 100% |
| **B (OFF)** | FIFO 99, one copy per CPU, no envelope | **10,000** | never ran | 200% | 0% |
| C | ceiling 63 only | 0 | 731 us | 169% | 0% |
| D | budget only (FIFO 99, 25% of 10 ms) | 2720 | 1700 us | 102% | 73% |
| E | ceiling 63 + budget 25% of 10 ms, every CPU | **0** | 676 us | 96% | 73% |
| **F (ON)** | CPU 0 only + ceiling 63 + budget 25% of 10 ms | **0** | 712 us | 54% | 45% |

With no envelope the control loop never runs. The ceiling alone saves the loop but starves ordinary
QNX work. A budget alone leaves the loop waiting while the Linux thread spends its 2.5 ms at FIFO 99.
Ceiling plus budget keeps every deadline and leaves the QNX worker 73%. In F the two copies each
have their own 25% (budgets are per thread), hence 54%.

`lspin` (`bench/lspin.c`, static glibc) counts loop iterations for 10 s at FIFO 30 on CPU 0 next to
the RR 20 QNX worker. `rt-throughput.sh`, `results/rt-throughput.txt`:

| run | budget | lspin rate (M loops/s) | share of the solo rate | QNX worker | loop missed |
| --- | --- | ---: | ---: | ---: | ---: |
| T0 | none, no worker | 3784 | 100% | - | 0 |
| T1 | none | 3432 | 91% | 7% | 0 |
| T2 | 50% of 10 ms | 1961 | 52% | 49% | 5 |
| T3 | 25% of 10 ms | 1053 | 28% | 74% | 1 |
| T4 | app A 40% + app B 10%, both on CPU 0 | A 1795, B 717 | A 47%, B 19% | 40% | 0 |

The Linux program keeps working in proportion to its budget, and two Linux apps get two different
budgets on the same CPU.

**From outside:** `shimctl --pid PID --prio 20f --budget 25 --show` changed a running `shimx lspin`
from `20f` to `20s` (pidin: sporadic) with one `SchedSet` per thread. `--watch MS` repeats this until
the process exits, so threads created later are caught too.

## 3. A security type per Linux app or distro

`secpol/` holds the policy and its tooling. Linux programs get types (`linux_alpine_t`,
`linux_bb_t`, attribute `linux_app`) with only what shimx needs: spawn, fork, prot_exec, map_fixed,
pgrp, sigev_thread, priority 1-63, and channels to the filesystem, /dev/random, pipes and ptys. No
clockset, no signals to other users' processes, no xprocess_*, no devc (serial consoles), no
io-sock, and no file-permission override for root. The image is built with
`mkqnximage --secpol=secure --policy=secpol/policy-full.txt` by `secpol/deploy.sh`.

How the policy was made:
1. The image was first booted with `--secpol=open`, so secpolgenerate learned the rules the whole
   system needs: boot, ssh, shimctl runs (`secpol/system-learned.txt`).
2. `secpol/build-policy.sh` combines those rules with the hand-written Linux rules
   (`secpol/linux.txt`) and turns root's file-permission override (`iofunc/read`, `iofunc/dup`)
   from a default for every type into a grant to the system types only.
3. secpolcompile builds the result into a secure-mode image; secpolpush loads it at boot.

One finding on the way: in an `--secpol=open` image a per-type `restricted` in secpolgenerate's
config has no effect, because mkqnximage starts secpolgenerate with `-t 100`. Confinement needs the
secure image.

`shimctl --uid U --type T` applies uid and type in the same spawn (`POSIX_SPAWN_SETCRED` +
`POSIX_SPAWN_SETTYPEID`). Every attempt below is made from inside the Linux program (busybox sh
under shimx; `secpol/secpol-test.sh`, `results/secpol-test.txt`):

| attempt from inside the Linux app | OFF: QNX root, no type | root + type `linux_bb_t` | uid 2002 + type `linux_bb_t` |
| --- | --- | --- | --- |
| raise priority to FIFO 99 | allowed | **refused** | refused |
| signal slogger2 (system service) | allowed | **refused** | refused |
| read procnto memory `/proc/1/as` | allowed | allowed | **refused** |
| open the serial console `/dev/ser1` | allowed | **refused** | refused |
| open the raw disk `/dev/hd0` | allowed | allowed | **refused** |
| list / read the other distro's root (uid 2001, mode 700) | allowed | allowed | **refused** |
| set the clock | refused | refused | refused |
| signal procnto (pid 1) | refused | refused | refused |

The type takes the abilities away; the per-app uid adds what QNX ties to the uid: other processes'
memory, uid-0-owned devices and other distros' roots. The launch `shimyard-distro commands` prints
is therefore uid + type per distro. `secpol/attempts.sh` is the six-line version recorded for the
video (`results/secpol-compact.txt`: six of six allowed OFF, six of six refused ON).

**Two Linux apps in two types.** App B is `shimctl --uid 2002 --type linux_bb_t -- shimx busybox
sleep 30`. App A tries to signal, debug, read, freeze, list and kill it:

| A's attempt on B | OFF: A is QNX root, no type | ON: A is uid 2001 + `linux_alpine_t` |
| --- | --- | --- |
| signal (`kill -0`) | allowed | **refused** |
| debug-attach `/proc/B/as` rw | refused | **refused** |
| read B's memory `/proc/B/as` | refused | **refused** |
| freeze B's threads (`ThreadCtlExt HOLD`) | refused | **refused** |
| list B's root `/data/distro/bb` | allowed | **refused** |
| terminate (`kill -TERM`) | allowed, B died | **refused, B still alive** |

## 4. Process start

`bench/` holds the harness (`bench/build.sh`, then `bench/run.sh` on the guest): tiny QNX and Linux
programs, fork + exec + wait and vfork + exec + wait in both worlds, and posix_spawn from a QNX
parent. shimx turns a Linux vfork (or `clone(CLONE_VM|CLONE_VFORK)`) followed by execve into one
QNX `posix_spawn` of shimx, with no copy of the parent. That is the path glibc's `posix_spawn` and
Python's `subprocess` take.

## Files

| file | what |
| --- | --- |
| `src/shimctl.c` | the launcher (envelope at spawn, `--pid/--watch` from outside); exports `SHIMX_*` envelope variables for shimx |
| `src/rtdemo.c` | RT-loop harness: spawned processes, HRT timer, calibrated work, idle keepers, CPU accounting by process group, `--live` |
| `src/ctlprobe.c` | native probe: envelope readback, privileged attempts, spinners |
| `rt-budget.sh`, `rt-throughput.sh`, `rt-onnx.sh` | the budget runs (guest side) |
| `bench/` | lspin, ltiny, forkexec (Linux and QNX), qspawn, qtiny, onnx_loop.py, run.sh |
| `secpol/` | linux.txt, system-learned.txt, build-policy.sh, deploy.sh, secpol-test.sh, attempts.sh, config-restricted (the open-mode attempt) |
| `guest.sh`, `vm-boot.sh`, `build.sh` | talk to / boot (and pin) the VMs; build for QNX |

Reproduce:
```
./build.sh && bench/build.sh
./vm-boot.sh                                   # the ctl VM, port 2292, QEMU pinned to CPUs 3,6
./guest.sh put build/* bench/build/* rt-*.sh bench/run.sh busybox ../build/shimx
./guest.sh run 'SECS=10 sh /data/ctl/rt-budget.sh'
./guest.sh run 'SECS=10 sh /data/ctl/rt-throughput.sh'
./guest.sh run "cd /data/ctl; SECS=20 DETECTOR='env PYTHONPATH=/opt/onnx/site ./shimx -r /lx /opt/python/bin/python3 -s /opt/onnx/stage/onnx_loop.py /opt/onnx/stage/yolox_nano.onnx /opt/onnx/stage/dog.jpg' sh rt-onnx.sh"
./guest.sh run 'sh /data/ctl/run.sh'          # process start
WORK=<verified alpine dir> BUSYBOX=<busybox> secpol/deploy.sh
SHIMCTL_PORT=2293 ./guest.sh run 'cd /data/ctl && sh ./secpol-test.sh'
```
