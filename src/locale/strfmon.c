/*
 * lib-spfxd — strfmon / strfmon_l.
 *
 * Directives: %[=f ^ + ( ! -][width][#left][.right]{i,n}, and %%.
 *
 * The value is laid out from the LC_MONETARY data of the locale: the
 * currency symbol (int_curr_symbol without its separator character for
 * %i), mon_decimal_point, mon_thousands_sep/mon_grouping (unless '^'),
 * frac_digits (int_frac_digits for %i; 2 when the locale gives none),
 * and the positions of symbol and sign from p/n_cs_precedes,
 * p/n_sep_by_space and p/n_sign_posn as POSIX defines them:
 *
 *   sign_posn 0  parentheses around quantity and symbol
 *             1  sign before quantity and symbol
 *             2  sign after quantity and symbol
 *             3  sign immediately before the symbol
 *             4  sign immediately after the symbol
 *   sep_by_space 0  no space
 *                1  a space between the value and the symbol, or between
 *                   the value and symbol-plus-sign when they are adjacent
 *                2  a space between symbol and sign when adjacent, else
 *                   between the sign and the value
 *
 * The '(' flag shows negative values in parentheses; '+' (the default)
 * uses positive_sign/negative_sign, with "-" when negative_sign is empty.
 * %i always separates the international symbol from the value by a space.
 *
 * Widths and the #left digit count follow glibc: the field width counts
 * bytes, the left precision pads the integer digits (before grouping is
 * applied to them, never to the fill; each separator position the lp
 * digits would have takes one more fill character) with the =f fill
 * character, and a
 * non-negative value formatted with a left precision is preceded by
 * spaces as wide as the negative sign that would precede it, so columns
 * of values align.  Width and precisions have no limit other than the
 * buffer size n.  An infinity or NaN prints as "inf" or "nan" in place of
 * the whole quantity (no grouping, radix character or fraction), with the
 * sign and symbol placed as for a number.  The C/POSIX locale defines no
 * monetary data: values print with '.' as the radix character, no symbol
 * and no grouping.
 */
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <monetary.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "locale_impl.h"

/* A growable output buffer that starts in caller-provided storage.  Its
 * size never exceeds max (the caller's n): beyond that the result cannot
 * fit, and err becomes E2BIG; an allocation failure gives ENOMEM. */
struct buf {
	char *s;
	size_t n, cap, max;
	int heap, err;
};

static void add(struct buf *b, const char *s, size_t l)
{
	if (b->err) return;
	if (l > b->max - b->n) {
		b->err = E2BIG;
		return;
	}
	if (l > b->cap - b->n) {
		size_t nc = b->cap;
		while (nc - b->n < l) nc = nc > SIZE_MAX / 2 ? SIZE_MAX : nc * 2;
		char *t = b->heap ? realloc(b->s, nc) : malloc(nc);
		if (!t) {
			b->err = ENOMEM;
			return;
		}
		if (!b->heap) memcpy(t, b->s, b->n);
		b->s = t;
		b->cap = nc;
		b->heap = 1;
	}
	memcpy(b->s + b->n, s, l);
	b->n += l;
}

static void addn(struct buf *b, char c, size_t k)
{
	char chunk[64];
	memset(chunk, c, sizeof chunk);
	for (; k && !b->err; k -= k < sizeof chunk ? k : sizeof chunk)
		add(b, chunk, k < sizeof chunk ? k : sizeof chunk);
}

static void buf_free(struct buf *b)
{
	if (b->heap) free(b->s);
}

/* Parse a decimal number, saturating at INT_MAX (which then cannot fit). */
static int getnum(const char **pp)
{
	const char *p = *pp;
	int v = 0;
	for (; *p >= '0' && *p <= '9'; p++) {
		int d = *p - '0';
		v = v > (INT_MAX - d) / 10 ? INT_MAX : v * 10 + d;
	}
	*pp = p;
	return v;
}

static void adds(struct buf *b, const char *s)
{
	add(b, s, strlen(s));
}

/* Is there a group boundary k digits from the right of the integer part?
 * (grouping strings as in LC_NUMERIC; see src/stdio/grouping.c) */
static int boundary(const char *g, long k)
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

/* Format one value into out (out->err reports E2BIG or ENOMEM). */
static void format_value(struct buf *out, const struct __spfxd_lc_monetary *m, double v,
	char conv, char fill, int nogroup, int paren, int nosym, int lp, int rp)
{
	char symbuf[8], nsmall[128], vsmall[256];
	int neg = signbit(v) && v != 0;
	if (isnan(v)) neg = signbit(v);

	/* digits, rounded as printf rounds; an infinity or NaN is the whole
	 * quantity, without grouping, radix character or fraction */
	if (rp < 0) {
		int fd = conv == 'i' ? m->int_frac_digits : m->frac_digits;
		rp = fd == CHAR_MAX || fd < 0 ? 2 : fd;
	}
	int finite = isfinite(v);
	/* a fraction or left precision as long as the output cannot fit */
	if ((finite && (size_t)rp >= out->max) || (lp > 0 && (size_t)lp >= out->max)) {
		out->err = E2BIG;
		return;
	}
	struct buf N = { nsmall, 0, sizeof nsmall, SIZE_MAX, 0, 0 };
	size_t ilen;
	int rpw = rp;      /* fraction width a finite value would have */
	if (!finite) {
		adds(&N, isnan(v) ? "nan" : "inf");
		ilen = N.n;
		rp = 0;
	} else {
		int nl = snprintf(nsmall, sizeof nsmall, "%.*f", rp, fabs(v));
		if (nl < 0) {
			out->err = E2BIG;
			return;
		}
		if ((size_t)nl >= sizeof nsmall) {
			if (!(N.s = malloc((size_t)nl + 1))) {
				out->err = ENOMEM;
				return;
			}
			N.heap = 1;
			N.cap = (size_t)nl + 1;
			snprintf(N.s, N.cap, "%.*f", rp, fabs(v));
		}
		N.n = (size_t)nl;
		ilen = 0;
		while (N.s[ilen] >= '0' && N.s[ilen] <= '9') ilen++;
		if (ilen == 1 && N.s[0] == '0' && neg) {
			/* -0.001 rounded to "0.00" is not negative */
			int nz = 0;
			for (size_t i = ilen; i < N.n; i++) nz |= N.s[i] > '0' && N.s[i] <= '9';
			if (!nz) neg = 0;
		}
	}
	const char *num = N.s;

	/* the number: fill, grouped integer digits, radix, fraction */
	struct buf V = { vsmall, 0, sizeof vsmall, out->max, 0, 0 };
	const char *sep = m->mon_thousands_sep, *grp = m->mon_grouping;
	const char *radix = *m->mon_decimal_point ? m->mon_decimal_point : ".";
	int grouping = !nogroup && *sep && *grp && *grp != CHAR_MAX;
	int group = finite && grouping;
	/* fill to the width of lp grouped digits; each separator position
	 * counts as one fill character (glibc) */
	long nfill = lp - (long)ilen;
	if (group && nfill > 0) {
		for (long k = 1; k < lp; k++) nfill += boundary(grp, k);
		for (long k = 1; k < (long)ilen; k++) nfill -= boundary(grp, k);
	}
	if (!finite && lp >= 0) {
		/* "inf"/"nan" is right-aligned, with spaces, in the column a
		 * finite value would take: lp digits, their separators, and
		 * the radix character and fraction (glibc) */
		if (grouping)
			for (long k = 1; k < lp; k++) nfill += boundary(grp, k);
		if (rpw > 0) nfill += (long)strlen(radix) + rpw;
		fill = ' ';
	}
	if (nfill > 0) addn(&V, fill, (size_t)nfill);
	for (size_t i = 0; i < ilen; i++) {
		if (group && i && boundary(grp, (long)(ilen - i))) adds(&V, sep);
		add(&V, num + i, 1);
	}
	if (rp > 0) {
		adds(&V, radix);
		add(&V, num + ilen + 1, N.n - ilen - 1);
	}
	buf_free(&N);
	if (V.err) {
		out->err = V.err;
		buf_free(&V);
		return;
	}

	/* symbol, sign and their positions */
	const char *sym = m->currency_symbol;
	if (conv == 'i') {
		size_t l = strlen(m->int_curr_symbol);
		if (l > 3 && l < sizeof symbuf) l = 3;   /* "EUR " -> "EUR" */
		if (l >= sizeof symbuf) l = sizeof symbuf - 1;
		memcpy(symbuf, m->int_curr_symbol, l);
		symbuf[l] = 0;
		sym = symbuf;
	}
	if (nosym) sym = "";
	int cs = neg ? m->n_cs_precedes : m->p_cs_precedes;
	int sp = neg ? m->n_sep_by_space : m->p_sep_by_space;
	int posn = neg ? m->n_sign_posn : m->p_sign_posn;
	if (cs == CHAR_MAX) cs = 1;
	if (sp == CHAR_MAX) sp = 0;
	if (posn == CHAR_MAX || posn < 0 || posn > 4) posn = 1;
	if (conv == 'i' && sp == 0 && *sym) sp = 1;
	if (!*sym) sp = 0;
	const char *sign = neg ? (*m->negative_sign ? m->negative_sign : "-") : m->positive_sign;
	if (paren) {
		posn = neg ? 0 : 1;
		if (!neg) sign = "";
	}
	if (!*sign && posn != 0) posn = 1;   /* no sign: only the symbol's place matters */

	/* alignment for #left: the width of a negative sign that precedes
	 * the number, as spaces in front of a non-negative value */
	size_t align = 0;
	if (lp >= 0 && !neg) {
		int nposn = paren ? 0 : m->n_sign_posn == CHAR_MAX ? 1 : m->n_sign_posn;
		int ncs = m->n_cs_precedes == CHAR_MAX ? 1 : m->n_cs_precedes;
		const char *ns = paren ? "(" : *m->negative_sign ? m->negative_sign : "-";
		if (nposn == 0 || nposn == 1 || (ncs && (nposn == 3 || nposn == 4)))
			align = strlen(ns);
	}

	for (size_t k = 0; k < align; k++) add(out, " ", 1);
	const char *s1 = sp == 1 ? " " : "", *s2 = sp == 2 ? " " : "";
	if (posn == 0) {
		add(out, "(", 1);
		if (cs) { adds(out, sym); if (sp) add(out, " ", 1); add(out, V.s, V.n); }
		else { add(out, V.s, V.n); if (sp) add(out, " ", 1); adds(out, sym); }
		add(out, ")", 1);
	} else if (cs) {
		switch (posn) {
		case 1: case 3:    /* sign sym value */
			adds(out, sign); adds(out, s2); adds(out, sym); adds(out, s1);
			break;
		case 2:            /* sym value sign */
			adds(out, sym); adds(out, s1);
			break;
		case 4:            /* sym sign value */
			adds(out, sym); adds(out, s2); adds(out, sign); adds(out, s1);
			break;
		}
		add(out, V.s, V.n);
		if (posn == 2) { adds(out, s2); adds(out, sign); }
	} else {
		switch (posn) {
		case 1:            /* sign value sym */
			adds(out, sign); adds(out, s2); add(out, V.s, V.n); adds(out, s1); adds(out, sym);
			break;
		case 2: case 4:    /* value sym sign */
			add(out, V.s, V.n); adds(out, s1); adds(out, sym); adds(out, s2); adds(out, sign);
			break;
		case 3:            /* value sign sym */
			add(out, V.s, V.n); adds(out, s1); adds(out, sign); adds(out, s2); adds(out, sym);
			break;
		}
	}
	buf_free(&V);
}

static ssize_t vstrfmon(char *restrict s, size_t n, const struct __spfxd_locale *L,
	const char *restrict fmt, va_list ap)
{
	const struct __spfxd_lc_monetary *m = L->monetary;
	size_t o = 0;
	for (const char *p = fmt; *p; p++) {
		if (*p != '%') {
			if (o + 1 >= n) goto big;
			s[o++] = *p;
			continue;
		}
		p++;
		if (*p == '%') {
			if (o + 1 >= n) goto big;
			s[o++] = '%';
			continue;
		}
		char fill = ' ';
		int paren = 0, left = 0, nogroup = 0, nosym = 0;
		for (;; p++) {
			if (*p == '=' && p[1]) { fill = *++p; continue; }
			if (*p == '^') { nogroup = 1; continue; }
			if (*p == '!') { nosym = 1; continue; }
			if (*p == '+') { paren = 0; continue; }
			if (*p == '(') { paren = 1; continue; }
			if (*p == '-') { left = 1; continue; }
			break;
		}
		int width = getnum(&p), lp = -1, rp = -1;
		if (*p == '#') {
			p++;
			lp = getnum(&p);
		}
		if (*p == '.') {
			p++;
			rp = getnum(&p);
		}
		if (*p != 'i' && *p != 'n') {
			errno = EINVAL;
			return -1;
		}
		double v = va_arg(ap, double);
		char field[256];
		struct buf F = { field, 0, sizeof field, n - o, 0, 0 };
		format_value(&F, m, v, *p, fill, nogroup, paren, nosym, lp, rp);
		size_t pad = (size_t)width > F.n ? (size_t)width - F.n : 0;
		if (F.err || pad >= n - o - F.n) {
			int e = F.err ? F.err : E2BIG;
			buf_free(&F);
			errno = e;
			return -1;
		}
		if (!left) { memset(s + o, ' ', pad); o += pad; }
		memcpy(s + o, F.s, F.n);
		o += F.n;
		buf_free(&F);
		if (left) { memset(s + o, ' ', pad); o += pad; }
	}
	if (o >= n) goto big;
	s[o] = 0;
	return (ssize_t)o;
big:
	errno = E2BIG;
	return -1;
}

ssize_t strfmon(char *restrict s, size_t n, const char *restrict fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	ssize_t r = vstrfmon(s, n, __current_locale(), fmt, ap);
	va_end(ap);
	return r;
}

ssize_t strfmon_l(char *restrict s, size_t n, locale_t l, const char *restrict fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	ssize_t r = vstrfmon(s, n, __locale_arg(l), fmt, ap);
	va_end(ap);
	return r;
}
