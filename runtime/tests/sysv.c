/* System V IPC test (Linux program): shm across fork, a semaphore handshake, a message queue.
 * Prints "sysv: PASS". */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/ipc.h>
#include <sys/msg.h>
#include <sys/sem.h>
#include <sys/shm.h>
#include <sys/wait.h>

struct msg { long type; char text[32]; };
int main(void)
{
	int fails = 0;
	int shm = shmget(IPC_PRIVATE, 8192, IPC_CREAT | 0600);
	int sem = semget(IPC_PRIVATE, 1, IPC_CREAT | 0600);
	int mq = msgget(IPC_PRIVATE, IPC_CREAT | 0600);
	if (shm < 0 || sem < 0 || mq < 0) { perror("get"); return 1; }
	char *p = shmat(shm, NULL, 0);
	strcpy(p, "before fork");
	if (fork() == 0) {
		char *c = shmat(shm, NULL, 0);
		strcpy(c, "written by the child");
		struct sembuf up = { 0, 1, 0 }; semop(sem, &up, 1);
		struct msg m = { 7, "hello over msgq" }; msgsnd(mq, &m, sizeof m.text, 0);
		_exit(0);
	}
	struct sembuf down = { 0, -1, 0 };
	if (semop(sem, &down, 1) != 0) { perror("semop"); fails++; }
	struct msg r = { 0 };
	if (msgrcv(mq, &r, sizeof r.text, 7, 0) < 0) { perror("msgrcv"); fails++; }
	wait(NULL);
	struct shmid_ds ds; shmctl(shm, IPC_STAT, &ds);
	printf("shm: \"%s\" (nattch %lu), msg: type %ld \"%s\", semval %d\n", p, (unsigned long)ds.shm_nattch, r.type, r.text, semctl(sem, 0, GETVAL));
	if (strcmp(p, "written by the child") || strcmp(r.text, "hello over msgq") || r.type != 7) fails++;
	shmdt(p); shmctl(shm, IPC_RMID, NULL); semctl(sem, 0, IPC_RMID); msgctl(mq, IPC_RMID, NULL);
	printf("sysv: %s\n", fails ? "FAIL" : "PASS");
	return fails;
}
