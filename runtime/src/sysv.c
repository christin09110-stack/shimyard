/* sysv.c - System V IPC (shm, sem, msg) for Linux programs. QNX 8.0 has none of it.
 *
 * All identifiers live in one table in shared memory (/dev/shmem/shimx-sysv.<uid>), guarded by a
 * process-shared mutex, so every shimx process of the user sees the same keys and ids, as on a
 * Linux machine. A shared memory segment is a QNX shared memory object (/shimx-shm.<id>) mapped
 * MAP_SHARED; semaphores and message queues are stored in the table itself and waiters sleep on
 * a process-shared condition variable. */
#include <time.h>
#include "shimx.h"

#define NSHM 128
#define NSEM 128
#define SEMMSL 64
#define NMSG 32
#define MSGBYTES 16384                 /* per queue (Linux default msgmnb) */
#define IPC_PRIVATE 0
#define IPC_CREAT 01000
#define IPC_EXCL 02000
#define IPC_NOWAIT 04000
#define IPC_RMID 0
#define IPC_SET 1
#define IPC_STAT 2
#define IPC_INFO 3
#define SEM_UNDO 0x1000
#define MSG_NOERROR 010000
#define MSG_EXCEPT 020000

struct perm { int32_t key; uint32_t uid, gid, cuid, cgid; uint16_t mode, pad1, seq, pad2; uint64_t u1, u2; };   /* Linux ipc64_perm */
struct shm_e { int used, rmid; struct perm p; uint64_t size; int64_t atime, dtime, ctime; int32_t cpid, lpid; uint64_t nattch; };
struct sem_e { int used; struct perm p; int nsems; int64_t otime, ctime; uint16_t val[SEMMSL]; int32_t pid[SEMMSL]; int ncnt[SEMMSL], zcnt[SEMMSL]; };
struct msg_e { int used; struct perm p; int64_t stime, rtime, ctime; uint64_t cbytes, qnum, qbytes; int32_t lspid, lrpid; int head, tail; unsigned char buf[MSGBYTES]; };
struct sysv {
	volatile int ready;
	pthread_mutex_t lock;
	pthread_cond_t cond;
	unsigned seq;
	struct shm_e shm[NSHM];
	struct sem_e sem[NSEM];
	struct msg_e msg[NMSG];
};
static struct sysv *S;
static pthread_mutex_t init_lock = PTHREAD_MUTEX_INITIALIZER;

static struct sysv *table(void)
{
	if (S) return S;
	pthread_mutex_lock(&init_lock);
	if (!S) {
		char name[64];
		snprintf(name, sizeof name, "/shimx-sysv.%d", (int)getuid());
		int fd = shm_open(name, O_RDWR | O_CREAT, 0600);
		if (fd >= 0) {
			struct stat st;
			if (fstat(fd, &st) == 0 && st.st_size < (off_t)sizeof(struct sysv) && ftruncate(fd, sizeof(struct sysv)) < 0) {}
			void *m = mmap(NULL, sizeof(struct sysv), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
			close(fd);
			if (m != MAP_FAILED) {
				struct sysv *t = m;
				int expect = 0;
				if (__atomic_compare_exchange_n(&t->ready, &expect, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
					pthread_mutexattr_t ma; pthread_mutexattr_init(&ma); pthread_mutexattr_setpshared(&ma, PTHREAD_PROCESS_SHARED);
					pthread_condattr_t ca; pthread_condattr_init(&ca); pthread_condattr_setpshared(&ca, PTHREAD_PROCESS_SHARED);
					pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
					pthread_mutex_init(&t->lock, &ma);
					pthread_cond_init(&t->cond, &ca);
					__atomic_store_n(&t->ready, 2, __ATOMIC_RELEASE);
				}
				while (__atomic_load_n(&t->ready, __ATOMIC_ACQUIRE) != 2) sched_yield();
				S = t;
			}
		}
	}
	pthread_mutex_unlock(&init_lock);
	return S;
}

#define ID(slot, seq) ((int)(((seq) & 0x7fff) * 1024 + (slot)))
#define SLOT(id) ((id) % 1024)
static long now(void) { return time(NULL); }

static void perm_init(struct perm *p, int key, int mode)
{
	memset(p, 0, sizeof *p);
	p->key = key; p->uid = p->cuid = id_view(geteuid()); p->gid = p->cgid = id_view(getegid());
	p->mode = mode & 0777; p->seq = S->seq++;
}

/* Linux permission check: owner, group, other bits for read (4) or write (2) */
static int allowed(struct perm *p, int want)
{
	int uid = id_view(geteuid());
	if (uid == 0) return 1;
	int bits = (uid == (int)p->uid || uid == (int)p->cuid) ? (p->mode >> 6) : (id_view(getegid()) == (int)p->gid ? (p->mode >> 3) : p->mode);
	return (bits & want) == want;
}

/* find or create: returns slot, or -errno */
#define LOOKUP(arr, N, K_, F_, create_body) ({ long _r = -LX_ENOENT; int _free = -1; \
	for (int _i = 0; _i < (N); _i++) { \
		if (!arr[_i].used) { if (_free < 0) _free = _i; continue; } \
		if ((K_) != IPC_PRIVATE && arr[_i].p.key == (K_)) { \
			if (((F_) & IPC_CREAT) && ((F_) & IPC_EXCL)) _r = -LX_EEXIST; \
			else if (!allowed(&arr[_i].p, ((F_) & 0400 ? 4 : 0) | ((F_) & 0200 ? 2 : 0))) _r = -LX_EACCES; \
			else _r = _i; \
			goto _done_##arr; } } \
	if (!((F_) & IPC_CREAT) && (K_) != IPC_PRIVATE) _r = -LX_ENOENT; \
	else if (_free < 0) _r = -28 /* ENOSPC */; \
	else { int _i = _free; create_body; _r = _i; } \
	_done_##arr: _r; })

/* ---- shared memory ---- */
struct att { unsigned long addr, len; int id; struct att *next; };
static struct att *atts;

static void shm_name(char *b, int id) { snprintf(b, 64, "/shimx-shm.%d.%d", (int)getuid(), id); }

static long do_shmget(long key, unsigned long size, long flg)
{
	if (size > (1UL << 32)) return -LX_EINVAL;
	struct shm_e *a = S->shm;
	long r = LOOKUP(a, NSHM, (int)key, flg, ({
		if (size < 1) return -LX_EINVAL;
		memset(&a[_i], 0, sizeof a[_i]); a[_i].used = 1; perm_init(&a[_i].p, key, flg);
		a[_i].size = size; a[_i].cpid = lx_getpid(); a[_i].ctime = now();
		char n[64]; shm_name(n, ID(_i, a[_i].p.seq));
		int fd = shm_open(n, O_RDWR | O_CREAT | O_TRUNC, 0600);
		if (fd >= 0) { if (ftruncate(fd, PGUP(size)) < 0) {} close(fd); }
	}));
	if (r < 0) return r;
	if (a[r].size < size) return -LX_EINVAL;
	return ID(r, a[r].p.seq);
}

static struct shm_e *shm_by_id(int id)
{
	if (id < 0) return NULL;
	struct shm_e *e = &S->shm[SLOT(id)];
	return SLOT(id) < NSHM && e->used && ID(SLOT(id), e->p.seq) == id ? e : NULL;
}

static long do_shmat(int id, unsigned long addr, long flg)
{
	struct shm_e *e = shm_by_id(id);
	if (!e || e->rmid) return -LX_EINVAL;
	if (!allowed(&e->p, (flg & 010000 /* SHM_RDONLY */) ? 4 : 6)) return -LX_EACCES;
	if (addr & (PG - 1)) { if (flg & 020000 /* SHM_RND */) addr &= ~(PG - 1); else return -LX_EINVAL; }
	char n[64]; shm_name(n, id);
	int fd = shm_open(n, (flg & 010000) ? O_RDONLY : O_RDWR, 0);
	if (fd < 0) return lx_err(errno);
	int prot = PROT_READ | ((flg & 010000) ? 0 : PROT_WRITE) | ((flg & 0100000 /* SHM_EXEC */) ? PROT_EXEC : 0);
	void *p = mmap((void *)addr, PGUP(e->size), prot, MAP_SHARED | (addr ? MAP_FIXED : 0), fd, 0);
	close(fd);
	if (p == MAP_FAILED) return lx_err(errno);
	e->nattch++; e->atime = now(); e->lpid = lx_getpid();
	struct att *a = malloc(sizeof *a);
	a->addr = (unsigned long)p; a->len = PGUP(e->size); a->id = id; a->next = atts; atts = a;
	return (long)p;
}

static long do_shmdt(unsigned long addr)
{
	for (struct att **pp = &atts; *pp; pp = &(*pp)->next) {
		struct att *a = *pp;
		if (a->addr != addr) continue;
		munmap((void *)a->addr, a->len);
		struct shm_e *e = shm_by_id(a->id);
		if (e) {
			e->nattch--; e->dtime = now(); e->lpid = lx_getpid();
			if (e->rmid && !e->nattch) { char n[64]; shm_name(n, a->id); shm_unlink(n); e->used = 0; }
		}
		*pp = a->next; free(a);
		return 0;
	}
	return -LX_EINVAL;
}

/* fork keeps attachments: count them again in the child */
void sysv_after_fork(void)
{
	if (!S) return;
	pthread_mutex_lock(&S->lock);
	for (struct att *a = atts; a; a = a->next) { struct shm_e *e = shm_by_id(a->id); if (e) e->nattch++; }
	pthread_mutex_unlock(&S->lock);
}

static long do_shmctl(int id, long cmd, void *buf)
{
	cmd &= ~0x100;                                  /* IPC_64 */
	if (cmd == IPC_INFO || cmd == 14 /* SHM_INFO */) { if (buf) memset(buf, 0, 112); return NSHM - 1; }
	struct shm_e *e = shm_by_id(id);
	if (!e) return -LX_EINVAL;
	switch (cmd) {
	case IPC_STAT: case 13 /* SHM_STAT */: {
		if (!allowed(&e->p, 4)) return -LX_EACCES;
		struct { struct perm p; uint64_t segsz; int64_t atime, dtime, ctime; int32_t cpid, lpid; uint64_t nattch, u4, u5; } *o = buf;
		o->p = e->p; o->p.mode |= e->rmid ? 01000 /* SHM_DEST */ : 0; o->segsz = e->size; o->atime = e->atime; o->dtime = e->dtime;
		o->ctime = e->ctime; o->cpid = e->cpid; o->lpid = e->lpid; o->nattch = e->nattch;
		return cmd == 13 ? id : 0;
	}
	case IPC_SET: {
		struct perm *in = buf;
		if (id_view(geteuid()) != 0 && id_view(geteuid()) != (int)e->p.uid && id_view(geteuid()) != (int)e->p.cuid) return -LX_EPERM;
		e->p.uid = in->uid; e->p.gid = in->gid; e->p.mode = (e->p.mode & ~0777) | (in->mode & 0777); e->ctime = now();
		return 0;
	}
	case IPC_RMID:
		if (id_view(geteuid()) != 0 && id_view(geteuid()) != (int)e->p.uid && id_view(geteuid()) != (int)e->p.cuid) return -LX_EPERM;
		e->rmid = 1; e->p.key = IPC_PRIVATE;
		if (!e->nattch) { char n[64]; shm_name(n, id); shm_unlink(n); e->used = 0; }
		return 0;
	case 11 /* SHM_LOCK */: case 12 /* SHM_UNLOCK */: return 0;
	}
	return -LX_EINVAL;
}

/* ---- semaphores ---- */
static struct sem_e *sem_by_id(int id)
{
	if (id < 0) return NULL;
	struct sem_e *e = &S->sem[SLOT(id)];
	return SLOT(id) < NSEM && e->used && ID(SLOT(id), e->p.seq) == id ? e : NULL;
}

static long do_semget(long key, long nsems, long flg)
{
	struct sem_e *a = S->sem;
	if (nsems < 0 || nsems > SEMMSL) return -LX_EINVAL;
	long r = LOOKUP(a, NSEM, (int)key, flg, ({
		if (nsems < 1) return -LX_EINVAL;
		memset(&a[_i], 0, sizeof a[_i]); a[_i].used = 1; perm_init(&a[_i].p, key, flg);
		a[_i].nsems = nsems; a[_i].ctime = now();
	}));
	if (r < 0) return r;
	if (nsems > a[r].nsems) return -LX_EINVAL;
	return ID(r, a[r].p.seq);
}

struct sembuf_lx { uint16_t num; int16_t op; int16_t flg; };

static long do_semop(struct tb *t, int id, struct sembuf_lx *ops, unsigned n, const struct timespec *ts)
{
	if (n < 1 || n > 500) return n ? -7 /* E2BIG */ : -LX_EINVAL;
	long deadline = 0;
	if (ts) {
		if (ts->tv_sec < 0 || ts->tv_nsec < 0 || ts->tv_nsec >= 1000000000) return -LX_EINVAL;
		struct timespec nw; clock_gettime(CLOCK_MONOTONIC, &nw);
		deadline = (nw.tv_sec + ts->tv_sec) * 1000000000L + nw.tv_nsec + ts->tv_nsec;
	}
	for (;;) {
		struct sem_e *e = sem_by_id(id);
		if (!e) return -LX_EINVAL;
		int write = 0;
		for (unsigned i = 0; i < n; i++) { if (ops[i].num >= e->nsems) return -27 /* EFBIG */; if (ops[i].op) write = 1; }
		if (!allowed(&e->p, write ? 2 : 4)) return -LX_EACCES;
		/* all or nothing */
		int block = -1;
		uint16_t v[SEMMSL]; memcpy(v, e->val, sizeof v);
		for (unsigned i = 0; i < n && block < 0; i++) {
			int s = ops[i].num, op = ops[i].op;
			if (op > 0) { if (v[s] + op > 32767) return -LX_ERANGE; v[s] += op; }
			else if (op < 0) { if (v[s] >= -op) v[s] += op; else block = i; }
			else if (v[s] != 0) block = i;
		}
		if (block < 0) {
			memcpy(e->val, v, sizeof v);
			for (unsigned i = 0; i < n; i++) e->pid[ops[i].num] = lx_getpid();
			e->otime = now();
			pthread_cond_broadcast(&S->cond);
			return 0;
		}
		if (ops[block].flg & IPC_NOWAIT) return -LX_EAGAIN;
		int s = ops[block].num;
		if (ops[block].op) e->ncnt[s]++; else e->zcnt[s]++;
		struct timespec nw; clock_gettime(CLOCK_MONOTONIC, &nw);
		long until = nw.tv_sec * 1000000000L + nw.tv_nsec + 50000000L;
		if (deadline && deadline < until) until = deadline;
		struct timespec w = { until / 1000000000L, until % 1000000000L };
		pthread_cond_timedwait(&S->cond, &S->lock, &w);
		if (sem_by_id(id) == e) { if (ops[block].op) e->ncnt[s]--; else e->zcnt[s]--; }
		else return -43 /* EIDRM */;
		clock_gettime(CLOCK_MONOTONIC, &nw);
		if (deadline && nw.tv_sec * 1000000000L + nw.tv_nsec >= deadline) return -LX_EAGAIN;
		if (sig_deliverable(t)) return -LX_EINTR;
	}
}

static long do_semctl(int id, int num, long cmd, unsigned long arg)
{
	cmd &= ~0x100;
	if (cmd == IPC_INFO || cmd == 19 /* SEM_INFO */) { if (arg) memset((void *)arg, 0, 40); return NSEM - 1; }
	struct sem_e *e = sem_by_id(id);
	if (!e) return -LX_EINVAL;
	switch (cmd) {
	case IPC_STAT: case 18 /* SEM_STAT */: {
		if (!allowed(&e->p, 4)) return -LX_EACCES;
		struct { struct perm p; int64_t otime, u1, ctime, u2; uint64_t nsems, u3, u4; } *o = (void *)arg;
		memset(o, 0, sizeof *o); o->p = e->p; o->otime = e->otime; o->ctime = e->ctime; o->nsems = e->nsems;
		return cmd == 18 ? id : 0;
	}
	case IPC_SET: {
		struct perm *in = (void *)arg;
		e->p.uid = in->uid; e->p.gid = in->gid; e->p.mode = (e->p.mode & ~0777) | (in->mode & 0777); e->ctime = now();
		return 0;
	}
	case IPC_RMID:
		if (id_view(geteuid()) != 0 && id_view(geteuid()) != (int)e->p.uid && id_view(geteuid()) != (int)e->p.cuid) return -LX_EPERM;
		e->used = 0; pthread_cond_broadcast(&S->cond); return 0;
	case 12 /* GETVAL */: if (num < 0 || num >= e->nsems) return -LX_EINVAL; if (!allowed(&e->p, 4)) return -LX_EACCES; return e->val[num];
	case 11 /* GETPID */: if (num < 0 || num >= e->nsems) return -LX_EINVAL; return e->pid[num];
	case 14 /* GETNCNT */: if (num < 0 || num >= e->nsems) return -LX_EINVAL; return e->ncnt[num];
	case 15 /* GETZCNT */: if (num < 0 || num >= e->nsems) return -LX_EINVAL; return e->zcnt[num];
	case 16 /* SETVAL */:
		if (num < 0 || num >= e->nsems || (int)arg < 0 || (int)arg > 32767) return (int)arg > 32767 ? -LX_ERANGE : -LX_EINVAL;
		if (!allowed(&e->p, 2)) return -LX_EACCES;
		e->val[num] = (int)arg; e->ctime = now(); pthread_cond_broadcast(&S->cond); return 0;
	case 13 /* GETALL */: if (!allowed(&e->p, 4)) return -LX_EACCES; memcpy((void *)arg, e->val, e->nsems * 2); return 0;
	case 17 /* SETALL */:
		if (!allowed(&e->p, 2)) return -LX_EACCES;
		for (int i = 0; i < e->nsems; i++) if (((uint16_t *)arg)[i] > 32767) return -LX_ERANGE;
		memcpy(e->val, (void *)arg, e->nsems * 2); e->ctime = now(); pthread_cond_broadcast(&S->cond); return 0;
	}
	return -LX_EINVAL;
}

/* ---- message queues: messages packed in a byte ring {long type; size_t len; data} ---- */
static struct msg_e *msg_by_id(int id)
{
	if (id < 0) return NULL;
	struct msg_e *e = &S->msg[SLOT(id)];
	return SLOT(id) < NMSG && e->used && ID(SLOT(id), e->p.seq) == id ? e : NULL;
}

static long do_msgget(long key, long flg)
{
	struct msg_e *a = S->msg;
	long r = LOOKUP(a, NMSG, (int)key, flg, ({
		memset(&a[_i], 0, offsetof(struct msg_e, buf)); a[_i].used = 1; perm_init(&a[_i].p, key, flg);
		a[_i].qbytes = MSGBYTES; a[_i].ctime = now();
	}));
	return r < 0 ? r : ID(r, a[r].p.seq);
}

struct mhdr { int64_t type; uint64_t len; };

static long do_msgsnd(struct tb *t, int id, void *msgp, size_t sz, long flg)
{
	int64_t type = *(int64_t *)msgp;
	if (type < 1 || (long)sz < 0) return -LX_EINVAL;
	if (sz > 8192) return -LX_EINVAL;
	for (;;) {
		struct msg_e *e = msg_by_id(id);
		if (!e) return -LX_EINVAL;
		if (!allowed(&e->p, 2)) return -LX_EACCES;
		size_t need = sizeof(struct mhdr) + ((sz + 7) & ~7UL);
		if (e->cbytes + sz <= e->qbytes && (size_t)e->tail + need <= MSGBYTES) {
			struct mhdr h = { type, sz };
			memcpy(e->buf + e->tail, &h, sizeof h);
			memcpy(e->buf + e->tail + sizeof h, (char *)msgp + 8, sz);
			e->tail += need; e->cbytes += sz; e->qnum++; e->stime = now(); e->lspid = lx_getpid();
			pthread_cond_broadcast(&S->cond);
			return 0;
		}
		if (flg & IPC_NOWAIT) return -LX_EAGAIN;
		struct timespec nw; clock_gettime(CLOCK_MONOTONIC, &nw);
		nw.tv_nsec += 50000000; if (nw.tv_nsec >= 1000000000) { nw.tv_sec++; nw.tv_nsec -= 1000000000; }
		pthread_cond_timedwait(&S->cond, &S->lock, &nw);
		if (!msg_by_id(id)) return -43;
		if (sig_deliverable(t)) return -LX_EINTR;
	}
}

static long do_msgrcv(struct tb *t, int id, void *msgp, size_t sz, long type, long flg)
{
	if ((long)sz < 0) return -LX_EINVAL;
	for (;;) {
		struct msg_e *e = msg_by_id(id);
		if (!e) return -LX_EINVAL;
		if (!allowed(&e->p, 4)) return -LX_EACCES;
		int pick = -1; int64_t best = 0;
		for (int off = e->head; off < e->tail; ) {
			struct mhdr h; memcpy(&h, e->buf + off, sizeof h);
			int ok = type == 0 || (type > 0 && !(flg & MSG_EXCEPT) && h.type == type) || (type > 0 && (flg & MSG_EXCEPT) && h.type != type) ||
				 (type < 0 && h.type <= -type && (pick < 0 || h.type < best));
			if (ok) { pick = off; best = h.type; if (type >= 0) break; }
			off += sizeof h + ((h.len + 7) & ~7UL);
		}
		if (pick >= 0) {
			struct mhdr h; memcpy(&h, e->buf + pick, sizeof h);
			if (h.len > sz && !(flg & MSG_NOERROR)) return -7 /* E2BIG */;
			size_t n = h.len > sz ? sz : h.len;
			*(int64_t *)msgp = h.type;
			memcpy((char *)msgp + 8, e->buf + pick + sizeof h, n);
			size_t whole = sizeof h + ((h.len + 7) & ~7UL);
			memmove(e->buf + pick, e->buf + pick + whole, e->tail - pick - whole);
			e->tail -= whole; e->cbytes -= h.len; e->qnum--; e->rtime = now(); e->lrpid = lx_getpid();
			pthread_cond_broadcast(&S->cond);
			return n;
		}
		if (flg & IPC_NOWAIT) return -42;   /* ENOMSG */
		struct timespec nw; clock_gettime(CLOCK_MONOTONIC, &nw);
		nw.tv_nsec += 50000000; if (nw.tv_nsec >= 1000000000) { nw.tv_sec++; nw.tv_nsec -= 1000000000; }
		pthread_cond_timedwait(&S->cond, &S->lock, &nw);
		if (!msg_by_id(id)) return -43;
		if (sig_deliverable(t)) return -LX_EINTR;
	}
}

static long do_msgctl(int id, long cmd, void *buf)
{
	cmd &= ~0x100;
	if (cmd == IPC_INFO || cmd == 12 /* MSG_INFO */) { if (buf) memset(buf, 0, 32); return NMSG - 1; }
	struct msg_e *e = msg_by_id(id);
	if (!e) return -LX_EINVAL;
	switch (cmd) {
	case IPC_STAT: case 11 /* MSG_STAT */: {
		if (!allowed(&e->p, 4)) return -LX_EACCES;
		struct { struct perm p; int64_t stime, rtime, ctime; uint64_t cbytes, qnum, qbytes; int32_t lspid, lrpid; uint64_t u4, u5; } *o = buf;
		o->p = e->p; o->stime = e->stime; o->rtime = e->rtime; o->ctime = e->ctime;
		o->cbytes = e->cbytes; o->qnum = e->qnum; o->qbytes = e->qbytes; o->lspid = e->lspid; o->lrpid = e->lrpid;
		return cmd == 11 ? id : 0;
	}
	case IPC_SET: {
		struct { struct perm p; int64_t s, r, c; uint64_t cb, qn, qbytes; } *in = buf;
		if (in->qbytes > MSGBYTES && id_view(geteuid()) != 0) return -LX_EPERM;
		e->p.uid = in->p.uid; e->p.gid = in->p.gid; e->p.mode = (e->p.mode & ~0777) | (in->p.mode & 0777);
		e->qbytes = in->qbytes > MSGBYTES ? MSGBYTES : in->qbytes; e->ctime = now();
		return 0;
	}
	case IPC_RMID:
		if (id_view(geteuid()) != 0 && id_view(geteuid()) != (int)e->p.uid && id_view(geteuid()) != (int)e->p.cuid) return -LX_EPERM;
		e->used = 0; pthread_cond_broadcast(&S->cond); return 0;
	}
	return -LX_EINVAL;
}

long sys_sysv(long nr, regs_t *c, struct tb *t)
{
	unsigned long a0 = c->rdi, a1 = c->rsi, a2 = c->rdx, a3 = c->r10, a4 = c->r8;
	switch (nr) {
	case 29: case 30: case 31: case 67: case 64: case 65: case 66: case 220: case 68: case 69: case 70: case 71: break;
	default: return SC_NEXT;
	}
	if (!table()) return -LX_ENOSYS;
	pthread_mutex_lock(&S->lock);
	long r;
	switch (nr) {
	case 29: r = do_shmget(a0, a1, a2); break;
	case 30: r = do_shmat(a0, a1, a2); break;
	case 31: r = do_shmctl(a0, a1, (void *)a2); break;
	case 67: r = do_shmdt(a0); break;
	case 64: r = do_semget(a0, a1, a2); break;
	case 65: r = do_semop(t, a0, (void *)a1, a2, NULL); break;
	case 220: r = do_semop(t, a0, (void *)a1, a2, (const struct timespec *)a3); break;
	case 66: r = do_semctl(a0, a1, a2, a3); break;
	case 68: r = do_msgget(a0, a1); break;
	case 69: r = do_msgsnd(t, a0, (void *)a1, a2, a3); break;
	case 70: r = do_msgrcv(t, a0, (void *)a1, a2, a3, a4); break;
	default: r = do_msgctl(a0, a1, (void *)a2); break;
	}
	pthread_mutex_unlock(&S->lock);
	return r;
}
