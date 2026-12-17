/* lib-spfxd — pthread_kill and scheduling/affinity/naming helpers. */
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>
#include <stdio.h>
#include "pthread_impl.h"

int pthread_kill(pthread_t th, int sig)
{
	struct pthread *t = (struct pthread *)th;
	sigset_t set;
	int r;
	/* Holding the list lock keeps an exiting thread's tid from being
	 * reused while we signal it. */
	__block_app_sigs(&set);
	__tl_lock();
	r = t->tid ? (int)-__syscall(SYS_tkill, t->tid, sig) : (sig < 0 || sig >= _NSIG ? EINVAL : 0);
	__tl_unlock();
	__restore_sigs(&set);
	return r;
}

/* The scheduling and affinity calls below take the thread by its kernel
 * tid.  The kernel zeroes that tid when the thread terminates, and to the
 * sched_* system calls tid 0 means the caller: a terminated thread that
 * has not been joined must give ESRCH, not act on the calling thread.
 * As in pthread_kill, the list lock keeps the tid from being reused while
 * it is in use. */
static int target_lock(struct pthread *t, sigset_t *set)
{
	__block_app_sigs(set);
	__tl_lock();
	int tid = t->tid;
	if (!tid) {
		__tl_unlock();
		__restore_sigs(set);
	}
	return tid;
}

static void target_unlock(sigset_t *set)
{
	__tl_unlock();
	__restore_sigs(set);
}

int pthread_getschedparam(pthread_t th, int *restrict policy, struct sched_param *restrict param)
{
	sigset_t set;
	int tid = target_lock((struct pthread *)th, &set);
	if (!tid) return ESRCH;
	long r = __syscall(SYS_sched_getparam, tid, param);
	if (!r) {
		r = __syscall(SYS_sched_getscheduler, tid);
		if (r >= 0) {
			*policy = (int)r;
			r = 0;
		}
	}
	target_unlock(&set);
	return (int)-r;
}

int pthread_setschedparam(pthread_t th, int policy, const struct sched_param *param)
{
	struct pthread *t = (struct pthread *)th;
	sigset_t set;
	int tid = target_lock(t, &set);
	if (!tid) return ESRCH;
	int r = (int)-__syscall(SYS_sched_setscheduler, tid, policy, param);
	/* a thread holding priority-ceiling mutexes keeps its boost */
	if (!r) __pthread_pp_rebase(t, policy, param->sched_priority);
	target_unlock(&set);
	return r;
}

int pthread_setschedprio(pthread_t th, int prio)
{
	struct sched_param p;
	memset(&p, 0, sizeof p);
	p.sched_priority = prio;
	struct pthread *t = (struct pthread *)th;
	sigset_t set;
	int tid = target_lock(t, &set);
	if (!tid) return ESRCH;
	int r = (int)-__syscall(SYS_sched_setparam, tid, &p);
	if (!r) {
		long policy = __syscall(SYS_sched_getscheduler, tid);
		if (policy >= 0) __pthread_pp_rebase(t, (int)policy, prio);
	}
	target_unlock(&set);
	return r;
}

int pthread_getcpuclockid(pthread_t th, clockid_t *clk)
{
	/* the clock names the tid, which is meaningless once it is gone */
	int tid = ((struct pthread *)th)->tid;
	if (!tid) return ESRCH;
	/* Linux encoding of a per-thread CPU clock: (~tid << 3) | 6 */
	*clk = (clockid_t)((~(unsigned)tid << 3) | 6);
	return 0;
}

int pthread_setaffinity_np(pthread_t th, size_t size, const cpu_set_t *cpus)
{
	sigset_t set;
	int tid = target_lock((struct pthread *)th, &set);
	if (!tid) return ESRCH;
	int r = (int)-__syscall(SYS_sched_setaffinity, tid, size, cpus);
	target_unlock(&set);
	return r;
}

int pthread_getaffinity_np(pthread_t th, size_t size, cpu_set_t *cpus)
{
	sigset_t set;
	int tid = target_lock((struct pthread *)th, &set);
	if (!tid) return ESRCH;
	long r = __syscall(SYS_sched_getaffinity, tid, size, cpus);
	target_unlock(&set);
	if (r < 0) return (int)-r;
	if ((size_t)r < size) memset((char *)cpus + r, 0, size - (size_t)r);
	return 0;
}

static int comm_path(pthread_t th, char *buf, size_t n)
{
	return snprintf(buf, n, "/proc/self/task/%d/comm", ((struct pthread *)th)->tid);
}

int pthread_setname_np(pthread_t th, const char *name)
{
	size_t len = strnlen(name, 16);
	if (len > 15) return ERANGE;
	if ((struct pthread *)th == __self())
		return (int)-__syscall(SYS_prctl, 15 /* PR_SET_NAME */, name, 0, 0, 0);
	char path[48];
	comm_path(th, path, sizeof path);
	int fd = (int)__syscall(SYS_openat, AT_FDCWD, path, O_WRONLY | O_CLOEXEC);
	if (fd < 0) return -fd;
	long r = __syscall(SYS_write, fd, name, len);
	__syscall(SYS_close, fd);
	return r < 0 ? (int)-r : 0;
}

int pthread_getname_np(pthread_t th, char *name, size_t len)
{
	if (len < 16) return ERANGE;
	if ((struct pthread *)th == __self())
		return (int)-__syscall(SYS_prctl, 16 /* PR_GET_NAME */, name, 0, 0, 0);
	char path[48];
	comm_path(th, path, sizeof path);
	int fd = (int)__syscall(SYS_openat, AT_FDCWD, path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) return -fd;
	long r = __syscall(SYS_read, fd, name, len - 1);
	__syscall(SYS_close, fd);
	if (r < 0) return (int)-r;
	if (r > 0 && name[r - 1] == '\n') r--;
	name[r] = 0;
	return 0;
}

int pthread_getconcurrency(void) { return 0; }
int pthread_setconcurrency(int n) { return n < 0 ? EINVAL : 0; }
int pthread_yield(void) { return (int)-__syscall(SYS_sched_yield); }
