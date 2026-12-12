#!/bin/sh
# Process start cost on an idle guest, with runtime/ctl/bench's programs (one harness for both agents).
# Copy build/shimx and ctl/bench/build/{qforkexec,qtiny,ltiny,lforkexec,lvforkexec,qspawn} to /data/rt.
cd /data/rt
N=${N:-300}
echo "# $(uname -a)"
run() { echo "\$ $*"; "$@"; }
run ./qforkexec $N ./qtiny
run ./qspawn $N ./qtiny
run ./qspawn $N ./shimx ./ltiny
run ./shimx ./lforkexec $N ./ltiny
run ./shimx ./lvforkexec $N ./ltiny
SHIMX_REALFORK=1 run ./shimx ./lvforkexec $N ./ltiny
