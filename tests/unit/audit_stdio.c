/* lib-spfxd test — stdio audit regressions: %ls precision bounds, wide
 * formatted I/O counting characters (also with multibyte thousands
 * separators), wide scanf conversions, stale error
 * indicators, stream orientation, perror, fflush(NULL) on input streams,
 * setvbuf and %mlc size overflow, %g precision overflow, memory streams. */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <locale.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wchar.h>
#include "t.h"

/* %*ls and friends are valid ISO C; gcc warns about them anyway, and the
 * huge-precision cases are deliberate */
#pragma GCC diagnostic ignored "-Wformat"
#pragma GCC diagnostic ignored "-Wformat-overflow"
#pragma GCC diagnostic ignored "-Wformat-truncation"

static char tmpl[] = "/tmp/spfxd_audit_stdioXXXXXX";

/* A file holding exactly `s`, opened with `mode`. */
static FILE *file_with(const char *s, const char *mode)
{
	FILE *f = fopen(tmpl, "w");
	if (!f) return 0;
	fputs(s, f);
	fclose(f);
	return fopen(tmpl, mode);
}

/* %.Nls must not read the array past the precision (C11 7.21.6.1p8). */
static void ls_precision(void)
{
	char out[32];
	long pg = sysconf(_SC_PAGESIZE);
	unsigned char *m = mmap(0, 2 * pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	CHECK(m != MAP_FAILED, "mmap");
	if (m == MAP_FAILED) return;
	CHECK(mprotect(m + pg, pg, PROT_NONE) == 0, "mprotect");
	wchar_t *w = (wchar_t *)(m + pg) - 1;       /* last element before the guard */
	*w = L'a';
	CHECK_EQ_INT(snprintf(out, sizeof out, "[%.1ls]", w), 3);
	CHECK_EQ_STR(out, "[a]");
	munmap(m, 2 * pg);

	/* an unencodable element beyond the precision is never converted */
	wchar_t bad[] = { L'a', 0xD800, 0 };
	errno = 0;
	CHECK_EQ_INT(snprintf(out, sizeof out, "%.1ls", bad), 1);
	CHECK(errno == 0 && !strcmp(out, "a"), "errno %d out [%s]", errno, out);
	CHECK_EQ_INT(snprintf(out, sizeof out, "%.0ls|", bad + 1), 1);
	/* the precision still never splits a character */
	CHECK_EQ_INT(snprintf(out, sizeof out, "[%.3ls]", L"\u00e9\u00e9"), 4);
	CHECK_EQ_STR(out, "[\u00e9]");
}

/* Narrow scanf %lc/%ls/%l[: the width counts characters. */
static void scanf_wide_conv(void)
{
	wchar_t wc = 0, ws[8];
	char c = 'Q';
	CHECK_EQ_INT(sscanf("\u00e9", "%lc", &wc), 1);
	CHECK_EQ_INT(wc, 0xe9);
	wc = 0;
	CHECK_EQ_INT(sscanf("\u00e9\u00e8x", "%2lc%c", ws, &c), 2);
	CHECK(ws[0] == 0xe9 && ws[1] == 0xe8 && c == 'x', "%%2lc %x %x %c", (unsigned)ws[0], (unsigned)ws[1], c);
	c = 'Q';
	CHECK_EQ_INT(sscanf("a\u00e9", "%2ls%c", ws, &c), 1);
	CHECK(ws[0] == 'a' && ws[1] == 0xe9 && ws[2] == 0 && c == 'Q', "%%2ls %x %x", (unsigned)ws[0], (unsigned)ws[1]);
	/* the field ends between characters, not inside one */
	int n = -1;
	CHECK_EQ_INT(sscanf("a\u00e9b", "%2l[a\xc3\xa9]%n", ws, &n), 1);
	CHECK(n == 3 && ws[1] == 0xe9 && ws[2] == 0, "%%l[ n=%d", n);
	n = -1;
	CHECK_EQ_INT(sscanf("\u00e9\u00e8", "%*1ls%n", &n), 0);
	CHECK_EQ_INT(n, 2);
	/* the same on a stream, where the character can straddle a refill */
	FILE *f = file_with("x\u00e9y", "r");
	CHECK(f != NULL, "file");
	if (f) {
		setvbuf(f, 0, _IONBF, 0);
		CHECK_EQ_INT(fscanf(f, "%*c%lc%c", &wc, &c), 2);
		CHECK(wc == 0xe9 && c == 'y', "fscanf %x %c", (unsigned)wc, c);
		fclose(f);
	}
	/* a character truncated by the end of input is an encoding error */
	errno = 0;
	CHECK(sscanf("\xc3", "%lc", &wc) == EOF && errno == EILSEQ, "truncated: errno %d", errno);
}

/* fwprintf/swprintf count wide characters (C11 7.29.2.1). */
static void wide_printf(void)
{
	wchar_t out[64];
	int n = -1;
	CHECK_EQ_INT(swprintf(out, 64, L"[%.1ls]", L"\u00e9\u00e9"), 3);
	CHECK(!wcscmp(out, L"[\u00e9]"), "%%.1ls");
	CHECK_EQ_INT(swprintf(out, 64, L"[%3ls]", L"\u00e9"), 5);
	CHECK(!wcscmp(out, L"[  \u00e9]"), "%%3ls");
	CHECK_EQ_INT(swprintf(out, 64, L"[%-3lc]", (wint_t)0xe9), 5);
	CHECK(!wcscmp(out, L"[\u00e9  ]"), "%%-3lc");
	CHECK_EQ_INT(swprintf(out, 64, L"\u00e9\u00e9%n|%.2ls|%3ls|", &n, L"\u00e9\u00e9\u00e9", L"\u00e9"), 10);
	CHECK_EQ_INT(n, 2);
	CHECK(!wcscmp(out, L"\u00e9\u00e9|\u00e9\u00e9|  \u00e9|"), "mixed");
	/* %s converts a multibyte string; the precision counts characters */
	errno = 0;
	CHECK_EQ_INT(swprintf(out, 64, L"[%.1s]", "\u00e9t\u00e9"), 3);
	CHECK(errno == 0 && !wcscmp(out, L"[\u00e9]"), "%%.1s errno %d", errno);
	CHECK_EQ_INT(swprintf(out, 64, L"[%.2s|%4s]", "\u00e9t\u00e9", "\u00e9"), 9);
	CHECK(!wcscmp(out, L"[\u00e9t|   \u00e9]"), "%%.2s %%4s");
	CHECK_EQ_INT(swprintf(out, 64, L"%c%c", 'a', 'b'), 2);
	/* a null wide character is written and counted */
	wmemset(out, L'?', 8);
	CHECK_EQ_INT(swprintf(out, 64, L"a%cb", 0), 3);
	CHECK(out[0] == 'a' && out[1] == 0 && out[2] == 'b' && out[3] == 0, "a%%cb");
	/* not fitting is an error, the array stays terminated */
	CHECK_EQ_INT(swprintf(out, 3, L"\u00e9\u00e9\u00e9"), -1);
	CHECK(out[2] == 0, "truncated");

	FILE *f = tmpfile();
	CHECK(f != NULL, "tmpfile");
	if (!f) return;
	CHECK_EQ_INT(fwprintf(f, L"[%.1s]", "\u00e9\u00e9"), 3);
	CHECK_EQ_INT(fwprintf(f, L"a%cb", 0), 3);
	CHECK_EQ_INT(fwprintf(f, L"\u00e9%n%5ls", &n, L"\u00e8"), 6);
	CHECK_EQ_INT(n, 1);
	char buf[32];
	fflush(f);
	ssize_t got = pread(fileno(f), buf, sizeof buf, 0);
	CHECK(got == 15 && !memcmp(buf, "[\xc3\xa9]a\0b\xc3\xa9    \xc3\xa8", 15), "fwprintf bytes %zd", got);
	fclose(f);
}

/* The ' flag in the wide engine: a multibyte thousands separator (U+202F
 * in fr_FR, U+00A0 in ru_RU) is one wide character for the field width,
 * %n and the result (C11 7.29.2.1). */
static void wide_grouping(void)
{
	static const struct { const char *loc; wchar_t sep; } L[] = {
		{ "fr_FR.UTF-8", 0x202f }, { "ru_RU.UTF-8", 0xa0 },
	};
	for (size_t i = 0; i < sizeof L / sizeof *L; i++) {
		CHECK(setlocale(LC_ALL, L[i].loc) != NULL, "setlocale %s", L[i].loc);
		const struct lconv *lc = localeconv();
		wchar_t sep = 0;
		CHECK(mbtowc(&sep, lc->thousands_sep, MB_CUR_MAX) > 1 && sep == L[i].sep,
			"%s thousands_sep U+%04X", L[i].loc, (unsigned)sep);
		wchar_t out[64], exp[64];
		int n = -1;
		CHECK_EQ_INT(swprintf(out, 64, L"%'d", 1234567), 9);
		swprintf(exp, 64, L"1%lc234%lc567", (wint_t)sep, (wint_t)sep);
		CHECK(!wcscmp(out, exp), "%s %%'d", L[i].loc);
		CHECK_EQ_INT(swprintf(out, 64, L"%'.2f", 1234567.891), 12);
		CHECK_EQ_INT(swprintf(out, 64, L"[%'12d]", 1234567), 14);
		swprintf(exp, 64, L"[   1%lc234%lc567]", (wint_t)sep, (wint_t)sep);
		CHECK(!wcscmp(out, exp), "%s %%'12d", L[i].loc);
		CHECK_EQ_INT(swprintf(out, 64, L"[%'-11u]", 1234567u), 13);
		CHECK(out[11] == ' ' && out[12] == ']', "%s %%'-11u", L[i].loc);
		CHECK_EQ_INT(swprintf(out, 64, L"[%'015.1f]", -1234567.25), 17);
		CHECK(!wcsncmp(out, L"[-0001", 6), "%s %%'015.1f", L[i].loc);
		/* nine characters fit in ten */
		CHECK_EQ_INT(swprintf(out, 10, L"%'d", 1234567), 9);
		CHECK_EQ_INT(swprintf(out, 64, L"%'d%n|", 1234567, &n), 10);
		CHECK_EQ_INT(n, 9);
		CHECK_EQ_INT(swprintf(out, 64, L"%'g%n", 123456.0, &n), 7);
		CHECK_EQ_INT(n, 7);
		FILE *f = tmpfile();
		CHECK(f != NULL, "tmpfile");
		if (!f) continue;
		CHECK_EQ_INT(fwprintf(f, L"[%'10d]%n", 1234567, &n), 12);
		CHECK_EQ_INT(n, 12);
		fclose(f);
	}
	/* the byte functions still count bytes */
	char b[32];
	CHECK(setlocale(LC_ALL, "fr_FR.UTF-8") != NULL, "setlocale fr_FR");
	CHECK_EQ_INT(snprintf(b, sizeof b, "%'d", 1234567), 13);
	CHECK(setlocale(LC_ALL, "C") != NULL && setlocale(LC_CTYPE, "C.UTF-8") != NULL, "setlocale back");
}

/* fwscanf/swscanf count wide characters and convert whole characters. */
static void wide_scanf(void)
{
	wchar_t wc = 0, ws[8];
	char b[8];
	int n = -1;
	CHECK_EQ_INT(swscanf(L"\u00e9", L"%lc", &wc), 1);
	CHECK_EQ_INT(wc, 0xe9);
	CHECK_EQ_INT(swscanf(L"\u00e9\u00e8x", L"%1ls", ws), 1);
	CHECK(ws[0] == 0xe9 && ws[1] == 0, "%%1ls");
	CHECK_EQ_INT(swscanf(L"\u00e9\u00e8x", L"%2lc", ws), 1);
	CHECK(ws[0] == 0xe9 && ws[1] == 0xe8, "%%2lc");
	CHECK_EQ_INT(swscanf(L"\u00e95", L"%*lc%n", &n), 0);
	CHECK_EQ_INT(n, 1);
	n = -1;
	CHECK_EQ_INT(swscanf(L"\u00e9 x", L"%*s%n", &n), 0);
	CHECK_EQ_INT(n, 1);
	/* %c without l stores the multibyte form of each wide character */
	memset(b, 0, sizeof b);
	CHECK_EQ_INT(swscanf(L"\u00e9", L"%c", b), 1);
	CHECK(!memcmp(b, "\xc3\xa9", 3), "%%c %02x %02x", (unsigned char)b[0], (unsigned char)b[1]);
	memset(b, 0, sizeof b);
	CHECK_EQ_INT(swscanf(L"\u00e9\u00e8z", L"%2s%lc", b, &wc), 2);
	CHECK(!strcmp(b, "\u00e9\u00e8") && wc == 'z', "%%2s [%s]", b);
	/* the scanset holds wide characters; a non-member is left unread */
	CHECK_EQ_INT(swscanf(L"\u00e9\u00e8", L"%l[\u00e9]%lc", ws, &wc), 2);
	CHECK(ws[0] == 0xe9 && ws[1] == 0 && wc == 0xe8, "%%l[ %x", (unsigned)wc);
	CHECK_EQ_INT(swscanf(L"\u00e0\u00e9\u00ff", L"%l[\u00e0-\u00ea]%lc", ws, &wc), 2);
	CHECK(!wcscmp(ws, L"\u00e0\u00e9") && wc == 0xff, "range");
	CHECK_EQ_INT(swscanf(L"ab\u00e9c", L"%[^\u00e9]%lc", b, &wc), 2);
	CHECK(!strcmp(b, "ab") && wc == 0xe9, "inverted");
	/* literal characters match whole characters */
	CHECK_EQ_INT(swscanf(L"\u00e8", L"\u00e9%lc", &wc), 0);
	CHECK_EQ_INT(swscanf(L"\u00e9:7", L"\u00e9:%d", &n), 1);
	CHECK_EQ_INT(n, 7);

	FILE *f = file_with("\u00e9\u00e8 12", "r");
	CHECK(f != NULL, "file");
	if (!f) return;
	CHECK_EQ_INT(fwscanf(f, L"%lc%n%c%d", &wc, &n, b, &n), 3);
	CHECK(wc == 0xe9 && !memcmp(b, "\xc3\xa8", 2) && n == 12, "fwscanf");
	fclose(f);
}

/* A stale error indicator does not make fgets/fgetws fail. */
static void stale_error(void)
{
	char buf[32];
	wchar_t wb[32];
	FILE *f = file_with("one\ntwo\nlast", "r");
	CHECK(f != NULL, "file");
	if (!f) return;
	CHECK(fputc('x', f) == EOF && ferror(f), "fputc on a read-only stream");
	fseek(f, 0, SEEK_SET);          /* does not clear the error indicator */
	int lines = 0;
	while (fgets(buf, sizeof buf, f)) lines++;
	CHECK_EQ_INT(lines, 3);
	CHECK(!strcmp(buf, "last") && ferror(f) && feof(f), "fgets last [%s]", buf);
	fclose(f);

	f = file_with("one\ntwo\nlast", "r");
	CHECK(f != NULL, "file");
	if (!f) return;
	CHECK(fputwc(L'x', f) == WEOF && ferror(f), "fputwc on a read-only stream");
	fseek(f, 0, SEEK_SET);
	lines = 0;
	while (fgetws(wb, 32, f)) lines++;
	CHECK_EQ_INT(lines, 3);
	CHECK(!wcscmp(wb, L"last") && ferror(f) && feof(f), "fgetws last");
	/* n == 1 stores an empty string */
	wb[0] = L'Q';
	CHECK(fgetws(wb, 1, f) == wb && wb[0] == 0, "fgetws n=1");
	fclose(f);
}

/* Byte character functions make a stream byte-oriented (C11 7.21.2p4). */
static void orientation(void)
{
	FILE *f = file_with("hello", "r+");
	CHECK(f != NULL, "file");
	if (!f) return;
	CHECK_EQ_INT(fgetc(f), 'h');
	CHECK_EQ_INT(fwide(f, 0), -1);
	fclose(f);
	f = file_with("hello", "r+");
	CHECK_EQ_INT(fputc('x', f), 'x');
	CHECK_EQ_INT(fwide(f, 1), -1);
	fclose(f);
	f = file_with("hello", "r");
	CHECK_EQ_INT(ungetc('z', f), 'z');
	CHECK_EQ_INT(fwide(f, 0), -1);
	fclose(f);
}

/* perror never truncates. */
static void perror_long(void)
{
	char msg[700];
	memset(msg, 'm', sizeof msg - 1);
	msg[sizeof msg - 1] = 0;
	FILE *f = tmpfile();
	CHECK(f != NULL, "tmpfile");
	if (!f) return;
	int saved = dup(2);
	fflush(stderr);
	dup2(fileno(f), 2);
	errno = ENOENT;
	perror(msg);
	fflush(stderr);
	dup2(saved, 2);
	close(saved);
	const char *e = strerror(ENOENT);
	size_t want = strlen(msg) + 2 + strlen(e) + 1;
	char *buf = malloc(want + 16);
	rewind(f);
	size_t got = fread(buf, 1, want + 16, f);
	CHECK(got == want, "perror wrote %zu bytes, expected %zu", got, want);
	CHECK(got == want && !memcmp(buf, msg, sizeof msg - 1) && !memcmp(buf + sizeof msg - 1, ": ", 2)
		&& !memcmp(buf + sizeof msg + 1, e, strlen(e)) && buf[want - 1] == '\n', "perror text");
	free(buf);
	fclose(f);
}

/* fflush(NULL) syncs seekable input streams like fflush(f) (POSIX). */
static void fflush_all_input(void)
{
	FILE *f = file_with("abcdef\nghijklmnop\n", "r");
	CHECK(f != NULL, "file");
	if (!f) return;
	for (int i = 0; i < 6; i++) fgetc(f);
	CHECK_EQ_INT(fflush(NULL), 0);
	CHECK_EQ_INT(lseek(fileno(f), 0, SEEK_CUR), 6);
	CHECK_EQ_INT(fgetc(f), '\n');
	fclose(f);

	/* a pipe cannot give its input back: it is kept, errno untouched */
	int p[2];
	CHECK(pipe(p) == 0, "pipe");
	CHECK(write(p[1], "xyz", 3) == 3, "write");
	close(p[1]);
	f = fdopen(p[0], "r");
	CHECK_EQ_INT(fgetc(f), 'x');
	errno = 0;
	CHECK_EQ_INT(fflush(NULL), 0);
	CHECK_EQ_INT(errno, 0);
	CHECK(fgetc(f) == 'y' && fgetc(f) == 'z', "pipe input kept");
	fclose(f);
}

/* %mlc with an absurd width: no size overflow, the buffer grows. */
static void mlc_width(void)
{
	char *blk[64];
	for (int i = 0; i < 64; i++) {
		blk[i] = malloc(4);
		memset(blk[i], 'X', 4);
	}
	free(blk[32]);
	wchar_t *p = 0;
	sscanf("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789",
		"%4611686018427387904mlc", &p);
	int bad = 0;
	for (int i = 0; i < 64; i++)
		if (i != 32 && memcmp(blk[i], "XXXX", 4)) bad++;
	CHECK_EQ_INT(bad, 0);
	for (int i = 0; i < 64; i++) if (i != 32) free(blk[i]);
	/* a width that does not even fit in a long */
	char c[4] = "";
	CHECK_EQ_INT(sscanf("ab", "%99999999999999999999999s", c), 1);
	CHECK_EQ_STR(c, "ab");
	/* %mc and %mlc still read exactly the width */
	char *m = 0;
	CHECK_EQ_INT(sscanf("abcdefghijklmnopqrstuvwxyz0123456789ABCDEF", "%40mc", &m), 1);
	CHECK(m && !memcmp(m, "abcdefghijklmnopqrstuvwxyz0123456789ABCD", 40), "%%40mc");
	free(m);
	p = 0;
	CHECK_EQ_INT(sscanf("\u00e9\u00e8", "%2mlc", &p), 1);
	CHECK(p && p[0] == 0xe9 && p[1] == 0xe8, "%%2mlc");
	free(p);
}

/* setvbuf with a size hint so large that its allocation size wraps. */
static void setvbuf_huge(void)
{
	FILE *f = fopen(tmpl, "w");
	CHECK(f != NULL, "fopen");
	if (!f) return;
	setvbuf(f, NULL, _IOFBF, SIZE_MAX - 7);
	char *victim = malloc(16);
	strcpy(victim, "victim-intact");
	char line[200];
	memset(line, 'A', sizeof line - 1);
	line[sizeof line - 1] = 0;
	for (int i = 0; i < 4; i++) fputs(line, f);
	CHECK_EQ_STR(victim, "victim-intact");
	free(victim);
	CHECK_EQ_INT(fclose(f), 0);
	f = fopen(tmpl, "r");
	CHECK_EQ_INT(fseek(f, 0, SEEK_END), 0);
	CHECK_EQ_INT(ftell(f), 4 * 199);
	fclose(f);
}

/* %#.INT_MAXg: the %f precision P - 1 - X must not wrap. */
static void g_overflow(void)
{
	char buf[16];
	errno = 0;
	CHECK(snprintf(buf, sizeof buf, "%#.*g", INT_MAX, 0.05) == -1 && errno == EOVERFLOW, "0.05 errno %d", errno);
	errno = 0;
	CHECK(snprintf(buf, sizeof buf, "%#.*g", INT_MAX, 0.0001) == -1 && errno == EOVERFLOW, "0.0001");
	errno = 0;
	CHECK(snprintf(buf, sizeof buf, "%.*e", INT_MAX, 0.5) == -1 && errno == EOVERFLOW, "%%e");
	errno = 0;
	CHECK(snprintf(buf, sizeof buf, "%.*f", INT_MAX, 1e300) == -1 && errno == EOVERFLOW, "%%f");
	/* without '#' trailing zeros go: the exact value of 0.05 */
	CHECK_EQ_INT(snprintf(buf, sizeof buf, "%.*g", INT_MAX, 0.05), 58);
}

/* Memory streams: short writes, errno. */
static void memstreams(void)
{
	char b[8];
	memset(b, 0, sizeof b);
	FILE *f = fmemopen(b, 4, "r+");
	CHECK(f != NULL, "fmemopen");
	if (!f) return;
	setvbuf(f, 0, _IONBF, 0);
	CHECK_EQ_INT(fwrite("abcdefg", 1, 7, f), 4);
	CHECK(!memcmp(b, "abcd", 4) && ferror(f), "fmemopen contents");
	errno = 0;
	CHECK(fputc('x', f) == EOF && errno != 0, "fputc on full: errno %d", errno);
	fclose(f);

	/* a stream open for writing only keeps its contents NUL terminated
	 * (POSIX fmemopen): the last byte is reserved for the NUL, and a
	 * failing write never overwrites what is stored */
	static const char *const wmodes[] = { "w", "a" };
	for (int i = 0; i < 2; i++) {
		memset(b, 'Z', sizeof b);
		b[0] = 0;
		f = fmemopen(b, 4, wmodes[i]);
		CHECK(f != NULL, "fmemopen %s", wmodes[i]);
		if (!f) continue;
		setvbuf(f, 0, _IONBF, 0);
		CHECK_EQ_INT(fwrite("abcd", 1, 4, f), 3);
		CHECK_EQ_INT(fwrite("e", 1, 1, f), 0);
		CHECK(!memcmp(b, "abc\0ZZ", 6), "%s contents %.4s", wmodes[i], b);
		fclose(f);
		/* exact fill and overflow through fprintf, buffered */
		memset(b, 'Z', sizeof b);
		b[0] = 0;
		f = fmemopen(b, 4, wmodes[i]);
		fputs("abcd", f);
		fclose(f);
		CHECK(!memcmp(b, "abc\0ZZ", 6), "%s exact fill %.4s", wmodes[i], b);
		memset(b, 'Z', sizeof b);
		b[0] = 0;
		f = fmemopen(b, 4, wmodes[i]);
		fprintf(f, "%d", 123456789);
		fclose(f);
		CHECK(!memcmp(b, "123\0ZZ", 6) && strlen(b) == 3, "%s fprintf overflow %.4s", wmodes[i], b);
	}
	/* an update stream may fill the whole buffer */
	memset(b, 'Z', sizeof b);
	b[0] = 0;
	f = fmemopen(b, 4, "w+");
	setvbuf(f, 0, _IONBF, 0);
	CHECK_EQ_INT(fwrite("abcd", 1, 4, f), 4);
	CHECK_EQ_INT(fwrite("e", 1, 1, f), 0);
	CHECK(!memcmp(b, "abcdZZ", 6), "w+ contents %.4s", b);
	fclose(f);

	char *mp = 0;
	size_t ms = 0;
	f = open_memstream(&mp, &ms);
	errno = 0;
	CHECK(fseek(f, LONG_MAX, SEEK_SET) == -1 && errno != 0, "open_memstream fseek errno %d", errno);
	fclose(f);
	free(mp);
	wchar_t *wp = 0;
	f = open_wmemstream(&wp, &ms);
	errno = 0;
	CHECK(fseek(f, LONG_MAX / 8, SEEK_SET) == -1 && errno != 0, "open_wmemstream fseek errno %d", errno);
	fclose(f);
	free(wp);
}

int main(void)
{
	int fd = mkstemp(tmpl);
	CHECK(fd >= 0, "mkstemp");
	close(fd);
	CHECK(setlocale(LC_CTYPE, "C.UTF-8") != NULL, "setlocale");

	ls_precision();
	scanf_wide_conv();
	wide_printf();
	wide_grouping();
	wide_scanf();
	stale_error();
	orientation();
	perror_long();
	fflush_all_input();
	g_overflow();
	memstreams();
	mlc_width();
	setvbuf_huge();

	unlink(tmpl);
	return DONE();
}
