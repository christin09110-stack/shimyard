# Building, testing and reproducing shimyard

shimyard is a host tool. It runs on Linux, macOS or Windows with Python 3.10 or newer and does
not need the QNX SDK for `scan`, `shims` and `rules`. `shimyard verify`, `tools/sdk_audit.py`
and the SDK tests need QNX SDP 8.0 (see the end).

## Install

```sh
python3 -m venv .venv
.venv/bin/pip install -e '.[dev]'
```

Dependencies are pinned in `pyproject.toml` (tree-sitter 0.26.0, tree-sitter-c 0.24.2,
tree-sitter-cpp 0.23.4, PyYAML 6.0.3). The pins matter: in review, tree-sitter 0.26.1 parsed
gnulib's `stdio.in.h` differently from 0.26.0 and changed one package's finding count by 99, so
published numbers are only reproducible with these versions. `eval/*.json` records the versions
each run used.

## Run

```sh
.venv/bin/shimyard scan path/to/upstream                       # grouped text report
.venv/bin/shimyard scan path/to/upstream --format html -o report.html \
    --source-url 'https://github.com/OWNER/REPO/blob/main/{path}#L{line}'
.venv/bin/shimyard scan path/to/upstream --format sarif -o shimyard.sarif
.venv/bin/shimyard scan path/to/upstream --fail-on error         # exit 1 on any error (CI)
.venv/bin/shimyard shims path/to/upstream -o path/to/upstream    # qnx_compat.h + link lines
.venv/bin/shimyard rules                                         # the 104 rules and their basis
```

`--fail-on` defaults to `never`, so `scan` exits 0 even when it reports errors. CI jobs that
should fail on findings must pass `--fail-on error` (or `warning`).

The SARIF file sets `SRCROOT` to the scanned directory and gives every result a
`partialFingerprints` entry, so the GitHub `upload-sarif` action and the VS Code SARIF viewer
resolve paths and de-duplicate across runs.

## Tests

```sh
.venv/bin/python -m pytest -q
```

`tests/test_rules.py` has a "fires on this / stays silent on that" pair for every QNX 7 to 8.0
migration rule and the other rules most likely to misfire. `tests/test_regressions.py` has one
test per defect found in the first review. `tests/test_shimyard.py` checks the catalogue against
two oracles scraped from QNX's 8.0 documentation (`src/shimyard/data/qnx80_libref.tsv`, the C
Library Reference index, and `qnx80_iosock.tsv`, the io-sock Socket API page): no rule may call a
documented function "missing", and every suggested replacement must be documented.

## Reproducing the evaluation

The evaluation needs two things outside this repository, both under `$SHIMYARD_CACHE` (any directory; `./cache` by default):

1. A clone of `github.com/qnx-ports/aports` at commit `1e319b1f87b1df056516a4e5afa9274b2aba8e3d`
   in `$SHIMYARD_CACHE/aports` (only used for the "walls" metric, which reads each APKBUILD).
2. The pristine upstream sources of each package (about 2.5 GB), in `$SHIMYARD_CACHE/upstream`.

```sh
git clone https://github.com/qnx-ports/aports $SHIMYARD_CACHE/aports
git -C $SHIMYARD_CACHE/aports checkout 1e319b1f87b1df056516a4e5afa9274b2aba8e3d
# optional: rebuild the patch index (it is committed as corpus/data/aports-index.json)
.venv/bin/python corpus/index_aports.py $SHIMYARD_CACHE/aports corpus/data/aports-index.json
# download and unpack every upstream tarball the APKBUILDs name (resumable; logs to fetch.jsonl)
.venv/bin/python corpus/fetch_upstream.py corpus/data/aports-index.json $SHIMYARD_CACHE/upstream
# score the dev split (about 15 minutes; prints one line per package)
.venv/bin/python eval/evaluate.py --split dev --out eval/dev.json
```

`--split` is required on purpose. The sealed split (40% of packages, chosen by a hash of the
package name in `corpus/index_aports.py`) was scored once, after every rule and the metric were
frozen (commit `30ebb6c`); its result is `eval/heldout.json`. It has not been re-run since, and the
rule corrections from the SDK audit came after it, so the sealed score describes `30ebb6c`.

## With the QNX SDK

shimyard itself never runs on QNX; it reads source code on the host. Three parts use QNX SDP 8.0
(found from `$SHIMYARD_QNX_SDK`, a shell that sourced `qnxsdp-env.sh`, or `~/qnx800`):

```sh
.venv/bin/python tools/sdk_audit.py            # every rule's claims vs SDP 8.0 -> eval/sdk_audit.json (~15 s)
.venv/bin/shimyard verify ../_clones/can-utils -o results/verify-can-utils.json --html results/verify-can-utils.html
.venv/bin/shimyard verify ../_clones/mosquitto -o results/verify-mosquitto.json --html results/verify-mosquitto.html
.venv/bin/shimyard verify ../_clones/mavlink-router --configure-arg=-Dsystemdsystemunitdir=/usr/lib/systemd/system \
    -o results/verify-mavlink-router.json --html results/verify-mavlink-router.html
.venv/bin/python -m pytest                      # the qcc tests skip, with a reason, without the SDK
```

The projects in `results/` are can-utils `834ceef`, mavlink-router `5e38c7a` (with its
`mavlink_c_library_v2` submodule) and mosquitto tag `v2.0.22`, cloned unmodified.
`results/build-mosquitto-ninja.log` is a full ninja build of mosquitto for QNX after verify configured it: the
broker, libmosquitto, libmosquittopp, the clients, `mosquitto_passwd` and the two example plugins link. Left out:
`mosquitto_ctrl` and the dynamic-security plugin (they need cJSON, which the SDK does not have, so CMake
skips them), and the man pages (`xsltproc` failed on the host; ninja's exit status 5 is from those). verify needs
cmake, meson and ninja on the host for the build-system path, and gcc/g++ for the host comparison.
x86_64 (`gcc_ntox86_64`) is the default. `SHIMYARD_ARCH=aarch64le shimyard verify <dir>` uses
`gcc_ntoaarch64le` (checked on libmnl and mbusd: `results/aarch64le/`); no aarch64 target was run.

### Verify sets and re-scoring

```sh
# a pre-registered set, once (each set's eval/verify-set*.md has the exact command and arguments)
tools/run_verify_set.sh ../_clones/verify-set-3 results/verify-set-3/run1 iperf-3.17.1 libmnl-1.0.5 \
    libnl-3.10.0 i2c-tools-4.4 libubox:-DBUILD_LUA=OFF,-DBUILD_EXAMPLES=OFF mbusd
# frozen runs re-scored with the current scorer (findings and errors kept; failing units recompiled
# with and without -D_QNX_SOURCE for the strict-ISO cause), then the tables in eval/RESULTS.md
.venv/bin/python tools/rescore.py results/verify-set-2/run1 results/verify-set-2/rescored
.venv/bin/python tools/verify_table.py results/verify-set-2/rescored/verify-*.json
```

To run a set on a frozen scanner commit while the working tree changes, check the commit out in
a git worktree and put its `src` first on `PYTHONPATH` (the editable install would otherwise pick
up working-tree edits; see `eval/verify-set-3.md`).

## On a QNX 8.0 target (QEMU, x86_64)

shimyard runs on the host; the target is for the port demos and the shim checks.

Three variables keep machine paths out of the scripts:

- `SHIMYARD_VM`: the directory that holds the QEMU image (any empty directory).
- `SHIMYARD_KEY`: the private key whose `.pub` goes into the image as root's key.
- `SHIMYARD_CACHE`: where the evaluation caches live (see above; defaults to `./cache`).

Build the image once:

```sh
source ~/qnx800/qnxsdp-env.sh
mkdir -p "$SHIMYARD_VM" && cd "$SHIMYARD_VM"
mkqnximage --noprompt --force --type=qemu --arch=x86_64 --ssh-ident="$SHIMYARD_KEY.pub"
```

shimyard's demos only need SSH into the guest, so QEMU's user-mode network with one forwarded
port is enough (no bridge, no root). From the image directory:

```sh
PORT=2236
mac=$(sed -n "s/^OPT_MACADDR='\(.*\)'/\1/p" output/options)
args=(-m 1G -smp 2 -enable-kvm -cpu host -nographic -monitor none
      -kernel output/ifs.bin
      -drive id=disk0,if=ide,file=output/disk-qemu.vmdk
      -device virtio-net-pci,netdev=n0,mac="$mac" -netdev user,id=n0,hostfwd=tcp:127.0.0.1:$PORT-:22
      -device virtio-rng-pci,rng=r0 -object rng-random,id=r0,filename=/dev/urandom
      -serial file:output/serial.log -pidfile output/qemu.pid)
qemu-system-x86_64 "${args[@]}" > output/qemu.out 2>&1 &
until grep -qs "Startup complete" output/serial.log; do sleep 1; done
# later: kill "$(cat output/qemu.pid)"
```

The default image has devc-pty (`/dev/ttyp0`/`/dev/ptyp0`), io-sock and sshd, which is all the
demos need. The guest reaches the host as 10.0.2.2. The scripts below take the SSH port and use
the root key in `$SHIMYARD_KEY`.

```sh
# the epoll, eventfd and timerfd shims, every check, on the target (see docs/shims.md); exits non-zero on any FAIL
tools/shim_checks_on_qnx.sh $PORT results/shim-checks/on-qnx.log
# the demo port: linyacool/WebServer from its Git URL, shims, qcc build, load test on the target
# (one load test per boot; reboot between runs: back-to-back WebBench runs can stall a 2-vCPU guest)
results/port-webserver/reproduce.sh /tmp/ws-port $PORT   # -> /tmp/ws-port/4-target.log
# port 1: microcom from the release tarball: scan, shims, build (fails without the header, links
# with it), then on the target at 230400 baud on a pty
results/port-demo/reproduce.sh /path/to/microcom-2023.09.0.tar.xz $PORT   # -> results/port-demo/9-reproduce.log
# port 2: mavlink-router from a fresh GitHub clone with the generated shims, built and run
results/port-demo-3/reproduce.sh /tmp/mr-port $PORT     # -> results/port-demo-3/6-reproduce-timerfd-counts.log
```

The binaries are built with the SDK's gcc driver (`x86_64-pc-nto-qnx8.0.0-gcc`, which is what
autotools and Meson pick for `--host=x86_64-pc-nto-qnx8.0.0`) or with `qcc -Vgcc_ntox86_64`; both
are the SDP 8.0 gcc 12.2.0.
