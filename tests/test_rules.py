"""Per-rule table: each snippet must fire the rule, and its counterpart must stay silent."""
from pathlib import Path

import pytest

from shimyard.model import load_rules
from shimyard.scanner import scan

RULES = load_rules()

# rule id, file name, fires on, stays silent on
CASES = [
    ("PS236", "a.c", "#include <strings.h>\nvoid f(char *b){ bzero(b, 4); }", "#include <string.h>\nvoid f(char *b){ memset(b, 0, 4); }"),
    ("PS237", "a.c", "#include <fcntl.h>\nint f(int fd){ return fcntl(fd, F_SETFL, FASYNC); }",
     "#include <fcntl.h>\nint f(int fd){ return fcntl(fd, F_SETFL, O_ASYNC); }"),
    ("PS238", "a.c", "#include <netinet/in.h>\nint o = IPV6_ADD_MEMBERSHIP;", "#include <netinet/in.h>\nint o = IPV6_JOIN_GROUP;"),
    ("PS229", "a.c", "#include <time.h>\nvoid f(void){ struct itimerspec its = {{0, 0}, {0, 1000000}}; (void)its; }",
     "#include <time.h>\nvoid f(void){ struct itimerspec a = {.it_interval = {0, 0}, .it_value = {0, 5}};\n"
     " struct itimerspec b = {{0, 5}, {0, 5}}; struct itimerspec c = {0}; (void)a; (void)b; (void)c; }"),
    ("PS229", "a.cpp", "#include <time.h>\nvoid f(){ itimerspec its{{1, 0}, {0, 0}}; (void)its; }",
     "#include <time.h>\nvoid f(){ itimerspec its{}; (void)its; }"),
    ("PS230", "a.c", "#include <net/if.h>\nint f(struct ifreq *r){ return r->ifr_ifindex; }",
     "#include <net/if.h>\nint f(struct ifreq *r){ return r->ifr_index; }"),
    ("PS231", "a.c", "#include <sys/socket.h>\nint f(int s){ return send(s, \"x\", 1, MSG_CONFIRM); }",
     "#include <sys/socket.h>\nint f(int s){ return send(s, \"x\", 1, 0); }"),
    ("PS232", "a.c", "#include <sys/socket.h>\nint f(int s){ int o = 1; return setsockopt(s, SOL_SOCKET, SO_TIMESTAMPING, &o, sizeof o); }",
     "#include <sys/socket.h>\nint f(int s){ int o = 1; return setsockopt(s, SOL_SOCKET, SO_TIMESTAMP, &o, sizeof o); }"),
    ("PS233", "a.c", "#include <sys/socket.h>\nint f(int s){ int m = 7; return setsockopt(s, SOL_SOCKET, SO_MARK, &m, sizeof m); }",
     "#include <sys/socket.h>\nint f(int s){ int m = 7; return setsockopt(s, SOL_SOCKET, SO_RCVBUF, &m, sizeof m); }"),
    ("PS234", "a.c", "#include <errno.h>\nint f(int e){ return e == ENOMEDIUM; }",
     "#include <errno.h>\nint f(int e){ return e == ENXIO; }"),
    ("PS235", "a.c", "#include <termios.h>\nvoid f(struct termios *t){ t->c_lflag &= ~FLUSHO; }",
     "#include <termios.h>\nvoid f(struct termios *t){ t->c_lflag &= ~ECHO; }"),
    ("PS101", "a.c", "int f(void){ return epoll_create1(0); }",
     "#ifdef __linux__\nint f(void){ return epoll_create1(0); }\n#endif"),
    ("PS104", "a.c", "#include <sys/timerfd.h>", "#include <time.h>"),
    ("PS111", "a.c", "#include <linux/i2c-dev.h>", '#include "linux/i2c-dev.h"'),
    ("PS115", "a.c", "int x = SOL_TCP;", "#ifndef SOL_TCP\n#define SOL_TCP IPPROTO_TCP\n#endif\nint x = SOL_TCP;"),
    ("PS124", "a.c", "void f(int fd){ struct termios2 t; ioctl(fd, TCGETS2, &t); }",
     "void f(int fd){ struct termios t; cfsetispeed(&t, 921600); tcsetattr(fd, 0, &t); }"),
    ("PS202", "a.c", "void f(char *s){ strchrnul(s, ':'); }", "void f(char *s){ getdtablesize(); }"),
    ("PS212", "a.c", "#include <pty.h>", '#include "pty.h"'),
    ("PS216", "a.c", "int f(void){ return SA_RESTART; }", "#ifdef SA_RESTART\nint f(void){ return SA_RESTART; }\n#endif"),
    ("PS221", "a.c", "void f(char *b){ itoa(5, b, 10); }", "void f(char *b){ snprintf(b, 4, \"%d\", 5); }"),
    ("PS221", "q.c", "#ifdef __QNX__\nvoid f(void){ sigblock(1); }\n#endif", "void f(void){ sigprocmask(0, 0, 0); }"),
    ("PS301", "a.c", "#if defined(__linux__) || defined(__FreeBSD__)\nint a;\n#endif",
     "#if defined(__linux__) || defined(__FreeBSD__) || defined(__QNX__)\nint a;\n#endif"),
    ("PS503", "a.c", "void f(void){ char b[300000]; }", "void f(void){ char b[60000]; }"),
    ("PS506", "a.c", "void f(int n){ char b[n]; }", "void f(void){ char b[BUFSZ]; }"),
    ("PS507", "a.c", "void f(pthread_attr_t *a, struct sched_param *p){ pthread_attr_setschedparam(a, p); }",
     "void f(pthread_attr_t *a, struct sched_param *p){ pthread_attr_setinheritsched(a, PTHREAD_EXPLICIT_SCHED);"
     " pthread_attr_setschedparam(a, p); }"),
    ("PS508", "a.c", "int p = SCHED_FIFO;", "int p = SCHED_OTHER;"),
    ("PS701", "q.c", "#ifdef __QNX__\nint f(void){ return InterruptAttach(1, h, 0, 0, 0); }\n#endif",
     "#ifdef __QNX__\nint f(void){ return InterruptAttachThread(1, 0); }\n#endif"),
    ("PS702", "q.c", "void f(struct _clockperiod *n){ ClockPeriod(CLOCK_REALTIME, n, NULL, 0); }",
     "void f(struct _clockperiod *o){ ClockPeriod(CLOCK_REALTIME, NULL, o, 0); }"),
    ("PS703", "q.c", "#ifdef __QNX__\nuint64_t f(void){ return SYSPAGE_ENTRY(qtime)->nsec; }\n#endif",
     "uint64_t f(void){ return clock_gettime_mon_ns(); }"),
    ("PS704", "q.c", "#if defined(__QNX__)\nvoid *p = _SYSPAGE_ENTRY(_syspage_ptr, new_cpuinfo);\n#endif",
     "#if defined(__QNX__)\nvoid *p = _SYSPAGE_ENTRY(_syspage_ptr, cpuinfo);\n#endif"),
    ("PS705", "q.c", 'int f(void){ return open("/pps/services/clipboard", 0); }', 'int f(void){ return open("/tmp/x", 0); }'),
    ("PS706", "q.c", "void f(void){ pthread_sleepon_lock(); }", "void f(void){ pthread_mutex_lock(0); }"),
    ("PS707", "q.c", "void f(int ch){ int rcvid = MsgReceive(ch, 0, 0, 0); }",
     "void f(int ch){ rcvid_t rcvid = MsgReceive(ch, 0, 0, 0); }"),
    ("PS708", "q.c", "int x = DCMD_I2C_MASTER_SEND;", "int x = DCMD_I2C_SEND;"),
    ("PS709", "q.c", "void f(pthread_mutex_t *m){ shm_open(\"/x\", 0, 0); pthread_mutex_init(m, 0); }",
     "void f(pthread_mutex_t *m, pthread_mutexattr_t *a){ shm_open(\"/x\", 0, 0);"
     " pthread_mutexattr_setpshared(a, PTHREAD_PROCESS_SHARED); pthread_mutex_init(m, a); }"),
    ("PS710", "q.c", "void f(void){ ThreadCtlExt(0, 2, _NTO_TCTL_RUNMASK, 0); }",
     "void f(void){ ThreadCtl(_NTO_TCTL_RUNMASK, 0); }"),
    ("PS711", "q.c", "#include <sys/slog.h>", "#include <sys/slog2.h>"),
    ("PS712", "q.c", "#ifdef __QNXNTO__\nint a;\n#endif", "#ifdef __QNX__\nint a;\n#endif"),
    ("PS714", "q.c", "#include <alsa/asoundlib.h>", "#include <stdio.h>"),
    ("PS612", "config.sub", "case $1 in nto-qnx*) ;; esac", "arm64-* | aarch64le-*) cpu=aarch64 ;;"),
    ("PS713", "configure.ac", "  *qnx[67]*) LIBS=-lunix ;;", "  *nto-qnx*) LIBS=-lsocket ;;"),
    ("PS603", "CMakeLists.txt", "set(CMAKE_C_FLAGS -std=c90)", "set(CMAKE_C_FLAGS -std=c99)"),
]


def _rules(tmp: Path, name: str, text: str) -> set[str]:
    tmp.mkdir(parents=True, exist_ok=True)
    (tmp / name).write_text(text + "\n")
    return {f.rule for f in scan(tmp, RULES).findings}


@pytest.mark.parametrize("rid,name,fires,silent", CASES, ids=[f"{c[0]}-{i}" for i, c in enumerate(CASES)])
def test_rule_fires_and_stays_silent(tmp_path, rid, name, fires, silent):
    assert rid in _rules(tmp_path / "pos", name, fires), f"{rid} did not fire on: {fires}"
    assert rid not in _rules(tmp_path / "neg", name, silent), f"{rid} fired on: {silent}"


def test_every_migration_rule_has_a_case_and_a_qnx_citation():
    covered = {c[0] for c in CASES}
    for r in RULES:
        if r.category == "qnx-migration":
            assert r.id in covered, f"{r.id} has no fires/silent case"
            assert any("qnx.com" in d for d in r.docs), f"{r.id} cites no QNX 8.0 document"


def test_ps102_warns_on_edge_triggered_epollout_without_oneshot(tmp_path):
    """The poll backend and the qnx-ports library deliver EPOLLET level-triggered, so EPOLLOUT|EPOLLET
    without EPOLLONESHOT spins on a writable socket there (the default ionotify backend has real edges);
    with EPOLLONESHOT (linyacool/WebServer) or without EPOLLOUT it does not."""
    def combos(text):
        (tmp_path / "a.c").write_text(text)
        return [f for f in scan(tmp_path, RULES).findings if f.rule == "PS102" and f.symbol == "EPOLLET|EPOLLOUT"]

    hit = combos("#include <sys/epoll.h>\nvoid f(struct epoll_event *e){\n"
                 "  e->events = EPOLLIN | (EPOLLOUT | EPOLLET);\n}\n")
    assert len(hit) == 1 and hit[0].line == 3 and hit[0].severity == "warning"
    assert "busy loop" in hit[0].message and "EPOLLONESHOT" in hit[0].fix
    assert len(combos("#include <sys/epoll.h>\n#define OUT_EV (EPOLLET | EPOLLOUT)\n")) == 1
    assert combos("#include <sys/epoll.h>\nvoid f(struct epoll_event *e){\n"
                  "  e->events = EPOLLOUT | EPOLLET | EPOLLONESHOT;\n  e->events = EPOLLIN | EPOLLET;\n"
                  "  e->events |= EPOLLOUT;\n}\n") == []
