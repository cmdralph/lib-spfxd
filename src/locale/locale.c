/* lib-spfxd — setlocale, localeconv, newlocale/duplocale/freelocale/uselocale,
 * nl_langinfo.  See locale_impl.h for what is supported. */
#include <errno.h>
#include <langinfo.h>
#include <limits.h>
#include <locale.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "coll.h"
#include "locale_impl.h"
#include "pthread_impl.h"

/* ----------------------------------------------------- the C locale */

hidden const struct __spfxd_lc_numeric __c_numeric = { ".", "", "" };

hidden const struct __spfxd_lc_time __c_time = {
	{ "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" },
	{ "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" },
	{ "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" },
	{ "January", "February", "March", "April", "May", "June", "July", "August",
	  "September", "October", "November", "December" },
	{ "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" },
	{ "January", "February", "March", "April", "May", "June", "July", "August",
	  "September", "October", "November", "December" },
	{ "AM", "PM" },
	"%a %b %e %H:%M:%S %Y", "%m/%d/%y", "%H:%M:%S", "%I:%M:%S %p",
};

hidden const struct __spfxd_lc_monetary __c_monetary = {
	"", "", "", "", "", "", "", "-",
	CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX,
};

hidden const struct __spfxd_lc_messages __c_messages = { "^[yY]", "^[nN]", "yes", "no" };

#define C_LOCALE_INIT { 0, 0, 0, 0, &__c_numeric, &__c_time, &__c_monetary, &__c_messages, \
	{ "C", "C", "C", "C", "C", "C" } }

hidden const struct __spfxd_locale __c_locale = C_LOCALE_INIT;
hidden struct __spfxd_locale __global_locale = C_LOCALE_INIT;

static volatile int locale_lock;

static const char *const cat_names[LC_ALL] = {
	"LC_CTYPE", "LC_NUMERIC", "LC_TIME", "LC_COLLATE", "LC_MONETARY", "LC_MESSAGES"
};

hidden const struct __spfxd_locale *__current_locale(void)
{
	struct __spfxd_locale *l = __self()->locale;
	return l ? l : &__global_locale;
}

size_t __spfxd_mb_cur_max(void)
{
	return __locale_utf8() ? 4 : 1;
}

/* -------------------------------------------------------- name lookup */

static int utf8_codeset(const char *cs, size_t len)
{
	return (len == 5 && !strncasecmp(cs, "utf-8", 5)) || (len == 4 && !strncasecmp(cs, "utf8", 4));
}

/* Is name a locale we provide?  *data gets its entry (0 for C/POSIX) and
 * *utf8 its LC_CTYPE encoding. */
static int valid_name(const char *name, const struct __spfxd_locale_data **data, int *utf8)
{
	size_t l = strlen(name);
	*data = 0;
	if (!l || l >= LOCALE_NAME_MAX || strchr(name, '/')) return 0;
	if (!strcmp(name, "C") || !strcmp(name, "POSIX")) {
		*utf8 = 0;
		return 1;
	}
	if (strchr(name, '@')) return 0;                    /* no modifiers */
	const char *dot = strchr(name, '.');
	size_t base = dot ? (size_t)(dot - name) : l;
	if (dot && !utf8_codeset(dot + 1, l - base - 1)) return 0;
	*utf8 = 1;
	if ((base == 1 && name[0] == 'C') || (base == 5 && !strncmp(name, "POSIX", 5)))
		return dot != 0;                                 /* C.UTF-8 */
	for (unsigned i = 0; i < __locale_db_count; i++) {
		const char *n = __locale_db[i].name;
		if (strlen(n) == base && !strncmp(n, name, base)) {
			*data = &__locale_db[i];
			return 1;
		}
	}
	return 0;
}

static const char *env_name(int cat)
{
	const char *s;
	if ((s = getenv("LC_ALL")) && *s) return s;
	if ((s = getenv(cat_names[cat])) && *s) return s;
	if ((s = getenv("LANG")) && *s) return s;
	return "C";
}

/* Apply one category; returns 0 on success. */
static int set_cat(struct __spfxd_locale *loc, int cat, const char *name)
{
	const struct __spfxd_locale_data *d;
	int utf8;
	if (!*name) name = env_name(cat);
	if (!valid_name(name, &d, &utf8)) return -1;
	switch (cat) {
	case LC_CTYPE:
		loc->utf8 = utf8;
		loc->turkic = d && !strcmp(d->lang, "tr");
		break;
	case LC_NUMERIC:
		loc->numeric = d ? d->numeric : &__c_numeric;
		break;
	case LC_TIME:
		loc->time = d ? d->time : &__c_time;
		break;
	case LC_COLLATE:
		loc->collate = d != 0;
		loc->coll = d ? __coll_find(strcmp(d->lang, "nb") ? d->lang : "no") : 0;
		break;
	case LC_MONETARY:
		loc->monetary = d ? d->monetary : &__c_monetary;
		break;
	case LC_MESSAGES:
		loc->messages = d ? d->messages : &__c_messages;
		break;
	}
	strcpy(loc->names[cat], name);
	return 0;
}

static char *query_all(const struct __spfxd_locale *loc)
{
	static char buf[LC_ALL * (LOCALE_NAME_MAX + 16)];
	int same = 1;
	for (int i = 1; i < LC_ALL; i++)
		if (strcmp(loc->names[i], loc->names[0])) same = 0;
	if (same) return (char *)loc->names[0];
	size_t n = 0;
	for (int i = 0; i < LC_ALL; i++) {
		size_t a = strlen(cat_names[i]), b = strlen(loc->names[i]);
		memcpy(buf + n, cat_names[i], a);
		n += a;
		buf[n++] = '=';
		memcpy(buf + n, loc->names[i], b);
		n += b;
		buf[n++] = i + 1 < LC_ALL ? ';' : 0;
	}
	return buf;
}

/* Parse a composite "LC_CTYPE=x;LC_NUMERIC=y;..." string. */
static int set_composite(struct __spfxd_locale *loc, const char *s)
{
	struct __spfxd_locale tmp = *loc;
	char part[LOCALE_NAME_MAX];
	while (*s) {
		const char *eq = strchr(s, '='), *end = strchrnul(s, ';');
		if (!eq || eq > end) return -1;
		int cat = -1;
		for (int i = 0; i < LC_ALL; i++)
			if ((size_t)(eq - s) == strlen(cat_names[i]) && !strncmp(s, cat_names[i], (size_t)(eq - s)))
				cat = i;
		size_t vl = (size_t)(end - eq - 1);
		if (cat < 0 || !vl || vl >= sizeof part) return -1;
		memcpy(part, eq + 1, vl);
		part[vl] = 0;
		if (set_cat(&tmp, cat, part)) return -1;
		s = *end ? end + 1 : end;
	}
	*loc = tmp;
	return 0;
}

char *setlocale(int cat, const char *name)
{
	if ((unsigned)cat > LC_ALL) return 0;
	__lock_always(&locale_lock);
	char *r = 0;
	if (!name) {
		r = cat == LC_ALL ? query_all(&__global_locale) : __global_locale.names[cat];
	} else if (cat == LC_ALL) {
		struct __spfxd_locale tmp = __global_locale;
		int ok = 1;
		if (strchr(name, ';') || strchr(name, '=')) {
			ok = !set_composite(&tmp, name);
		} else {
			for (int i = 0; i < LC_ALL && ok; i++) ok = !set_cat(&tmp, i, name);
		}
		if (ok) {
			__global_locale = tmp;
			r = query_all(&__global_locale);
		}
	} else if (!set_cat(&__global_locale, cat, name)) {
		r = __global_locale.names[cat];
	}
	__unlock_always(&locale_lock);
	return r;
}

/* The struct lconv of the calling thread's locale (POSIX lets a later call
 * overwrite it). */
struct lconv *localeconv(void)
{
	static struct lconv c;
	const struct __spfxd_locale *l = __current_locale();
	const struct __spfxd_lc_numeric *n = l->numeric;
	const struct __spfxd_lc_monetary *m = l->monetary;
	c.decimal_point = (char *)n->decimal_point;
	c.thousands_sep = (char *)n->thousands_sep;
	c.grouping = (char *)n->grouping;
	c.int_curr_symbol = (char *)m->int_curr_symbol;
	c.currency_symbol = (char *)m->currency_symbol;
	c.mon_decimal_point = (char *)m->mon_decimal_point;
	c.mon_thousands_sep = (char *)m->mon_thousands_sep;
	c.mon_grouping = (char *)m->mon_grouping;
	c.positive_sign = (char *)m->positive_sign;
	c.negative_sign = (char *)m->negative_sign;
	c.int_frac_digits = m->int_frac_digits;
	c.frac_digits = m->frac_digits;
	c.p_cs_precedes = c.int_p_cs_precedes = m->p_cs_precedes;
	c.p_sep_by_space = c.int_p_sep_by_space = m->p_sep_by_space;
	c.n_cs_precedes = c.int_n_cs_precedes = m->n_cs_precedes;
	c.n_sep_by_space = c.int_n_sep_by_space = m->n_sep_by_space;
	c.p_sign_posn = c.int_p_sign_posn = m->p_sign_posn;
	c.n_sign_posn = c.int_n_sign_posn = m->n_sign_posn;
	return &c;
}

locale_t newlocale(int mask, const char *name, locale_t base)
{
	struct __spfxd_locale tmp;
	if ((unsigned)mask & ~(unsigned)LC_ALL_MASK || !name) {
		errno = EINVAL;
		return 0;
	}
	if (base && base != LC_GLOBAL_LOCALE) tmp = *base;
	else tmp = __c_locale;
	for (int i = 0; i < LC_ALL; i++) {
		if (!(mask & (1 << i))) continue;
		if (set_cat(&tmp, i, name)) {
			errno = ENOENT;
			return 0;
		}
	}
	if (base && base != LC_GLOBAL_LOCALE) {
		*base = tmp;
		return base;
	}
	struct __spfxd_locale *l = malloc(sizeof *l);
	if (!l) return 0;
	*l = tmp;
	return l;
}

locale_t duplocale(locale_t old)
{
	struct __spfxd_locale *l = malloc(sizeof *l);
	if (!l) return 0;
	*l = old == LC_GLOBAL_LOCALE ? __global_locale : *old;
	return l;
}

void freelocale(locale_t l)
{
	free(l);
}

locale_t uselocale(locale_t new)
{
	struct pthread *self = __self();
	locale_t old = self->locale ? self->locale : LC_GLOBAL_LOCALE;
	if (new) self->locale = new == LC_GLOBAL_LOCALE ? 0 : new;
	return old;
}

char *nl_langinfo_l(nl_item item, locale_t loc)
{
	const struct __spfxd_locale *l = __locale_arg(loc);
	const struct __spfxd_lc_time *t = l->time;
	if (item >= ABDAY_1 && item <= ABDAY_7) return (char *)t->abday[item - ABDAY_1];
	if (item >= DAY_1 && item <= DAY_7) return (char *)t->day[item - DAY_1];
	if (item >= ABMON_1 && item <= ABMON_12) return (char *)t->abmon[item - ABMON_1];
	if (item >= MON_1 && item <= MON_12) return (char *)t->mon[item - MON_1];
	if (item >= ABALTMON_1 && item <= ABALTMON_12) return (char *)t->abaltmon[item - ABALTMON_1];
	if (item >= ALTMON_1 && item <= ALTMON_12) return (char *)t->altmon[item - ALTMON_1];
	switch (item) {
	case CODESET: return (char *)(l->utf8 ? "UTF-8" : "ANSI_X3.4-1968");
	case D_T_FMT: return (char *)t->d_t_fmt;
	case D_FMT: return (char *)t->d_fmt;
	case T_FMT: return (char *)t->t_fmt;
	case T_FMT_AMPM: return (char *)t->t_fmt_ampm;
	case AM_STR: return (char *)t->am_pm[0];
	case PM_STR: return (char *)t->am_pm[1];
	case RADIXCHAR: return (char *)l->numeric->decimal_point;
	case THOUSEP: return (char *)l->numeric->thousands_sep;
	case YESEXPR: return (char *)l->messages->yesexpr;
	case NOEXPR: return (char *)l->messages->noexpr;
	case YESSTR: return (char *)l->messages->yesstr;
	case NOSTR: return (char *)l->messages->nostr;
	case CRNCYSTR: return (char *)l->monetary->crncystr;
	}
	return (char *)"";
}

char *nl_langinfo(nl_item item)
{
	return nl_langinfo_l(item, 0);
}
