/* pthreads test (Linux program): TLS, mutex contention, condvar, semaphores, join, futex-based
 * barrier, thread ids. Prints "pthreads: PASS" if every check holds. */
#define _GNU_SOURCE
#include <pthread.h>
#include <semaphore.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/syscall.h>

#define NT 8
#define ITER 20000
static __thread long tls_val = 7;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static pthread_barrier_t bar;
static sem_t sem;
static long counter, ready;
static int tids[NT];
static int fails;

static void *worker(void *arg)
{
	long id = (long)arg;
	if (tls_val != 7) __atomic_add_fetch(&fails, 1, __ATOMIC_SEQ_CST);
	tls_val = 100 + id;
	tids[id] = syscall(SYS_gettid);
	pthread_barrier_wait(&bar);
	for (int i = 0; i < ITER; i++) { pthread_mutex_lock(&mu); counter++; pthread_mutex_unlock(&mu); }
	pthread_mutex_lock(&mu);
	ready++;
	pthread_cond_broadcast(&cv);
	pthread_mutex_unlock(&mu);
	sem_post(&sem);
	if (tls_val != 100 + id) __atomic_add_fetch(&fails, 1, __ATOMIC_SEQ_CST);
	return (void *)(id * 2);
}

int main(void)
{
	pthread_t th[NT];
	pthread_barrier_init(&bar, NULL, NT);
	sem_init(&sem, 0, 0);
	for (long i = 0; i < NT; i++) if (pthread_create(&th[i], NULL, worker, (void *)i)) { printf("create failed\n"); return 1; }
	pthread_mutex_lock(&mu);
	while (ready < NT) pthread_cond_wait(&cv, &mu);
	pthread_mutex_unlock(&mu);
	for (int i = 0; i < NT; i++) sem_wait(&sem);
	long sum = 0;
	for (long i = 0; i < NT; i++) { void *r; pthread_join(th[i], &r); sum += (long)r; }
	int distinct = 1;
	for (int i = 0; i < NT; i++) for (int j = i + 1; j < NT; j++) if (tids[i] == tids[j] || tids[i] == getpid()) distinct = 0;
	printf("threads=%d counter=%ld (want %d) joinsum=%ld (want %d) tls_main=%ld distinct_tids=%d fails=%d\n",
	       NT, counter, NT * ITER, sum, NT * (NT - 1), tls_val, distinct, fails);
	int ok = counter == NT * ITER && sum == NT * (NT - 1) && tls_val == 7 && distinct && !fails;
	printf("pthreads: %s\n", ok ? "PASS" : "FAIL");
	return !ok;
}
