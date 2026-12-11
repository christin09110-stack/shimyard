#!/bin/sh
# cross-build the server and its WebBench with the QNX SDP 8.0 toolchain, the repo's own Makefile
Q="q++ -Vgcc_ntox86_64_cxx"
make -s -C WebServer/WebServer -j4 WebServer CC="$Q" CXX="$Q" \
  CXXFLAGS="-std=c++11 -O2 -D_PTHREADS -D_QNX_SOURCE -I$PWD/gen/qnx_include -include $PWD/gen/qnx_compat.h" \
  LIBS="$PWD/gen/qnx_epoll.o $PWD/gen/qnx_eventfd.o -lsocket -Wl,--wrap=read,--wrap=write,--wrap=close"
qcc -Vgcc_ntox86_64 -O2 -include gen-bench/qnx_compat.h WebServer/WebBench/webbench.c -lsocket -o webbench-qnx
