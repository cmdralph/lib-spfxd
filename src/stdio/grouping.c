/*
 * lib-spfxd — digit grouping (LC_NUMERIC/LC_MONETARY "grouping" strings).
 *
 * A grouping string lists group sizes from the radix character leftwards:
 * each byte is the size of the next group, a final NUL repeats the last
 * size indefinitely, and CHAR_MAX (or any value <= 0) ends grouping, so
 * the remaining digits form one group.  "\3" gives 1,234,567; "\3\2"
 * gives 12,34,567; "" gives no grouping at all.
 */
#include <limits.h>
#include <string.h>
#include <wchar.h>
#include "stdio_impl.h"

/* Is there a group boundary k digits from the right (k >= 1)? */
hidden int __group_boundary(const char *g, long k)
{
	long acc = 0;
	int last = 0;
	for (; *g; g++) {
		int c = *g;
		if (c <= 0 || c == CHAR_MAX) return 0;
		last = c;
		acc += c;
		if (k == acc) return 1;
		if (k < acc) return 0;
	}
	return last && (k - acc) % last == 0;
}

/* Number of separators among n integer digits. */
hidden long __group_count(const char *g, long n)
{
	long c = 0;
	if (!*g) return 0;
	for (long k = 1; k < n; k++) c += __group_boundary(g, k);
	return c;
}

/* Width of one thousands separator in the units the printf engines count:
 * bytes, or (FL_WIDE, the fwprintf family) characters, since a separator
 * such as U+202F or U+00A0 is several bytes but one wide character.  A
 * byte that does not start a valid character counts as one, as it does
 * when the output is decoded. */
hidden long __sep_width(const char *sep, unsigned fl)
{
	size_t n = strlen(sep);
	if (!(fl & FL_WIDE)) return (long)n;
	mbstate_t st;
	long c = 0;
	memset(&st, 0, sizeof st);
	while (n) {
		size_t k = mbrtowc(0, sep, n, &st);
		if (k == 0 || k > n) {
			k = 1;
			memset(&st, 0, sizeof st);
		}
		sep += k;
		n -= k;
		c++;
	}
	return c;
}
