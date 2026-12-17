/* lib-spfxd — perror: "prefix: message\n" written to stderr, in one piece
 * when it fits a local buffer and otherwise piecewise under the stream
 * lock, so neither part is ever truncated. */
#include <errno.h>
#include <string.h>
#include "stdio_impl.h"

void perror(const char *msg)
{
	FILE *f = &__stderr_FILE;
	const char *err = strerror(errno);
	char buf[512];
	size_t ml = msg && *msg ? strlen(msg) : 0, el = strlen(err);
	FLOCK(f);
	if (!f->mode) f->mode = -1;
	if (ml < sizeof buf - 3 && el < sizeof buf - 3 - ml) {
		size_t n = 0;
		if (ml) {
			memcpy(buf, msg, ml);
			n = ml;
			buf[n++] = ':';
			buf[n++] = ' ';
		}
		memcpy(buf + n, err, el);
		n += el;
		buf[n++] = '\n';
		__fwritex((unsigned char *)buf, n, f);
	} else {
		if (ml) {
			__fwritex((const unsigned char *)msg, ml, f);
			__fwritex((const unsigned char *)": ", 2, f);
		}
		__fwritex((const unsigned char *)err, el, f);
		__fwritex((const unsigned char *)"\n", 1, f);
	}
	FUNLOCK(f);
}
