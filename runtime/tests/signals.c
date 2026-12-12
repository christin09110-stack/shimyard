/* Signals test (Linux program). Prints one line per check and "signals: PASS". */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <sys/wait.h>

static volatile sig_atomic_t got_usr1, got_usr2, got_alrm, got_chld, info_code, info_pid, handler_tid;
static volatile void *alt_local;
static sigjmp_buf segv_jb;
static int failures;
#define CHECK(name, cond) do { int _ok = (cond); printf("%-34s %s\n", name, _ok ? "ok" : "FAIL"); if (!_ok) failures++; } while (0)

static void on_usr1(int s, siginfo_t *si, void *uc) { (void)uc; got_usr1 = s; info_code = si->si_code; info_pid = si->si_pid; handler_tid = syscall(SYS_gettid); int x; alt_local = &x; }
static void on_usr2(int s) { got_usr2 = s; }
static void on_alrm(int s) { got_alrm = s; }
static void on_chld(int s) { got_chld = s; }
static void on_segv(int s) { (void)s; siglongjmp(segv_jb, 1); }
static void *thr(void *a) { (void)a; sleep(1); return NULL; }

int main(void)
{
	struct sigaction sa; memset(&sa, 0, sizeof sa);
	sa.sa_sigaction = on_usr1; sa.sa_flags = SA_SIGINFO; sigaction(SIGUSR1, &sa, NULL);
	signal(SIGUSR2, on_usr2);

	raise(SIGUSR1);
	CHECK("raise -> SA_SIGINFO handler", got_usr1 == SIGUSR1 && info_code == SI_TKILL && info_pid == getpid());
	kill(getpid(), SIGUSR2);
	CHECK("kill(self) -> handler", got_usr2 == SIGUSR2);

	sigset_t b, old, pend; sigemptyset(&b); sigaddset(&b, SIGUSR1);
	got_usr1 = 0; sigprocmask(SIG_BLOCK, &b, &old);
	raise(SIGUSR1);
	sigpending(&pend);
	CHECK("blocked: not delivered, pending", !got_usr1 && sigismember(&pend, SIGUSR1));
	sigprocmask(SIG_SETMASK, &old, NULL);
	CHECK("unblock -> delivered", got_usr1 == SIGUSR1);

	stack_t ss; static char altmem[65536]; ss.ss_sp = altmem; ss.ss_size = sizeof altmem; ss.ss_flags = 0;
	sigaltstack(&ss, NULL);
	sa.sa_flags = SA_SIGINFO | SA_ONSTACK; sigaction(SIGUSR1, &sa, NULL);
	raise(SIGUSR1);
	CHECK("SA_ONSTACK runs on sigaltstack", (char *)alt_local >= altmem && (char *)alt_local < altmem + sizeof altmem);

	int fds[2]; pipe(fds);
	sa.sa_handler = on_alrm; sa.sa_flags = SA_RESTART; sigemptyset(&sa.sa_mask); sigaction(SIGALRM, &sa, NULL);
	pid_t w = fork();
	if (w == 0) { sleep(2); write(fds[1], "x", 1); _exit(0); }
	alarm(1);
	char c = 0; ssize_t n = read(fds[0], &c, 1);
	CHECK("SA_RESTART: read restarted", n == 1 && c == 'x' && got_alrm == SIGALRM);
	waitpid(w, NULL, 0);
	sa.sa_flags = 0; sigaction(SIGALRM, &sa, NULL); got_alrm = 0;
	alarm(1);
	n = read(fds[0], &c, 1);
	CHECK("no SA_RESTART: read -> EINTR", n == -1 && errno == EINTR && got_alrm == SIGALRM);

	signal(SIGSEGV, on_segv);
	volatile int *bad = (int *)16;
	int caught = 0;
	if (sigsetjmp(segv_jb, 1) == 0) { *bad = 1; } else caught = 1;
	CHECK("SIGSEGV handler + siglongjmp", caught);

	errno = 0;
	n = write(1, (void *)8, 10);
	CHECK("bad pointer -> EFAULT, no crash", n == -1 && errno == EFAULT);

	pthread_t th; pthread_create(&th, NULL, thr, NULL);
	usleep(100000);
	handler_tid = 0; sa.sa_sigaction = on_usr1; sa.sa_flags = SA_SIGINFO; sigaction(SIGUSR1, &sa, NULL);
	pthread_kill(th, SIGUSR1);
	pthread_join(th, NULL);
	CHECK("pthread_kill -> runs in that thread", handler_tid != 0 && handler_tid != getpid());

	signal(SIGCHLD, on_chld);
	pid_t ch = fork();
	if (ch == 0) _exit(3);
	int st = 0; while (waitpid(ch, &st, 0) < 0 && errno == EINTR) {}
	usleep(50000);
	if (got_chld != SIGCHLD || !WIFEXITED(st)) printf("  got_chld=%d st=%#x\n", (int)got_chld, st);
	CHECK("SIGCHLD + exit status", got_chld == SIGCHLD && WIFEXITED(st) && WEXITSTATUS(st) == 3);

	sigprocmask(SIG_BLOCK, &b, &old);
	got_usr1 = 0;
	pid_t k = fork();
	if (k == 0) { usleep(200000); kill(getppid(), SIGUSR1); _exit(0); }
	sigset_t wait_mask = old; sigdelset(&wait_mask, SIGUSR1);
	sigsuspend(&wait_mask);
	sigset_t now; sigprocmask(SIG_SETMASK, NULL, &now);
	CHECK("sigsuspend + mask restored", got_usr1 == SIGUSR1 && sigismember(&now, SIGUSR1));
	waitpid(k, NULL, 0);
	sigprocmask(SIG_SETMASK, &old, NULL);

	pid_t d = fork();
	if (d == 0) { signal(SIGTERM, SIG_DFL); pause(); _exit(0); }
	usleep(100000); kill(d, SIGTERM); waitpid(d, &st, 0);
	CHECK("default action: killed by SIGTERM", WIFSIGNALED(st) && WTERMSIG(st) == SIGTERM);

	printf("signals: %s\n", failures ? "FAIL" : "PASS");
	return failures != 0;
}
