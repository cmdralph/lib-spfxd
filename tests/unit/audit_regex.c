/* lib-spfxd test — audit regressions: regcomp/regexec, fnmatch, glob,
 * wordexp and strverscmp. */
#include <fcntl.h>
#include <fnmatch.h>
#include <glob.h>
#include <locale.h>
#include <pthread.h>
#include <regex.h>
#include <stdint.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wordexp.h>
#include "t.h"

/* regexec with up to 4 subexpressions; prints "(so,eo)..." or "nomatch" */
static const char *rx(const char *pat, int cflags, const char *s, int so, int eo)
{
	static char out[128];
	regex_t re;
	regmatch_t m[4];
	int r = regcomp(&re, pat, cflags);
	if (r) {
		snprintf(out, sizeof out, "comp %d", r);
		return out;
	}
	int ef = 0;
	if (so >= 0) {
		m[0].rm_so = so;
		m[0].rm_eo = eo;
		ef = REG_STARTEND;
	}
	r = regexec(&re, s, 4, m, ef);
	if (r) {
		snprintf(out, sizeof out, r == REG_NOMATCH ? "nomatch" : "exec %d", r);
	} else {
		out[0] = 0;
		for (size_t k = 0; k <= re.re_nsub && k < 4; k++)
			snprintf(out + strlen(out), sizeof out - strlen(out), "(%d,%d)", (int)m[k].rm_so, (int)m[k].rm_eo);
	}
	regfree(&re);
	return out;
}

#define RX(pat, s, want) CHECK_EQ_STR(rx(pat, REG_EXTENDED, s, -1, -1), want)

static size_t long_n;
static void *long_patterns(void *arg)
{
	(void)arg;
	/* concatenation and alternation chains far longer than the thread
	 * stack could hold one compile() frame per element of */
	char *p = malloc(2 * long_n + 2);
	if (!p) return (void *)1;
	regex_t re;
	p[0] = '^';
	memset(p + 1, 'a', long_n);
	p[long_n + 1] = 0;
	int r1 = regcomp(&re, p, REG_EXTENDED | REG_NOSUB);
	int e1 = r1 ? -1 : regexec(&re, p + 1, 0, 0, 0);
	if (!r1) regfree(&re);
	for (size_t i = 0; i < long_n; i++) {
		p[2 * i] = 'a';
		p[2 * i + 1] = '|';
	}
	p[2 * long_n - 2] = 'b';
	p[2 * long_n - 1] = 0;
	int r2 = regcomp(&re, p, REG_EXTENDED | REG_NOSUB);
	int e2 = r2 ? -1 : regexec(&re, "xxb", 0, 0, 0);
	if (!r2) regfree(&re);
	free(p);
	return (void *)(intptr_t)(r1 || e1 || r2 || e2);
}

/* regexec of n copies of "( *[a-z]*)*" on "xab" in a child limited to
 * 256 MiB of address space: 0 if it matched */
static int many_nullable(int n)
{
	pid_t pid = fork();
	if (pid < 0) return -1;
	if (!pid) {
		struct rlimit rl = { 256 << 20, 256 << 20 };
		setrlimit(RLIMIT_AS, &rl);
		const char *u = "( *[a-z]*)*";
		size_t ul = strlen(u);
		char *p = malloc(ul * (size_t)n + 1);
		if (!p) _exit(2);
		for (int i = 0; i < n; i++) memcpy(p + i * ul, u, ul);
		p[ul * (size_t)n] = 0;
		regex_t re;
		regmatch_t m[1];
		if (regcomp(&re, p, REG_EXTENDED)) _exit(3);
		_exit(regexec(&re, "xab", 1, m, 0) || m[0].rm_so != 0 || m[0].rm_eo != 3 ? 4 : 0);
	}
	int st;
	if (waitpid(pid, &st, 0) != pid) return -1;
	return WIFEXITED(st) ? WEXITSTATUS(st) : 128;
}

static int we(const char *s, int flags, const char *want)
{
	wordexp_t w;
	int r = wordexp(s, &w, flags);
	if (r || !want) return r;
	char buf[256] = "";
	for (size_t i = 0; i < w.we_wordc; i++) {
		if (i) strcat(buf, ",");
		strncat(buf, w.we_wordv[i], sizeof buf - strlen(buf) - 2);
	}
	wordfree(&w);
	return strcmp(buf, want) ? -1 : 0;
}

int main(void)
{
	/* --- regcomp: unterminated [. / [= must not read past the pattern */
	{
		regex_t re;
		char buf[] = "[[.\0.]]";
		CHECK(regcomp(&re, buf, 0) == REG_EBRACK, "[[. followed by .]] beyond NUL");
		char buf2[] = "[a-[=\0=]]";
		CHECK(regcomp(&re, buf2, REG_EXTENDED) == REG_EBRACK, "range end [= at NUL");
		long pg = sysconf(_SC_PAGESIZE);
		char *m = mmap(0, 2 * (size_t)pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (m != MAP_FAILED && !mprotect(m + pg, (size_t)pg, PROT_NONE)) {
			char *p = m + pg - 4;
			memcpy(p, "[[=", 4);
			CHECK(regcomp(&re, p, 0) == REG_EBRACK, "[[= at page end");
			memcpy(p, "[[.", 4);
			CHECK(regcomp(&re, p, REG_EXTENDED) == REG_EBRACK, "[[. at page end");
		}
		if (m != MAP_FAILED) munmap(m, 2 * (size_t)pg);
		CHECK(!regcomp(&re, "[[.a.]-c]", 0) && !regexec(&re, "b", 0, 0, 0), "[.a.] still works");
		regfree(&re);
	}

	/* --- bounded repetition of a nullable group: no extra empty
	 * iteration (both engines: "()\N" forces the backtracking one) */
	RX("(a*){1,2}", "aa", "(0,2)(0,2)");
	RX("(a*){1,2}()\\2", "aa", "(0,2)(0,2)(2,2)");
	RX("((a)|b*){1,2}", "a", "(0,1)(0,1)(0,1)");
	RX("((a)|b*){1,2}()\\3", "a", "(0,1)(0,1)(0,1)(1,1)");
	RX("(.*){1,2}", "xy", "(0,2)(0,2)");
	RX("(a*){0,3}b", "aab", "(0,3)(0,2)");
	RX("(a*)+", "aa", "(0,2)(0,2)");
	/* an empty extra iteration is still allowed when a back-reference
	 * needs it for the leftmost match */
	RX("(a*){1,2}b\\1", "aab", "(0,3)(2,2)");

	/* --- '*' over a group that can only match empty */
	RX("(a*)*b\\1", "b", "(0,1)(0,0)");
	RX("(a*)*b", "b", "(0,1)(0,0)");
	RX("(a*){0,2}b\\1", "b", "(0,1)(0,0)");
	RX("(a*)*", "aa", "(0,2)(0,2)");
	RX("(a*)*", "b", "(0,0)(0,0)");
	RX("(a*)*b\\1", "aabaa", "(0,5)(0,2)");

	/* --- nested nullable repetitions with a back-reference: empty
	 * iterations that change nothing a back-reference can see are not
	 * explored, so the backtracker stays within its budget */
	RX("(((|)+)+.)+\\1", "aab", "(0,2)(0,1)(0,0)(0,0)");
	RX("^(([a-z]* *)*)\\1$", "aaaaaaaaaa aaaaaaaaaa", "nomatch");
	RX("^(([a-z]* *)*)\\1$", "ab ab ", "(0,6)(0,3)(0,3)");

	/* --- the Pike VM keeps no per-thread state for the empty-iteration
	 * guards: 3000 nullable repetitions need a few MB, not 550 */
	CHECK_EQ_INT(many_nullable(3000), 0);

	/* --- REG_STARTEND: the character before rm_so counts for \b and \<
	 * in both engines */
	CHECK_EQ_STR(rx("\\bb", REG_EXTENDED, "ab", 1, 2), "nomatch");
	CHECK_EQ_STR(rx("\\bb()\\1", REG_EXTENDED, "ab", 1, 2), "nomatch");
	CHECK_EQ_STR(rx("\\<b()\\1", REG_EXTENDED, "ab", 1, 2), "nomatch");
	CHECK_EQ_STR(rx("\\Bb()\\1", REG_EXTENDED, "ab", 1, 2), "(1,2)(2,2)");
	CHECK_EQ_STR(rx("\\bb()\\1", REG_EXTENDED, " b", 1, 2), "(1,2)(2,2)");

	/* --- long patterns compile without deep recursion (in a thread
	 * with a small stack) */
	{
		pthread_attr_t a;
		pthread_t t;
		void *res = (void *)1;
		long_n = 20000;
		pthread_attr_init(&a);
		pthread_attr_setstacksize(&a, 256 * 1024);
		if (!pthread_create(&t, &a, long_patterns, 0)) pthread_join(t, &res);
		CHECK(!res, "20000-element concatenation/alternation in a 256 KiB thread");
		pthread_attr_destroy(&a);
	}

	/* --- strverscmp: a digit and a non-digit outside a digit run
	 * compare as in strcmp */
	CHECK(strverscmp("a", "1") > 0 && strverscmp("1", "a") < 0, "a vs 1");
	CHECK(strverscmp("file", "1file") > 0 && strverscmp("b", "9") > 0, "letters vs digits");
	CHECK(strverscmp("x.10", "x.9") > 0 && strverscmp("12", "1a") > 0 && strverscmp("a1", "a01") > 0 &&
	      strverscmp("000", "00") < 0 && strverscmp("1.0", "1.0") == 0, "digit runs");

	/* --- fnmatch: trailing backslash, escaped slash, [.c.] and [=c=] */
	CHECK(fnmatch("\\", "\\", 0) == FNM_NOMATCH && fnmatch("a\\", "a\\", 0) == FNM_NOMATCH &&
	      fnmatch("[a\\", "[a\\", 0) == FNM_NOMATCH && fnmatch("*\\", "x\\", FNM_PATHNAME) == FNM_NOMATCH,
	      "trailing backslash");
	CHECK(!fnmatch("a\\", "a\\", FNM_NOESCAPE) && !fnmatch("a\\\\", "a\\", 0), "escaped/literal backslash");
	CHECK(!fnmatch("a\\/b", "a/b", FNM_PATHNAME) && !fnmatch("*\\/*", "x/y", FNM_PATHNAME) &&
	      fnmatch("a\\/b", "a/c", FNM_PATHNAME) == FNM_NOMATCH, "escaped slash");
	CHECK(!fnmatch("[[.a.]]", "a", 0) && !fnmatch("[[=a=]]", "a", 0) && !fnmatch("[[.a.]-c]", "b", 0) &&
	      !fnmatch("x[[.].]]", "x]", 0) && fnmatch("[[.a.]]", "b", 0) == FNM_NOMATCH, "[.c.] [=c=]");
	CHECK(!fnmatch("[[.", "[[.", 0) && !fnmatch("[[=a", "[[=a", 0), "unterminated [. is literal");

	/* --- fnmatch in UTF-8: characters, not bytes */
	if (setlocale(LC_CTYPE, "C.UTF-8")) {
		const char *e = "\xc3\xa9", *E = "\xc3\x89";
		CHECK(!fnmatch("?", e, 0) && fnmatch("??", e, 0) == FNM_NOMATCH, "? is one character");
		CHECK(!fnmatch("[\xc3\xa9]", e, 0) && !fnmatch("[!a]", e, 0) && !fnmatch("[[:alpha:]]", e, 0) &&
		      !fnmatch("[\xc3\xa0-\xc3\xbc]", e, 0) && fnmatch("[!\xc3\xa9]", e, 0) == FNM_NOMATCH,
		      "brackets");
		CHECK(!fnmatch(E, e, FNM_CASEFOLD) && fnmatch(E, e, 0) == FNM_NOMATCH &&
		      !fnmatch("[\xc3\x89]", e, FNM_CASEFOLD), "FNM_CASEFOLD");
		CHECK(!fnmatch("*\xc3\xa9?", "a\xc3\xa9\xc3\xa9", 0) && !fnmatch("*?", e, 0) &&
		      fnmatch("*\xa9", e, 0) == FNM_NOMATCH, "star steps by characters");
		CHECK(!fnmatch("?", "\xe9", 0) && !fnmatch("\xe9*", "\xe9x", 0) && !fnmatch("[!a]", "\xe9", 0),
		      "undecodable bytes");
		/* regex back-references fold per character too */
		CHECK_EQ_STR(rx("(\xc3\xa9)\\1", REG_EXTENDED | REG_ICASE, "\xc3\xa9\xc3\x89", -1, -1), "(0,4)(0,2)");
		CHECK_EQ_STR(rx("(\xc3\xa9)\\1", REG_EXTENDED | REG_ICASE, "\xc3\xa9x", -1, -1), "nomatch");
		CHECK_EQ_STR(rx("(a)\\1", REG_EXTENDED | REG_ICASE, "aA", -1, -1), "(0,2)(0,1)");
		/* \<: a multibyte letter before rm_so is a word character */
		CHECK_EQ_STR(rx("\\<b()\\1", REG_EXTENDED, "\xc3\xa9" "b", 2, 3), "nomatch");
		setlocale(LC_CTYPE, "C");
	} else {
		SKIP("C.UTF-8 not available");
	}

	/* --- glob */
	{
		char dir[] = "audit_regex.d";
		char name[128], pat[512];
		glob_t g;
		mkdir(dir, 0700);
		memset(name, 0, sizeof name);
		strcpy(name, "audit_regex.d/");
		memset(name + strlen(name), 'a', 80);
		int fd = open(name, O_CREAT | O_WRONLY, 0600);
		if (fd >= 0) close(fd);
		strcpy(pat, "audit_regex.d/");
		for (int i = 0; i < 80; i++) strcat(pat, "[aA]");
		CHECK(!glob(pat, 0, 0, &g) && g.gl_pathc == 1 && !strcmp(g.gl_pathv[0], name),
		      "component longer than NAME_MAX");
		if (g.gl_pathc) globfree(&g);
		CHECK(glob("", 0, 0, &g) == GLOB_NOMATCH, "glob(\"\")");
		g.gl_offs = SIZE_MAX / sizeof(char *);
		CHECK(glob("audit_regex.d/a*", GLOB_DOOFFS, 0, &g) == GLOB_NOSPACE, "huge gl_offs");
		g.gl_offs = 2;
		CHECK(!glob("audit_regex.d/a*", GLOB_DOOFFS, 0, &g) && g.gl_pathc == 1 && !g.gl_pathv[0] &&
		      !g.gl_pathv[1] && !strcmp(g.gl_pathv[2], name) && !g.gl_pathv[3], "gl_offs");
		globfree(&g);
		unlink(name);
		rmdir(dir);
	}

	/* --- wordexp: WRDE_NOCMD sees command substitution everywhere */
	{
		const char *mark = "audit_regex.pwned";
		static const char *const bad[] = {
			"${x:-$(touch audit_regex.pwned)}",
			"${x:-`touch audit_regex.pwned`}",
			"\"${x:-$(touch audit_regex.pwned)}\"",
			"$(( $(touch audit_regex.pwned) 1 ))",
			"$((1+`touch audit_regex.pwned`))",
			"\"${x:-'$(touch audit_regex.pwned)'}\"",
			"\"${x:-'}\"$(touch audit_regex.pwned)\"'}\"",
			"${x:-${y:-$(touch audit_regex.pwned)}}",
			"${x:-<(touch audit_regex.pwned)}",
			/* bash decodes $'...' there, POSIX does not */
			"\"${x:-$'\\x60touch audit_regex.pwned\\x60'}\"",
			"${x:=a}${x@P}",
			"$((touch audit_regex.pwned) )",
			/* the shell removes backslash-newline before parsing */
			"\"$\\\n(touch audit_regex.pwned)\"",
			"\"${x:-$\\\n(touch audit_regex.pwned)}\"",
			/* bash's $[...]: single quotes inside do not quote */
			"$['$(touch audit_regex.pwned)']",
			/* bash performs process substitution in "${x/a/<(cmd)}" */
			"\"${x:-a<(touch audit_regex.pwned)}\"",
			"$(( ${x/a/>(touch audit_regex.pwned)} ))",
			"${x:=a}${x[0]@P}",
			"${x:=a}${!x@P}",
		};
		unlink(mark);
		for (size_t i = 0; i < sizeof bad / sizeof *bad; i++)
			CHECK(we(bad[i], WRDE_NOCMD, 0) == WRDE_CMDSUB, "WRDE_NOCMD: %s", bad[i]);
		CHECK(access(mark, F_OK) == -1, "no command ran");
		unlink(mark);
		CHECK(!we("${x:-hi} $((1+2)) 'a$(b)' \"$((3*(1+1)))\"", WRDE_NOCMD, "hi,3,a$(b),6"), "NOCMD accepts");
		/* POSIX.1-2024 $'...' is quoting: decoded to text, nothing runs */
		CHECK(!we("$'\\x60touch audit_regex.pwned\\x60'", WRDE_NOCMD, "`touch audit_regex.pwned`"),
		      "NOCMD accepts $'...' as quoted text");
		CHECK(access(mark, F_OK) == -1, "no command ran for $'...'");
		/* no process substitution in plain double quotes or arithmetic,
		 * and '@' is ${name@op} only right after the name */
		CHECK(!we("\"a<(b)\" \"x>(y)\" $((2<(2+1))) \"$((3>(2)))\"", WRDE_NOCMD, "a<(b),x>(y),1,1"),
		      "NOCMD accepts <( and >( where they are plain text");
		CHECK(!we("${audit_regex_unset:-me@x} \"${audit_regex_unset:-root@h}\"", WRDE_NOCMD, "me@x,root@h"),
		      "NOCMD accepts @x} in a default value");
		CHECK(!we("$(echo hi)", 0, "hi"), "command substitution without NOCMD");
		wordexp_t w;
		w.we_offs = SIZE_MAX / sizeof(char *);
		CHECK(wordexp("a b", &w, WRDE_DOOFFS) == WRDE_NOSPACE, "huge we_offs");
		w.we_offs = 1;
		CHECK(!wordexp("a b", &w, WRDE_DOOFFS) && w.we_wordc == 2 && !w.we_wordv[0] &&
		      !strcmp(w.we_wordv[1], "a") && !strcmp(w.we_wordv[2], "b") && !w.we_wordv[3], "we_offs");
		wordfree(&w);
	}
	return DONE();
}
