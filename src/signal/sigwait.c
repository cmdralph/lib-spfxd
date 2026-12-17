/* lib-spfxd — sigwait / sigwaitinfo / sigtimedwait. */
#include <errno.h>
#include <signal.h>
#include "pthread_impl.h"

int sigtimedwait(const sigset_t *restrict mask, siginfo_t *restrict si,
	const struct timespec *restrict timeout)
{
	sigset_t m;
	m.__bits[0] = mask->__bits[0];
	__sig_strip_internal(&m);
	/* No retry on EINTR: the timeout is relative and the kernel does not
	 * update it, so retrying would restart the full interval after every
	 * caught signal.  EINTR goes to the caller, as POSIX allows. */
	return (int)__syscall_ret((unsigned long)__syscall_cp(SYS_rt_sigtimedwait, &m, si, timeout, 8));
}

int sigwaitinfo(const sigset_t *restrict mask, siginfo_t *restrict si)
{
	return sigtimedwait(mask, si, 0);
}

int sigwait(const sigset_t *restrict mask, int *restrict sig)
{
	siginfo_t si;
	int r;
	/* sigwait has no EINTR: wait again (there is no timeout to keep) */
	while ((r = sigtimedwait(mask, &si, 0)) < 0 && errno == EINTR);
	if (r < 0) return errno;
	*sig = si.si_signo;
	return 0;
}
