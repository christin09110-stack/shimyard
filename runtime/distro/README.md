# runtime/distro: a verified Linux distro root for shimx

`shimyard-distro` (host-side Python, stdlib only) fetches Alpine Linux's official x86_64
minirootfs, verifies it twice, and unpacks it into a root folder on the QNX guest. shimx then runs
Alpine's own programs from that root, apk included.

## Verification: checksum and signature

A SHA-256 published on the same server as the tarball only shows the download is not damaged:
whoever can change the tarball on the mirror can change the checksum next to it. shimyard-distro
also checks the release manager's OpenPGP signature:

1. `latest-releases.yaml` from `dl-cdn.alpinelinux.org/alpine/latest-stable/releases/x86_64/` names
   the current minirootfs and its SHA-256.
2. The tarball, its `.sha256` and its detached signature `.asc` are downloaded into a fresh
   scratch dir (`mktemp`, or `--work DIR`). The tarball is never executed or unpacked on the host.
3. The SHA-256 must match both the YAML and the `.sha256` file.
4. Alpine's signing key is downloaded from `https://alpinelinux.org/keys/ncopa.asc` and accepted
   only if its fingerprint is the pinned one:
   **`0482 D840 22F5 2DF1 C4E7 CD43 293A CD09 07D9 495A`** (Natanael Copa, Alpine's release signing
   key). The key goes into a throwaway keyring and `gpgv` checks the signature.
5. `verify.json` records the file, the three hashes, the key URL, the key's fingerprint(s), the
   pinned fingerprint, the gpgv output and the result. `install` refuses anything not verified,
   and re-hashes the tarball before copying it.

Run of 2026-12-12 (`results/fetch.txt`, `results/verify.json`):
```
latest stable minirootfs: alpine-minirootfs-3.25.0-x86_64.tar.gz (version 3.25.0, 3715252 bytes)
sha256 2ca566adec81d9e0002c2a50366c3a139236bfc9b5763165fd02809613bab568: yaml match, .sha256 match
gpgv: Signature made Thu 03 Dec 2026 09:41:30 PM GMT
gpgv:                using RSA key 0482D84022F52DF1C4E7CD43293ACD0907D9495A
gpgv: Good signature from "Natanael Copa <ncopa@alpinelinux.org>"
verified: True
```
Negative test (`results/tamper-test.txt`): the same tarball with one bit flipped at offset 100000
gives `BAD signature from "Natanael Copa <ncopa@alpinelinux.org>"`, exit status 1.

## Install on the guest

```
./shimyard-distro fetch alpine                          # prints the work dir
./shimyard-distro install alpine --work /tmp/shimyard-alpine-XXXX --port 2292 \
                                 --root /data/distro/alpine --uid 2001
```
The tarball is copied over ssh and its SHA-256 checked again on the guest (`openssl dgst`). It is
unpacked with QNX's own `gzip | tar` (symlinks such as `/bin/sh -> /bin/busybox` are kept), owned
by the distro's uid, and the root is set to mode 700. Another distro running under a different uid
cannot read it; `../ctl`'s security test checks exactly that. Result:
`installed Alpine 3.25.0 into /data/distro/alpine (owner uid 2001, mode 700)` (`results/install.txt`).

## Alpine on QNX 8.0

Alpine's programs are dynamically linked against musl (`/bin/busybox`: ELF PIE, interpreter
`/lib/ld-musl-x86_64.so.1`). shimx loads them with musl's own loader and resolves every path and
symlink inside the root, like a chroot. Recorded on 2026-12-12 (`results/apk-add.txt`):

```
$ ./shimx -r /data/distro/alpine /bin/sh -c "cat /etc/alpine-release; uname -sr"
3.25.0
Linux 6.1.0-shimx
$ ./shimx -r /data/distro/alpine /sbin/apk add figlet
(1/1) Installing figlet (2.2.5-r3)
Executing busybox-1.38.0-r9.trigger
OK: 8874 KiB in 17 packages
$ ./shimx -r /data/distro/alpine /usr/bin/figlet -w 100 QNX 8.0
  ___  _   ___  __   ___   ___
 / _ \| \ | \ \/ /  ( _ ) / _ \
| | | |  \| |\  /   / _ \| | | |
| |_| | |\  |/  \  | (_) | |_| |
 \__\_\_| \_/_/\_\  \___(_)___/
```
`apk update` fetched both signed indexes over HTTPS (`OK: 28645 distinct packages available`);
`apk add` then downloads, verifies and installs the package and runs busybox's trigger. The root
needs a nameserver in its `/etc/resolv.conf` (the guest's DHCP one, 10.0.2.3 under QEMU).

Inside a budget and its own security type, as the distro's own uid (secure-mode image;
`shimyard-distro commands alpine` prints the same):
```
./shimctl --uid 2001 --type linux_alpine_t --policy /proc/boot/secpol.bin \
          --cpus 1 --max-prio 63 --budget 25 -- ./shimx -r /data/distro/alpine /bin/sh
```
