/* Shared futexes across fork (Linux program): a process-shared mutex and semaphore in
 * MAP_SHARED anonymous memory. Prints "futex_shared: PASS". */
#include <pthread.h>
#include <semaphore.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/wait.h>

struct shm { pthread_mutex_t mu; sem_t go, done; long counter; };

int main(void)
{
	struct shm *s = mmap(NULL, sizeof *s, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	pthread_mutexattr_t a; pthread_mutexattr_init(&a); pthread_mutexattr_setpshared(&a, PTHREAD_PROCESS_SHARED);
	pthread_mutex_init(&s->mu, &a);
	sem_init(&s->go, 1, 0); sem_init(&s->done, 1, 0);
	pid_t p = fork();
	if (p == 0) {
		sem_wait(&s->go);                       /* blocks until the parent posts: a real futex wait */
		for (int i = 0; i < 50000; i++) { pthread_mutex_lock(&s->mu); s->counter++; pthread_mutex_unlock(&s->mu); }
		sem_post(&s->done);
		_exit(0);
	}
	usleep(200000);
	sem_post(&s->go);
	for (int i = 0; i < 50000; i++) { pthread_mutex_lock(&s->mu); s->counter++; pthread_mutex_unlock(&s->mu); }
	sem_wait(&s->done);
	int st; waitpid(p, &st, 0);
	printf("counter=%ld (want 100000) child_exit=%d\n", s->counter, WEXITSTATUS(st));
	int ok = s->counter == 100000 && WIFEXITED(st) && WEXITSTATUS(st) == 0;
	printf("futex_shared: %s\n", ok ? "PASS" : "FAIL");
	return !ok;
}
