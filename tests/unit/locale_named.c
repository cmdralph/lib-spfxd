/* lib-spfxd test — the named (CLDR) locales: names, localeconv and
 * nl_langinfo data, LC_NUMERIC in printf/scanf/strtod, LC_TIME in
 * strftime/strptime, LC_MONETARY in strfmon, Turkish casing, and
 * LC_COLLATE (UCA + CLDR tailorings).  Expected values come from the
 * CLDR 49 data; the collation orders were produced by ICU and the
 * printf/strfmon layouts agree with glibc where both use the same data. */
#define _GNU_SOURCE 1
#include <ctype.h>
#include <errno.h>
#include <langinfo.h>
#include <limits.h>
#include <locale.h>
#include <monetary.h>
#include <stdlib.h>
#include <time.h>
#include <wchar.h>
#include <wctype.h>
#include "t.h"

/* Adjacent words are in strictly increasing collation order (ICU). */
static const struct { const char *loc; const char *words[40]; } orders[] = {
	{ "en_US.UTF-8", { "_id", "-x", "10th", "1st", "2nd", "ae", "\xc3\xa6", "\xc3\x86", "ape", "\xc3\x84""pfel", "apple", "co-op", "Co-op", "coop", "cote", "cot\xc3\xa9", "c\xc3\xb4""te", "c\xc3\xb4""t\xc3\xa9", "fi", "\xef\xac\x81", "l", "\xc5\x81", "m", "naive", "na\xc3\xaf""ve", "re-sume", "resume", "Resume", "r\xc3\xa9""sum\xc3\xa9", "ss", "\xc3\x9f", "st", "zebra", "Zebra", "\xcf\x89", "\xce\xa9", 0 } },
	{ "de_DE.UTF-8", { "apfel", "Apfel", "\xc3\x84""pfel", "Mueller", "Mull", "Muller", "M\xc3\xbc""ller", "Ol", "\xc3\x96""l", "Ozean", "Strasse", "Stra\xc3\x9f""e", "Strauss", "Uber", "\xc3\xbc""ber", "Ufer", "Zucker", 0 } },
	{ "sv_SE.UTF-8", { "aa", "v\xc3\xa4""g", "wagon", "\xc3\xbf", "\xc3\xbc", "yxa", "zebra", "Zulu", "\xc3\xa5""l", "\xc3\x85""l", "\xc3\xa5""ngstr\xc3\xb6""m", "\xc3\xa6", "\xc3\xa4""pple", "\xc3\x84""rlig", "\xc3\x96", "\xc3\xb8", "\xc3\xb6""l", "\xc3\xb8""re", "\xc3\x98""st", 0 } },
	{ "fi_FI.UTF-8", { "\xc5\xa1", "vesi", "wc", "\xc3\xbc", "y\xc3\xb6", "\xc5\xbe", "zeta", "\xc3\xa5""ngstr\xc3\xb6""m", "\xc3\xa6", "\xc3\xa4""iti", "\xc3\xb8", "\xc3\xb6""ljy", 0 } },
	{ "da_DK.UTF-8", { "Ab", "ab", "y", "\xc3\xbc", "zz", "\xc3\xa4", "\xc3\xa6""ble", "\xc3\x86""r\xc3\xb8", "\xc3\xb6", "\xc3\xb8""l", "AA", "Aa", "aa", "\xc3\xa5""b", "\xc3\x85""rhus", "Aarhus", 0 } },
	{ "nb_NO.UTF-8", { "\xc3\xbc", "zz", "\xc3\xa4", "\xc3\xa6""ble", "\xc3\xb6", "\xc3\xb8""l", "aa", "\xc3\xa5""b", "\xc3\x85""l", "Aarhus", 0 } },
	{ "es_ES.UTF-8", { "ch", "chico", "cuna", "cz", "llama", "luz", "lz", "nandu", "nube", "\xc3\xb1", "\xc3\x91""and\xc3\xba", "\xc3\xb1""u", "oso", 0 } },
	{ "cs_CZ.UTF-8", { "a", "\xc3\xa1", "ciz\xc3\xad", "\xc4\x8d""aj", "d\xc5\xaf""m", "e", "\xc4\x9b", "h", "hrad", "ch", "Ch", "CH", "chata", "i", "rak", "\xc5\x99""eka", "sud", "\xc5\xa1""um", "zub", "\xc5\xbe""ena", 0 } },
	{ "pl_PL.UTF-8", { "ab", "\xc4\x85""b", "cma", "\xc4\x87""ma", "ek", "\xc4\x99""k", "lato", "\xc5\x82""\xc4\x85""ka", "\xc5\x81""\xc3\xb3""d\xc5\xba", "na", "\xc5\x84""a", "ow", "\xc3\xb3""\xc5\x82""w", "smak", "\xc5\x9b""miech", "zebra", "\xc5\xba""le", "\xc5\xbc""aba", 0 } },
	{ "tr_TR.UTF-8", { "cam", "\xc3\xa7""ay", "gaz", "\xc4\x9f", "\xc4\xb1", "I", "\xc4\xb1""rmak", "Istanbul", "i", "\xc4\xb0", "ilk", "\xc4\xb0""zmir", "oda", "\xc3\xb6""z", "sabah", "\xc5\x9f""eker", "uzun", "\xc3\xbc""z\xc3\xbc""m", 0 } },
	{ "ru_RU.UTF-8", { "\xd0\xb0", "\xd0\x91", "\xd0\xb5""\xd0\xb4""\xd0\xb0", "\xd1\x91""\xd0\xb6", "\xd0\xb5""\xd0\xbb""\xd0\xba""\xd0\xb0", "\xd0\x81""\xd0\xbb""\xd0\xba""\xd0\xb0", "\xd0\xb5""\xd0\xbb""\xd1\x8c", "\xd0\xb6""\xd1\x83""\xd0\xba", "\xd1\x89""\xd1\x83""\xd0\xba""\xd0\xb0", "\xd1\x8a", "\xd1\x8c", "\xd1\x8f""\xd0\xb1""\xd0\xbb""\xd0\xbe""\xd0\xba""\xd0\xbe", "apple", "zebra", 0 } },
	{ "it_IT.UTF-8", { "abaco", "\xc3\xa0""baco", "citta", "citt\xc3\xa0", "perche", "Perche", "perch\xc3\xa9", "zoo", 0 } },
	{ "fr_FR.UTF-8", { "cote", "cot\xc3\xa9", "c\xc3\xb4""te", "C\xc3\xb4""te", "c\xc3\xb4""t\xc3\xa9", "eleve", "\xc3\xa9""l\xc3\xa8""ve", "\xc3\x89""l\xc3\xa8""ve", "oeuf", "\xc5\x93""uf", "z\xc3\xa8""bre", 0 } },
	{ "nl_NL.UTF-8", { "appel", "ij", "ijs", "\xc4\xb3""s", "IJssel", "\xc4\xb2""ssel", "ik", "y", "z", 0 } },
	{ "pt_BR.UTF-8", { "acao", "a\xc3\xa7""\xc3\xa3""o", "acucar", "a\xc3\xa7""\xc3\xba""car", "pao", "p\xc3\xa3""o", "P\xc3\xa3""o", "zebra", 0 } },
	{ "pt_PT.UTF-8", { "acao", "a\xc3\xa7""\xc3\xa3""o", "acucar", "a\xc3\xa7""\xc3\xba""car", "pao", "p\xc3\xa3""o", "zebra", 0 } },
	{ "ja_JP.UTF-8", { "\xe3\x83\xbc", "1", "\xef\xbc\x91", "a", "A", "\xe3\x81\x82", "\xe3\x82\xa2", "\xef\xbd\xb1", "\xe3\x81\x8b", "\xe3\x82\xab", "\xe3\x81\x8c", "\xe3\x82\xac", "\xe3\x81\x8b""\xe3\x83\xbc", "\xe3\x82\xab""\xe3\x82\xa2", "\xe3\x81\x8d""\xe3\x82\x83", "\xe3\x82\xad""\xe3\x83\xa3", "\xe6\xbc\xa2", "\xe5\xad\x97", 0 } },
	{ "ko_KR.UTF-8", { "1", "\xe1\x84\x80", "\xe3\x84\xb1", "\xea\xb0\x80", "\xea\xb0\x81", "\xeb\x82\x98", "\xed\x95\x98", "\xe6\xbc\xa2", "\xe9\x9f\x93", "\xed\x9e\xa3", "a", 0 } },
	{ "zh_CN.UTF-8", { "1", "\xe9\x98\xbf", "\xe5\x95\x8a", "\xe5\x90\xa7", "\xe5\x9b\xbd", "\xe6\xb1\x89", "\xe6\xb1\x89""\xe5\xad\x97", "\xe5\xa5\xbd", "\xe6\x9d\x8e", "\xe9\x92\xb1", "\xe4\xba\xba", "\xe5\xad\x99", "\xe7\x8e\x8b", "\xe5\xbc\xa0", "\xe9\x95\xbf", "\xe8\xb5\xb5", "\xe4\xb8\xad", "\xe9\x87\x8d", "a", 0 } },
};

static int by_coll(const void *a, const void *b)
{
	return strcoll(*(const char *const *)a, *(const char *const *)b);
}

static void collation(void)
{
	for (size_t i = 0; i < sizeof orders / sizeof *orders; i++) {
		const char *loc = orders[i].loc;
		CHECK(setlocale(LC_ALL, loc) != NULL, "setlocale(LC_ALL, %s)", loc);
		const char *const *w = orders[i].words;
		size_t n = 0;
		while (w[n]) n++;
		for (size_t k = 0; k + 1 < n; k++) {
			char ka[512], kb[512];
			size_t la = strxfrm(ka, w[k], sizeof ka), lb = strxfrm(kb, w[k + 1], sizeof kb);
			CHECK(strcoll(w[k], w[k + 1]) < 0 && strcoll(w[k + 1], w[k]) > 0,
				"%s: %s < %s", loc, w[k], w[k + 1]);
			CHECK(la < sizeof ka && lb < sizeof kb && strcmp(ka, kb) < 0,
				"%s: strxfrm order %s < %s", loc, w[k], w[k + 1]);
			CHECK(strxfrm(0, w[k], 0) == la && strlen(ka) == la, "%s: strxfrm length", loc);
			wchar_t wa[64], wb[64], xa[512], xb[512];
			mbstowcs(wa, w[k], 64);
			mbstowcs(wb, w[k + 1], 64);
			CHECK(wcscoll(wa, wb) < 0 && wcsxfrm(xa, wa, 512) == la && wcsxfrm(xb, wb, 512) == lb &&
			      wcscmp(xa, xb) < 0, "%s: wide %s < %s", loc, w[k], w[k + 1]);
			CHECK(strcoll(w[k], w[k]) == 0, "%s: equal", loc);
		}
		/* qsort with strcoll reproduces the order from a reversed list */
		const char *rev[40];
		for (size_t k = 0; k < n; k++) rev[k] = w[n - 1 - k];
		qsort(rev, n, sizeof *rev, by_coll);
		int same = 1;
		for (size_t k = 0; k < n; k++) same &= rev[k] == w[k];
		CHECK(same, "%s: qsort order", loc);
	}

	/* _l forms with the global locale left in C */
	setlocale(LC_ALL, "C");
	locale_t sv = newlocale(LC_COLLATE_MASK, "sv_SE.UTF-8", 0);
	CHECK(sv != 0, "newlocale sv");
	CHECK(strcoll("\xc3\xa5", "z") > 0 && strcoll_l("\xc3\xa5", "z", sv) > 0 &&
	      strcoll_l("\xc3\xa4", "\xc3\xa5", sv) > 0, "strcoll_l sv");
	CHECK(strcoll_l("z", "\xc3\xa4", sv) < 0, "sv: z < \xc3\xa4");
	locale_t de = newlocale(LC_ALL_MASK, "de_DE.UTF-8", 0);
	CHECK(strcoll_l("z", "\xc3\xa4", de) > 0 && strcoll("z", "\xc3\xa4") < 0, "de: \xc3\xa4 < z, C: z < \xc3\xa4");
	char key[64];
	CHECK(strxfrm_l(key, "a", sizeof key, de) > 1 && strxfrm(key, "a", sizeof key) == 1 && !strcmp(key, "a"), "strxfrm_l");
	wchar_t wk[64];
	CHECK(wcscoll_l(L"z", L"\xe4", de) > 0 && wcsxfrm_l(wk, L"a", 64, de) > 1, "wcscoll_l/wcsxfrm_l");
	/* only identical strings compare equal; canonically equivalent ones too */
	CHECK(strcoll_l("e\xcc\x81", "\xc3\xa9", de) == 0, "NFD == NFC");
	CHECK(strcoll_l("a", "A", de) < 0 && strcoll_l("A", "\xc3\xa1", de) < 0, "tertiary < secondary");
	/* invalid UTF-8 collates after valid text, deterministically */
	CHECK(strcoll_l("a\xff", "a\xe4\xb8\xad", de) > 0 && strcoll_l("a\xff", "a\xfe", de) > 0 &&
	      strcoll_l("\xff", "\xff", de) == 0, "invalid bytes");
	/* a short buffer: the full length is still returned */
	char tiny[4];
	size_t full = strxfrm_l(0, "hello", 0, de);
	CHECK(strxfrm_l(tiny, "hello", sizeof tiny, de) == full && full > 15, "strxfrm short buffer");
	/* long strings (heap buffers) */
	char *big = malloc(20001), *big2 = malloc(20001);
	memset(big, 'a', 20000);
	big[20000] = 0;
	memcpy(big2, big, 20001);
	big2[19999] = 'b';
	CHECK(strcoll_l(big, big2, de) < 0 && strcoll_l(big2, big, de) > 0, "long strings");
	free(big);
	free(big2);
	freelocale(sv);
	freelocale(de);
}

static void names(void)
{
	CHECK(setlocale(LC_ALL, "de_DE.UTF-8") && !strcmp(setlocale(LC_ALL, 0), "de_DE.UTF-8"), "de_DE.UTF-8");
	CHECK(setlocale(LC_ALL, "fr_FR.utf8") != NULL, "fr_FR.utf8");
	CHECK(setlocale(LC_ALL, "ja_JP") != NULL && !strcmp(nl_langinfo(CODESET), "UTF-8"), "no codeset: UTF-8");
	CHECK(setlocale(LC_ALL, "nb_NO.UTF-8") != NULL, "nb_NO");
	CHECK(!setlocale(LC_ALL, "de_DE.ISO-8859-1"), "other codesets rejected");
	CHECK(!setlocale(LC_ALL, "de_DE@euro") && !setlocale(LC_ALL, "xx_XX.UTF-8") &&
	      !setlocale(LC_ALL, "de") && !setlocale(LC_ALL, "../de_DE"), "unknown names rejected");
	CHECK(!strcmp(setlocale(LC_ALL, 0), "nb_NO.UTF-8"), "failed setlocale leaves locale unchanged");
	setlocale(LC_ALL, "C");
	setlocale(LC_NUMERIC, "de_DE.UTF-8");
	setlocale(LC_TIME, "ru_RU.UTF-8");
	char *all = strdup(setlocale(LC_ALL, 0));
	CHECK(strstr(all, "LC_NUMERIC=de_DE.UTF-8") && strstr(all, "LC_TIME=ru_RU.UTF-8") && strstr(all, "LC_CTYPE=C"),
		"composite name %s", all);
	setlocale(LC_ALL, "C");
	CHECK(setlocale(LC_ALL, all) && !strcmp(setlocale(LC_TIME, 0), "ru_RU.UTF-8") &&
	      !strcmp(setlocale(LC_COLLATE, 0), "C"), "composite name restores");
	free(all);
	setlocale(LC_ALL, "C");
	CHECK(!newlocale(LC_ALL_MASK, "xx_YY", 0) && errno == ENOENT, "newlocale unknown -> ENOENT");
	errno = 0;
	CHECK(!newlocale(LC_ALL_MASK, 0, 0) && errno == EINVAL, "newlocale NULL -> EINVAL");
}

static void data(void)
{
	setlocale(LC_ALL, "de_DE.UTF-8");
	struct lconv *lc = localeconv();
	CHECK_EQ_STR(lc->decimal_point, ",");
	CHECK_EQ_STR(lc->thousands_sep, ".");
	CHECK_EQ_STR(lc->grouping, "\3");
	CHECK_EQ_STR(lc->int_curr_symbol, "EUR ");
	CHECK_EQ_STR(lc->currency_symbol, "\xe2\x82\xac");
	CHECK(lc->frac_digits == 2 && lc->p_cs_precedes == 0 && lc->p_sep_by_space == 1 &&
	      lc->n_sign_posn == 1, "de monetary positions");
	CHECK_EQ_STR(nl_langinfo(RADIXCHAR), ",");
	CHECK_EQ_STR(nl_langinfo(D_FMT), "%d.%m.%Y");
	CHECK_EQ_STR(nl_langinfo(DAY_1), "Sonntag");
	CHECK_EQ_STR(nl_langinfo(ABMON_3), "M\xc3\xa4rz");   /* CLDR: "März" in dates, "Mär" alone */
	CHECK_EQ_STR(nl_langinfo(ABALTMON_3), "M\xc3\xa4r");
	CHECK_EQ_STR(nl_langinfo(CRNCYSTR), "+\xe2\x82\xac");
	CHECK(!strcmp(nl_langinfo(YESEXPR), "^[+1JYjy]") && !strcmp(nl_langinfo(NOEXPR), "^[-0Nn]"), "yes/no %s %s",
		nl_langinfo(YESEXPR), nl_langinfo(NOEXPR));
	setlocale(LC_ALL, "ru_RU.UTF-8");
	CHECK_EQ_STR(nl_langinfo(MON_3), "\xd0\xbc\xd0\xb0\xd1\x80\xd1\x82\xd0\xb0");
	CHECK_EQ_STR(nl_langinfo(ALTMON_3), "\xd0\xbc\xd0\xb0\xd1\x80\xd1\x82");
	CHECK_EQ_STR(localeconv()->thousands_sep, "\xc2\xa0");
	setlocale(LC_ALL, "en_US.UTF-8");
	CHECK_EQ_STR(localeconv()->currency_symbol, "$");
	CHECK_EQ_STR(nl_langinfo(D_FMT), "%m/%d/%Y");
	CHECK_EQ_STR(nl_langinfo(CRNCYSTR), "-$");
	locale_t ja = newlocale(LC_ALL_MASK, "ja_JP.UTF-8", 0);
	CHECK_EQ_STR(nl_langinfo_l(DAY_3, ja), "\xe7\x81\xab\xe6\x9b\x9c\xe6\x97\xa5");
	CHECK_EQ_STR(nl_langinfo_l(AM_STR, ja), "\xe5\x8d\x88\xe5\x89\x8d");
	freelocale(ja);
	setlocale(LC_ALL, "C");
	lc = localeconv();
	CHECK(!strcmp(lc->decimal_point, ".") && !*lc->currency_symbol && lc->frac_digits == CHAR_MAX, "C localeconv");
}

static void numeric(void)
{
	char b[128];
	setlocale(LC_ALL, "de_DE.UTF-8");
	snprintf(b, sizeof b, "%'.2f|%'d|%g|%a|%.1e|%'12d|%'012d|%'.10d|%'u|%'010d", 1234567.891, -9876543, 0.5, 1.5, 25.0,
		-1234567, 1234567, 1234567, 4000000000u, 1234567);
	CHECK_EQ_STR(b, "1.234.567,89|-9.876.543|0,5|0x1,8p+0|2,5e+01|  -1.234.567|0001.234.567|0001.234.567|4.000.000.000|01.234.567");
	snprintf(b, sizeof b, "%'.0f|%'#.0f|%'f|%'Lf|%'g", 999.5, 1e6, -0.5, 1e20L, 1234567.0);
	CHECK_EQ_STR(b, "1.000|1.000.000,|-0,500000|100.000.000.000.000.000.000,000000|1,23457e+06");
	char *end;
	CHECK(strtod("1,5", &end) == 1.5 && !*end, "strtod de radix");
	CHECK(strtod("1.5", &end) == 1.0 && *end == '.', "'.' ends a number in de");
	CHECK(strtof("0x1,8p1", 0) == 3.0f && strtold("2,5e2", 0) == 250.0L, "strtof/strtold");
	double d;
	float f;
	CHECK(sscanf("3,25 x", "%lf", &d) == 1 && d == 3.25, "scanf radix");
	CHECK(sscanf("3.25", "%f", &f) == 1 && f == 3.0f, "scanf stops at '.'");
	CHECK(wcstod(L"6,5", 0) == 6.5, "wcstod radix");
	locale_t c = newlocale(LC_ALL_MASK, "C", 0);
	CHECK(strtod_l("1.5", 0, c) == 1.5 && strtod_l("1,5", 0, c) == 1.0, "strtod_l C");
	freelocale(c);
	char *s = ecvt(3.25, 3, &(int){0}, &(int){0});
	CHECK_EQ_STR(s, "325");
	int dp, sg;
	s = fcvt(12.5, 2, &dp, &sg);
	CHECK(!strcmp(s, "1250") && dp == 2, "fcvt in de: %s %d", s, dp);
	setlocale(LC_ALL, "fr_FR.UTF-8");
	snprintf(b, sizeof b, "%'d|%'.2f", 1234567, -1234.5);
	CHECK_EQ_STR(b, "1\xe2\x80\xaf""234\xe2\x80\xaf""567|-1\xe2\x80\xaf""234,50");
	setlocale(LC_ALL, "en_US.UTF-8");
	snprintf(b, sizeof b, "%'d|%'.1f|%'-12d|", 1234567, 1234.25, 1234);
	CHECK_EQ_STR(b, "1,234,567|1,234.2|1,234       |");
	setlocale(LC_ALL, "C");
	snprintf(b, sizeof b, "%'d|%'.1f", 1234567, 1234.25);
	CHECK_EQ_STR(b, "1234567|1234.2");
}

static void timefmt(void)
{
	char b[256];
	struct tm tm = { .tm_year = 124, .tm_mon = 2, .tm_mday = 5, .tm_hour = 15, .tm_min = 4, .tm_sec = 9,
		.tm_wday = 2, .tm_yday = 64 };
	setlocale(LC_ALL, "de_DE.UTF-8");
	strftime(b, sizeof b, "%a|%A|%b|%B|%^B|%#A|%c|%x|%X", &tm);
	CHECK_EQ_STR(b, "Di.|Dienstag|M\xc3\xa4rz|M\xc3\xa4rz|M\xc3\x84RZ|DIENSTAG|05.03.2024, 15:04:09|05.03.2024|15:04:09");
	setlocale(LC_ALL, "ru_RU.UTF-8");
	strftime(b, sizeof b, "%b|%B|%OB|%^B|%c", &tm);
	CHECK_EQ_STR(b, "\xd0\xbc\xd0\xb0\xd1\x80.|\xd0\xbc\xd0\xb0\xd1\x80\xd1\x82\xd0\xb0|\xd0\xbc\xd0\xb0\xd1\x80\xd1\x82|"
		"\xd0\x9c\xd0\x90\xd0\xa0\xd0\xa2\xd0\x90|05 \xd0\xbc\xd0\xb0\xd1\x80. 2024\xe2\x80\xaf\xd0\xb3., 15:04:09");
	setlocale(LC_ALL, "pl_PL.UTF-8");
	strftime(b, sizeof b, "%B|%OB", &tm);
	CHECK_EQ_STR(b, "marca|marzec");
	setlocale(LC_ALL, "tr_TR.UTF-8");
	strftime(b, sizeof b, "%^A|%p|%r", &tm);
	CHECK_EQ_STR(b, "SALI|\xc3\x96S|03:04:09 \xc3\x96S");
	setlocale(LC_ALL, "ja_JP.UTF-8");
	strftime(b, sizeof b, "%a|%B|%p|%c", &tm);
	CHECK_EQ_STR(b, "\xe7\x81\xab|3\xe6\x9c\x88|\xe5\x8d\x88\xe5\xbe\x8c|2024/03/05 15:04:09");
	setlocale(LC_ALL, "C");
	strftime(b, sizeof b, "%a|%B|%p|%P|%c|%r|%#p", &tm);
	CHECK_EQ_STR(b, "Tue|March|PM|pm|Tue Mar  5 15:04:09 2024|03:04:09 PM|pm");
	locale_t sv = newlocale(LC_TIME_MASK, "sv_SE.UTF-8", 0);
	CHECK(strftime_l(b, sizeof b, "%A %x", &tm, sv) && !strcmp(b, "tisdag 2024-03-05"), "strftime_l %s", b);
	freelocale(sv);

	/* strptime: round trips of the locale formats, in every locale */
	static const char *const locs[] = { "C", "cs_CZ", "da_DK", "de_DE", "en_GB", "en_US", "es_ES", "fi_FI",
		"fr_FR", "it_IT", "ja_JP", "ko_KR", "nb_NO", "nl_NL", "pl_PL", "pt_BR", "pt_PT", "ru_RU", "sv_SE",
		"tr_TR", "zh_CN" };
	static const char *const fmts[] = { "%c", "%x", "%X", "%r", "%A %d %B %Y", "%a %b %d %Y %I %p", "%d %OB %Y" };
	for (size_t i = 0; i < sizeof locs / sizeof *locs; i++) {
		CHECK(setlocale(LC_ALL, locs[i]) != NULL, "setlocale %s", locs[i]);
		for (int mon = 0; mon < 12; mon += 5) {
			struct tm in = tm;
			in.tm_mon = mon;
			in.tm_mday = 28;
			in.tm_wday = (mon * 3) % 7;
			for (size_t k = 0; k < sizeof fmts / sizeof *fmts; k++) {
				char s[256];
				strftime(s, sizeof s, fmts[k], &in);
				struct tm out;
				memset(&out, 0, sizeof out);
				char *e = strptime(s, fmts[k], &out);
				int ok = e && !*e;
				if (strstr(fmts[k], "%c") || strstr(fmts[k], "%x") || strstr(fmts[k], "%Y") || strstr(fmts[k], "%B"))
					ok &= out.tm_year == in.tm_year && out.tm_mon == in.tm_mon && out.tm_mday == in.tm_mday;
				if (strstr(fmts[k], "%c") || strstr(fmts[k], "%X") || strstr(fmts[k], "%r") || strstr(fmts[k], "%p"))
					ok &= out.tm_hour == in.tm_hour;
				if (strstr(fmts[k], "%a") || strstr(fmts[k], "%A")) ok &= out.tm_wday == in.tm_wday;
				CHECK(ok, "%s: strptime(\"%s\", \"%s\")", locs[i], s, fmts[k]);
			}
		}
	}
	/* names: case-insensitive, any month form, English names as well */
	setlocale(LC_ALL, "ru_RU.UTF-8");
	struct tm t;
	memset(&t, 0, sizeof t);
	CHECK(strptime("5 \xd0\x9c\xd0\x90\xd0\xa0\xd0\xa2 2024", "%d %B %Y", &t) && t.tm_mon == 2, "ru nominative upper case");
	setlocale(LC_ALL, "de_DE.UTF-8");
	memset(&t, 0, sizeof t);
	CHECK(strptime("Dienstag, 5. m\xc3\xa4rz", "%A, %d. %B", &t) && t.tm_wday == 2 && t.tm_mon == 2, "de names");
	memset(&t, 0, sizeof t);
	CHECK(strptime("Tuesday March", "%A %B", &t) && t.tm_wday == 2 && t.tm_mon == 2, "English names in de");
	setlocale(LC_ALL, "en_US.UTF-8");
	memset(&t, 0, sizeof t);
	CHECK(strptime("03:04:09 PM", "%r", &t) && t.tm_hour == 15, "%%r with ASCII space for U+202F");
	setlocale(LC_ALL, "C");
}

static void monetary(void)
{
	char b[256];
	setlocale(LC_ALL, "de_DE.UTF-8");
	CHECK(strfmon(b, sizeof b, "[%n][%i][%(#3n][%!n][%^n][%=*#6n]", -1234.5, 1234.5, -1.0, 2.0, 12345.0, 5.0) > 0 &&
	      !strcmp(b, "[-1.234,50 \xe2\x82\xac][1.234,50 EUR][(  1,00 \xe2\x82\xac)][2,00][12345,00 \xe2\x82\xac]"
	                 "[ ******5,00 \xe2\x82\xac]"), "de strfmon %s", b);
	setlocale(LC_ALL, "en_US.UTF-8");
	CHECK(strfmon(b, sizeof b, "[%n][%i][%11n][%-14n][%#5n][%(n]", 1234567.891, 1234567.891, -123.45, -123.45,
		-123.45, -123.45) > 0 &&
	      !strcmp(b, "[$1,234,567.89][USD 1,234,567.89][   -$123.45][-$123.45      ][-$   123.45][($123.45)]"),
		"en strfmon %s", b);
	setlocale(LC_ALL, "sv_SE.UTF-8");
	CHECK(strfmon(b, sizeof b, "%n", -1234.5) > 0 && !strcmp(b, "\xe2\x88\x92""1\xc2\xa0""234,50 kr"), "sv %s", b);
	locale_t tr = newlocale(LC_ALL_MASK, "tr_TR.UTF-8", 0);
	setlocale(LC_ALL, "C");
	CHECK(strfmon_l(b, sizeof b, tr, "%n", -1234.5) > 0 && !strcmp(b, "-\xe2\x82\xba""1.234,50"), "strfmon_l tr %s", b);
	CHECK(strfmon(b, sizeof b, "%n", -1234.5) > 0 && !strcmp(b, "-1234.50"), "C strfmon %s", b);
	errno = 0;
	CHECK(strfmon(b, 5, "%n", 1234.5) == -1 && errno == E2BIG, "E2BIG");
	freelocale(tr);
}

static void casing(void)
{
	setlocale(LC_ALL, "tr_TR.UTF-8");
	CHECK(towupper('i') == 0x130 && towlower('I') == 0x131 && towupper(0x131) == 'I' && towlower(0x130) == 'i',
		"Turkish towupper/towlower");
	/* through pointers: GCC assumes toupper never returns a lower-case
	 * letter (and tolower an upper-case one), as in the C locale */
	int (*volatile up)(int) = toupper, (*volatile lo)(int) = tolower;
	volatile int ci = 'i';
	CHECK(up('i') == 'i' && lo('I') == 'I' && up('a') == 'A', "Turkish toupper/tolower");
	CHECK(towctrans('i', wctrans("toupper")) == 0x130, "towctrans");
	locale_t de = newlocale(LC_ALL_MASK, "de_DE.UTF-8", 0);
	CHECK(towupper_l('i', de) == 'I' && toupper_l(ci, de) == 'I', "_l casing in de");
	setlocale(LC_ALL, "C");
	locale_t tr = newlocale(LC_CTYPE_MASK, "tr_TR.UTF-8", 0);
	CHECK(towupper_l('i', tr) == 0x130 && towupper('i') == 'I', "towupper_l tr");
	freelocale(tr);
	freelocale(de);
}

int main(void)
{
	names();
	data();
	numeric();
	timefmt();
	monetary();
	casing();
	collation();
	return DONE();
}
