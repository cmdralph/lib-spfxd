/* lib-spfxd — fflush; fflush(NULL) flushes every output stream and, as
 * POSIX requires, gives back the read-ahead of seekable input streams. */
#include <errno.h>
#include "stdio_impl.h"

/* One stream of fflush(NULL).  Input that cannot be given back (a pipe or
 * terminal) is kept; that is not an error, and errno is left alone. */
static int flush_one(FILE *g)
{
	int r = 0;
	FLOCK(g);
	if (g->wpos != g->wbase) {
		r = __fflush_unlocked(g);
	} else if (g->rpos != g->rend) {
		int e = errno;
		__fflush_unlocked(g);
		errno = e;
	}
	FUNLOCK(g);
	return r;
}

static int flush_all(void)
{
	int r = 0;
	r |= flush_one(&__stdin_FILE);
	r |= flush_one(&__stdout_FILE);
	r |= flush_one(&__stderr_FILE);
	FILE **head = __ofl_lock();
	for (FILE *g = *head; g; g = g->next) r |= flush_one(g);
	__ofl_unlock();
	return r;
}

int fflush(FILE *f)
{
	int r = 0;
	if (f) {
		FLOCK(f);
		r = __fflush_unlocked(f);
		FUNLOCK(f);
		return r;
	}
	return flush_all();
}

int fflush_unlocked(FILE *f)
{
	return f ? __fflush_unlocked(f) : fflush(0);
}
