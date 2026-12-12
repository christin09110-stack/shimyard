#!/bin/sh
# Phase 2 tests on the QNX guest. Static Linux test binaries in /data/rt; Linux root on /lx.
cd /data/rt
for t in pthreads futex_shared signals memory net_events; do
	echo "\$ ./shimx ./$t"; ./shimx ./$t; echo "[exit $?]"
	echo "\$ SHIMX_TRAPONLY=1 ./shimx ./$t | tail -1"; SHIMX_TRAPONLY=1 ./shimx ./$t | tail -1
done
echo '$ ./shimx -r /data/rt/root /bin/pthreads   (dynamic glibc)'; ./shimx -r /data/rt/root /bin/pthreads; echo "[exit $?]"
echo "\$ ./shimx -r /lx /opt/python/bin/python3 -c 'import os,threading,socket,json; print(...)'"
./shimx -r /lx /opt/python/bin/python3 -c 'import os,threading,socket,json; print(json.dumps({"os": " ".join(os.uname()), "threads": threading.active_count(), "host": socket.gethostname(), "pid": os.getpid()}))'; echo "[exit $?]"
echo '$ ./shimx -r /lx /opt/python/bin/python3 /tmp/py_smoke.py'; ./shimx -r /lx /opt/python/bin/python3 /tmp/py_smoke.py; echo "[exit $?]"
echo '$ time ./shimx -r /lx /opt/python/bin/python3 -c pass'; time ./shimx -r /lx /opt/python/bin/python3 -c pass
