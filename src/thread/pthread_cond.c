/*
 * lib-spfxd — condition variables.
 *
 * __seq is a wake-up sequence number.  A waiter samples it while still
 * holding the mutex, announces itself in __waiters, unlocks the mutex and
 * sleeps on the futex only while __seq still has the sampled value.  Any
 * signal or broadcast between the unlock and the sleep bumps __seq, so the
 * futex call returns immediately: no wake-up can be lost.  signal/broadcast
 * skip the system call entirely when nobody waits.
 *
 * Waiting is a cancellation point; a cleanup handler re-acquires the mutex
 * before cancellation handlers run, as POSIX requires.
 *
 * Destruction: once broadcast returns no thread is blocked, so POSIX lets
 * the caller destroy and free the condvar at once, yet the woken waiters
 * still have to leave __waiters.  pthread_cond_destroy therefore sets
 * CV_DESTROY in __waiters and sleeps until the count drains; the waiter
 * that drops it to zero wakes the destroyer.  Waiters leave before they
 * re-acquire the mutex, so a destroyer holding the mutex cannot deadlock.
 */
#include <errno.h>
#include <limits.h>
#include <string.h>
#include "pthread_impl.h"

#define CV_DESTROY ((int)0x80000000)  /* __waiters: a destroyer is waiting */

int pthread_condattr_init(pthread_condattr_t *a) { a->__attr = 0; return 0; }
int pthread_condattr_destroy(pthread_condattr_t *a) { return 0; }

int pthread_condattr_getclock(const pthread_condattr_t *restrict a, clockid_t *restrict c)
{
	*c = (clockid_t)(a->__attr & 0x7fffffff);
	return 0;
}

int pthread_condattr_setclock(pthread_condattr_t *a, clockid_t c)
{
	if (c != CLOCK_REALTIME && c != CLOCK_MONOTONIC) return EINVAL;
	a->__attr = (a->__attr & 0x80000000U) | (unsigned)c;
	return 0;
}

int pthread_condattr_getpshared(const pthread_condattr_t *restrict a, int *restrict p)
{
	*p = (int)(a->__attr >> 31);
	return 0;
}

int pthread_condattr_setpshared(pthread_condattr_t *a, int p)
{
	if ((unsigned)p > 1) return EINVAL;
	a->__attr = (a->__attr & 0x7fffffffU) | ((unsigned)p << 31);
	return 0;
}

int pthread_cond_init(pthread_cond_t *restrict c, const pthread_condattr_t *restrict a)
{
	memset(c, 0, sizeof *c);
	if (a) {
		c->__clock = (int)(a->__attr & 0x7fffffff);
		c->__shared = (int)(a->__attr >> 31);
	}
	return 0;
}

int pthread_cond_destroy(pthread_cond_t *c)
{
	int priv = !c->__shared;
	for (;;) {
		int v = c->__waiters;
		if (!(v & ~CV_DESTROY)) {
			c->__waiters = 0;
			return 0;
		}
		if (!(v & CV_DESTROY) && a_cas(&c->__waiters, v, v | CV_DESTROY) != v) continue;
		__futex_wait(&c->__waiters, v | CV_DESTROY, priv);
	}
}

/* Leave the waiter count.  After the decrement the condvar may be freed
 * by a destroyer, so only the address is used for the wake-up (a stray
 * FUTEX_WAKE on a recycled address is at worst a spurious wake-up). */
static void leave(pthread_cond_t *c, int priv)
{
	if (a_fetch_add(&c->__waiters, -1) == (CV_DESTROY | 1))
		__futex_wake(&c->__waiters, 1, priv);
}

struct cond_wait_cleanup {
	pthread_cond_t *c;
	pthread_mutex_t *m;
	int priv;
	int relock;                       /* result of re-acquiring the mutex */
};

static void unwait(void *p)
{
	struct cond_wait_cleanup *w = p;
	leave(w->c, w->priv);
	w->relock = __pthread_mutex_lock_internal(w->m);
}

hidden int __pthread_cond_timedwait_internal(pthread_cond_t *restrict c, pthread_mutex_t *restrict m,
	clockid_t clk, const struct timespec *restrict at)
{
	struct __spfxd_cleanup cb;
	struct cond_wait_cleanup w = { c, m, !c->__shared, 0 };
	int r;

	if (at && (unsigned long)at->tv_nsec >= 1000000000UL) return EINVAL;
	pthread_testcancel();

	unsigned seq = c->__seq;
	a_inc(&c->__waiters);
	r = __pthread_mutex_unlock_internal(m);
	if (r) {
		leave(c, w.priv);
		return r;
	}
	__spfxd_cleanup_push(&cb, unwait, &w);
	r = __timedwait((volatile int *)&c->__seq, (int)seq, clk, at, w.priv, 1);
	__spfxd_cleanup_pop(&cb, 1);
	/* a robust mutex may come back EOWNERDEAD or ENOTRECOVERABLE */
	if (w.relock) return w.relock;
	return r == ETIMEDOUT || r == EINVAL ? r : 0;
}

int pthread_cond_wait(pthread_cond_t *restrict c, pthread_mutex_t *restrict m)
{
	return __pthread_cond_timedwait_internal(c, m, c->__clock, 0);
}

int pthread_cond_timedwait(pthread_cond_t *restrict c, pthread_mutex_t *restrict m,
	const struct timespec *restrict at)
{
	return __pthread_cond_timedwait_internal(c, m, c->__clock, at);
}

int pthread_cond_clockwait(pthread_cond_t *restrict c, pthread_mutex_t *restrict m,
	clockid_t clk, const struct timespec *restrict at)
{
	if (clk != CLOCK_REALTIME && clk != CLOCK_MONOTONIC) return EINVAL;
	return __pthread_cond_timedwait_internal(c, m, clk, at);
}

/* __shared is read before __seq is bumped: a woken waiter may let the
 * condvar be destroyed and freed before the wake-up call is made. */
int pthread_cond_signal(pthread_cond_t *c)
{
	if (!a_load((volatile int *)&c->__waiters)) return 0;
	int priv = !c->__shared;
	a_inc((volatile int *)&c->__seq);
	__futex_wake(&c->__seq, 1, priv);
	return 0;
}

int pthread_cond_broadcast(pthread_cond_t *c)
{
	if (!a_load((volatile int *)&c->__waiters)) return 0;
	int priv = !c->__shared;
	a_inc((volatile int *)&c->__seq);
	__futex_wake(&c->__seq, INT_MAX, priv);
	return 0;
}
