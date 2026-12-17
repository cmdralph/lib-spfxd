/*
 * lib-spfxd — strptime (POSIX, plus %s %z %F %T %R %D %e %k %l %C %G/%g/%V
 * parsed-and-ignored) and getdate (XSI).
 *
 * Day, month and AM/PM names are those of LC_TIME (the format-context and
 * stand-alone month names, full or abbreviated), compared case-insensitively
 * by Unicode character; as in glibc, the C locale's English names are also
 * accepted.  Where several names match, the longest wins.  %c %x %X %r use
 * the LC_TIME formats.  A white-space character in the format — including
 * the no-break spaces some locales put in their formats (U+00A0, U+202F) —
 * matches any amount of white space in the input, these included.
 */
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <wctype.h>
#include "time_impl.h"
#include "locale_impl.h"

/* Length of a white-space character at s: ASCII space, or a UTF-8
 * encoded U+00A0, U+2000..U+200A, U+202F, U+205F, U+3000; else 0. */
static size_t space_len(const char *str)
{
	const unsigned char *s = (const unsigned char *)str;
	if (isspace(s[0])) return 1;
	if (s[0] == 0xc2 && s[1] == 0xa0) return 2;
	if (s[0] == 0xe2 && s[1] == 0x80 && (s[2] <= 0x8a || s[2] == 0xaf)) return 3;
	if (s[0] == 0xe2 && s[1] == 0x81 && s[2] == 0x9f) return 3;
	if (s[0] == 0xe3 && s[1] == 0x80 && s[2] == 0x80) return 3;
	return 0;
}

static const char *skip_space(const char *s)
{
	size_t n;
	while ((n = space_len(s))) s += n;
	return s;
}

static const char *num(const char *s, int min, int max, int maxdig, int *out)
{
	int v = 0, n = 0, neg = 0;
	s = skip_space(s);
	if (min < 0 && (*s == '-' || *s == '+')) neg = *s++ == '-';
	for (; n < maxdig && *s - '0' < 10u; n++, s++) v = v * 10 + (*s - '0');
	if (!n) return 0;
	if (neg) v = -v;
	if (v < min || v > max) return 0;
	*out = v;
	return s;
}

static size_t u8_dec(const unsigned char *s, long *cp)
{
	unsigned c = s[0], n = c < 0x80 ? 1 : c >= 0xc2 && c < 0xe0 ? 2 : c >= 0xe0 && c < 0xf0 ? 3 :
		c >= 0xf0 && c < 0xf5 ? 4 : 0;
	if (!n) goto bad;
	unsigned long u = n == 1 ? c : c & (0x7f >> n);
	for (unsigned k = 1; k < n; k++) {
		if ((s[k] & 0xc0) != 0x80) goto bad;
		u = u << 6 | (s[k] & 0x3f);
	}
	*cp = (long)u;
	return n;
bad:
	*cp = -(long)c - 1;
	return 1;
}

/* If the input at s begins with name (ignoring case), the number of
 * input bytes it spans; else 0. */
static size_t match(const char *s, const char *name, locale_t loc)
{
	const unsigned char *a = (const unsigned char *)s, *b = (const unsigned char *)name;
	if (!*b) return 0;
	while (*b) {
		long x, y;
		if (!*a) return 0;
		size_t na = u8_dec(a, &x), nb = u8_dec(b, &y);
		if (x != y && (x < 0 || y < 0 ||
		    towlower_l((wint_t)x, loc) != towlower_l((wint_t)y, loc)))
			return 0;
		a += na;
		b += nb;
	}
	return (size_t)(a - (const unsigned char *)s);
}

/* The longest match among the name lists; its index modulo count. */
static const char *names(const char *s, const char *const *const *lists, int nlists, int count,
	int *out, locale_t loc)
{
	size_t best = 0;
	for (int k = 0; k < nlists; k++) {
		for (int i = 0; i < count; i++) {
			size_t n = match(s, lists[k][i], loc);
			if (n > best) {
				best = n;
				*out = i;
			}
		}
	}
	return best ? s + best : 0;
}

static char *parse(const char *s, const char *f, struct tm *tm, const struct __spfxd_locale *L)
{
	const struct __spfxd_lc_time *T = L->time, *C = &__c_time;
	locale_t loc = (locale_t)L;
	int v, century = -1, have_yy = 0, yy = 0, pm = -1;
	size_t sp;
	for (; *f; f++) {
		if ((sp = space_len(f))) {
			f += sp - 1;
			s = skip_space(s);
			continue;
		}
		if (*f != '%') {
			if (*s++ != *f) return 0;
			continue;
		}
		f++;
		if (*f == 'E' || *f == 'O') f++;
		switch (*f) {
		case 'a': case 'A': {
			const char *const *l[] = { T->day, T->abday, C->day, C->abday };
			if (!(s = names(s, l, 4, 7, &tm->tm_wday, loc))) return 0;
			break;
		}
		case 'b': case 'B': case 'h': {
			const char *const *l[] = { T->mon, T->abmon, T->altmon, T->abaltmon, C->mon, C->abmon };
			if (!(s = names(s, l, 6, 12, &tm->tm_mon, loc))) return 0;
			break;
		}
		case 'c':
			if (!(s = parse(s, T->d_t_fmt, tm, L))) return 0;
			break;
		case 'C':
			if (!(s = num(s, 0, 99, 2, &century))) return 0;
			break;
		case 'd': case 'e':
			if (!(s = num(s, 1, 31, 2, &tm->tm_mday))) return 0;
			break;
		case 'D':
			if (!(s = parse(s, "%m/%d/%y", tm, L))) return 0;
			break;
		case 'x':
			if (!(s = parse(s, T->d_fmt, tm, L))) return 0;
			break;
		case 'F':
			if (!(s = parse(s, "%Y-%m-%d", tm, L))) return 0;
			break;
		case 'H': case 'k':
			if (!(s = num(s, 0, 23, 2, &tm->tm_hour))) return 0;
			break;
		case 'I': case 'l':
			if (!(s = num(s, 1, 12, 2, &tm->tm_hour))) return 0;
			if (pm >= 0) tm->tm_hour = tm->tm_hour % 12 + 12 * pm;
			break;
		case 'j':
			if (!(s = num(s, 1, 366, 3, &v))) return 0;
			tm->tm_yday = v - 1;
			break;
		case 'm':
			if (!(s = num(s, 1, 12, 2, &v))) return 0;
			tm->tm_mon = v - 1;
			break;
		case 'M':
			if (!(s = num(s, 0, 59, 2, &tm->tm_min))) return 0;
			break;
		case 'n': case 't':
			s = skip_space(s);
			break;
		case 'p': case 'P': {
			const char *const *l[] = { T->am_pm, C->am_pm };
			s = skip_space(s);
			if (!(s = names(s, l, 2, 2, &v, loc))) return 0;
			pm = v;
			if (tm->tm_hour >= 0 && tm->tm_hour <= 12) tm->tm_hour = tm->tm_hour % 12 + 12 * pm;
			break;
		}
		case 'r':
			if (!(s = parse(s, *T->t_fmt_ampm ? T->t_fmt_ampm : T->t_fmt, tm, L))) return 0;
			break;
		case 'R':
			if (!(s = parse(s, "%H:%M", tm, L))) return 0;
			break;
		case 's': {
			char *end;
			errno = 0;
			long long t = strtoll(s, &end, 10);
			if (end == s || errno) return 0;
			time_t tt = (time_t)t;
			if (!localtime_r(&tt, tm)) return 0;
			s = end;
			break;
		}
		case 'S':
			if (!(s = num(s, 0, 61, 2, &tm->tm_sec))) return 0;
			break;
		case 'T':
			if (!(s = parse(s, "%H:%M:%S", tm, L))) return 0;
			break;
		case 'X':
			if (!(s = parse(s, T->t_fmt, tm, L))) return 0;
			break;
		case 'u':
			if (!(s = num(s, 1, 7, 1, &v))) return 0;
			tm->tm_wday = v % 7;
			break;
		case 'w':
			if (!(s = num(s, 0, 6, 1, &tm->tm_wday))) return 0;
			break;
		case 'U': case 'W': case 'V':
			if (!(s = num(s, 0, 53, 2, &v))) return 0;
			break;
		case 'g':
			if (!(s = num(s, 0, 99, 2, &v))) return 0;
			break;
		case 'G':
			if (!(s = num(s, INT_MIN + 1900, INT_MAX, 9, &v))) return 0;
			break;
		case 'y':
			if (!(s = num(s, 0, 99, 2, &yy))) return 0;
			have_yy = 1;
			break;
		case 'Y':
			if (!(s = num(s, INT_MIN + 1900, INT_MAX, 9, &v))) return 0;
			tm->tm_year = v - 1900;
			have_yy = 0;
			break;
		case 'z': {
			int sign, hh, mm = 0;
			s = skip_space(s);
			if (*s == 'Z') { s++; tm->tm_gmtoff = 0; break; }
			if (*s != '+' && *s != '-') return 0;
			sign = *s++ == '-' ? -1 : 1;
			if (!(s = num(s, 0, 99, 2, &hh))) return 0;
			if (*s == ':') s++;
			if (*s - '0' < 10u && !(s = num(s, 0, 59, 2, &mm))) return 0;
			tm->tm_gmtoff = sign * (hh * 3600L + mm * 60L);
			break;
		}
		case 'Z':
			while (isalpha((unsigned char)*s)) s++;
			break;
		case '%':
			s = skip_space(s);
			if (*s++ != '%') return 0;
			break;
		default:
			return 0;
		}
	}
	if (have_yy) {
		if (century >= 0) tm->tm_year = century * 100 + yy - 1900;
		else tm->tm_year = yy < 69 ? yy + 100 : yy;
	} else if (century >= 0) {
		tm->tm_year = century * 100 - 1900 + (tm->tm_year + 1900) % 100;
	}
	return (char *)s;
}

char *strptime(const char *restrict s, const char *restrict f, struct tm *restrict tm)
{
	return parse(s, f, tm, __current_locale());
}

int getdate_err;

/*
 * getdate: try each template from the file named by DATEMSK.  Fields the
 * template does not set start out as UNSET and are then filled in by the
 * XSI rules, relative to the current local time: a weekday alone is the
 * first such day from today on, a month alone the first such month from
 * the current one (on its first day), no time of day means the current
 * one, a time without a date is the first such hour from now on, and
 * any other missing date field (the month and day after a year alone) is
 * the current one.
 */
#define UNSET INT_MIN
struct tm *getdate(const char *s)
{
	static struct tm tm;
	const char *path = getenv("DATEMSK");
	if (!path || !*path) {
		getdate_err = 1;
		return 0;
	}
	FILE *f = fopen(path, "re");
	if (!f) {
		getdate_err = 2;
		return 0;
	}
	time_t now = time(0);
	struct tm cur;
	if (!localtime_r(&now, &cur)) {
		fclose(f);
		getdate_err = 8;
		return 0;
	}
	char line[256];
	struct tm *res = 0;
	getdate_err = 7;
	while (fgets(line, sizeof line, f)) {
		size_t l = strlen(line);
		if (l && line[l - 1] == '\n') line[--l] = 0;
		memset(&tm, 0, sizeof tm);
		tm.tm_year = tm.tm_mon = tm.tm_mday = tm.tm_wday = UNSET;
		tm.tm_hour = tm.tm_min = tm.tm_sec = UNSET;
		const char *end = strptime(s, line, &tm);
		if (!end) continue;
		while (isspace((unsigned char)*end)) end++;
		if (*end) continue;

		int have_y = tm.tm_year != UNSET, have_m = tm.tm_mon != UNSET;
		int have_d = tm.tm_mday != UNSET, have_wd = tm.tm_wday != UNSET;
		int have_date = have_y || have_m || have_d;
		int have_time = tm.tm_hour != UNSET || tm.tm_min != UNSET || tm.tm_sec != UNSET;
		if (!have_time) {
			tm.tm_hour = cur.tm_hour;
			tm.tm_min = cur.tm_min;
			tm.tm_sec = cur.tm_sec;
		} else {
			if (tm.tm_hour == UNSET) tm.tm_hour = 0;
			if (tm.tm_min == UNSET) tm.tm_min = 0;
			if (tm.tm_sec == UNSET) tm.tm_sec = 0;
		}
		if (!have_y) tm.tm_year = cur.tm_year;
		if (have_m) {
			/* a month without a year: from the current month on */
			if (!have_y && tm.tm_mon < cur.tm_mon) tm.tm_year++;
			if (!have_d) tm.tm_mday = 1;
		} else {
			/* no month, with or without a year: the current one */
			tm.tm_mon = cur.tm_mon;
			if (!have_d) tm.tm_mday = cur.tm_mday;
		}
		if (!have_date && have_wd) {
			/* a weekday alone: the first such day from today on */
			tm.tm_mday += (tm.tm_wday - cur.tm_wday + 7) % 7;
		} else if (!have_date && have_time && tm.tm_hour < cur.tm_hour) {
			/* a time alone: the first such hour from now on */
			tm.tm_mday++;
		}
		tm.tm_isdst = -1;
		if (mktime(&tm) == -1) {
			getdate_err = 8;
			continue;
		}
		res = &tm;
		break;
	}
	if (ferror(f)) getdate_err = 5;
	fclose(f);
	return res;
}
