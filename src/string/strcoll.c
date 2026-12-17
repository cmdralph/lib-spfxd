/*
 * lib-spfxd — collation: strcoll, strxfrm, wcscoll, wcsxfrm and their _l
 * forms.
 *
 * In the C and POSIX locales (and C.UTF-8) the collation order is the
 * byte order of strcmp, which for UTF-8 text is code point order; strxfrm
 * then copies its argument.  In the named locales the order is the
 * Unicode Collation Algorithm with the CLDR root order and the language's
 * CLDR tailoring (src/locale/collate.c): three levels (base letters,
 * accents, case) and, as the last tie-break, the NFD code points, so the
 * order is total and only canonically equivalent strings compare equal.
 *
 * Strings are taken to be UTF-8 in the named locales (the only codeset
 * they support).  A byte that does not begin a valid UTF-8 sequence
 * collates as the lone surrogate U+DC00+byte, which sorts with the
 * unassigned code points after all assigned ones; a wchar_t outside
 * 0..0x10FFFF collates as U+FFFD.
 */
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "locale_impl.h"
#include "coll.h"

#define LOCAL 128

struct cps {
	uint32_t *v;
	size_t n;
	uint32_t local[LOCAL];
};

static int cps_alloc(struct cps *c, size_t max)
{
	c->n = 0;
	c->v = c->local;
	if (max > LOCAL) {
		if (max > SIZE_MAX / sizeof *c->v || !(c->v = malloc(max * sizeof *c->v))) {
			c->v = c->local;
			errno = ENOMEM;
			return -1;
		}
	}
	return 0;
}

static void cps_free(struct cps *c)
{
	if (c->v != c->local) free(c->v);
}

/* UTF-8 decoding with the invalid-byte rule described above. */
static int from_mb(struct cps *c, const char *str)
{
	const unsigned char *s = (const unsigned char *)str;
	if (cps_alloc(c, strlen(str))) return -1;
	while (*s) {
		uint32_t u = *s, min;
		unsigned len;
		if (u < 0x80) { c->v[c->n++] = u; s++; continue; }
		if (u >= 0xc2 && u <= 0xdf) { len = 2; u &= 0x1f; min = 0x80; }
		else if (u >= 0xe0 && u <= 0xef) { len = 3; u &= 0x0f; min = 0x800; }
		else if (u >= 0xf0 && u <= 0xf4) { len = 4; u &= 0x07; min = 0x10000; }
		else goto bad;
		for (unsigned k = 1; k < len; k++) {
			if ((s[k] & 0xc0) != 0x80) goto bad;
			u = u << 6 | (s[k] & 0x3f);
		}
		if (u < min || u > 0x10ffff || (u >= 0xd800 && u <= 0xdfff)) goto bad;
		c->v[c->n++] = u;
		s += len;
		continue;
	bad:
		c->v[c->n++] = 0xdc00 + *s++;
	}
	return 0;
}

static int from_wcs(struct cps *c, const wchar_t *s)
{
	if (cps_alloc(c, wcslen(s))) return -1;
	for (; *s; s++) {
		uint32_t u = (uint32_t)*s;
		c->v[c->n++] = u > 0x10ffff ? 0xfffd : u;
	}
	return 0;
}

/* ------------------------------------------------------------ strcoll */

int strcoll_l(const char *l, const char *r, locale_t loc)
{
	const struct __spfxd_locale *L = __locale_arg(loc);
	if (!L->collate) return strcmp(l, r);
	struct cps a, b;
	if (from_mb(&a, l)) return strcmp(l, r);
	if (from_mb(&b, r)) {
		cps_free(&a);
		return strcmp(l, r);
	}
	int res = __coll_compare(L->coll, a.v, a.n, b.v, b.n);
	cps_free(&a);
	cps_free(&b);
	return res;
}

int strcoll(const char *l, const char *r)
{
	return strcoll_l(l, r, 0);
}

/* ------------------------------------------------------------ strxfrm */

size_t strxfrm_l(char *restrict d, const char *restrict s, size_t n, locale_t loc)
{
	const struct __spfxd_locale *L = __locale_arg(loc);
	if (L->collate) {
		struct cps c;
		if (from_mb(&c, s)) return (size_t)-1;
		size_t len = __coll_key(L->coll, c.v, c.n, (unsigned char *)d, n);
		cps_free(&c);
		return len;
	}
	size_t len = strlen(s);
	if (len < n) memcpy(d, s, len + 1);
	return len;
}

size_t strxfrm(char *restrict d, const char *restrict s, size_t n)
{
	return strxfrm_l(d, s, n, 0);
}

/* ------------------------------------------------------------ wcscoll */

int wcscoll_l(const wchar_t *l, const wchar_t *r, locale_t loc)
{
	const struct __spfxd_locale *L = __locale_arg(loc);
	if (!L->collate) return wcscmp(l, r);
	struct cps a, b;
	if (from_wcs(&a, l)) return wcscmp(l, r);
	if (from_wcs(&b, r)) {
		cps_free(&a);
		return wcscmp(l, r);
	}
	int res = __coll_compare(L->coll, a.v, a.n, b.v, b.n);
	cps_free(&a);
	cps_free(&b);
	return res;
}

int wcscoll(const wchar_t *l, const wchar_t *r)
{
	return wcscoll_l(l, r, 0);
}

/* ------------------------------------------------------------ wcsxfrm */

/* The wide key is the byte key with one byte per wchar_t (all bytes are
 * non-zero, so wcscmp order equals strcmp order of the byte key).  The
 * byte key is built in the last quarter of d and widened in place from
 * the front: d[i] occupies bytes 4i..4i+3, which lie before key byte
 * 3n+i for every i < n, so no key byte is overwritten before it is read. */
size_t wcsxfrm_l(wchar_t *restrict d, const wchar_t *restrict s, size_t n, locale_t loc)
{
	const struct __spfxd_locale *L = __locale_arg(loc);
	if (L->collate) {
		struct cps c;
		if (from_wcs(&c, s)) return (size_t)-1;
		unsigned char *key = n ? (unsigned char *)d + 3 * n * sizeof(wchar_t) / 4 : 0;
		size_t len = __coll_key(L->coll, c.v, c.n, key, n);
		cps_free(&c);
		if (len != (size_t)-1 && n) {
			size_t m = len < n ? len + 1 : n;
			for (size_t i = 0; i < m; i++) d[i] = key[i];
		}
		return len;
	}
	size_t len = wcslen(s);
	if (len < n) wmemcpy(d, s, len + 1);
	return len;
}

size_t wcsxfrm(wchar_t *restrict d, const wchar_t *restrict s, size_t n)
{
	return wcsxfrm_l(d, s, n, 0);
}
