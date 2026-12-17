/*
 * lib-spfxd — fnmatch: shell pattern matching (POSIX), with FNM_PATHNAME,
 * FNM_PERIOD, FNM_NOESCAPE, FNM_CASEFOLD and FNM_LEADING_DIR.
 *
 * '*' is matched with the classic backtracking scheme that remembers only
 * the most recent star, which is linear in practice and never recursive
 * (the last star can absorb whatever an earlier star would have).
 * Bracket expressions support ranges, negation with '!' or '^', the
 * character classes [:alpha:] etc., and single-character collating
 * symbols [.c.] and equivalence classes [=c=] (as in regcomp).
 *
 * Characters are bytes in the C locale and multibyte characters in a
 * UTF-8 locale, in both pattern and string; an undecodable byte is a
 * character of its own, matched by itself, '?', '*' and negated brackets.
 */
#include <fnmatch.h>
#include <ctype.h>
#include <string.h>
#include <wctype.h>
#include <wchar.h>
#include <stdlib.h>
#include "locale_impl.h"

#define BAD_BYTE 0x110000                /* + byte: an undecodable byte */

/* The character at s (s < e); *len receives its length in bytes. */
static int get(const char *s, const char *e, int *len)
{
	unsigned char c = (unsigned char)*s;
	*len = 1;
	if (c < 0x80 || !__locale_utf8()) return c;
	wchar_t wc;
	mbstate_t st;
	memset(&st, 0, sizeof st);
	size_t l = mbrtowc(&wc, s, (size_t)(e - s), &st);
	if (l == (size_t)-1 || l == (size_t)-2 || !l) return BAD_BYTE + c;
	*len = (int)l;
	return (int)wc;
}

static int lower(int c)
{
	return __locale_utf8() ? (int)towlower((wint_t)c) : tolower(c);
}

static int upper(int c)
{
	return __locale_utf8() ? (int)towupper((wint_t)c) : toupper(c);
}

/* One bracket member that can be a range endpoint, at *pp: an ordinary
 * (possibly escaped) character, [.c.] or [=c=].  Returns -1 if malformed. */
static int member(const char **pp, const char *pe, int flags)
{
	const char *p = *pp;
	int len, c;
	if (p[0] == '[' && pe - p > 1 && (p[1] == '.' || p[1] == '=')) {
		char kind = p[1];
		p += 2;
		if (p >= pe) return -1;
		c = get(p, pe, &len);
		p += len;
		if (pe - p < 2 || p[0] != kind || p[1] != ']') return -1;
		*pp = p + 2;
		return c;
	}
	if (*p == '\\' && !(flags & FNM_NOESCAPE) && ++p >= pe) return -1;
	c = get(p, pe, &len);
	*pp = p + len;
	return c;
}

static int in_range(int c, int lo, int hi, int flags)
{
	if (lo >= BAD_BYTE || hi >= BAD_BYTE) return c == lo && lo == hi;
	if (c >= lo && c <= hi) return 1;
	if (!(flags & FNM_CASEFOLD) || c >= BAD_BYTE) return 0;
	int l = lower(c), u = upper(c);
	return (l >= lo && l <= hi) || (u >= lo && u <= hi);
}

/* Match one bracket expression at p (after '[', before pe) against c.
 * Returns the pattern position after ']' through *end, or -1 if the
 * expression is malformed (then '[' is an ordinary character). */
static int bracket(const char *p, const char *pe, int c, int flags, const char **end)
{
	int neg = 0, match = 0;
	if (p < pe && (*p == '!' || *p == '^')) {
		neg = 1;
		p++;
	}
	const char *first = p;
	for (;;) {
		if (p >= pe) return -1;
		if (*p == ']' && p != first) break;
		if (p[0] == '[' && pe - p > 1 && p[1] == ':') {
			const char *close = p + 2;
			while (pe - close > 1 && (close[0] != ':' || close[1] != ']')) close++;
			if (pe - close < 2) return -1;
			char cls[16];
			size_t l = (size_t)(close - p - 2);
			if (l >= sizeof cls) return -1;
			memcpy(cls, p + 2, l);
			cls[l] = 0;
			wctype_t t = wctype(cls);
			if (!t) return -1;
			if (c < BAD_BYTE) {
				if (iswctype((wint_t)c, t)) match = 1;
				if ((flags & FNM_CASEFOLD) && (!strcmp(cls, "upper") || !strcmp(cls, "lower")) &&
				    (iswupper((wint_t)c) || iswlower((wint_t)c)))
					match = 1;
			}
			p = close + 2;
			continue;
		}
		int lo = member(&p, pe, flags);
		if (lo < 0) return -1;
		int hi = lo;
		if (pe - p > 1 && p[0] == '-' && p[1] != ']') {
			p++;
			hi = member(&p, pe, flags);
			if (hi < 0) return -1;
		}
		if (in_range(c, lo, hi, flags)) match = 1;
	}
	*end = p + 1;
	return match != neg;
}

/* Match the pattern [p, pe) against the string [s, se). */
static int match_seg(const char *p, const char *pe, const char *s, const char *se, int flags)
{
	const char *star_p = 0, *star_s = 0;
	const char *s0 = s;
	int period = flags & FNM_PERIOD;
	for (;;) {
		if (p < pe && *p == '*') {
			/* a leading period must be matched explicitly */
			if (period && s == s0 && s < se && *s == '.') return 0;
			while (p < pe && *p == '*') p++;
			star_p = p;
			star_s = s;
			continue;
		}
		if (p == pe && s == se) return 1;
		if (p < pe && s < se) {
			int len, c = get(s, se, &len);
			const char *np = p + 1, *end;
			int ok, r;
			if (*p == '?') {
				ok = !(period && s == s0 && c == '.');
			} else if (*p == '[' && (r = bracket(p + 1, pe, c, flags, &end)) >= 0) {
				ok = r && !(period && s == s0 && c == '.');
				np = end;
			} else {
				const char *q = p;
				int pl;
				/* a pattern ending in an unescaped backslash is invalid
				 * and matches nothing */
				if (*q == '\\' && !(flags & FNM_NOESCAPE) && ++q == pe) return 0;
				int pc = get(q, pe, &pl);
				np = q + pl;
				ok = pc == c || ((flags & FNM_CASEFOLD) && pc < BAD_BYTE && c < BAD_BYTE &&
				                 lower(pc) == lower(c));
			}
			if (ok) {
				p = np;
				s += len;
				continue;
			}
		}
		if (star_p && star_s < se) {
			int len;
			get(star_s, se, &len);   /* the star absorbs one more character */
			star_s += len;
			p = star_p;
			s = star_s;
			continue;
		}
		return 0;
	}
}

int fnmatch(const char *pat, const char *str, int flags)
{
	int esc = !(flags & FNM_NOESCAPE);
	if (!(flags & FNM_PATHNAME)) {
		const char *pe = pat + strlen(pat), *end = str + strlen(str);
		if (match_seg(pat, pe, str, end, flags)) return 0;
		if (flags & FNM_LEADING_DIR) {
			for (const char *q = str; *q; q++)
				if (*q == '/' && match_seg(pat, pe, str, q, flags)) return 0;
		}
		return FNM_NOMATCH;
	}
	/* FNM_PATHNAME: match component by component; '/' only matches an
	 * explicit '/' in the pattern, which may be escaped ("\/") */
	const char *pend = pat + strlen(pat);
	for (;;) {
		const char *pe = pat, *next = 0, *end;
		while (pe < pend) {
			if (*pe == '/') {
				next = pe + 1;
				break;
			}
			if (*pe == '\\' && esc && pe + 1 < pend) {
				if (pe[1] == '/') {
					next = pe + 2;
					break;
				}
				pe += 2;
				continue;
			}
			if (*pe == '[' && bracket(pe + 1, pend, 0, flags, &end) >= 0) {
				/* a bracket expression is one element, even one
				 * containing '/' (which then cannot match) */
				pe = end;
				continue;
			}
			pe++;
		}
		const char *se = strchrnul(str, '/');
		if (!match_seg(pat, pe, str, se, flags)) return FNM_NOMATCH;
		if (!next) {
			if (!*se) return 0;
			return (flags & FNM_LEADING_DIR) ? 0 : FNM_NOMATCH;
		}
		if (!*se) return FNM_NOMATCH;
		pat = next;
		str = se + 1;
	}
}
