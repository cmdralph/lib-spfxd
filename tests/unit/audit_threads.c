/* lib-spfxd test — regressions from the threads audit: cancellation of a
 * thread blocked before the first pthread_cancel, timed waits with
 * deadlines before 1970, a PI mutex whose owner died, PTHREAD_EXPLICIT_SCHED,
 * the initial thread's stack in pthread_getattr_np, scheduling calls on a
 * terminated thread, destruction right after wake-up (condvar, mutex,
 * semaphore, rwlock) and pthread_kill from a handler during pthread_exit.
 * Round 2: self-cancellation while single-threaded (and in a fork child),
 * a second locker of a stalled PI mutex, a semaphore's waiter flag left
 * behind by a timed-out wait, and clock_nanosleep / mq_timed* deadlines
 * before 1970.
 *
 * Each check that could hang or crash on a regression runs in a forked
 * child with a time limit, so a failure is reported instead of stalling. */
#include <errno.h>
#include <fcntl.h>
#include <mqueue.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <threads.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#include "t.h"

static int emulated;

/* Run fn in a child process; its exit status, or -1 if it had to be
 * killed after `secs` seconds, or 128+signal if it died of a signal. */
static int in_child(int (*fn)(void), int secs)
{
	fflush(stdout);
	pid_t p = fork();
	if (p < 0) return -2;
	if (!p) _exit(fn());
	int st;
	for (int i = 0; i < secs * 100; i++) {
		pid_t w = waitpid(p, &st, WNOHANG);
		if (w == p) return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
		usleep(10000);
	}
	kill(p, SIGKILL);
	waitpid(p, &st, 0);
	return -1;
}

/* Child-side check: report and count failures in the exit status. */
static int c_fails;
#define C(cond, ...) do { if (!(cond)) { c_fails++; printf("  child FAIL line %d: %s: ", __LINE__, #cond); \
	printf(__VA_ARGS__); printf("\n"); fflush(stdout); } } while (0)

static struct timespec in_ms(clockid_t clk, long ms)
{
	struct timespec t;
	clock_gettime(clk, &t);
	t.tv_sec += ms / 1000;
	t.tv_nsec += (ms % 1000) * 1000000;
	if (t.tv_nsec >= 1000000000) { t.tv_nsec -= 1000000000; t.tv_sec++; }
	return t;
}

/* ------------------------------------------------------------------
 * A thread blocked in a cancellation point before the process's first
 * pthread_cancel is still cancelled.  (The child is a fresh process in
 * which nothing has been cancelled yet.) */
static int cpipe[2];
static void *block_in_read(void *p)
{
	char c;
	if (read(cpipe[0], &c, 1) < 0) return p;
	return p;
}

static int child_cancel_first(void)
{
	pthread_t t;
	void *res = 0;
	if (pipe(cpipe)) return 99;
	C(!pthread_create(&t, 0, block_in_read, 0), "create");
	usleep(200000);                        /* let it block in read() */
	C(!pthread_cancel(t), "cancel");
	struct timespec dl = in_ms(CLOCK_REALTIME, 3000);
	int r = pthread_timedjoin_np(t, &res, &dl);
	C(r == 0, "join = %d (thread blocked in read() was not cancelled)", r);
	C(res == PTHREAD_CANCELED, "result %p", res);
	return c_fails;
}

/* ------------------------------------------------------------------
 * pthread_cancel(pthread_self()) in a single-threaded process, or in the
 * child of a fork from a multi-threaded one, is acted on at the next
 * cancellation point (nanosleep), not only at pthread_testcancel. */
static volatile int past_nanosleep;
static void self_cancelled(void *p)
{
	(void)p;
	_exit(past_nanosleep ? 4 : 0);
}

static int self_cancel_at_nanosleep(void)
{
	int r = 2;
	pthread_cleanup_push(self_cancelled, 0);
	pthread_cancel(pthread_self());
	struct timespec ts = { 0, 1000000 };
	nanosleep(&ts, 0);
	past_nanosleep = 1;
	printf("  child FAIL: pending cancellation ignored by nanosleep\n");
	pthread_testcancel();
	r = 3;
	pthread_cleanup_pop(0);
	return r;
}

static void *noop_thread(void *p)
{
	return p;
}

static int child_self_cancel(void)
{
	pthread_t t;
	int st, r;
	/* this child has created no thread */
	r = in_child(self_cancel_at_nanosleep, 5);
	C(r == 0, "single-threaded: status %d", r);
	/* a fork child of a process that had threads */
	C(!pthread_create(&t, 0, noop_thread, 0), "create");
	pthread_join(t, 0);
	fflush(stdout);
	pid_t p = fork();
	if (!p) _exit(self_cancel_at_nanosleep());
	C(p > 0 && waitpid(p, &st, 0) == p && WIFEXITED(st) && !WEXITSTATUS(st),
	  "fork child: status %#x", st);
	return c_fails;
}

/* ------------------------------------------------------------------
 * Absolute deadlines before the Epoch have passed: ETIMEDOUT at once. */
static pthread_mutex_t held_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t held_robust, held_pi;
static pthread_rwlock_t held_rd = PTHREAD_RWLOCK_INITIALIZER, held_wr = PTHREAD_RWLOCK_INITIALIZER;
static sem_t holder_ready;
static int pi_ok;
static void *holder(void *p)
{
	pthread_mutex_lock(&held_m);
	pthread_mutex_lock(&held_robust);
	pi_ok = !pthread_mutex_lock(&held_pi);
	pthread_rwlock_rdlock(&held_rd);
	pthread_rwlock_wrlock(&held_wr);
	sem_post(&holder_ready);
	block_in_read(0);                      /* until the process ends */
	return p;
}

static int child_negative_deadline(void)
{
	static const struct timespec negs[] = { { -1, 0 }, { -1, 999999999 }, { -100000, 5 } };
	pthread_mutexattr_t ma;
	pthread_t h;
	if (pipe(cpipe)) return 99;
	pthread_mutexattr_init(&ma);
	pthread_mutexattr_setrobust(&ma, PTHREAD_MUTEX_ROBUST);
	pthread_mutex_init(&held_robust, &ma);
	pthread_mutexattr_init(&ma);
	pthread_mutexattr_setprotocol(&ma, PTHREAD_PRIO_INHERIT);
	pthread_mutex_init(&held_pi, &ma);
	sem_init(&holder_ready, 0, 0);
	pthread_create(&h, 0, holder, 0);
	sem_wait(&holder_ready);

	for (unsigned i = 0; i < sizeof negs / sizeof *negs; i++) {
		const struct timespec *ts = &negs[i];
		pthread_mutex_t cm = PTHREAD_MUTEX_INITIALIZER;
		pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
		pthread_condattr_t ca;
		int r;

		pthread_mutex_lock(&cm);
		r = pthread_cond_timedwait(&cv, &cm, ts);
		C(r == ETIMEDOUT, "cond_timedwait({%ld,%ld}) = %d", (long)ts->tv_sec, ts->tv_nsec, r);
		r = pthread_cond_clockwait(&cv, &cm, CLOCK_MONOTONIC, ts);
		C(r == ETIMEDOUT, "cond_clockwait(MONOTONIC) = %d", r);
		pthread_condattr_init(&ca);
		pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
		pthread_cond_init(&cv, &ca);
		r = pthread_cond_timedwait(&cv, &cm, ts);
		C(r == ETIMEDOUT, "cond_timedwait(MONOTONIC cond) = %d", r);
		pthread_mutex_unlock(&cm);

		mtx_t mx;
		cnd_t cn;
		mtx_init(&mx, mtx_timed);
		cnd_init(&cn);
		mtx_lock(&mx);
		r = cnd_timedwait(&cn, &mx, ts);
		C(r == thrd_timedout, "cnd_timedwait = %d", r);
		mtx_unlock(&mx);

		r = pthread_mutex_timedlock(&held_m, ts);
		C(r == ETIMEDOUT, "mutex_timedlock = %d", r);
		r = pthread_mutex_clocklock(&held_m, CLOCK_MONOTONIC, ts);
		C(r == ETIMEDOUT, "mutex_clocklock(MONOTONIC) = %d", r);
		r = pthread_mutex_timedlock(&held_robust, ts);
		C(r == ETIMEDOUT, "robust mutex_timedlock = %d", r);
		if (pi_ok) {
			r = pthread_mutex_timedlock(&held_pi, ts);
			C(r == ETIMEDOUT, "PI mutex_timedlock = %d", r);
			r = pthread_mutex_clocklock(&held_pi, CLOCK_MONOTONIC, ts);
			C(r == ETIMEDOUT, "PI mutex_clocklock(MONOTONIC) = %d", r);
		}
		r = mtx_timedlock((mtx_t *)&held_m, ts);
		C(r == thrd_timedout, "mtx_timedlock = %d", r);

		sem_t s;
		sem_init(&s, 0, 0);
		errno = 0;
		r = sem_timedwait(&s, ts);
		C(r == -1 && errno == ETIMEDOUT, "sem_timedwait = %d errno %d", r, errno);
		errno = 0;
		r = sem_clockwait(&s, CLOCK_MONOTONIC, ts);
		C(r == -1 && errno == ETIMEDOUT, "sem_clockwait = %d errno %d", r, errno);

		r = pthread_rwlock_timedwrlock(&held_rd, ts);
		C(r == ETIMEDOUT, "rwlock_timedwrlock = %d", r);
		r = pthread_rwlock_timedrdlock(&held_wr, ts);
		C(r == ETIMEDOUT, "rwlock_timedrdlock = %d", r);
		r = pthread_rwlock_clockwrlock(&held_rd, CLOCK_MONOTONIC, ts);
		C(r == ETIMEDOUT, "rwlock_clockwrlock = %d", r);

		r = pthread_timedjoin_np(h, 0, ts);
		C(r == ETIMEDOUT, "timedjoin = %d", r);
	}
	/* an out-of-range tv_nsec is still EINVAL */
	struct timespec bad = { -1, 1000000000 };
	C(pthread_mutex_timedlock(&held_m, &bad) == EINVAL, "mutex_timedlock bad nsec");

	/* deadlines handed to the kernel: clock_nanosleep returns at once,
	 * mq_timed* do what they can without blocking, else ETIMEDOUT */
	for (unsigned i = 0; i < sizeof negs / sizeof *negs; i++) {
		int r = clock_nanosleep(CLOCK_REALTIME, TIMER_ABSTIME, &negs[i], 0);
		C(r == 0, "clock_nanosleep(REALTIME, {%ld,%ld}) = %d", (long)negs[i].tv_sec, negs[i].tv_nsec, r);
		r = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &negs[i], 0);
		C(r == 0, "clock_nanosleep(MONOTONIC) = %d", r);
	}
	C(clock_nanosleep(CLOCK_REALTIME, TIMER_ABSTIME, &bad, 0) == EINVAL, "clock_nanosleep bad nsec");
	struct mq_attr qa = { .mq_maxmsg = 1, .mq_msgsize = 8 };
	char qname[32], buf[8];
	snprintf(qname, sizeof qname, "/spfxd_audit_mq.%d", (int)getpid());
	mqd_t q = mq_open(qname, O_RDWR | O_CREAT | O_EXCL, 0600, &qa);
	if (q == (mqd_t)-1) {
		printf("  SKIP: POSIX message queues unavailable\n");
	} else {
		mq_unlink(qname);
		const struct timespec *ts = &negs[0];
		errno = 0;
		ssize_t n = mq_timedreceive(q, buf, sizeof buf, 0, ts);
		C(n == -1 && errno == ETIMEDOUT, "mq_timedreceive(empty) = %zd errno %d", n, errno);
		C(mq_timedsend(q, "x", 1, 0, ts) == 0, "mq_timedsend(room) errno %d", errno);
		errno = 0;
		int r = mq_timedsend(q, "y", 1, 0, ts);
		C(r == -1 && errno == ETIMEDOUT, "mq_timedsend(full) = %d errno %d", r, errno);
		n = mq_timedreceive(q, buf, sizeof buf, 0, ts);
		C(n == 1 && buf[0] == 'x', "mq_timedreceive(message) = %zd errno %d", n, errno);
		errno = 0;
		n = mq_timedreceive(q, buf, sizeof buf, 0, &bad);
		C(n == -1 && errno == EINVAL, "mq_timedreceive bad nsec = %zd errno %d", n, errno);
		mq_close(q);
	}
	return c_fails;
}

/* ------------------------------------------------------------------
 * Timed lock of a non-robust PI mutex whose owner exited holding it:
 * ETIMEDOUT at the deadline (not an endless FUTEX_LOCK_PI/ESRCH loop). */
static pthread_mutex_t dead_pi;
static volatile pid_t dead_tid;
static void *lock_and_exit(void *p)
{
	dead_tid = (pid_t)syscall(SYS_gettid);
	return (void *)(intptr_t)pthread_mutex_lock(&dead_pi);
}

static void *timedlock_dead(void *p)
{
	struct timespec dl = in_ms(CLOCK_REALTIME, 800);
	return (void *)(intptr_t)pthread_mutex_timedlock(&dead_pi, &dl);
}

static volatile int lock_dead_ret;
static void *lock_dead(void *p)
{
	lock_dead_ret = pthread_mutex_lock(&dead_pi) + 1;
	return p;
}

static int child_pi_dead_owner(void)
{
	pthread_mutexattr_t ma;
	pthread_t t;
	void *res;
	pthread_mutexattr_init(&ma);
	pthread_mutexattr_setprotocol(&ma, PTHREAD_PRIO_INHERIT);
	pthread_mutex_init(&dead_pi, &ma);
	pthread_create(&t, 0, lock_and_exit, 0);
	pthread_join(t, &res);
	if (res) {
		printf("  SKIP: PI mutexes unavailable (%d)\n", (int)(intptr_t)res);
		return 0;
	}
	/* pthread_join can return before the kernel task is gone: under
	 * qemu-user the emulator clears the thread id itself and the host
	 * thread exits later, and a FUTEX_LOCK_PI meanwhile would wait for a
	 * live owner and be handed the mutex when it exits.  Wait until the
	 * owner's tid no longer exists. */
	for (int i = 0; i < 500 && syscall(SYS_tgkill, getpid(), dead_tid, 0) == 0; i++) usleep(10000);
	struct timespec t0, t1, dl = in_ms(CLOCK_REALTIME, 200);
	clock_gettime(CLOCK_MONOTONIC, &t0);
	int r = pthread_mutex_timedlock(&dead_pi, &dl);
	clock_gettime(CLOCK_MONOTONIC, &t1);
	long ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
	C(r == ETIMEDOUT, "timedlock = %d", r);
	C(ms >= 150, "returned after %ld ms", ms);
	dl = in_ms(CLOCK_MONOTONIC, 100);
	r = pthread_mutex_clocklock(&dead_pi, CLOCK_MONOTONIC, &dl);
	C(r == ETIMEDOUT, "clocklock = %d", r);
	C(pthread_mutex_trylock(&dead_pi) == EBUSY, "trylock");

	/* While one thread waits on the stalled mutex, other lockers still
	 * block or time out (no EINVAL from a waiter queued on the PI word). */
	pthread_t a, b;
	C(!pthread_create(&a, 0, timedlock_dead, 0), "create");
	usleep(150000);                        /* let it wait */
	C(!pthread_create(&b, 0, lock_dead, 0), "create");
	usleep(150000);                        /* let it block */
	dl = in_ms(CLOCK_REALTIME, 200);
	r = pthread_mutex_timedlock(&dead_pi, &dl);
	C(r == ETIMEDOUT, "second timedlock = %d", r);
	C(!lock_dead_ret, "untimed lock returned %d", lock_dead_ret - 1);
	pthread_join(a, &res);
	C((intptr_t)res == ETIMEDOUT, "first timedlock = %d", (int)(intptr_t)res);
	return c_fails;                        /* b stays blocked until exit */
}

/* ------------------------------------------------------------------
 * A non-robust PI mutex whose owner exits while another thread waits for
 * it is handed to the waiter by the kernel with FUTEX_OWNER_DIED set; the
 * waiter owns it and gets 0 (EOWNERDEAD is for robust mutexes only), and
 * the mutex stays usable. */
static pthread_mutex_t ho_pi;
static void *ho_owner(void *p)
{
	pthread_mutex_lock(&ho_pi);
	usleep(200000);
	return p;                              /* exits holding it */
}
static void *ho_waiter(void *p)
{
	int r = pthread_mutex_lock(&ho_pi);
	if (!r) r = pthread_mutex_unlock(&ho_pi) ? -1 : 0;
	return (void *)(intptr_t)r;
}

static int child_pi_handover(void)
{
	pthread_mutexattr_t ma;
	pthread_t o, w;
	void *res;
	pthread_mutexattr_init(&ma);
	pthread_mutexattr_setprotocol(&ma, PTHREAD_PRIO_INHERIT);
	pthread_mutex_init(&ho_pi, &ma);
	if (pthread_mutex_trylock(&ho_pi)) {
		printf("  SKIP: PI mutexes unavailable\n");
		return 0;
	}
	pthread_mutex_unlock(&ho_pi);
	pthread_create(&o, 0, ho_owner, 0);
	usleep(50000);
	pthread_create(&w, 0, ho_waiter, 0);
	pthread_join(o, 0);
	pthread_join(w, &res);
	C((intptr_t)res == 0, "handed-over lock/unlock = %d", (int)(intptr_t)res);
	C(pthread_mutex_lock(&ho_pi) == 0, "relock");
	C(pthread_mutex_unlock(&ho_pi) == 0, "unlock");
	return c_fails;
}

/* ------------------------------------------------------------------
 * A waiter that times out leaves the semaphore's "waited" flag behind;
 * the next sem_post with nobody waiting drops it, so later posts make no
 * futex system call, and a waiter arriving later is still woken. */
static sem_t flag_sem;
static void *sem_waiter(void *p)
{
	return (void *)(intptr_t)sem_wait(&flag_sem);
}

static int child_sem_stale_flag(void)
{
	struct timespec dl = in_ms(CLOCK_REALTIME, 20);
	pthread_t t;
	void *res = (void *)1;
	int r;
	sem_init(&flag_sem, 0, 0);
	errno = 0;
	r = sem_timedwait(&flag_sem, &dl);
	C(r == -1 && errno == ETIMEDOUT, "timedwait = %d errno %d", r, errno);
	C(!sem_post(&flag_sem), "post");
	C(!(flag_sem.__val & (int)0x80000000), "waited flag still set: %#x", (unsigned)flag_sem.__val);
	C(!sem_trywait(&flag_sem), "trywait");
	/* a sleeper after that is still woken by a post */
	C(!pthread_create(&t, 0, sem_waiter, 0), "create");
	usleep(100000);
	C(!sem_post(&flag_sem), "post");
	dl = in_ms(CLOCK_REALTIME, 3000);
	r = pthread_timedjoin_np(t, &res, &dl);
	C(r == 0 && !res, "sleeper not woken (join %d)", r);
	return c_fails;
}

/* ------------------------------------------------------------------
 * PTHREAD_EXPLICIT_SCHED applies the attribute's policy and priority. */
static volatile int ran;
static void *report_policy(void *p)
{
	ran = 1;
	return (void *)(intptr_t)sched_getscheduler(0);
}

static int child_explicit_sched(void)
{
	pthread_attr_t a;
	pthread_t t;
	void *res;
	struct sched_param sp = { 0 };
	int r;
	if (sched_getscheduler(0) != SCHED_OTHER) {
		printf("  SKIP: not running under SCHED_OTHER\n");
		return 0;
	}
	pthread_attr_init(&a);
	C(pthread_attr_setschedpolicy(&a, 42) == EINVAL, "setschedpolicy(42)");
	/* inherited by default, even when the attribute names a policy */
	pthread_attr_setschedpolicy(&a, SCHED_BATCH);
	pthread_attr_setschedparam(&a, &sp);
	r = pthread_create(&t, &a, report_policy, 0);
	C(r == 0, "create (inherit) = %d", r);
	if (!r) {
		pthread_join(t, &res);
		C((intptr_t)res == SCHED_OTHER, "inherit: policy %d", (int)(intptr_t)res);
	}
	C(!pthread_attr_setinheritsched(&a, PTHREAD_EXPLICIT_SCHED), "setinheritsched");
	r = pthread_create(&t, &a, report_policy, 0);
	C(r == 0, "create (explicit) = %d", r);
	if (!r) {
		pthread_join(t, &res);
		C((intptr_t)res == SCHED_BATCH, "explicit: policy %d, expected SCHED_BATCH", (int)(intptr_t)res);
	}
	/* a priority the policy does not allow: the creation fails and the
	 * start routine never runs */
	pthread_attr_setschedpolicy(&a, SCHED_OTHER);
	sp.sched_priority = 5;
	pthread_attr_setschedparam(&a, &sp);
	ran = 0;
	r = pthread_create(&t, &a, report_policy, 0);
	C(r == EINVAL, "create (bad priority) = %d", r);
	if (!r) pthread_join(t, 0);
	usleep(50000);
	C(!ran, "start routine ran after a failed creation");
	return c_fails;
}

/* ------------------------------------------------------------------
 * pthread_getattr_np on the initial thread: the real stack region. */
static char **main_argv;
static pthread_t main_thread;
static void *getattr_main(void *p)
{
	return (void *)(intptr_t)pthread_getattr_np(main_thread, p);
}

static int child_main_stack(void)
{
	pthread_attr_t a, b;
	void *addr, *addr2;
	size_t size, size2;
	volatile char here = 1;
	C(!pthread_getattr_np(pthread_self(), &a), "getattr");
	C(!pthread_attr_getstack(&a, &addr, &size), "getstack");
	char *lo = addr, *hi = lo + size;
	C(lo <= (char *)&here && (char *)&here < hi, "local %p outside [%p,%p)", (void *)&here, (void *)lo, (void *)hi);
	C(lo <= main_argv[0] && main_argv[0] < hi, "argv[0] %p outside [%p,%p)", (void *)main_argv[0], (void *)lo, (void *)hi);
	C(size >= 65536, "size %zu", size);
	C(((uintptr_t)hi & 4095) == 0, "top %p not page aligned", (void *)hi);
	fflush(stdout);
	volatile char top = hi[-1];          /* what a conservative GC reads */
	(void)top;
	/* the same answer when asked from another thread */
	pthread_t t;
	void *res;
	main_thread = pthread_self();
	pthread_create(&t, 0, getattr_main, &b);
	pthread_join(t, &res);
	C(!res, "getattr from another thread");
	pthread_attr_getstack(&b, &addr2, &size2);
	C((char *)addr2 + size2 == hi, "top from another thread %p, expected %p", (void *)((char *)addr2 + size2), (void *)hi);
	return c_fails;
}

/* ------------------------------------------------------------------
 * Scheduling calls on a terminated, not yet joined thread: ESRCH, and
 * never the caller's own scheduling. */
static volatile pid_t exited_tid;
static void *note_tid(void *p)
{
	exited_tid = (pid_t)syscall(SYS_gettid);
	return p;
}

static int child_exited_thread(void)
{
	pthread_t t;
	struct sched_param sp = { 0 };
	int policy;
	cpu_set_t cpus;
	clockid_t clk;
	if (sched_getscheduler(0) != SCHED_OTHER) {
		printf("  SKIP: not running under SCHED_OTHER\n");
		return 0;
	}
	pthread_create(&t, 0, note_tid, 0);
	for (int i = 0; i < 500 && (!exited_tid || sched_getscheduler(exited_tid) >= 0); i++) usleep(10000);
	usleep(20000);
	int r = pthread_setschedparam(t, SCHED_BATCH, &sp);
	C(r == ESRCH, "setschedparam = %d", r);
	C(sched_getscheduler(0) == SCHED_OTHER, "caller's policy changed to %d", sched_getscheduler(0));
	r = pthread_getschedparam(t, &policy, &sp);
	C(r == ESRCH, "getschedparam = %d", r);
	r = pthread_setschedprio(t, 0);
	C(r == ESRCH, "setschedprio = %d", r);
	CPU_ZERO(&cpus);
	sched_getaffinity(0, sizeof cpus, &cpus);
	int before = CPU_COUNT(&cpus);
	cpu_set_t one;
	CPU_ZERO(&one);
	CPU_SET(0, &one);
	r = pthread_setaffinity_np(t, sizeof one, &one);
	C(r == ESRCH, "setaffinity = %d", r);
	sched_getaffinity(0, sizeof cpus, &cpus);
	C(CPU_COUNT(&cpus) == before, "caller's affinity changed");
	r = pthread_getaffinity_np(t, sizeof cpus, &cpus);
	C(r == ESRCH, "getaffinity = %d", r);
	r = pthread_getcpuclockid(t, &clk);
	C(r == ESRCH, "getcpuclockid = %d", r);
	C(!pthread_join(t, 0), "join");
	return c_fails;
}

/* ------------------------------------------------------------------
 * A condvar destroyed and unmapped right after broadcast (the POSIX
 * rationale's pattern): the woken waiters must not touch it again. */
#define CD_N 16
static pthread_mutex_t cd_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t *cd_c;
static int cd_go, cd_n;
static void *cd_wait(void *p)
{
	pthread_mutex_lock(&cd_m);
	cd_n++;
	while (!cd_go) pthread_cond_wait(cd_c, &cd_m);
	pthread_mutex_unlock(&cd_m);
	return p;
}

static int child_cond_destroy(void)
{
	int rounds = emulated ? 10 : 100;
	for (int round = 0; round < rounds; round++) {
		cd_c = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		pthread_cond_init(cd_c, 0);
		cd_go = cd_n = 0;
		pthread_t t[CD_N];
		for (int i = 0; i < CD_N; i++) pthread_create(&t[i], 0, cd_wait, 0);
		for (;;) {
			pthread_mutex_lock(&cd_m);
			int n = cd_n;
			pthread_mutex_unlock(&cd_m);
			if (n == CD_N) break;
			usleep(1000);
		}
		usleep(2000);
		pthread_mutex_lock(&cd_m);
		cd_go = 1;
		pthread_cond_broadcast(cd_c);
		C(!pthread_cond_destroy(cd_c), "destroy");
		munmap(cd_c, 4096);
		pthread_mutex_unlock(&cd_m);
		for (int i = 0; i < CD_N; i++) pthread_join(t[i], 0);
	}
	return c_fails;
}

/* ------------------------------------------------------------------
 * Nothing may be read from a mutex, semaphore, rwlock or condvar once the
 * operation has released it.  x86-64 only: the releasing thread is single-
 * stepped (EFLAGS.TF); as soon as the release is visible the object's page
 * is made inaccessible, standing in for another thread destroying and
 * unmapping it, and any later access by the releasing thread is caught. */
#if defined(__x86_64__)
static char *st_page;
static volatile int st_armed, st_released, st_done, st_touched, st_tid;
static int (*st_pred)(void);

static void st_trap(int sig, siginfo_t *si, void *ctx)
{
	if (!st_armed || st_released) return;
	if (st_pred()) {
		st_released = 1;
		mprotect(st_page, 4096, PROT_NONE);
	}
}

static void st_segv(int sig, siginfo_t *si, void *ctx)
{
	char *a = si->si_addr;
	if (a < st_page || a >= st_page + 4096) {
		signal(SIGSEGV, SIG_DFL);
		return;
	}
	if (syscall(SYS_gettid) == st_tid && !st_done) {
		st_touched = 1;
		mprotect(st_page, 4096, PROT_READ | PROT_WRITE);
		return;
	}
	/* a woken thread: hold it until the stepped operation is over */
	while (!st_done) sched_yield();
}

static int step_release(void (*op)(void *), void *arg, int (*pred)(void))
{
	st_pred = pred;
	st_released = st_touched = st_done = 0;
	st_tid = (int)syscall(SYS_gettid);
	st_armed = 1;
	__asm__ volatile("sub $128,%%rsp; pushfq; orq $0x100,(%%rsp); popfq; add $128,%%rsp" ::: "memory", "cc");
	op(arg);
	__asm__ volatile("sub $128,%%rsp; pushfq; andq $~0x100,(%%rsp); popfq; add $128,%%rsp" ::: "memory", "cc");
	st_armed = 0;
	st_done = 1;
	mprotect(st_page, 4096, PROT_READ | PROT_WRITE);
	if (!st_released) return -1;
	return st_touched;
}

static void op_mutex_unlock(void *p) { pthread_mutex_unlock(p); }
static void op_sem_post(void *p) { sem_post(p); }
static void op_rw_unlock(void *p) { pthread_rwlock_unlock(p); }
static void op_cond_signal(void *p) { pthread_cond_signal(p); }
static int pred_word_zero(void) { return *(volatile int *)st_page == 0; }
static int pred_word_nonzero(void) { return (*(volatile int *)st_page & 0x7fffffff) != 0; }
static unsigned st_seq;
static int pred_seq_moved(void) { return *(volatile unsigned *)st_page != st_seq; }

static void *st_lock_unlock(void *p)
{
	pthread_mutex_lock(p);
	pthread_mutex_unlock(p);
	return 0;
}
static void *st_sem_wait(void *p) { sem_wait(p); return 0; }
static void *st_rdlock(void *p)
{
	pthread_rwlock_rdlock(p);
	pthread_rwlock_unlock(p);
	return 0;
}
static pthread_mutex_t st_cm = PTHREAD_MUTEX_INITIALIZER;
static volatile int st_go;
static void *st_cwait(void *p)
{
	pthread_mutex_lock(&st_cm);
	while (!st_go) pthread_cond_wait(p, &st_cm);
	pthread_mutex_unlock(&st_cm);
	return 0;
}

static int child_release_no_touch(void)
{
	struct sigaction sa;
	pthread_t t;
	int r;
	memset(&sa, 0, sizeof sa);
	sa.sa_flags = SA_SIGINFO;
	sa.sa_sigaction = st_trap;
	sigaction(SIGTRAP, &sa, 0);
	sa.sa_sigaction = st_segv;
	sa.sa_flags = SA_SIGINFO | SA_NODEFER;
	sigaction(SIGSEGV, &sa, 0);
	st_page = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

	/* contended mutex: a waiter sleeps, so unlock must wake it */
	pthread_mutex_t *m = (void *)st_page;
	pthread_mutex_init(m, 0);
	pthread_mutex_lock(m);
	pthread_mutex_unlock(m);
	pthread_mutex_lock(m);
	pthread_create(&t, 0, st_lock_unlock, m);
	usleep(100000);
	r = step_release(op_mutex_unlock, m, pred_word_zero);
	C(r == 0, "pthread_mutex_unlock touched the mutex after releasing it (%d)", r);
	pthread_join(t, 0);

	/* semaphore with a sleeper */
	sem_t *s = (void *)st_page;
	sem_init(s, 0, 0);
	sem_post(s);
	sem_wait(s);
	pthread_create(&t, 0, st_sem_wait, s);
	usleep(100000);
	r = step_release(op_sem_post, s, pred_word_nonzero);
	C(r == 0, "sem_post touched the semaphore after posting (%d)", r);
	pthread_join(t, 0);

	/* write-locked rwlock with a sleeping reader */
	pthread_rwlock_t *rw = (void *)st_page;
	pthread_rwlock_init(rw, 0);
	pthread_rwlock_wrlock(rw);
	pthread_create(&t, 0, st_rdlock, rw);
	usleep(100000);
	r = step_release(op_rw_unlock, rw, pred_word_zero);
	C(r == 0, "pthread_rwlock_unlock touched the lock after releasing it (%d)", r);
	pthread_join(t, 0);

	/* condvar with a waiter: signal may not read it after the wake-up
	 * sequence number moves */
	pthread_cond_t *c = (void *)st_page;
	pthread_cond_init(c, 0);
	pthread_cond_signal(c);
	pthread_create(&t, 0, st_cwait, c);
	usleep(100000);
	pthread_mutex_lock(&st_cm);
	st_go = 1;
	pthread_mutex_unlock(&st_cm);
	st_seq = *(volatile unsigned *)st_page;
	r = step_release(op_cond_signal, c, pred_seq_moved);
	C(r == 0, "pthread_cond_signal touched the condvar after the wake-up (%d)", r);
	pthread_join(t, 0);
	return c_fails;
}

/* pthread_kill (async-signal-safe) from a handler on a thread that is
 * inside pthread_exit: the exiting thread is single-stepped and the
 * handler calls pthread_kill at every instruction until the thread blocks
 * signals for good. */
static pthread_t pk_main;
static void pk_trap(int sig, siginfo_t *si, void *ctx)
{
	ucontext_t *uc = ctx;
	const unsigned char *pc = (const unsigned char *)uc->uc_mcontext.gregs[REG_RIP];
	greg_t *g = uc->uc_mcontext.gregs;
	if (pc[0] == 0x0f && pc[1] == 0x05 && g[REG_RAX] == SYS_rt_sigprocmask &&
	    (g[REG_RDI] == SIG_BLOCK || g[REG_RDI] == SIG_SETMASK) && g[REG_RSI] &&
	    (*(unsigned long *)g[REG_RSI] & (1UL << (SIGTRAP - 1)))) {
		g[REG_EFL] &= ~0x100L;         /* about to block SIGTRAP: stop */
		return;
	}
	pthread_kill(pk_main, 0);
}

static void *pk_exit(void *p)
{
	__asm__ volatile("sub $128,%%rsp; pushfq; orq $0x100,(%%rsp); popfq; add $128,%%rsp" ::: "memory", "cc");
	pthread_exit(p);
}

static int child_kill_during_exit(void)
{
	struct sigaction sa;
	pthread_t t;
	memset(&sa, 0, sizeof sa);
	sa.sa_flags = SA_SIGINFO;
	sa.sa_sigaction = pk_trap;
	sigaction(SIGTRAP, &sa, 0);
	pk_main = pthread_self();
	pthread_create(&t, 0, pk_exit, 0);
	struct timespec dl = in_ms(CLOCK_REALTIME, 5000);
	int r = pthread_timedjoin_np(t, 0, &dl);
	C(r == 0, "exiting thread deadlocked in pthread_kill from a handler (join %d)", r);
	return c_fails;
}
#endif

static void run(const char *name, int (*fn)(void), int secs)
{
	int st = in_child(fn, secs);
	CHECK(st == 0, "%s: %s", name, st == -1 ? "hung (killed)" : st > 128 ? "crashed" : "failed");
}

int main(int argc, char **argv)
{
	(void)argc;
	main_argv = argv;
	emulated = getenv("SPFXD_EMULATED") != 0;
	setvbuf(stdout, 0, _IONBF, 0);

	run("cancel a thread blocked before the first pthread_cancel", child_cancel_first, 10);
	run("self-cancellation while single-threaded or in a fork child", child_self_cancel, 20);
	run("timed waits with a deadline before 1970", child_negative_deadline, 20);
	run("timedlock of a PI mutex whose owner exited", child_pi_dead_owner, 20);
	run("non-robust PI mutex handed over by an exiting owner", child_pi_handover, 20);
	run("semaphore waiter flag left by a timed-out wait", child_sem_stale_flag, 20);
	run("PTHREAD_EXPLICIT_SCHED", child_explicit_sched, 20);
	run("pthread_getattr_np on the initial thread", child_main_stack, 20);
	run("scheduling calls on a terminated thread", child_exited_thread, 20);
	run("condvar destroyed right after broadcast", child_cond_destroy, 60);
#if defined(__x86_64__)
	if (emulated) {
		SKIP("single-stepping checks need native x86-64");
	} else {
		run("no access to a lock after releasing it", child_release_no_touch, 60);
		run("pthread_kill from a handler during pthread_exit", child_kill_during_exit, 60);
	}
#endif
	return DONE();
}
