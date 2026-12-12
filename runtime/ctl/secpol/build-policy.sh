#!/bin/bash
# build-policy.sh: compose policy-full.txt = Linux type declarations + the system rules learned by
# secpolgenerate (system-learned.txt) + the Linux rules (linux.txt), and compile it to secpol.bin.
set -e
cd "$(dirname "$0")"
source "$HOME/qnx800/qnxsdp-env.sh" >/dev/null
# Root's override of file permissions (iofunc/read, iofunc/dup) becomes opt-in per type instead of a
# default for root in every type: every system type keeps it, the Linux types do not get it.
SYS=$(grep -E '^type ' system-learned.txt | sed 's/type \(.*\);/\1/' | grep -v '^default$' | tr '\n' ' ')
{ grep -E '^(attribute|type) ' linux.txt
  sed -e 's/^ability iofunc\/read allow { root };/ability iofunc\/read allow { };/' \
      -e 's/^ability iofunc\/dup allow { root };/ability iofunc\/dup allow { };/' system-learned.txt
  echo "# root's file-permission override, granted to every system type (not to linux_app)"
  echo "allow { $SYS } self:ability { iofunc/read iofunc/dup };"
  grep -v -E '^(attribute|type) ' linux.txt; } > policy-full.txt
mkdir -p build
secpolcompile -o build/secpol.bin policy-full.txt
ls -la build/secpol.bin
