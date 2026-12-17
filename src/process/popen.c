/* lib-spfxd — popen / pclose. */
#include <errno.h>
#include <fcntl.h>
#include <paths.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include "stdio_impl.h"
#include "lock.h"

/* Streams the child must not inherit (POSIX: every stream of an earlier
 * popen still open in the parent is closed in a new popen child).  The
 * table grows as needed: a stream left out of it would leak its pipe into
 * every later child and could keep pclose waiting for an EOF forever. */
static volatile int popen_lock;
static FILE **popen_list;
static size_t popen_n, popen_cap;

FILE *popen(const char *cmd, const char *mode)
{
	int p[2], op;
	posix_spawn_file_actions_t fa;
	FILE *f;
	pid_t pid;

	if (*mode == 'r') op = 0;
	else if (*mode == 'w') op = 1;
	else {
		errno = EINVAL;
		return 0;
	}
	if (pipe2(p, O_CLOEXEC)) return 0;
	f = fdopen(p[op], mode);
	if (!f) {
		close(p[0]);
		close(p[1]);
		return 0;
	}

	int e = posix_spawn_file_actions_init(&fa);
	__lock_always(&popen_lock);
	/* make room first, so the stream is always recorded once its child
	 * exists */
	if (!e && popen_n == popen_cap) {
		size_t cap = popen_cap ? 2 * popen_cap : 16;
		FILE **n = realloc(popen_list, cap * sizeof *n);
		if (n) {
			popen_list = n;
			popen_cap = cap;
		} else {
			e = ENOMEM;
		}
	}
	for (size_t i = 0; !e && i < popen_n; i++)
		e = posix_spawn_file_actions_addclose(&fa, popen_list[i]->fd);
	if (!e) e = posix_spawn_file_actions_adddup2(&fa, p[1 - op], 1 - op);
	if (!e) {
		char *argv[] = { (char *)"sh", (char *)"-c", (char *)cmd, 0 };
		e = posix_spawn(&pid, _PATH_BSHELL, &fa, 0, argv, __environ);
	}
	posix_spawn_file_actions_destroy(&fa);
	if (!e) {
		popen_list[popen_n++] = f;
		f->pipe_pid = pid;
	}
	__unlock_always(&popen_lock);
	close(p[1 - op]);
	if (e) {
		fclose(f);
		errno = e;
		return 0;
	}
	if (!strchr(mode, 'e')) fcntl(p[op], F_SETFD, 0);
	return f;
}

int pclose(FILE *f)
{
	int status;
	pid_t pid = f->pipe_pid;
	__lock_always(&popen_lock);
	for (size_t i = 0; i < popen_n; i++)
		if (popen_list[i] == f) {
			popen_list[i] = popen_list[--popen_n];
			break;
		}
	__unlock_always(&popen_lock);
	fclose(f);
	while (waitpid(pid, &status, 0) < 0) {
		if (errno != EINTR) return -1;
	}
	return status;
}
