#!/bin/sh
# Run on the QNX guest from /data/rt (shimx, hello, busybox, sysbench, root/ copied there).
cd /data/rt
B="./shimx ./busybox"
echo '$ ./shimx ./hello a b';                          ./shimx ./hello a b; echo "[exit $?]"
echo '$ ./shimx ./busybox echo hello from busybox';    $B echo hello from busybox; echo "[exit $?]"
echo '$ ./shimx ./busybox ls /';                       $B ls /; echo "[exit $?]"
echo "\$ ./shimx ./busybox sh -c 'echo \$((6*7))'";    $B sh -c 'echo $((6*7))'; echo "[exit $?]"
echo '$ ./shimx ./busybox cat t.txt';                  $B cat t.txt; echo "[exit $?]"
echo "\$ ./shimx ./busybox sh -c './busybox echo piped through busybox | ./busybox tr a-z A-Z'"
$B sh -c './busybox echo piped through busybox | ./busybox tr a-z A-Z'; echo "[exit $?]"
echo '$ ./shimx ./busybox uname -a';                   $B uname -a; echo "[exit $?]"
echo "\$ ./shimx ./busybox sh -c 'false; echo \$?; (exit 3); echo \$?'"; $B sh -c 'false; echo $?; (exit 3); echo $?'
echo '$ ./shimx -r /data/rt/root /bin/hello dyn';      ./shimx -r /data/rt/root /bin/hello dyn; echo "[exit $?]"
echo '--- per-call cost'
for i in 1 2 3; do ./shimx ./sysbench 1000000; done
for i in 1 2 3; do SHIMX_TRAPONLY=1 ./shimx ./sysbench 200000; done
