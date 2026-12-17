/* lib-spfxd — pthread_attr_* */
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <string.h>
#include <sys/resource.h>
#include "pthread_impl.h"

int pthread_attr_init(pthread_attr_t *a)
{
	memset(a, 0, sizeof *a);
	a->__guardsize = __libc.default_guard;
	return 0;
}

int pthread_attr_destroy(pthread_attr_t *a) { return 0; }

int pthread_attr_getguardsize(const pthread_attr_t *restrict a, size_t *restrict s)
{
	*s = a->__guardsize;
	return 0;
}

int pthread_attr_setguardsize(pthread_attr_t *a, size_t s)
{
	if (s > SIZE_MAX / 8) return EINVAL;
	a->__guardsize = s;
	return 0;
}

int pthread_attr_getstacksize(const pthread_attr_t *restrict a, size_t *restrict s)
{
	*s = a->__stacksize ? a->__stacksize : __libc.default_stack;
	return 0;
}

int pthread_attr_setstacksize(pthread_attr_t *a, size_t s)
{
	if (s < PTHREAD_STACK_MIN || s > SIZE_MAX / 4) return EINVAL;
	a->__stackaddr = 0;
	a->__stacksize = s;
	return 0;
}

int pthread_attr_getstack(const pthread_attr_t *restrict a, void **restrict addr, size_t *restrict size)
{
	if (!a->__stackaddr) return EINVAL;
	*size = a->__stacksize;
	*addr = a->__stackaddr;
	return 0;
}

int pthread_attr_setstack(pthread_attr_t *a, void *addr, size_t size)
{
	if (size < PTHREAD_STACK_MIN || size > SIZE_MAX / 4) return EINVAL;
	a->__stackaddr = addr;
	a->__stacksize = size;
	return 0;
}

int pthread_attr_getdetachstate(const pthread_attr_t *a, int *s)
{
	*s = a->__detach;
	return 0;
}

int pthread_attr_setdetachstate(pthread_attr_t *a, int s)
{
	if ((unsigned)s > 1) return EINVAL;
	a->__detach = s;
	return 0;
}

int pthread_attr_getscope(const pthread_attr_t *restrict a, int *restrict s)
{
	*s = PTHREAD_SCOPE_SYSTEM;
	return 0;
}

int pthread_attr_setscope(pthread_attr_t *a, int s)
{
	if (s == PTHREAD_SCOPE_SYSTEM) return 0;
	return s == PTHREAD_SCOPE_PROCESS ? ENOTSUP : EINVAL;
}

int pthread_attr_getschedpolicy(const pthread_attr_t *restrict a, int *restrict p)
{
	*p = a->__sched_policy;
	return 0;
}

int pthread_attr_setschedpolicy(pthread_attr_t *a, int p)
{
	/* the policies sched_setscheduler can set for a new thread
	 * (SCHED_DEADLINE needs sched_setattr parameters) */
	switch (p) {
	case SCHED_OTHER: case SCHED_FIFO: case SCHED_RR: case SCHED_BATCH: case SCHED_IDLE:
		break;
	default:
		return EINVAL;
	}
	a->__sched_policy = p;
	return 0;
}

int pthread_attr_getschedparam(const pthread_attr_t *restrict a, struct sched_param *restrict p)
{
	memset(p, 0, sizeof *p);
	p->sched_priority = a->__sched_prio;
	return 0;
}

int pthread_attr_setschedparam(pthread_attr_t *restrict a, const struct sched_param *restrict p)
{
	a->__sched_prio = p->sched_priority;
	return 0;
}

int pthread_attr_getinheritsched(const pthread_attr_t *restrict a, int *restrict i)
{
	*i = a->__inherit;
	return 0;
}

int pthread_attr_setinheritsched(pthread_attr_t *a, int i)
{
	if ((unsigned)i > 1) return EINVAL;
	a->__inherit = i;
	return 0;
}

/*
 * The initial thread runs on the stack the kernel built for exec, which
 * also holds argv, the environment and the aux vector (__libc.auxv points
 * into it).  Its top is the end of the mapping that contains the aux
 * vector; it may grow down to RLIMIT_STACK below that top, though never
 * into the mapping beneath.  Both come from /proc/self/maps.  Without
 * /proc the top is derived from the exec file name string, which the
 * kernel copies to the very top of the stack.
 */
static void main_stack(pthread_attr_t *a)
{
	uintptr_t probe = (uintptr_t)__libc.auxv, top = 0, below = 0;
	uintptr_t page = __libc.page_size, lo = 0, hi = 0;
	char buf[1024];
	int fd = (int)__syscall(SYS_openat, AT_FDCWD, "/proc/self/maps", O_RDONLY | O_CLOEXEC);
	if (fd >= 0) {
		/* each line starts "lo-hi "; parsed as a stream, so lines may
		 * straddle reads.  state 0: lo, 1: hi, 2: rest of the line */
		int state = 0;
		long n;
		while (!top && (n = __syscall(SYS_read, fd, buf, sizeof buf)) > 0) {
			for (long i = 0; i < n && !top; i++) {
				int c = buf[i], d = c >= '0' && c <= '9' ? c - '0' :
					c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
				if (state == 0) {
					if (d >= 0) lo = lo << 4 | d;
					else state = 1;
				} else if (state == 1) {
					if (d >= 0) {
						hi = hi << 4 | d;
						continue;
					}
					if (lo <= probe && probe < hi) top = hi;
					else if (hi <= probe) below = hi;
					state = 2;
				}
				if (c == '\n') {
					state = 0;
					lo = hi = 0;
				}
			}
		}
		__syscall(SYS_close, fd);
	}
	if (!top) {
		uintptr_t end = probe;
		size_t *v = __libc.auxv;
		for (; v[0]; v += 2) {
			if (v[0] == AT_EXECFN && v[1]) {
				const char *f = (const char *)v[1];
				end = (uintptr_t)(f + strlen(f) + 1);
			}
		}
		if (end == probe) end = (uintptr_t)(v + 2);
		top = (end + page - 1) & -page;
		below = 0;
	}

	struct rlimit rl;
	uintptr_t size = top - below;
	if (!getrlimit(RLIMIT_STACK, &rl) && rl.rlim_cur != RLIM_INFINITY && rl.rlim_cur < size)
		size = rl.rlim_cur & -page;
	a->__stackaddr = (void *)(top - size);
	a->__stacksize = size;
}

int pthread_getattr_np(pthread_t th, pthread_attr_t *a)
{
	struct pthread *t = (struct pthread *)th;
	pthread_attr_init(a);
	a->__detach = t->detach_state == DT_DETACHED;
	a->__guardsize = t->guard_size;
	if (t->stack) {
		a->__stackaddr = (char *)t->stack - t->stack_size;
		a->__stacksize = t->stack_size;
	} else {
		main_stack(a);
	}
	return 0;
}
