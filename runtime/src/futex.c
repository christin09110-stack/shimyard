/* futex.c - Linux futex on QNX.
 *
 * A futex is a wait queue keyed by an address. Private futexes (FUTEX_PRIVATE_FLAG) live in
 * a table inside this process, keyed by the virtual address. Shared futexes live in a table
 * in shared memory (/dev/shmem/shimx-futex.<uid>, process-shared mutex and condvars) keyed by
 * the physical address QNX reports for the word (mem_offset64), so two processes that map
 * the same page find the same queue whatever their virtual addresses.
 *
 * Each waiter takes a slot {key, bitset, state}. A wake marks matching slots woken and
 * broadcasts the condvar of the key's bucket; a waiter re-checks its slot under the table
 * lock, so no wake-up can be lost. Requeue rewrites the key of a slot and broadcasts both
 * buckets so the waiter moves to the new bucket's condvar. */
#include <time.h>
#include "shimx.h"

#define FX_SLOTS 1024
#define FX_BUCKETS 64
enum { FREE = 0, WAITING = 1, WOKEN = 2 };

struct fx_slot { uint64_t key; uint32_t bitset; volatile int state; };
struct fx_table {
	volatile int ready;                 /* 0 new, 1 initialising, 2 ready */
	pthread_mutex_t lock;
	pthread_cond_t cond[FX_BUCKETS];
	struct fx_slot slot[FX_SLOTS];
};

static struct fx_table priv_table;
static struct fx_table *shared_table;
static pthread_mutex_t shared_once = PTHREAD_MUTEX_INITIALIZER;

#define FUTEX_WAIT 0
#define FUTEX_WAKE 1
#define FUTEX_REQUEUE 3
#define FUTEX_CMP_REQUEUE 4
#define FUTEX_WAKE_OP 5
#define FUTEX_WAIT_BITSET 9
#define FUTEX_WAKE_BITSET 10
#define FUTEX_PRIVATE_FLAG 128
#define FUTEX_CLOCK_REALTIME 256
#define FUTEX_BITSET_ANY 0xffffffffu

static void table_init(struct fx_table *tb, int pshared)
{
	if (__atomic_load_n(&tb->ready, __ATOMIC_ACQUIRE) == 2) return;
	int expect = 0;
	if (__atomic_compare_exchange_n(&tb->ready, &expect, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		pthread_mutexattr_t ma; pthread_mutexattr_init(&ma);
		pthread_condattr_t ca; pthread_condattr_init(&ca);
		if (pshared) {
			pthread_mutexattr_setpshared(&ma, PTHREAD_PROCESS_SHARED);
			pthread_condattr_setpshared(&ca, PTHREAD_PROCESS_SHARED);
		}
		pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
		pthread_mutex_init(&tb->lock, &ma);
		for (int i = 0; i < FX_BUCKETS; i++) pthread_cond_init(&tb->cond[i], &ca);
		__atomic_store_n(&tb->ready, 2, __ATOMIC_RELEASE);
	}
	while (__atomic_load_n(&tb->ready, __ATOMIC_ACQUIRE) != 2) sched_yield();
}

void futex_init(void) { table_init(&priv_table, 0); }

static struct fx_table *get_shared(void)
{
	if (shared_table) return shared_table;
	pthread_mutex_lock(&shared_once);
	if (!shared_table) {
		char name[64];
		snprintf(name, sizeof name, "/shimx-futex.%d", (int)getuid());
		int fd = shm_open(name, O_RDWR | O_CREAT, 0600);
		if (fd >= 0) {
			struct stat st;
			if (fstat(fd, &st) == 0 && st.st_size < (off_t)sizeof(struct fx_table))
				if (ftruncate(fd, sizeof(struct fx_table)) < 0) {}
			void *m = mmap(NULL, sizeof(struct fx_table), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
			close(fd);
			if (m != MAP_FAILED) { table_init(m, 1); shared_table = m; }
		}
		if (!shared_table) shared_table = &priv_table;   /* degrade to process-local */
	}
	pthread_mutex_unlock(&shared_once);
	return shared_table;
}

static uint64_t key_of(int *uaddr, int priv, struct fx_table **tbp)
{
	if (priv) { *tbp = &priv_table; return (uint64_t)uaddr; }
	off64_t phys = 0;
	size_t contig = 0;
	if (mem_offset64(uaddr, NOFD, 4, &phys, &contig) == 0) { *tbp = get_shared(); return (uint64_t)phys | (1ULL << 63); }
	*tbp = &priv_table;
	return (uint64_t)uaddr;
}

static unsigned bucket(uint64_t key) { return (unsigned)((key >> 2) * 0x9E3779B1u) % FX_BUCKETS; }

static long now_ns(clockid_t c) { struct timespec ts; clock_gettime(c, &ts); return ts.tv_sec * 1000000000L + ts.tv_nsec; }

static int wake_locked(struct fx_table *tb, uint64_t key, int n, uint32_t bitset)
{
	int woken = 0;
	for (int i = 0; i < FX_SLOTS && woken < n; i++) {
		struct fx_slot *s = &tb->slot[i];
		if (s->state == WAITING && s->key == key && (s->bitset & bitset)) { s->state = WOKEN; woken++; }
	}
	if (woken) pthread_cond_broadcast(&tb->cond[bucket(key)]);
	return woken;
}

static long do_wait(struct tb *t, int *uaddr, int val, long deadline_mono, uint32_t bitset, int priv)
{
	struct fx_table *tb;
	if (!bitset) return -LX_EINVAL;
	uint64_t key = key_of(uaddr, priv, &tb);
	pthread_mutex_lock(&tb->lock);
	long cur = GUARD(t, (long)__atomic_load_n(uaddr, __ATOMIC_SEQ_CST));
	if (cur == -LX_EFAULT) { pthread_mutex_unlock(&tb->lock); return -LX_EFAULT; }
	if ((int)cur != val) { pthread_mutex_unlock(&tb->lock); return -LX_EAGAIN; }
	struct fx_slot *s = NULL;
	for (int i = 0; i < FX_SLOTS; i++) if (tb->slot[i].state == FREE) { s = &tb->slot[i]; break; }
	if (!s) { pthread_mutex_unlock(&tb->lock); return -LX_ENOMEM; }
	s->key = key; s->bitset = bitset; s->state = WAITING;
	long r = 0;
	for (;;) {
		if (s->state == WOKEN) break;
		long now = now_ns(CLOCK_MONOTONIC);
		if (deadline_mono && now >= deadline_mono) { r = -LX_ETIMEDOUT; break; }
		if (sig_deliverable(t)) { r = -LX_EINTR; break; }
		/* sleep in slices so a signal recorded for this thread is noticed */
		long until = now + 100000000L;
		if (deadline_mono && deadline_mono < until) until = deadline_mono;
		struct timespec ts = { until / 1000000000L, until % 1000000000L };
		pthread_cond_timedwait(&tb->cond[bucket(s->key)], &tb->lock, &ts);
	}
	s->state = FREE;
	pthread_mutex_unlock(&tb->lock);
	return r;
}

void futex_wake_addr(int *uaddr, int n)
{
	struct fx_table *tb;
	for (int priv = 1; priv >= 0; priv--) {       /* the waiter may have used either kind */
		uint64_t key = key_of(uaddr, priv, &tb);
		pthread_mutex_lock(&tb->lock);
		wake_locked(tb, key, n, FUTEX_BITSET_ANY);
		pthread_mutex_unlock(&tb->lock);
	}
}

static int wake_op_apply(struct tb *t, int *uaddr2, int op3, int *old)
{
	int op = (op3 >> 28) & 7, cmp = (op3 >> 24) & 15, oparg = (op3 >> 12) & 0xfff, cmparg = op3 & 0xfff;
	if (op3 & (8 << 28)) oparg = 1 << oparg;
	if (oparg & 0x800) oparg |= ~0xfff;     /* sign-extend 12 bits */
	if (cmparg & 0x800) cmparg |= ~0xfff;
	long r = GUARD(t, ({ int o;
		switch (op) {
		case 0: o = __atomic_exchange_n(uaddr2, oparg, __ATOMIC_SEQ_CST); break;
		case 1: o = __atomic_fetch_add(uaddr2, oparg, __ATOMIC_SEQ_CST); break;
		case 2: o = __atomic_fetch_or(uaddr2, oparg, __ATOMIC_SEQ_CST); break;
		case 3: o = __atomic_fetch_and(uaddr2, ~oparg, __ATOMIC_SEQ_CST); break;
		default: o = __atomic_fetch_xor(uaddr2, oparg, __ATOMIC_SEQ_CST); break;
		}
		*old = o; 0L; }));
	if (r) return -1;
	switch (cmp) {
	case 0: return *old == cmparg;
	case 1: return *old != cmparg;
	case 2: return *old < cmparg;
	case 3: return *old <= cmparg;
	case 4: return *old > cmparg;
	default: return *old >= cmparg;
	}
}

long futex_op(struct tb *t, int *uaddr, int op, int val, const struct timespec *ts, int *uaddr2, int val3)
{
	int priv = (op & FUTEX_PRIVATE_FLAG) != 0;
	int realtime = (op & FUTEX_CLOCK_REALTIME) != 0;
	int cmd = op & 127;
	long deadline = 0;
	struct fx_table *tb, *tb2;
	if (ts && (cmd == FUTEX_WAIT || cmd == FUTEX_WAIT_BITSET)) {
		struct timespec k;
		if (GUARD(t, (k = *ts, 0L))) return -LX_EFAULT;
		long ns = k.tv_sec * 1000000000L + k.tv_nsec;
		if (cmd == FUTEX_WAIT) deadline = now_ns(CLOCK_MONOTONIC) + ns;
		else if (realtime) deadline = now_ns(CLOCK_MONOTONIC) + (ns - now_ns(CLOCK_REALTIME));
		else deadline = ns;
		if (deadline <= 0) deadline = 1;
	}
	switch (cmd) {
	case FUTEX_WAIT: return do_wait(t, uaddr, val, deadline, FUTEX_BITSET_ANY, priv);
	case FUTEX_WAIT_BITSET: return do_wait(t, uaddr, val, deadline, val3, priv);
	case FUTEX_WAKE: case FUTEX_WAKE_BITSET: {
		uint32_t bs = cmd == FUTEX_WAKE ? FUTEX_BITSET_ANY : (uint32_t)val3;
		if (!bs) return -LX_EINVAL;
		uint64_t key = key_of(uaddr, priv, &tb);
		pthread_mutex_lock(&tb->lock);
		int n = wake_locked(tb, key, val, bs);
		pthread_mutex_unlock(&tb->lock);
		return n;
	}
	case FUTEX_REQUEUE: case FUTEX_CMP_REQUEUE: {
		long nreq = (long)ts;                         /* val2 travels in the timeout slot */
		uint64_t k1 = key_of(uaddr, priv, &tb), k2 = key_of(uaddr2, priv, &tb2);
		if (tb != tb2) return -LX_EINVAL;
		pthread_mutex_lock(&tb->lock);
		if (cmd == FUTEX_CMP_REQUEUE) {
			long cur = GUARD(t, (long)__atomic_load_n(uaddr, __ATOMIC_SEQ_CST));
			if (cur == -LX_EFAULT || (int)cur != val3) { pthread_mutex_unlock(&tb->lock); return cur == -LX_EFAULT ? cur : -LX_EAGAIN; }
		}
		int woken = wake_locked(tb, k1, val, FUTEX_BITSET_ANY), moved = 0;
		for (int i = 0; i < FX_SLOTS && moved < nreq; i++) {
			struct fx_slot *s = &tb->slot[i];
			if (s->state == WAITING && s->key == k1) { s->key = k2; moved++; }
		}
		if (moved) { pthread_cond_broadcast(&tb->cond[bucket(k1)]); pthread_cond_broadcast(&tb->cond[bucket(k2)]); }
		pthread_mutex_unlock(&tb->lock);
		return woken + (cmd == FUTEX_CMP_REQUEUE ? moved : 0);
	}
	case FUTEX_WAKE_OP: {
		long nwake2 = (long)ts;
		uint64_t k1 = key_of(uaddr, priv, &tb), k2 = key_of(uaddr2, priv, &tb2);
		if (tb != tb2) return -LX_EINVAL;
		pthread_mutex_lock(&tb->lock);
		int old, cond = wake_op_apply(t, uaddr2, val3, &old);
		if (cond < 0) { pthread_mutex_unlock(&tb->lock); return -LX_EFAULT; }
		int n = wake_locked(tb, k1, val, FUTEX_BITSET_ANY);
		if (cond) n += wake_locked(tb, k2, nwake2, FUTEX_BITSET_ANY);
		pthread_mutex_unlock(&tb->lock);
		return n;
	}
	}
	return -LX_ENOSYS;
}
