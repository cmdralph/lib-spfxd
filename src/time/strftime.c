/*
 * lib-spfxd — strftime / strftime_l / wcsftime.
 *
 * All POSIX conversions plus the common GNU ones (%k %l %P %s %+), the
 * POSIX flags '0' (zeros) and '+' (zeros, and a sign on a year wider than
 * four digits or a century wider than two; with a width, %F pads its year
 * as %Y with width x-6), and the GNU flags: '_' (pad with spaces), '-' (no
 * padding), '^' (upper case), '#' (upper case for names, lower case for %p
 * and %Z) and a field width.  '%+' not followed by a width or by C, F, G
 * or Y is the GNU date(1)-style conversion.  Names and the %c %x %X %r
 * formats come from LC_TIME.  The O modifier selects the stand-alone month
 * names for %OB and %Ob (POSIX.1-2024; %B is the form used inside a date,
 * which differs in e.g. Russian and Polish); otherwise the E and O
 * modifiers are accepted and ignored, as no supported locale has eras or
 * alternative digits.  Case conversion is by Unicode character
 * (towupper/towlower of the LC_CTYPE locale) on the UTF-8 text of the
 * locale's names.
 */
#include <limits.h>
#include <locale.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wchar.h>
#include <wctype.h>
#include "time_impl.h"
#include "locale_impl.h"

struct out {
	char *s;
	size_t n, len;
	int overflow;
};

static void put(struct out *o, const char *s, size_t l)
{
	if (o->overflow) return;
	if (o->len + l >= o->n) {
		o->overflow = 1;
		return;
	}
	memcpy(o->s + o->len, s, l);
	o->len += l;
}

static void put_padded(struct out *o, const char *s, size_t l, int width, char pad)
{
	for (long k = (long)width - (long)l; k > 0 && !o->overflow; k--) put(o, &pad, 1);
	put(o, s, l);
}

static int is_leap(long y)
{
	return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
}

/* ISO 8601 weeks start on Monday; week 1 contains the year's first
 * Thursday, so a year has 53 weeks iff Jan 1 is a Thursday, or a Wednesday
 * in a leap year. */
static int iso_weeks(long y, int jan1_wday)
{
	return (jan1_wday == 4 || (is_leap(y) && jan1_wday == 3)) ? 53 : 52;
}

static void iso_week(const struct tm *tm, long *year, int *week)
{
	long y = (long)tm->tm_year + 1900;
	int jan1 = ((tm->tm_wday - tm->tm_yday % 7) % 7 + 7) % 7;   /* Sunday = 0 */
	int wday = (tm->tm_wday + 6) % 7;                             /* Monday = 0 */
	int w = (tm->tm_yday - wday + 10) / 7;
	if (w < 1) {
		y--;
		int pjan1 = ((jan1 - (365 + is_leap(y)) % 7) % 7 + 7) % 7;
		w = iso_weeks(y, pjan1);
	} else if (w > iso_weeks(y, jan1)) {
		w = 1;
		y++;
	}
	*year = y;
	*week = w;
}

static size_t fmt_core(struct out *o, const char *f, const struct tm *tm,
	const struct __spfxd_locale *L);

/* Decode one UTF-8 character at s (l bytes left); invalid bytes decode
 * as themselves with length 1 and *cp = -1. */
static size_t u8_dec(const unsigned char *s, size_t l, long *cp)
{
	unsigned c = s[0], n = c < 0x80 ? 1 : c >= 0xc2 && c < 0xe0 ? 2 : c >= 0xe0 && c < 0xf0 ? 3 :
		c >= 0xf0 && c < 0xf5 ? 4 : 0;
	if (!n || n > l) goto bad;
	unsigned long u = n == 1 ? c : c & (0x7f >> n);
	for (unsigned k = 1; k < n; k++) {
		if ((s[k] & 0xc0) != 0x80) goto bad;
		u = u << 6 | (s[k] & 0x3f);
	}
	*cp = (long)u;
	return n;
bad:
	*cp = -1;
	return 1;
}

static size_t u8_enc(unsigned long u, char *out)
{
	if (u < 0x80) { out[0] = (char)u; return 1; }
	if (u < 0x800) { out[0] = (char)(0xc0 | u >> 6); out[1] = (char)(0x80 | (u & 0x3f)); return 2; }
	if (u < 0x10000) {
		out[0] = (char)(0xe0 | u >> 12);
		out[1] = (char)(0x80 | (u >> 6 & 0x3f));
		out[2] = (char)(0x80 | (u & 0x3f));
		return 3;
	}
	out[0] = (char)(0xf0 | u >> 18);
	out[1] = (char)(0x80 | (u >> 12 & 0x3f));
	out[2] = (char)(0x80 | (u >> 6 & 0x3f));
	out[3] = (char)(0x80 | (u & 0x3f));
	return 4;
}

enum { CASE_KEEP, CASE_UPPER, CASE_LOWER };

/* Case-convert l bytes of UTF-8 at in into out (room for 2*l bytes:
 * no simple case mapping more than doubles a character's length). */
static size_t case_xform(const char *in, size_t l, int mode, char *out, locale_t loc)
{
	size_t o = 0;
	if (mode == CASE_KEEP) {
		memcpy(out, in, l);
		return l;
	}
	for (size_t i = 0; i < l;) {
		long cp;
		size_t n = u8_dec((const unsigned char *)in + i, l - i, &cp);
		if (cp < 0) {
			out[o++] = in[i];
		} else {
			wint_t m = mode == CASE_UPPER ? towupper_l((wint_t)cp, loc) : towlower_l((wint_t)cp, loc);
			o += u8_enc(m, out + o);
		}
		i += n;
	}
	return o;
}

static size_t fmt_core(struct out *o, const char *f, const struct tm *tm,
	const struct __spfxd_locale *L)
{
	const struct __spfxd_lc_time *T = L->time;
	char buf[512], cbuf[1024];
	for (; *f; f++) {
		if (*f != '%') {
			put(o, f, 1);
			continue;
		}
		f++;
		char pad = 0;
		int upper = 0, swap = 0, plus = 0;
		for (;; f++) {
			if (*f == '_') pad = ' ';
			else if (*f == '-') pad = '-';
			else if (*f == '0') pad = '0';
			else if (*f == '^') upper = 1;
			else if (*f == '#') swap = 1;
			else if (*f == '+' && f[1] && (f[1] - '0' < 10u || strchr("CFGY", f[1]))) pad = '0', plus = 1;
			else break;
		}
		/* saturate: a width too large to fit must still overflow */
		int width = 0, alt = 0;
		for (; *f - '0' < 10u; f++) {
			int d = *f - '0';
			width = width > (INT_MAX - d) / 10 ? INT_MAX : width * 10 + d;
		}
		if (*f == 'E' || *f == 'O') alt = *f++;

		long num = 0;
		int ndig = 0;          /* >0: numeric conversion with this default width */
		int ywidth = 0;        /* '+' flag: digits beyond which a sign is shown */
		char npad = '0';
		const char *str = 0;
		size_t sl = 0;
		const char *sub = 0;   /* composite conversions */

		switch (*f) {
		case 'a':
			str = (unsigned)tm->tm_wday < 7 ? T->abday[tm->tm_wday] : "?";
			sl = strlen(str);
			break;
		case 'A':
			str = (unsigned)tm->tm_wday < 7 ? T->day[tm->tm_wday] : "?";
			sl = strlen(str);
			break;
		case 'b': case 'h':
			str = (unsigned)tm->tm_mon < 12 ?
				(alt == 'O' ? T->abaltmon : T->abmon)[tm->tm_mon] : "?";
			sl = strlen(str);
			break;
		case 'B':
			str = (unsigned)tm->tm_mon < 12 ?
				(alt == 'O' ? T->altmon : T->mon)[tm->tm_mon] : "?";
			sl = strlen(str);
			break;
		case 'c': sub = T->d_t_fmt; break;
		case 'C': {
			long y = (long)tm->tm_year + 1900;
			num = y >= 0 ? y / 100 : -((-y + 99) / 100);
			ndig = 2;
			ywidth = 2;
			break;
		}
		case 'd': num = tm->tm_mday; ndig = 2; break;
		case 'D': sub = "%m/%d/%y"; break;
		case 'e': num = tm->tm_mday; ndig = 2; npad = ' '; break;
		case 'F':
			if (width && pad == '0') {
				/* POSIX: the year as by %Y with the same flag and a
				 * width of x-6 (x at least 6) */
				char yf[24], *q = yf + 12;
				memcpy(q, "Y-%m-%d", 8);
				for (int yw = width > 6 ? width - 6 : 0; yw; yw /= 10) *--q = (char)('0' + yw % 10);
				*--q = plus ? '+' : '0';
				*--q = '%';
				fmt_core(o, q, tm, L);
				continue;
			}
			sub = "%Y-%m-%d";
			break;
		case 'G': case 'g': case 'V': {
			long y;
			int w;
			iso_week(tm, &y, &w);
			if (*f == 'V') { num = w; ndig = 2; }
			else if (*f == 'g') { num = ((y % 100) + 100) % 100; ndig = 2; }
			else { num = y; ndig = 1; ywidth = 4; }
			break;
		}
		case 'H': num = tm->tm_hour; ndig = 2; break;
		case 'I': num = tm->tm_hour % 12 ? tm->tm_hour % 12 : 12; ndig = 2; break;
		case 'j': num = tm->tm_yday + 1; ndig = 3; break;
		case 'k': num = tm->tm_hour; ndig = 2; npad = ' '; break;
		case 'l': num = tm->tm_hour % 12 ? tm->tm_hour % 12 : 12; ndig = 2; npad = ' '; break;
		case 'm': num = tm->tm_mon + 1; ndig = 2; break;
		case 'M': num = tm->tm_min; ndig = 2; break;
		case 'n': str = "\n"; sl = 1; break;
		case 't': str = "\t"; sl = 1; break;
		case 'p': case 'P':
			str = T->am_pm[tm->tm_hour >= 12];
			sl = strlen(str);
			break;
		case 'r': sub = *T->t_fmt_ampm ? T->t_fmt_ampm : T->t_fmt; break;
		case 'R': sub = "%H:%M"; break;
		case 's': {
			struct tm copy = *tm;
			num = (long)mktime(&copy);
			ndig = 1;
			break;
		}
		case 'S': num = tm->tm_sec; ndig = 2; break;
		case 'T': sub = "%H:%M:%S"; break;
		case 'u': num = tm->tm_wday ? tm->tm_wday : 7; ndig = 1; break;
		case 'U': num = (tm->tm_yday + 7 - tm->tm_wday) / 7; ndig = 2; break;
		case 'w': num = tm->tm_wday; ndig = 1; break;
		case 'W': num = (tm->tm_yday + 7 - (tm->tm_wday + 6) % 7) / 7; ndig = 2; break;
		case 'x': sub = T->d_fmt; break;
		case 'X': sub = T->t_fmt; break;
		case 'y': num = (((long)tm->tm_year + 1900) % 100 + 100) % 100; ndig = 2; break;
		case 'Y': num = (long)tm->tm_year + 1900; ndig = 1; ywidth = 4; break;
		case 'z': {
			long off = tm->tm_gmtoff;
			char sign = off < 0 ? '-' : '+';
			if (off < 0) off = -off;
			int l = 0;
			buf[l++] = sign;
			long hh = off / 3600, mm = off / 60 % 60;
			buf[l++] = (char)('0' + hh / 10 % 10);
			buf[l++] = (char)('0' + hh % 10);
			buf[l++] = (char)('0' + mm / 10);
			buf[l++] = (char)('0' + mm % 10);
			put_padded(o, buf, (size_t)l, width, pad == ' ' ? ' ' : '0');
			continue;
		}
		case 'Z':
			str = tm->tm_zone ? tm->tm_zone : "";
			sl = strlen(str);
			break;
		case '+': sub = "%a %b %e %H:%M:%S %Z %Y"; break;
		case '%': str = "%"; sl = 1; break;
		case 0:
			f--;
			str = "%";
			sl = 1;
			break;
		default:
			/* unknown conversion: copy it literally */
			buf[0] = '%';
			buf[1] = *f;
			put(o, buf, 2);
			continue;
		}

		/* '^' upper-cases; '#' upper-cases names and lower-cases %p and %Z
		 * (glibc); %P is %p in lower case */
		int cmode = upper ? CASE_UPPER : CASE_KEEP;
		if (*f == 'P') cmode = CASE_LOWER;
		if (swap) {
			if (*f == 'p' || *f == 'Z') cmode = CASE_LOWER;
			else if (strchr("aAbBh", *f)) cmode = CASE_UPPER;
		}
		if (sub) {
			struct out tmp = { buf, sizeof buf, 0, 0 };
			fmt_core(&tmp, sub, tm, L);
			if (tmp.overflow) o->overflow = 1;
			size_t l = case_xform(buf, tmp.len, cmode, cbuf, (locale_t)L);
			put_padded(o, cbuf, l, width, pad && pad != '-' ? pad : ' ');
			continue;
		}
		if (str) {
			size_t l = sl < sizeof buf ? sl : sizeof buf;
			l = case_xform(str, l, cmode, cbuf, (locale_t)L);
			put_padded(o, cbuf, l, pad == '-' ? 0 : width, pad == '0' ? '0' : ' ');
			continue;
		}
		/* numeric */
		{
			char digits[32], *e = digits + sizeof digits, *p = e;
			int neg = num < 0;
			unsigned long u = neg ? 0UL - (unsigned long)num : (unsigned long)num;
			do *--p = (char)('0' + u % 10); while (u /= 10);
			int w = width ? width : ndig;
			char pc = npad;
			if (pad == ' ') pc = ' ';
			else if (pad == '0') pc = '0';
			if (pad == '-') w = 0;
			size_t l = (size_t)(e - p) + neg;
			/* POSIX '+': a year field (with padding) longer than four
			 * bytes, or a century longer than two, gets a sign */
			int sign = neg;
			if (plus && ywidth && !neg && (w > ywidth || e - p > ywidth)) sign = 1, l++;
			if (pc == '0') {
				if (sign) put(o, neg ? "-" : "+", 1);
				for (long k = w - (long)l; k > 0 && !o->overflow; k--) put(o, "0", 1);
				put(o, p, (size_t)(e - p));
			} else {
				for (long k = w - (long)l; k > 0 && !o->overflow; k--) put(o, " ", 1);
				if (sign) put(o, neg ? "-" : "+", 1);
				put(o, p, (size_t)(e - p));
			}
		}
	}
	return o->len;
}

size_t strftime_l(char *restrict s, size_t n, const char *restrict f, const struct tm *restrict tm, locale_t l)
{
	struct out o = { s, n, 0, 0 };
	if (!n) return 0;
	fmt_core(&o, f, tm, __locale_arg(l));
	if (o.overflow) return 0;
	s[o.len] = 0;
	return o.len;
}

size_t strftime(char *restrict s, size_t n, const char *restrict f, const struct tm *restrict tm)
{
	return strftime_l(s, n, f, tm, 0);
}

/*
 * wcsftime: narrow the format, run the byte formatter and widen the
 * result.  The intermediate buffers are sized from the arguments: the
 * format by its multibyte length, the output by doubling until it fits or
 * holds at least n * MB_CUR_MAX bytes, at which point the result has n or
 * more characters and cannot fit in ws.
 */
size_t wcsftime(wchar_t *restrict ws, size_t n, const wchar_t *restrict wf, const struct tm *restrict tm)
{
	char fsmall[256], osmall[1024], *fmt = fsmall, *out = osmall;
	size_t r = 0;
	mbstate_t st;
	const wchar_t *src = wf;
	if (!n) return 0;
	memset(&st, 0, sizeof st);
	size_t fl = wcsrtombs(0, &src, 0, &st);
	if (fl == (size_t)-1) goto done;
	if (fl >= sizeof fsmall && !(fmt = malloc(fl + 1))) goto done;
	src = wf;
	memset(&st, 0, sizeof st);
	wcsrtombs(fmt, &src, fl + 1, &st);

	size_t mb = MB_CUR_MAX, cap = sizeof osmall;
	size_t limit = n > SIZE_MAX / mb ? SIZE_MAX : n * mb;
	struct out o;
	for (;;) {
		o = (struct out){ out, cap, 0, 0 };
		fmt_core(&o, fmt, tm, __current_locale());
		if (!o.overflow) break;
		if (cap >= limit || cap > SIZE_MAX / 2) goto done;
		if (out != osmall) free(out);
		cap *= 2;
		if (!(out = malloc(cap))) goto done;
	}
	out[o.len] = 0;
	const char *in = out;
	memset(&st, 0, sizeof st);
	size_t wl = mbsrtowcs(ws, &in, n, &st);
	if (wl != (size_t)-1 && wl < n) r = wl;
	else ws[0] = 0;
done:
	if (fmt != fsmall) free(fmt);
	if (out && out != osmall) free(out);
	return r;
}
