#!/bin/sh
# Run shimyard verify on every project of a verify set, sequentially.
#   tools/run_verify_set.sh <clones dir> <out dir> name[:configure-arg,configure-arg] ...
set -u
clones=$1; out=$2; shift 2
mkdir -p "$out"
for spec in "$@"; do
  name=${spec%%:*}; args=""
  case "$spec" in *:*) for a in $(echo "${spec#*:}" | tr ',' ' '); do args="$args --configure-arg=$a"; done;; esac
  short=$(echo "$name" | sed 's/-[0-9][0-9.]*$//')
  shimyard verify "$clones/$name" --jobs 6 $args -o "$out/verify-$short.json" --html "$out/verify-$short.html" \
    > "$out/verify-$short.txt" 2> "$out/verify-$short.err"
  echo "$short: $(sed -n 2,5p "$out/verify-$short.txt" | tr '\n' ' ')"
done
