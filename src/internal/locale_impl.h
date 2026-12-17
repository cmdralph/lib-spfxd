/*
 * lib-spfxd — locales.
 *
 * Besides C/POSIX (and C.UTF-8, the C locale with UTF-8 characters), the
 * library provides the named locales listed in src/locale/locale_data.c
 * (generated from Unicode CLDR by tools/gen-locales.py): every category
 * of them is implemented — LC_CTYPE (UTF-8; Turkish casing for tr),
 * LC_NUMERIC, LC_TIME, LC_COLLATE (Unicode Collation Algorithm with the
 * CLDR root order and the language's CLDR tailoring, src/locale/
 * collate.c), LC_MONETARY and LC_MESSAGES (yes/no expressions; messages
 * stay English).  Locale names are lang_TERRITORY with an optional
 * ".UTF-8"/".utf8" codeset; other codesets are not supported.
 *
 * In the plain C locale the multibyte encoding is a single-byte one in
 * which every byte value b maps to the wide character b (so all 256 byte
 * values round-trip, as POSIX.1-2024 requires).
 */
#ifndef _SPFXD_LOCALE_IMPL_H
#define _SPFXD_LOCALE_IMPL_H

#include <locale.h>
#include "libc.h"

#define LOCALE_NAME_MAX 64

struct __spfxd_lc_numeric {
	const char *decimal_point, *thousands_sep, *grouping;
};

struct __spfxd_lc_time {
	const char *abday[7], *day[7];
	const char *abmon[12], *mon[12];         /* format context (may be genitive) */
	const char *abaltmon[12], *altmon[12];   /* stand-alone month names */
	const char *am_pm[2];
	const char *d_t_fmt, *d_fmt, *t_fmt, *t_fmt_ampm;
};

struct __spfxd_lc_monetary {
	const char *int_curr_symbol, *currency_symbol, *mon_decimal_point, *mon_thousands_sep,
		*mon_grouping, *positive_sign, *negative_sign, *crncystr;
	char int_frac_digits, frac_digits, p_cs_precedes, p_sep_by_space,
		n_cs_precedes, n_sep_by_space, p_sign_posn, n_sign_posn;
};

struct __spfxd_lc_messages {
	const char *yesexpr, *noexpr, *yesstr, *nostr;
};

struct __spfxd_locale_data {
	const char *name;                       /* lang_TERRITORY */
	const char *lang;
	const struct __spfxd_lc_numeric *numeric;
	const struct __spfxd_lc_time *time;
	const struct __spfxd_lc_monetary *monetary;
	const struct __spfxd_lc_messages *messages;
};

extern hidden const struct __spfxd_locale_data __locale_db[];
extern hidden const unsigned __locale_db_count;
extern hidden const struct __spfxd_lc_numeric __c_numeric;
extern hidden const struct __spfxd_lc_time __c_time;
extern hidden const struct __spfxd_lc_monetary __c_monetary;
extern hidden const struct __spfxd_lc_messages __c_messages;

struct coll_tailoring;

struct __spfxd_locale {
	int utf8;                               /* LC_CTYPE is UTF-8 */
	int turkic;                             /* LC_CTYPE casing of i/I (tr) */
	int collate;                            /* LC_COLLATE: 0 code point order, 1 UCA */
	const struct coll_tailoring *coll;      /* its tailoring (0: root order) */
	const struct __spfxd_lc_numeric *numeric;
	const struct __spfxd_lc_time *time;
	const struct __spfxd_lc_monetary *monetary;
	const struct __spfxd_lc_messages *messages;
	char names[LC_ALL][LOCALE_NAME_MAX];    /* per-category names */
};

extern hidden struct __spfxd_locale __global_locale;
extern hidden const struct __spfxd_locale __c_locale;

/* Locale in effect for the calling thread (uselocale or global). */
hidden const struct __spfxd_locale *__current_locale(void);

/* A locale_t argument of the *_l functions, LC_GLOBAL_LOCALE resolved. */
static __inline const struct __spfxd_locale *__locale_arg(locale_t l)
{
	return l && l != LC_GLOBAL_LOCALE ? l : __current_locale();
}

static __inline int __locale_utf8(void)
{
	return __current_locale()->utf8;
}

#endif
