"""Turn scan findings into the mechanical part of a QNX port: a compat header, shim files, link lines.

qnx_compat.h: one line or block per rule (the comment names it); most are the change a qnx-ports
patch made for the same rule, the PS22x ones come from the SDP 8.0 headers.
Shim files (data/shims/): qnx_timerfd.h + qnx_timerfd.c (timerfd on timer_create(SIGEV_PULSE), one
channel and pulse thread per process, one table shared by every translation unit),
qnx_serial.h (baud rates and RTS/CTS without termios2), a sys/errno.h forwarder, and for epoll
qnx_include/sys/epoll.h + qnx_epoll.c (epoll on ionotify() and pulses, one private channel per set,
from data/shims/qnx_epoll_ionotify.c; or, with epoll_backend="poll", on poll() from data/shims/qnx_epoll.c;
both tested on a QNX 8.0 target with data/shims/epoll_test.c), which replaces linking the qnx-ports
epoll library, and for eventfd
qnx_include/sys/eventfd.h + qnx_eventfd.c (a counter on a pipe, tested with data/shims/eventfd_test.c).
The tests compile all of them with qcc (SDP 8.0, x86_64), as C and C++, when the SDK is installed.
"""
from __future__ import annotations

# rule -> lines for the compat header (inside #ifdef __QNX__)
HEADER = {
    "PS210": ["#include <sys/select.h>            /* PS210: select()/fd_set */"],
    "PS211": ["#include <sys/time.h>              /* PS211: struct timeval */"],
    "PS212": ["#include <unix.h>                  /* PS212: forkpty(), openpty(), login_tty() */"],
    "PS213": ["#if __has_include(<sys/memstream.h>)  /* optional package, not in the base SDP 8.0 */",
              "#include <sys/memstream.h>         /* PS213: open_memstream() */",
              "#else",
              "#warning \"PS213: open_memstream() needs the com.qnx.qnx800.target.memstream package\"",
              "#endif"],
    "PS215": ["#include <sys/link.h>              /* PS215: dl_iterate_phdr() */"],
    "PS214": ["#include <limits.h>                /* PS214: PATH_MAX */"],
    "PS216": ["#ifndef SA_RESTART", "#define SA_RESTART 0               /* PS216: retry on EINTR yourself */",
              "#endif"],
    "PS217": ["#ifndef IOV_MAX", "#define IOV_MAX 1024                /* PS217 */", "#endif"],
    "PS115": ["#ifndef SOL_TCP", "#define SOL_TCP IPPROTO_TCP         /* PS115 */", "#endif",
              "#ifndef POLLRDHUP", "#define POLLRDHUP 0                 /* PS115: detect hang-up via read() == 0 */",
              "#endif"],
    "PS203": ["#include <sys/process.h>           /* PS203: getprogname() */",
              "#define program_invocation_short_name getprogname()  /* PS203 */"],
    # QNX <unistd.h> declares unsigned delay(unsigned): read it first, then rename the project's own
    "PS223": ["#include <unistd.h>                 /* PS223: QNX's delay() is declared here first */",
              "#define delay shimyard_project_delay  /* PS223: the project's delay() under another name */"],
    "PS224": ["#include <termios.h>", "#ifndef CRTSCTS",
              "#define CRTSCTS (IHFLOW | OHFLOW)   /* PS224: QNX splits RTS/CTS into two c_cflag bits */",
              "#endif"],
    "PS228": ["#include <termios.h>             /* PS228: QNX speed_t is the rate itself (B115200 == 115200L) */",
              "#ifndef B230400", "#define B230400 230400L", "#endif",
              "#ifndef B460800", "#define B460800 460800L", "#endif",
              "#ifndef B500000", "#define B500000 500000L", "#endif",
              "#ifndef B576000", "#define B576000 576000L", "#endif",
              "#ifndef B921600", "#define B921600 921600L", "#endif",
              "#ifndef B1000000", "#define B1000000 1000000L", "#endif",
              "#ifndef B1152000", "#define B1152000 1152000L", "#endif",
              "#ifndef B1500000", "#define B1500000 1500000L", "#endif",
              "#ifndef B2000000", "#define B2000000 2000000L", "#endif",
              "#ifndef B2500000", "#define B2500000 2500000L", "#endif",
              "#ifndef B3000000", "#define B3000000 3000000L", "#endif",
              "#ifndef B3500000", "#define B3500000 3500000L", "#endif",
              "#ifndef B4000000", "#define B4000000 4000000L", "#endif"],
    "PS230": ["#include <net/if.h>", "#ifndef ifr_ifindex",
              "#define ifr_ifindex ifr_index          /* PS230: QNX's struct ifreq field */", "#endif"],
    "PS231": ["#ifndef MSG_CONFIRM", "#define MSG_CONFIRM 0               /* PS231: only a neighbour-cache hint */",
              "#endif"],
    "PS235": ["#include <termios.h>", "#ifndef FLUSHO", "#define FLUSHO 0                    /* PS235 */", "#endif",
              "#ifndef PENDIN", "#define PENDIN 0                    /* PS235 */", "#endif"],
    "PS236": ["#include <string.h>                /* PS236: legacy BSD names QNX 8.0 does not have */",
              "/* inline functions, not macros: a class with its own bzero() method still compiles */",
              "static inline void bzero(void *p, size_t n) { memset(p, 0, n); }",
              "static inline void bcopy(const void *s, void *d, size_t n) { memmove(d, s, n); }",
              "static inline int bcmp(const void *a, const void *b, size_t n) { return memcmp(a, b, n); }",
              "static inline char *index(const char *s, int c) { return (char *)strchr(s, c); }",
              "static inline char *rindex(const char *s, int c) { return (char *)strrchr(s, c); }"],
    "PS237": ["#include <fcntl.h>", "#ifndef FASYNC", "#define FASYNC O_ASYNC              /* PS237 */", "#endif"],
    "PS238": ["#include <netinet/in.h>", "#ifndef IPV6_ADD_MEMBERSHIP",
              "#define IPV6_ADD_MEMBERSHIP IPV6_JOIN_GROUP   /* PS238 */", "#endif", "#ifndef IPV6_DROP_MEMBERSHIP",
              "#define IPV6_DROP_MEMBERSHIP IPV6_LEAVE_GROUP /* PS238 */", "#endif"],
    "PS225": ["#include <limits.h>                /* PS225: PATH_MAX */"],
    "PS226": ["#ifndef MAX", "#define MAX(a, b) ((a) > (b) ? (a) : (b))  /* PS226: glibc <sys/param.h> has it */",
              "#endif", "#ifndef MIN", "#define MIN(a, b) ((a) < (b) ? (a) : (b))", "#endif"],
}
# rule -> shim files written next to qnx_compat.h (data/shims/), real QNX code compiled by the tests
FILES = {"PS101": ["qnx_include/sys/epoll.h", "qnx_epoll.c"], "PS102": ["qnx_include/sys/epoll.h", "qnx_epoll.c"],
         "PS103": ["qnx_include/sys/eventfd.h", "qnx_eventfd.c"],
         "PS104": ["qnx_timerfd.h", "qnx_timerfd.c"], "PS124": ["qnx_serial.h"], "PS224": ["qnx_serial.h"], "PS228": ["qnx_serial.h"]}
SOURCE = {"qnx_include/sys/epoll.h": "qnx_epoll.h", "qnx_include/sys/eventfd.h": "qnx_eventfd.h"}   # written name -> data/shims/ file
# what the generated qnx_epoll.c waits on -> data/shims/ file. ionotify: the cost of a wait does not
# grow with idle descriptors (results/wake-bench/); poll: the earlier backend, kept as a fallback.
EPOLL_BACKENDS = {"ionotify": "qnx_epoll_ionotify.c", "poll": "qnx_epoll.c"}
# PS222: a forwarder for builds that cannot be edited (put the directory on the include path)
FORWARDERS = {"PS222": ("qnx_include/sys/errno.h",
                        "/* written by shimyard (PS222): QNX 8.0 has only <errno.h> */\n#include <errno.h>\n")}


def shim_files(rules_fired: set[str], epoll_backend: str = "ionotify") -> dict[str, str]:
    """name -> contents of the extra shim files these findings need."""
    from importlib import resources
    if epoll_backend not in EPOLL_BACKENDS:
        raise ValueError(f"epoll_backend must be one of {sorted(EPOLL_BACKENDS)}")
    source = SOURCE | {"qnx_epoll.c": EPOLL_BACKENDS[epoll_backend]}
    out = {}
    for rid, names in FILES.items():
        if rid in rules_fired:
            for n in names:
                out[n] = resources.files("shimyard").joinpath(f"data/shims/{source.get(n, n)}").read_text()
    for rid, (name, text) in FORWARDERS.items():
        if rid in rules_fired:
            out[name] = text
    return out
# rule -> library the qnx-ports builds link (foot: -lsocket -lregex -lepoll -ltimerfd -leventfd).
# epoll and eventfd are not listed: the generated qnx_epoll.c and qnx_eventfd.c replace -lepoll
# (not in the SDK) and -leventfd.
LINK = {"PS604": "socket",
        "PS605": "regex", "PS106": "fsnotify", "PS606": "fsnotify", "PS123": "sysv-ipc"}


def compat_header(rules_fired: set[str]) -> str:
    body, incs = [], set()
    for ln in (ln for rid in sorted(HEADER) if rid in rules_fired for ln in HEADER[rid]):
        inc = ln.split("/*")[0].strip() if ln.startswith("#include") else ""
        if inc and inc in incs:
            continue          # two rules want the same header: include it once
        incs.add(inc)
        body.append(ln)
    if not body:
        return ""
    return "\n".join([
        "/* qnx_compat.h: generated by shimyard from this project's findings.",
        " * Each block is the change a qnx-ports patch or the SDK audit backs for that rule; see `shimyard rules`.",
        " * The full header compiles with qcc (SDP 8.0, x86_64) as C and C++.",
        " * Use with -include qnx_compat.h, or include it first in the files the findings name. */",
        "#ifndef SHIMYARD_QNX_COMPAT_H", "#define SHIMYARD_QNX_COMPAT_H", "#ifdef __QNX__", *body,
        "#endif /* __QNX__ */", "#endif", ""])


def link_snippets(rules_fired: set[str]) -> str:
    libs = sorted({LINK[r] for r in rules_fired if r in LINK})
    if not libs:
        return ""
    flags = " ".join(f"-l{x}" for x in libs)
    return "\n".join([
        f"# Libraries QNX keeps outside libc for the APIs this project uses: {', '.join(libs)}",
        "# (socket, regex and fsnotify ship with QNX 8.0; epoll, eventfd and timerfd come as generated"
        " sources instead)",
        "# CMake:", "if(QNX)", f"  target_link_libraries(<target> PRIVATE {' '.join(libs)})", "endif()",
        "# Meson:", f"#   link_args : host_machine.system() == 'qnx' ? [{', '.join(repr('-l' + x) for x in libs)}] : []",
        "# Make / autotools:", f"#   LIBS += {flags}", ""])
