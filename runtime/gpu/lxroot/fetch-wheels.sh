#!/bin/bash
# Fetch the stock PyPI wheels for the moderngl demo and unpack them into $SHIMYARD_VM/../shimx-gpu/wheels/site
# (picked up by build-lxroot.sh as /opt/gl/site). Hashes pinned from https://pypi.org/pypi/<pkg>/<ver>/json.
set -e
W=$SHIMYARD_VM/../shimx-gpu/wheels; mkdir -p "$W/dl"; cd "$W/dl"
cat > sha256.txt <<'H'
99a3b90929f11a2311328e6edac08fc70f1d6fe73f0f42ce222e1adfcaebd484  moderngl-5.13.0-cp312-cp312-manylinux2014_x86_64.manylinux_2_17_x86_64.manylinux_2_28_x86_64.whl
4c0aeecf4a31294377b54ab63542e0f39e042b816fe9ee06c50b2bdfb1a45546  glcontext-3.2.0-cp312-cp312-manylinux1_x86_64.manylinux_2_28_x86_64.manylinux_2_5_x86_64.whl
H
pip download --no-deps --only-binary=:all: --platform manylinux2014_x86_64 --platform manylinux_2_17_x86_64 \
    --platform manylinux_2_28_x86_64 --python-version 3.12 --implementation cp --abi cp312 \
    moderngl==5.13.0 glcontext==3.2.0 -d . >/dev/null
sha256sum -c sha256.txt
rm -rf "$W/site.new"; mkdir -p "$W/site.new"
for w in $(awk '{print $2}' sha256.txt); do python3 -I -m zipfile -e "$w" "$W/site.new"; done
rm -rf "$W/site"; mv "$W/site.new" "$W/site"; ls "$W/site"
