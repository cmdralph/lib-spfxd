/*
 * lib-spfxd — wcstol family and wcstod family.  The longest prefix made
 * only of characters that can appear in a number is narrowed to ASCII and
 * parsed by the byte-string converters, then the end pointer is mapped
 * back.  Any non-ASCII wide character ends the number.
 */
#include <errno.h>
#include <stdlib.h>
#include <wchar.h>
#include <wctype.h>
#include <inttypes.h>
#include <string.h>
#include "stdio_impl.h"

#define NUMBUF 512

/*
 * Copy a candidate numeral into a buffer.  The leading white space (which
 * may include non-ASCII iswspace characters) becomes a single ' ' so that
 * offsets stay computable; the ASCII run after it is copied in full.  A
 * numeral can be arbitrarily long (leading zeros, long fractions), so the
 * buffer is `small` when the run fits and malloc'd otherwise; the caller
 * frees it when it is not `small`.  Returns 0 when memory runs out.  *ws
 * receives the number of white-space characters skipped.
 */
static char *narrow(const wchar_t *s, char *small, size_t *ws)
{
	size_t i = 0, len = 0, k = 0;
	while (iswspace((wint_t)s[i])) i++;
	while (s[i + len] > 0 && s[i + len] < 0x80) len++;
	char *buf = small;
	if (len + 2 > NUMBUF && !(buf = malloc(len + 2))) {
		errno = ENOMEM;
		return 0;
	}
	*ws = i;
	if (i) buf[k++] = ' ';
	for (size_t j = 0; j < len; j++) buf[k++] = (char)s[i + j];
	buf[k] = 0;
	return buf;
}

static wchar_t *map_end(const wchar_t *s, const char *buf, const char *end, size_t ws)
{
	if (end == buf) return (wchar_t *)s;
	size_t off = (size_t)(end - buf);
	return (wchar_t *)s + off + (ws ? ws - 1 : 0);
}

long long wcstoll(const wchar_t *restrict s, wchar_t **restrict end, int base)
{
	char small[NUMBUF], *buf, *e;
	size_t ws;
	if (!(buf = narrow(s, small, &ws))) {
		if (end) *end = (wchar_t *)s;
		return 0;
	}
	long long r = strtoll(buf, &e, base);
	if (end) *end = map_end(s, buf, e, ws);
	if (buf != small) free(buf);
	return r;
}

unsigned long long wcstoull(const wchar_t *restrict s, wchar_t **restrict end, int base)
{
	char small[NUMBUF], *buf, *e;
	size_t ws;
	if (!(buf = narrow(s, small, &ws))) {
		if (end) *end = (wchar_t *)s;
		return 0;
	}
	unsigned long long r = strtoull(buf, &e, base);
	if (end) *end = map_end(s, buf, e, ws);
	if (buf != small) free(buf);
	return r;
}

long wcstol(const wchar_t *restrict s, wchar_t **restrict end, int base)
{
	return (long)wcstoll(s, end, base);
}

unsigned long wcstoul(const wchar_t *restrict s, wchar_t **restrict end, int base)
{
	return (unsigned long)wcstoull(s, end, base);
}

intmax_t wcstoimax(const wchar_t *restrict s, wchar_t **restrict end, int base)
{
	return wcstoll(s, end, base);
}

uintmax_t wcstoumax(const wchar_t *restrict s, wchar_t **restrict end, int base)
{
	return wcstoull(s, end, base);
}

static long double wcsto_fp(const wchar_t *restrict s, wchar_t **restrict end, int prec)
{
	char small[NUMBUF], *buf, *e;
	size_t ws;
	if (!(buf = narrow(s, small, &ws))) {
		if (end) *end = (wchar_t *)s;
		return 0;
	}
	long double r = __strtold_internal(buf, &e, prec);
	if (end) *end = map_end(s, buf, e, ws);
	if (buf != small) free(buf);
	return r;
}

float wcstof(const wchar_t *restrict s, wchar_t **restrict end) { return (float)wcsto_fp(s, end, 0); }
double wcstod(const wchar_t *restrict s, wchar_t **restrict end) { return (double)wcsto_fp(s, end, 1); }
long double wcstold(const wchar_t *restrict s, wchar_t **restrict end) { return wcsto_fp(s, end, 2); }
