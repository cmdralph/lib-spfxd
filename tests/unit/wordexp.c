/* lib-spfxd test — wordexp: quoting, tilde, parameter, command and
 * arithmetic expansion, field splitting, pathname expansion, every flag
 * and error code, WRDE_NOCMD (which must never fork), values that try to
 * be evaluated (bash's recursive arithmetic), and memory on errors.  Where
 * POSIX and glibc differ, this checks POSIX (see src/misc/wordexp.c). */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <locale.h>
#include <pwd.h>
#include <signal.h>
#include <stdint.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wordexp.h>
#include "t.h"

/* the words as "<w1><w2>..." */
static char *show(const wordexp_t *w)
{
	size_t n = 1;
	for (size_t i = 0; i < w->we_wordc; i++) n += strlen(w->we_wordv[w->we_offs + i]) + 2;
	char *s = malloc(n), *p = s;
	for (size_t i = 0; i < w->we_wordc; i++) p += sprintf(p, "<%s>", w->we_wordv[w->we_offs + i]);
	*p = 0;
	return s;
}

static void ok(int line, const char *s, int flags, const char *want)
{
	wordexp_t w;
	int r = wordexp(s, &w, flags);
	CHECK(!r, "line %d: [%s] %#x -> %d", line, s, flags, r);
	if (r) return;
	char *got = show(&w);
	CHECK(!strcmp(got, want), "line %d: [%s] %#x -> %s, expected %s", line, s, flags, got, want);
	free(got);
	wordfree(&w);
}

static void err(int line, const char *s, int flags, int code)
{
	wordexp_t w;
	int r = wordexp(s, &w, flags);
	CHECK(r == code, "line %d: [%s] %#x -> %d, expected %d", line, s, flags, r, code);
	if (!r) wordfree(&w);
}

#define OK(s, f, want) ok(__LINE__, s, f, want)
#define ERR(s, f, code) err(__LINE__, s, f, code)

/* s with a, n times, before and b, m times, after */
static char *rep(const char *a, size_t n, const char *s, const char *b, size_t m)
{
	size_t la = strlen(a), lb = strlen(b), ls = strlen(s);
	char *r = malloc(la * n + ls + lb * m + 1), *p = r;
	for (size_t i = 0; i < n; i++, p += la) memcpy(p, a, la);
	memcpy(p, s, ls);
	p += ls;
	for (size_t i = 0; i < m; i++, p += lb) memcpy(p, b, lb);
	*p = 0;
	return r;
}

static volatile sig_atomic_t children;
static void on_chld(int sig) { children++; }

static int nfds(void)
{
	int n = 0;
	for (int i = 0; i < 1024; i++)
		if (fcntl(i, F_GETFD) >= 0) n++;
	return n;
}

static int exists(const char *p)
{
	struct stat st;
	return !lstat(p, &st);
}

static long rss_kb(void)
{
	long size = 0, res = 0;
	FILE *f = fopen("/proc/self/statm", "r");
	if (f) {
		if (fscanf(f, "%ld %ld", &size, &res) != 2) res = 0;
		fclose(f);
	}
	return res * (sysconf(_SC_PAGESIZE) / 1024);
}

/* run wordexp with stderr going to a file; returns what was written */
static char errbuf[4096];
static const char *stderr_of(const char *s, int flags, int *r)
{
	char name[] = "wordexp.err.XXXXXX";
	int fd = mkstemp(name), save = dup(2);
	wordexp_t w;
	unlink(name);
	fflush(stderr);
	dup2(fd, 2);
	*r = wordexp(s, &w, flags);
	if (!*r) wordfree(&w);
	fflush(stderr);
	dup2(save, 2);
	close(save);
	ssize_t k = pread(fd, errbuf, sizeof errbuf - 1, 0);
	errbuf[k > 0 ? k : 0] = 0;
	close(fd);
	return errbuf;
}

/* Run this program again with arguments, for the positional parameters
 * (under qemu through $RUN). */
static int rerun(const char *self, char *const args[])
{
	pid_t pid = fork();
	int st;
	if (!pid) {
		char *av[64];
		int n = 0;
		char *run = getenv("RUN");
		if (run && *run) {
			run = strdup(run);
			for (char *s = run, *t; (t = strtok_r(s, " ", &s)) && n < 20;) av[n++] = t;
			av[n++] = (char *)"-0";
			av[n++] = (char *)self;
		}
		av[n++] = (char *)self;
		for (int i = 0; args[i] && n < 62; i++) av[n++] = args[i];
		av[n] = 0;
		if (run && *run) execvp(av[0], av);
		else execv(self, av);
		_exit(126);
	}
	if (pid < 0 || waitpid(pid, &st, 0) != pid) return -1;
	return WIFEXITED(st) ? WEXITSTATUS(st) : 128;
}

/* in the re-run: $0 $1 ... "$@" "$*" with the arguments
 * --params "a b" "" "c*d" -x */
static int params(char *argv0)
{
	char *want = malloc(strlen(argv0) + 3);
	sprintf(want, "<%s>", argv0);
	OK("\"$0\"", 0, want);
	OK("$# ${#} ${#@} ${#*}", 0, "<5><5><5><5>");
	OK("$1", 0, "<--params>");
	OK("$2 \"$2\" $3 \"$3\" $4 $5", 0, "<a><b><a b><><c*d><-x>");
	OK("$10 ${10} ${1}0 $9", 0, "<--params0><--params0>");
	OK("$@", 0, "<--params><a><b><c*d><-x>");
	OK("$*", 0, "<--params><a><b><c*d><-x>");
	OK("\"$@\"", 0, "<--params><a b><><c*d><-x>");
	OK("\"x$@y\"", 0, "<x--params><a b><><c*d><-xy>");
	OK("\"$*\"", 0, "<--params a b  c*d -x>");
	setenv("IFS", ":", 1);
	OK("\"$*\"", 0, "<--params:a b::c*d:-x>");
	OK("$*", 0, "<--params><a b><c*d><-x>");
	setenv("IFS", "", 1);
	OK("\"$*\"", 0, "<--paramsa bc*d-x>");
	unsetenv("IFS");
	OK("${#2} ${2%b} ${3:-empty} ${3-unset} ${6-unset} ${6:+set} ${2:+set}", 0,
	   "<3><a><empty><unset><set>");
	ERR("$6", WRDE_UNDEF, WRDE_BADVAL);
	OK("$5 $@ $*", WRDE_UNDEF, "<-x><--params><a><b><c*d><-x><--params><a><b><c*d><-x>");
	unsetenv("WE_JOIN");
	OK("${WE_JOIN:=$@}", 0, "<--params><a><b><c*d><-x>");
	CHECK_EQ_STR(getenv("WE_JOIN"), "--params a b  c*d -x");
	/* the pattern forms (unspecified for $@ and $*) work on "$*" */
	OK("${@%x} ${*#--}", 0, "<--params><a><b><c*d><-><params><a><b><c*d><-x>");
	free(want);
	return DONE();
}

/* in the re-runs with --colon "a" ":b" and --colon "a:" ":b": with IFS=:
 * each positional parameter is split on its own, so ":b" gives an empty
 * field before b (XCU 2.5.2) */
static int colon(void)
{
	setenv("IFS", ":", 1);
	OK("$@", 0, "<--colon><a><><b>");
	OK("$*", 0, "<--colon><a><><b>");
	OK("x$@y", 0, "<x--colon><a><><by>");
	setenv("IFS", " :", 1);
	OK("$@", 0, "<--colon><a><><b>");
	unsetenv("IFS");
	OK("$# $3", 0, "<3><:b>");
	return DONE();
}

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "--params")) return params(argv[0]);
	if (argc > 1 && !strcmp(argv[1], "--colon")) return colon();
	int emulated = getenv("SPFXD_EMULATED") != 0;
	char *self = realpath(argv[0], 0);
	char dir[64], buf[256];
	wordexp_t w;
	int r;

	struct sigaction sa = { .sa_handler = on_chld, .sa_flags = SA_RESTART };
	sigaction(SIGCHLD, &sa, 0);
	unsetenv("IFS");
	setenv("HOME", "/home/wt", 1);
	snprintf(dir, sizeof dir, "wordexp.tmp.%ld", (long)getpid());
	CHECK(!mkdir(dir, 0700) && !chdir(dir), "temporary directory");

	/* --- words and quoting */
	OK("hello world", 0, "<hello><world>");
	OK("  a\t b  ", 0, "<a><b>");
	OK("", 0, "");
	OK(" \t ", 0, "");
	OK("'a b' \"c d\" e\\ f", 0, "<a b><c d><e f>");
	OK("a\"b\"c'd'e", 0, "<abcde>");
	OK("\"\" '' a\"\" ''b", 0, "<><><a><b>");
	OK("\"a\\$b\" \"a\\`b\" \"a\\\"b\" \"a\\\\b\" \"a\\b\" \"a\\'\"", 0, "<a$b><a`b><a\"b><a\\b><a\\b><a\\'>");
	OK("'a\\b' a\\\\b \\a \\'", 0, "<a\\b><a\\b><a><'>");
	OK("\"a\\\nb\" a\\\nb '\\\n'", 0, "<ab><ab><\\\n>");     /* line continuation */
	OK("'a\nb' \"c\nd\"", 0, "<a\nb><c\nd>");
	OK("\"a|b&c;d<e>f(g)h{i}\" 'j|k' l\\&m", 0, "<a|b&c;d<e>f(g)h{i}><j|k><l&m>");
	OK("$ a$ $/ \"$\" $% $=", 0, "<$><a$><$/><$><$%><$=>");
	OK("$'x' $\"y\"", 0, "<x><$y>");      /* POSIX.1-2024 $'...'; $" is unspecified */
	OK("a#b #c a~b", 0, "<a#b><#c><a~b>");
	OK("\"'\" '\"' \"a'b'c\"", 0, "<'><\"><a'b'c>");

	/* --- unquoted shell operators */
	static const char *const bad[] = { "a|b", "a&b", "a;b", "a<b", "a>b", "a(b", "a)b", "x{y}", "{", "}",
	                                   "a\nb", "${HOME}}", "\"a\"|b", "$((1)))" };
	for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) ERR(bad[i], 0, WRDE_BADCHAR);
	OK("${WE_UNS:-a|b;c<d>e(f)g{h}", 0, "<a|b;c<d>e(f)g{h>");
	OK("$((1|2)) $((6&3)) $((1<2)) $((2>1))", 0, "<3><2><1><1>");

	/* --- unterminated and malformed */
	static const char *const syn[] = { "'a", "\"a", "a\\", "\"a\\", "${a", "${a:-b", "${a:-'b}", "$(a", "\"$(a\"",
	                                   "$((1", "$((1)", "`a", "\"`a\"", "${}", "${:-a}", "${a:}", "${a/b/c}",
	                                   "${a@P}", "${!a}", "${a[1]}", "${a:1}", "${1:=x}", "${#:=x}", "${@=x}",
	                                   "${#a:-b}", "$(echo ')", "$(echo \")" };
	for (size_t i = 0; i < sizeof syn / sizeof *syn; i++) ERR(syn[i], 0, WRDE_SYNTAX);

	/* --- tilde */
	OK("~ ~/x ~/ ~//", 0, "</home/wt></home/wt/x></home/wt/></home/wt//>");
	OK("a~ '~' \"~\" \\~ ~\"/x\" ~\\/x", 0, "<a~><~><~><~><~/x><~/x>");
	OK("~\"root\" ~'root'/x", 0, "<~root><~root/x>");
	OK("~nosuchuser_wexyz/a ~nosuchuser_wexyz", 0, "<~nosuchuser_wexyz/a><~nosuchuser_wexyz>");
	OK("${WE_UNS:-~/d} \"${WE_UNS:-~}\" ${WE_UNS:-x~}", 0, "</home/wt/d><~><x~>");
	OK("x=~/y ~:x", 0, "<x=~/y><~:x>");
	setenv("HOME", "/h o*me", 1);
	OK("~ ~/a", 0, "</h o*me></h o*me/a>");       /* as if quoted */
	setenv("HOME", "", 1);
	OK("~/a", 0, "</a>");
	struct passwd *pw = getpwnam("root");
	if (pw) {
		snprintf(buf, sizeof buf, "<%s/x>", pw->pw_dir);
		OK("~root/x", 0, buf);
	}
	unsetenv("HOME");
	pw = getpwuid(getuid());
	if (pw) {
		snprintf(buf, sizeof buf, "<%s>", pw->pw_dir);
		OK("~", 0, buf);
	}
	setenv("HOME", "/home/wt", 1);
	{
		char *u = rep("u", 5000, "", "", 0), *s = malloc(5003);
		sprintf(s, "~%s", u);
		wordexp_t lw;
		CHECK(!wordexp(s, &lw, 0) && lw.we_wordc == 1 && !strcmp(lw.we_wordv[0], s), "long ~user");
		wordfree(&lw);
		free(u);
		free(s);
	}

	/* --- parameters */
	setenv("WX", "a b  c", 1);
	setenv("E", "", 1);
	setenv("N", "12", 1);
	setenv("P", "a*b", 1);
	setenv("Q", "x:y::z", 1);
	unsetenv("UNS");
	OK("$WX \"$WX\" ${WX}x x${WX}y", 0, "<a><b><c><a b  c><a><b><cx><xa><b><cy>");
	OK("$N$N $Nx ${N}x", 0, "<1212><12x>");
	OK("$E", 0, "");
	OK("\"$E\" $E\"\" \"${E}\"", 0, "<><><>");
	OK("$E $E x a$E", 0, "<x><a>");
	OK("${N:-d} ${UNS:-d} ${E:-d} ${E-d} ${UNS-d}", 0, "<12><d><d><d>");
	OK("${UNS:+x} ${N:+x} ${E:+x} ${E+x} ${N+$N}", 0, "<x><x><12>");
	OK("${UNS:-$N} ${UNS:-\"$WX\"} ${UNS:-$WX} ${UNS:-'a b'}", 0, "<12><a b  c><a><b><c><a b>");
	OK("\"${UNS:-$WX}\" \"${UNS:-'q'}\" \"${UNS:-\"q r\"}\"", 0, "<a b  c><'q'><q r>");
	OK("${UNS:-a  b} ${UNS:-\"\"} ${UNS:-''}", 0, "<a><b><><>");
	OK("\"${N:+}\" ${N:+} \"${UNS:+x}\"", 0, "<><>");
	OK("\"${UNS:-\"}\"}\" \"${UNS:-\\}}\" ${UNS:-\\}}", 0, "<}><}><}>");
	OK("${#WX} ${#UNS} ${#E} ${#N}", 0, "<6><0><0><2>");
	OK("${P%b} ${P%%b} ${P#a} ${P##a}", 0, "<a*><a*><*b><*b>");
	OK("${P%\\*b} ${P%'*b'} ${P%\"*b\"} \"${P%*b}\" \"${P%'*b'}\"", 0, "<a><a><a><a*><a>");
	OK("${Q%:*} ${Q%%:*} ${Q#*:} ${Q##*:}", 0, "<x:y:><x><y::z><z>");
	OK("\"${Q#'x'}\" \"${Q#\"x\"}\" ${Q#$UNS}", 0, "<:y::z><:y::z><x:y::z>");
	OK("${Q#*} ${Q##*} ${Q%*} ${Q%%*}", 0, "<x:y::z><x:y::z>");
	OK("${Q#[a-x]} ${Q%[!z]} ${Q%?} ${Q#??}", 0, "<:y::z><x:y::z><x:y::><y::z>");
	setenv("PX", "*:", 1);
	OK("${Q#$PX} ${Q#\"$PX\"} ${Q##$PX}", 0, "<y::z><x:y::z><z>");
	OK("${UNS#x} ${UNS%%*}", 0, "");
	/* := assigns with setenv */
	unsetenv("NEWV");
	OK("${NEWV:=a b} $NEWV", 0, "<a><b><a><b>");
	CHECK_EQ_STR(getenv("NEWV"), "a b");
	unsetenv("NEWV2");
	OK("\"${NEWV2=x  y}\"", 0, "<x  y>");
	CHECK_EQ_STR(getenv("NEWV2"), "x  y");
	setenv("EMP", "", 1);
	OK("${EMP=x}", 0, "");
	CHECK_EQ_STR(getenv("EMP"), "");
	OK("${EMP:=y}", 0, "<y>");
	CHECK_EQ_STR(getenv("EMP"), "y");
	unsetenv("NEWV3");
	unsetenv("NEWV4");
	OK("${NEWV3:=~/h} ${NEWV4:=$((2+3))'x'}", 0, "</home/wt/h><5x>");
	CHECK_EQ_STR(getenv("NEWV3"), "/home/wt/h");
	CHECK_EQ_STR(getenv("NEWV4"), "5x");
	/* ? and :? */
	ERR("${UNS?}", 0, WRDE_BADVAL);
	ERR("${UNS:?msg}", 0, WRDE_BADVAL);
	ERR("${E:?}", 0, WRDE_BADVAL);
	ERR("a b ${UNS?}", 0, WRDE_BADVAL);
	OK("${E?} ${N:?x} ${N?}", 0, "<12><12>");
	/* long names: no fixed-size buffers */
	{
		char *name = rep("V", 3000, "", "", 0), *s = malloc(4 * 3000 + 64);
		setenv(name, "5", 1);
		sprintf(s, "$%s ${%s} $((%s+1)) ${#%s}", name, name, name, name);
		OK(s, 0, "<5><5><6><1>");
		unsetenv(name);
		free(name);
		free(s);
	}

	/* --- special parameters (no arguments here: $# is 0) */
	OK("$# ${#} $? ${?} ${#?} ${#-}", 0, "<0><0><0><0><1><0>");
	OK("$- \"$-\" $! \"$!\"", 0, "<><>");
	snprintf(buf, sizeof buf, "<%ld><%ld>", (long)getpid(), (long)getpid());
	OK("$$ ${$}", 0, buf);
	snprintf(buf, sizeof buf, "<%s>", argv[0]);
	OK("\"$0\"", 0, buf);
	OK("\"$@\" $@ $* $1 ${10}", 0, "");
	OK("\"$*\" \"a$@b\" ${#@} ${#*}", 0, "<><ab><0><0>");

	/* --- WRDE_UNDEF, WRDE_BADVAL, WRDE_SHOWERR */
	ERR("$UNS", WRDE_UNDEF, WRDE_BADVAL);
	ERR("${UNS}", WRDE_UNDEF, WRDE_BADVAL);
	ERR("\"$UNS\"", WRDE_UNDEF, WRDE_BADVAL);
	ERR("${#UNS}", WRDE_UNDEF, WRDE_BADVAL);
	ERR("${UNS%x}", WRDE_UNDEF, WRDE_BADVAL);
	ERR("$((UNS+1))", WRDE_UNDEF, WRDE_BADVAL);
	ERR("$9", WRDE_UNDEF, WRDE_BADVAL);
	ERR("$!", WRDE_UNDEF, WRDE_BADVAL);
	OK("${UNS-a} ${UNS:-b} ${UNS+c} ${UNS:+d} $E \"$@\" $* $# $?", WRDE_UNDEF, "<a><b><0><0>");
	unsetenv("UNDEFA");
	OK("${UNDEFA:=z} $UNDEFA", WRDE_UNDEF, "<z><z>");
	OK("$UNS", 0, "");
	CHECK_EQ_STR(stderr_of("${UNS:?boom $N}", 0, &r), "");
	CHECK(r == WRDE_BADVAL, "no SHOWERR: BADVAL");
	CHECK_EQ_STR(stderr_of("${UNS:?boom $N}", WRDE_SHOWERR, &r), "UNS: boom 12\n");
	CHECK(r == WRDE_BADVAL, "SHOWERR: BADVAL");
	CHECK_EQ_STR(stderr_of("${E:?}", WRDE_SHOWERR, &r), "E: parameter null or not set\n");
	CHECK_EQ_STR(stderr_of("$(echo err >&2; echo out)", 0, &r), "");
	CHECK_EQ_STR(stderr_of("$(echo err >&2; echo out)", WRDE_SHOWERR, &r), "err\n");
	CHECK_EQ_STR(stderr_of("$(nosuchcommand_wexyz)", 0, &r), "");
	CHECK(!r, "a failing command is not an error");

	/* --- arithmetic */
	static const char *const ar[][2] = {
		{ "1+2*3", "7" }, { "(1+2)*3", "9" }, { "7/2", "3" }, { "-7/2", "-3" }, { "-7%2", "-1" },
		{ "7%-2", "1" }, { "0x10", "16" }, { "0X1f", "31" }, { "010", "8" }, { "0", "0" }, { "00", "0" },
		{ "1<<3", "8" }, { "256>>2", "64" }, { "-8>>1", "-4" }, { "-1>>63", "-1" },
		{ "1<<63", "-9223372036854775808" }, { "1<<64", "1" }, { "1<<-1", "-9223372036854775808" },
		{ "1<2", "1" }, { "2<=2", "1" }, { "3>4", "0" }, { "3>=4", "0" }, { "-1<0", "1" },
		{ "1==1", "1" }, { "1!=1", "0" }, { "5&3", "1" }, { "5^3", "6" }, { "5|3", "7" },
		{ "1&&0", "0" }, { "1||0", "1" }, { "0||0", "0" }, { "2&&3", "1" }, { "1?2:3", "2" },
		{ "0?2:3", "3" }, { "0?1:0?2:3", "3" }, { "1?0?4:5:6", "5" }, { "~0", "-1" }, { "~5", "-6" },
		{ "!0", "1" }, { "!5", "0" }, { "-3", "-3" }, { "+3", "3" }, { "- -3", "3" }, { "--3", "3" },
		{ "!!7", "1" }, { "-(2+3)", "-5" }, { "1+2<<1", "6" }, { "1<<2+1", "8" }, { "1<2==1", "1" },
		{ "6&3|8", "10" }, { "6^3&1", "7" }, { "1||0&&0", "1" }, { "2*3%4", "2" }, { "10-2-3", "5" },
		{ "100/10/5", "2" }, { "2>1?10:20", "10" }, { "  42  ", "42" }, { "1\n+\t1", "2" },
		{ "(((((1)))))", "1" }, { "!0+1", "2" }, { "-2*-3", "6" }, { "1 - -1", "2" },
		{ "9223372036854775807+1", "-9223372036854775808" },
		{ "-9223372036854775807-1", "-9223372036854775808" },
		{ "-9223372036854775808", "-9223372036854775808" },
		{ "9223372036854775808", "-9223372036854775808" },
		{ "18446744073709551615", "-1" }, { "0xffffffffffffffff", "-1" },
		{ "9223372036854775807*2", "-2" }, { "(-9223372036854775807-1)%-1", "0" },
		{ "(-9223372036854775807-1)*-1", "-9223372036854775808" }, { "-5%-1", "0" }, { "7/-1", "-7" },
		{ "AN*2", "24" }, { "AS+1", "-4" }, { "AH+AO", "24" }, { "AP", "3" }, { "AE", "0" },
		{ "AU", "0" }, { "AN+AU+AE", "12" }, { "$AN+1", "13" }, { "${AN}0", "120" },
		{ "$((AN))+1", "13" }, { "${AU:-4}*2", "8" }, { "$AB", "2" }, { "$#+1", "1" },
		{ "AN>AS?AN:AS", "12" }, { "AX8", "-1" },
	};
	setenv("AN", "12", 1);
	setenv("AS", " -5 ", 1);
	setenv("AH", "0x10", 1);
	setenv("AO", "010", 1);
	setenv("AP", "+3", 1);
	setenv("AE", "", 1);
	setenv("AB", "1+1", 1);
	setenv("AX8", "\t-0x1\n", 1);
	unsetenv("AU");
	for (size_t i = 0; i < sizeof ar / sizeof *ar; i++) {
		char *s = malloc(strlen(ar[i][0]) + 6), *want = malloc(strlen(ar[i][1]) + 3);
		sprintf(s, "$((%s))", ar[i][0]);
		sprintf(want, "<%s>", ar[i][1]);
		ok(__LINE__, s, 0, want);
		free(s);
		free(want);
	}
	OK("\"$((1+1))\" $(( 1 + (2) )) $((2))$((3))", 0, "<2><3><23>");
	/* assignment operators */
	unsetenv("AV");
	OK("$((AV=5)) $((AV+=2)) $((AV-=1)) $((AV*=3)) $((AV/=4)) $((AV%=3)) $((AV<<=4)) $((AV>>=2))"
	   " $((AV&=6)) $((AV|=3)) $((AV^=5)) $AV", 0, "<5><7><6><18><4><1><16><4><4><7><2><2>");
	CHECK_EQ_STR(getenv("AV"), "2");
	unsetenv("AW");
	unsetenv("AY");
	OK("$((AW=AY=3)) $(((AV=9)+1)) $((AV = 4)) $((AV+=AV))", 0, "<3><10><4><8>");
	CHECK(getenv("AW") && getenv("AY") && !strcmp(getenv("AW"), "3") && !strcmp(getenv("AY"), "3"), "a=b=3");
	/* && || ?: do not evaluate the other side */
	unsetenv("SC");
	OK("$((0&&(SC=1))) $((1||(SC=1)))", 0, "<0><1>");
	CHECK(!getenv("SC"), "short-circuit: no assignment");
	OK("$((1&&(SC=2))) $((0?(SC=3):4)) $((1?5:(SC=6)))", 0, "<1><4><5>");
	CHECK_EQ_STR(getenv("SC"), "2");
	OK("$((1||1/0)) $((0&&1/0)) $((0?1/0:2)) $((1?2:1%0)) $((0&&AB)) $((0&&(AV/=0)))", 0, "<1><0><2><2><0><0>");
	/* errors */
	static const char *const arbad[] = {
		"1/0", "1%0", "(-9223372036854775807-1)/-1", "", "  ", "1+", "+", "(1", "1 2", "1,2",
		"08", "09", "0x", "1a", "0x1g", "a b", "99999999999999999999", "0x10000000000000000",
		"1=2", "AN=", "=1", "1?2", "1?2:", "x[1]", "'1'", "\"1\"", "1++", "AN++", "AV/=0", "AV%=0",
		"(AN)=1", "AN+1=2", "1 ? 2 : 3 : 4", "$AN$AN$", "\\1", "AB", "AR", "AA", "$AA", "A8", "AW2",
		"AN=AB", "1+AB",
	};
	setenv("AR", "AN", 1);                         /* a name, not a number */
	setenv("AA", "a[$(touch F)]", 1);
	setenv("A8", "08", 1);
	setenv("AW2", "5 5", 1);
	for (size_t i = 0; i < sizeof arbad / sizeof *arbad; i++) {
		char *s = malloc(strlen(arbad[i]) + 6);
		sprintf(s, "$((%s))", arbad[i]);
		err(__LINE__, s, 0, WRDE_SYNTAX);
		free(s);
	}
	CHECK_EQ_STR(getenv("AN"), "12");
	/* arithmetic results are field-split */
	setenv("IFS", "1", 1);
	OK("$((101)) \"$((101))\"", 0, "<><0><101>");
	unsetenv("IFS");
	/* nesting */
	{
		char *in = rep("(", 150, "1", ")", 150), *s = malloc(strlen(in) + 6);
		sprintf(s, "$((%s))", in);
		OK(s, 0, "<1>");
		free(in);
		free(s);
		in = rep("(", 1000, "1", ")", 1000), s = malloc(strlen(in) + 6);
		sprintf(s, "$((%s))", in);
		ERR(s, 0, WRDE_SYNTAX);
		free(in);
		free(s);
		in = rep("-", 100000, "1", "", 0), s = malloc(strlen(in) + 6);
		sprintf(s, "$((%s))", in);
		ERR(s, 0, WRDE_SYNTAX);
		free(in);
		free(s);
		in = rep("!", 150, "0", "", 0), s = malloc(strlen(in) + 6);
		sprintf(s, "$((%s))", in);
		OK(s, 0, "<0>");
		free(in);
		free(s);
		s = rep("$((", 150, "7", "))", 150);
		OK(s, 0, "<7>");
		free(s);
		s = rep("$((", 1000, "7", "))", 1000);
		ERR(s, 0, WRDE_SYNTAX);
		free(s);
		in = rep("1+", 100000, "1", "", 0);
		s = rep("$((1+", 1, in, "))", 1);
		OK(s, 0, "<100002>");
		free(in);
		free(s);
	}

	/* --- field splitting */
	setenv("V1", " a  b ", 1);
	setenv("V2", ":a::b:", 1);
	setenv("V3", " :a: :b: ", 1);
	setenv("V4", "a:b", 1);
	setenv("V5", "a:", 1);
	setenv("V6", ":", 1);
	OK("$V1 $V2 $V3 $V4 x$V2 \"\"$V1", 0, "<a><b><:a::b:><:a:><:b:><a:b><x:a::b:><><a><b>");
	setenv("IFS", ":", 1);
	OK("$V1", 0, "< a  b >");
	OK("$V2", 0, "<><a><><b>");
	OK("$V3", 0, "< ><a>< ><b>< >");
	OK("$V4 x$V2 ${V2}y", 0, "<a><b><x><a><><b><><a><><b><y>");
	OK("a:b \"$V2\" $V5\"\" $V6 $V5", 0, "<a:b><:a::b:><a><><><a>");
	OK("$(echo a:b) $((1)):$((2))", 0, "<a><b><1:2>");
	setenv("IFS", " :", 1);
	OK("$V1 $V2", 0, "<a><b><><a><><b>");
	OK("$V3", 0, "<><a><><b>");
	OK("x$V2 ${V2}y", 0, "<x><a><><b><><a><><b><y>");
	setenv("V7", "a :b", 1);
	setenv("V8", "a: :b", 1);
	setenv("V9", " : ", 1);
	OK("$V7 $V8 $V9", 0, "<a><b><a><><b><>");
	setenv("IFS", "", 1);
	OK("$V1 $V2 $V3", 0, "< a  b ><:a::b:>< :a: :b: >");
	setenv("IFS", "\n", 1);
	setenv("V10", "a b\nc\n\nd", 1);
	OK("$V10", 0, "<a b><c><d>");
	setenv("IFS", "x", 1);
	OK("axb ${UNS:-cxd}", 0, "<axb><c><d>");
	unsetenv("IFS");

	/* --- pathname expansion */
	mkdir("g", 0700);
	static const char *const files[] = { "g/ab", "g/ac", "g/a*", "g/b", "g/.h", "g/x y" };
	for (size_t i = 0; i < sizeof files / sizeof *files; i++) close(open(files[i], O_WRONLY | O_CREAT, 0600));
	OK("g/a*", 0, "<g/a*><g/ab><g/ac>");
	OK("'g/a*' g/'a*' g/a\\* \"g/a*\"", 0, "<g/a*><g/a*><g/a*><g/a*>");
	OK("\"g/a\"* g/a?", 0, "<g/a*><g/ab><g/ac><g/a*><g/ab><g/ac>");
	OK("g/z* 'g/z'* g/z?", 0, "<g/z*><g/z*><g/z?>");
	OK("g/[ab] g/\\[ab] 'g/[ab]' g/a[*] g/[\"a\"]?", 0, "<g/b><g/[ab]><g/[ab]><g/a*><g/a*><g/ab><g/ac>");
	OK("g/*", 0, "<g/a*><g/ab><g/ac><g/b><g/x y>");
	OK("g/x* g/x\\ * \"g/x \"?", 0, "<g/x y><g/x y><g/x y>");
	setenv("GP", "g/a?", 1);
	setenv("GS", "g/a? g/b", 1);
	setenv("GN", "g/n*", 1);
	OK("$GP \"$GP\" $GS $GN", 0, "<g/a*><g/ab><g/ac><g/a?><g/a*><g/ab><g/ac><g/b><g/n*>");
	OK("${UNS:-g/b*} ${UNS:-'g/b*'} ${UNS:-g/\"b\"*}", 0, "<g/b><g/b*><g/b>");
	OK("$(echo 'g/a*') \"$(echo 'g/a*')\"", 0, "<g/a*><g/ab><g/ac><g/a*>");
	OK("~/* ${HOME}/nosuch*", 0, "</home/wt/*></home/wt/nosuch*>");

	/* --- command substitution */
	OK("$(echo hi there) \"$(echo hi there)\" `echo q`", 0, "<hi><there><hi there><q>");
	OK("$(printf 'a\\n\\n\\n')x \"$(printf 'a\\n\\nb\\n\\n')\" $(printf 'a\\n\\nb\\n')", 0, "<ax><a\n\nb><a><b>");
	OK("\"$(printf 'a\\000b\\000')\"", 0, "<ab>");
	OK("$(exit 3) \"$(exit 3)\" x$(true)y", 0, "<><xy>");
	OK("$(echo $(echo nested)) $(echo ')') $(echo \"(\") $(echo '`') \"$(echo \"a  b\")\"", 0,
	   "<nested><)><(><`><a  b>");
	OK("$(echo a #c)\n) $(echo a#b) $(echo \\#x)", 0, "<a><a#b><#x>");
	OK("$( (echo sub) ) $((echo sub) ) \"$((printf '%s\\n' 'a  b') )\" $((cd /; echo $PWD) )", 0, "<sub><sub><a  b></>");
	OK("$(case x in (x) echo c;; esac)", 0, "<c>");
	OK("$(echo ${N} ${N:-')'} \"${N%2}\")", 0, "<12><12><1>");
	setenv("BQ", "v", 1);
	OK("`echo \\$BQ` `echo \\\\$BQ` `echo a\\`echo b\\`` \"`echo \\\"q\\\"`\" `printf %s '\\x'`", 0,
	   "<v><$BQ><ab><q><\\x>");
	OK("`echo a\\\nb`", 0, "<ab>");
	OK("$((1+$(echo 2))) $((`echo 2`*3)) ${UNS:-$(echo dflt)}", 0, "<3><6><dflt>");
	setenv("CV", "cv1", 1);
	unsetenv("CW");
	OK("$(echo $CV) ${CW:=assigned} $(echo $CW)", 0, "<cv1><assigned><assigned>");
	{
		/* stdin is the caller's */
		int p[2], save = dup(0);
		if (!pipe(p)) {
			write(p[1], "from stdin\n", 11);
			close(p[1]);
			dup2(p[0], 0);
			close(p[0]);
			OK("\"$(cat)\"", 0, "<from stdin>");
			dup2(save, 0);
		}
		close(save);
		/* long output */
		CHECK(!wordexp("$(printf '%0200000d' 0)", &w, 0) && w.we_wordc == 1 &&
		      strlen(w.we_wordv[0]) == 200000 && strspn(w.we_wordv[0], "0") == 200000, "200000 bytes of output");
		wordfree(&w);
		/* no descriptor is left open, no child unreaped */
		int before = nfds();
		for (int i = 0; i < 20; i++) {
			ERR("$(echo a) ${UNS?}", 0, WRDE_BADVAL);
			OK("$(echo a)`echo b`", 0, "<ab>");
		}
		CHECK(nfds() == before, "descriptors: %d before, %d after", before, nfds());
		CHECK(waitpid(-1, 0, WNOHANG) == -1 && errno == ECHILD, "children reaped");
	}

	/* --- WRDE_NOCMD: refused everywhere, before anything runs */
	{
		static const char *const nocmd[] = {
			"$(touch F)", "`touch F`", "\"$(touch F)\"", "\"`touch F`\"", "x$(", "$(", "`",
			"${N:-$(touch F)}", "${UNS-`touch F`}", "${N:+x} ${UNS-$(touch F)}", "$(( $(touch F) ))",
			"$((1+`touch F`))", "$((touch F) )", "$( (touch F) )", "${N#$(touch F)}", "${UNS:=$(touch F)}",
			"${UNS:?$(touch F)}", "\"${N:-$(touch F)}\"", "\\\\$(touch F)", "${x:-${y:-${z:-`touch F`}}}",
			"\"$\\\n(touch F)\"", "$\\\n(touch F)", "'a' $(touch F) 'b'", "${UNS3:=a} $(touch F)",
			/* bash spellings (from the audit of the shell-based version) */
			"${x:-$(touch F)}", "${x:-`touch F`}", "\"${x:-$(touch F)}\"", "$(( $(touch F) 1 ))",
			"\"${x:-'$(touch F)'}\"", "\"${x:-'}\"$(touch F)\"'}\"", "${x:-${y:-$(touch F)}}",
			"${x:-<(touch F)}", "\"${x:-$'\\x60touch F\\x60'}\"", "${x:=a}${x@P}", "\"${x:-$\\\n(touch F)}\"",
			"$['$(touch F)']", "\"${x:-a<(touch F)}\"", "$(( ${x/a/>(touch F)} ))", "${x:=a}${x[0]@P}",
			"${x:=a}${!x@P}", "${!N}", "${N/1/2}", "${N:0:1}", "$(( ${x:->(touch F)} ))",
		};
		usleep(100000);          /* earlier children's SIGCHLD */
		children = 0;
		unsetenv("UNS3");
		for (size_t i = 0; i < sizeof nocmd / sizeof *nocmd; i++) {
			wordexp_t s = { 12345, (char **)&s, 7 };
			r = wordexp(nocmd[i], &s, WRDE_NOCMD);
			CHECK(r == WRDE_CMDSUB, "WRDE_NOCMD: [%s] -> %d", nocmd[i], r);
			CHECK(s.we_wordc == 12345 && s.we_wordv == (char **)&s && s.we_offs == 7, "unchanged: [%s]", nocmd[i]);
		}
		CHECK(!getenv("UNS") && !getenv("UNS3") && !getenv("x"), "nothing assigned");
		/* the legitimate words still expand */
		OK("'$(touch F)' \"\\$(touch F)\" \\$\\(x\\) \"\\`x\\`\"", WRDE_NOCMD, "<$(touch F)><$(touch F)><$(x)><`x`>");
		OK("${UNS:-hi} $((1+2)) \"$((3*(1+1)))\" ~ $N \"$N\" ${N%2} $((AN<<1)) g/a?", WRDE_NOCMD,
		   "<hi><3><6></home/wt><12><12><1><24><g/a*><g/ab><g/ac>");
		OK("\"a<(b)\" \"x>(y)\" $((2<(2+1))) \"$((3>(2)))\"", WRDE_NOCMD, "<a<(b)><x>(y)><1><1>");
		OK("${UNS:-me@x} \"${UNS:-root@h}\" \"$'x'\"", WRDE_NOCMD, "<me@x><root@h><$'x'>");
		ERR("\"$[1]\"", WRDE_NOCMD, WRDE_CMDSUB);     /* bash arithmetic, even in "..." */
		OK("\"$[1]\" $'x'", 0, "<$[1]><x>");
		/* $'...' is POSIX quoting: it decodes to text and runs nothing */
		OK("$'\\x60touch F\\x60' ${UNS:-$'$(touch F)'}", WRDE_NOCMD, "<`touch F`><$(touch F)>");
		ERR("$(( $'1' ))", WRDE_NOCMD, WRDE_CMDSUB);   /* bash decodes it there */
		ERR("a|b", WRDE_NOCMD, WRDE_BADCHAR);
		ERR("'a", WRDE_NOCMD, WRDE_SYNTAX);
		ERR("${UNS?}", WRDE_NOCMD | WRDE_UNDEF, WRDE_BADVAL);
		ERR("$UNS", WRDE_NOCMD | WRDE_UNDEF, WRDE_BADVAL);
		/* and nothing was ever forked: no word above has run a process */
		CHECK(children == 0, "WRDE_NOCMD forked %d times", (int)children);
		CHECK(!exists("F"), "a command ran");
	}

	/* --- values are data: nothing a value holds is evaluated or run */
	{
		setenv("ATK", "a[$(touch F)]", 1);
		setenv("ATK2", "$(touch F)", 1);
		setenv("ATK3", "`touch F`", 1);
		setenv("ATK4", "1+$(touch F)", 1);
		children = 0;
		for (int f = 0; f <= WRDE_NOCMD; f += WRDE_NOCMD) {
			ERR("$((ATK))", f, WRDE_SYNTAX);
			ERR("$(($ATK))", f, WRDE_SYNTAX);
			ERR("$((ATK+1)) ", f, WRDE_SYNTAX);
			ERR("$((ATK2)) ", f, WRDE_SYNTAX);
			ERR("$(($ATK4))", f, WRDE_SYNTAX);
			ERR("$((x=ATK))", f, WRDE_SYNTAX);
			ERR("${ATK2:+$((ATK2))}", f, WRDE_SYNTAX);
			OK("\"$ATK\" $ATK2 \"$ATK3\" ${ATK#a} \"${UNS:-$ATK2}\" ${#ATK2}", f,
			   "<a[$(touch F)]><$(touch><F)><`touch F`><[$(touch><F)]><$(touch F)><10>");
			unsetenv("ASM");
			OK("${ASM:=\\$(touch F)} \"$ASM\"", f, "<$(touch><F)><$(touch F)>");
			ERR("$((ASM))", f, WRDE_SYNTAX);
			ERR("${ATK2%$(touch G)}", f, f ? WRDE_CMDSUB : 0);
		}
		CHECK(!exists("F"), "a value's command ran");
		ERR("${!ATK}", 0, WRDE_SYNTAX);
		ERR("${!ATK}", WRDE_NOCMD, WRDE_CMDSUB);
		/* only the ${ATK2%$(touch G)} without WRDE_NOCMD ran a process */
		CHECK(exists("G"), "command substitution in a pattern runs");
		unlink("G");
	}

	/* --- the whole string is checked first: nothing is assigned or run
	 * for a string that is rejected */
	unsetenv("PRE");
	ERR("${PRE:=1} $(touch F) a|b", 0, WRDE_BADCHAR);
	ERR("${PRE:=1} $(touch F) $(", 0, WRDE_SYNTAX);
	ERR("$((PRE=1)) `touch F` ${a/b}", 0, WRDE_SYNTAX);
	CHECK(!getenv("PRE") && !exists("F"), "rejected string had effects");

	/* a command substitution forks (and the reads survive SIGCHLD) */
	children = 0;
	OK("$(echo x) $(sleep 0; echo y)", 0, "<x><y>");
	for (int i = 0; i < 200 && children < 1; i++) usleep(10000);
	CHECK(children >= 1, "command substitution without fork?");

	/* --- WRDE_DOOFFS, WRDE_APPEND, WRDE_REUSE */
	w.we_offs = 2;
	CHECK(!wordexp("one two", &w, WRDE_DOOFFS), "DOOFFS");
	CHECK(!wordexp("three", &w, WRDE_DOOFFS | WRDE_APPEND), "DOOFFS|APPEND");
	CHECK(w.we_wordc == 3 && !w.we_wordv[0] && !w.we_wordv[1] && !strcmp(w.we_wordv[2], "one") &&
	      !strcmp(w.we_wordv[4], "three") && !w.we_wordv[5], "offsets");
	CHECK(wordexp("a ${UNS?}", &w, WRDE_DOOFFS | WRDE_APPEND) == WRDE_BADVAL && w.we_wordc == 3 &&
	      !strcmp(w.we_wordv[4], "three") && !w.we_wordv[5], "failed APPEND leaves the words");
	CHECK(!wordexp("", &w, WRDE_DOOFFS | WRDE_APPEND) && w.we_wordc == 3, "APPEND nothing");
	wordfree(&w);
	CHECK(!w.we_wordv && !w.we_wordc, "wordfree");
	wordfree(&w);
	CHECK(!wordexp("a b", &w, 0) && w.we_wordc == 2 && !w.we_offs, "plain");
	CHECK(!wordexp("c", &w, WRDE_REUSE) && w.we_wordc == 1 && !strcmp(w.we_wordv[0], "c") && !w.we_wordv[1], "REUSE");
	CHECK(!wordexp("d e", &w, WRDE_APPEND) && w.we_wordc == 3 && !strcmp(w.we_wordv[2], "e"), "APPEND");
	CHECK(!wordexp("f", &w, WRDE_REUSE | WRDE_APPEND) && w.we_wordc == 1 && !strcmp(w.we_wordv[0], "f"),
	      "REUSE|APPEND");
	CHECK(wordexp("'", &w, WRDE_REUSE) == WRDE_SYNTAX && !w.we_wordc && !w.we_wordv, "REUSE then error");
	wordfree(&w);
	/* errors leave *we as it was */
	{
		static const char *const e[] = { "a '", "a|b", "x ${UNS?}", "$((1/0))", "a $(echo b) ${UNS:?}" };
		static const int code[] = { WRDE_SYNTAX, WRDE_BADCHAR, WRDE_BADVAL, WRDE_SYNTAX, WRDE_BADVAL };
		for (size_t i = 0; i < 5; i++) {
			wordexp_t s = { 12345, (char **)&s, 7 };
			CHECK(wordexp(e[i], &s, 0) == code[i] && s.we_wordc == 12345 && s.we_wordv == (char **)&s &&
			      s.we_offs == 7, "[%s] changed *we", e[i]);
		}
		/* WRDE_NOSPACE: no words, *we valid for wordfree */
		w.we_offs = SIZE_MAX / sizeof(char *);
		CHECK(wordexp("a b", &w, WRDE_DOOFFS) == WRDE_NOSPACE && !w.we_wordc && !w.we_wordv, "huge we_offs");
		wordfree(&w);
		w.we_offs = SIZE_MAX / sizeof(char *) - 3;
		CHECK(wordexp("a b c", &w, WRDE_DOOFFS) == WRDE_NOSPACE, "we_offs + words wrap");
		wordfree(&w);
		w.we_offs = 1;
		CHECK(!wordexp("a b", &w, WRDE_DOOFFS) && w.we_wordc == 2 && !w.we_wordv[0] &&
		      !strcmp(w.we_wordv[1], "a") && !strcmp(w.we_wordv[2], "b") && !w.we_wordv[3], "we_offs");
		wordfree(&w);
	}
	/* out of memory, for real (not under qemu, whose own mappings need the address space) */
	if (!emulated) {
		pid_t pid = fork();
		if (!pid) {
			/* (an environment string over 128 kB could not be passed
			 * to the shell of a command substitution) */
			struct rlimit rl = { 256 << 20, 256 << 20 };
			char *big = rep("x", 100000, "", "", 0);
			setenv("BIG", big, 1);
			free(big);
			char *s = rep("$BIG", 4000, "", "", 0);
			wordexp_t m;
			int fail = 0;
			if (setrlimit(RLIMIT_AS, &rl)) _exit(99);
			if (wordexp(s, &m, 0) != WRDE_NOSPACE || m.we_wordc || m.we_wordv) fail |= 1;
			wordfree(&m);
			/* a command whose output does not fit: the child is reaped */
			if (wordexp("$(yes 0123456789abcdef)", &m, 0) != WRDE_NOSPACE || m.we_wordc || m.we_wordv) fail |= 2;
			if (waitpid(-1, 0, WNOHANG) != -1) fail |= 4;
			m.we_offs = 0;
			if (wordexp("a $BIG", &m, WRDE_APPEND) || m.we_wordc != 2) fail |= 8;
			if (wordexp("$BIG$BIG$BIG $(echo q) $((1+1))", &m, WRDE_APPEND) || m.we_wordc != 5) fail |= 16;
			if (wordexp(s, &m, WRDE_APPEND) != WRDE_NOSPACE || m.we_wordc != 5 ||
			    strcmp(m.we_wordv[4], "2")) fail |= 32;
			wordfree(&m);
			_exit(fail);
		}
		int st = -1;
		waitpid(pid, &st, 0);
		CHECK(WIFEXITED(st) && !WEXITSTATUS(st), "WRDE_NOSPACE child: status %#x", st);
	}
	/* no leaks on the error paths */
	{
		char *lit = rep("y", 1 << 18, "", "", 0), *s = malloc(2 * strlen(lit) + 64);
		static const char *const tail[] = { " '", " ${UNS?}", " $((1/0))", " a|b", " ${N:-$(x)}" };
		long before = 0;
		for (int i = 0; i < 300; i++) {
			if (i == 20) before = rss_kb();
			sprintf(s, "%s %s${N}g/a*$((AN+1))%s", lit, lit, tail[i % 5]);
			wordexp(s, &w, i % 5 == 4 ? WRDE_NOCMD : 0);
			sprintf(s, "%s g/a* $N", lit);
			if (!wordexp(s, &w, 0)) wordfree(&w);
		}
		CHECK(rss_kb() - before < 32768, "memory grew by %ld kB", rss_kb() - before);
		free(lit);
		free(s);
	}

	/* --- nesting and long inputs */
	{
		char *s = rep("${u:-", 150, "x", "}", 150);
		OK(s, 0, "<x>");
		free(s);
		s = rep("\"${u:-", 100, "x y", "}\"", 100);
		OK(s, 0, "<x y>");
		free(s);
		static const char *const deep[][3] = { { "${u:-", "x", "}" }, { "\"${u:-", "x", "}\"" }, { "$(", "", ")" },
		                                       { "$((", "1", "))" }, { "$(( (", "1", ") ))" } };
		for (size_t i = 0; i < sizeof deep / sizeof *deep; i++) {
			s = rep(deep[i][0], 100000, deep[i][1], deep[i][2], 100000);
			r = wordexp(s, &w, 0);
			CHECK(r == WRDE_SYNTAX, "deep %s: %d", deep[i][0], r);
			if (!r) wordfree(&w);
			free(s);
		}
		struct timespec t0, t1;
		clock_gettime(CLOCK_MONOTONIC, &t0);
		s = rep("a", 4 << 20, "", "", 0);
		CHECK(!wordexp(s, &w, 0) && w.we_wordc == 1 && strlen(w.we_wordv[0]) == 4 << 20, "4 MB word");
		wordfree(&w);
		free(s);
		s = rep("ab ", 200000, "", "", 0);
		CHECK(!wordexp(s, &w, 0) && w.we_wordc == 200000, "200000 words");
		wordfree(&w);
		free(s);
		s = rep("$N", 200000, "", "", 0);
		CHECK(!wordexp(s, &w, 0) && w.we_wordc == 1 && strlen(w.we_wordv[0]) == 400000, "200000 expansions");
		wordfree(&w);
		free(s);
		s = rep("$/", 1 << 19, "", "", 0);
		CHECK(!wordexp(s, &w, 0) && w.we_wordc == 1 && strlen(w.we_wordv[0]) == 1 << 20, "1M dollars");
		wordfree(&w);
		free(s);
		s = rep("ab", 1 << 19, "", "", 0);
		setenv("L", s, 1);
		free(s);
		char *l = rep("ab", 1 << 19, "", "", 0), *want = malloc(5 * strlen(l) + 64);
		sprintf(want, "<%s><%s>", l, l);
		OK("${L##*/} ${L%%/*}", 0, want);
		sprintf(want, "<%s><%s><%s><%s><1048576>", l, l, l, l);
		OK("${L%*x*} ${L%%?*x} ${L#a*x} ${L#*x*} ${L##*b} ${#L}", 0, want);
		sprintf(want, "<%s><%s>", l + 2, l + 2);
		OK("${L#*b} ${L%a*}", 0, want);
		free(l);
		free(want);
		s = rep("a ", 1 << 19, "", "", 0);
		setenv("L", s, 1);
		free(s);
		CHECK(!wordexp("$L", &w, 0) && w.we_wordc == 1 << 19, "524288 fields");
		wordfree(&w);
		unsetenv("L");
		clock_gettime(CLOCK_MONOTONIC, &t1);
		double secs = t1.tv_sec - t0.tv_sec + (t1.tv_nsec - t0.tv_nsec) / 1e9;
		CHECK(secs < (emulated ? 120 : 20), "long inputs took %.1f s", secs);
	}

	/* --- review regressions */
	{
		/* a quoted ] ! ^ - inside a bracket expression is an ordinary
		 * character (XCU 2.14.1), in pathname expansion and in patterns */
		static const char *const bf[] = { "ab/a", "ab/b", "rb/!", "rb/b", "rb/c", "rb/x", "rb/[x]" };
		mkdir("ab", 0700);
		mkdir("rb", 0700);
		for (size_t i = 0; i < sizeof bf / sizeof *bf; i++) close(open(bf[i], O_CREAT | O_WRONLY, 0600));
		setenv("A", "hello", 1);
		setenv("C", "a,b", 1);
		setenv("X", "?!", 1);
		setenv("V", "bc", 1);
		setenv("W", "[x]y", 1);
		OK("${A#[\\!h]} ${A#[\"!\"h]} ${C##*[b\\]} ab/${X%[]!\\]} ${A#[a\"-\"z]}", WRDE_NOCMD,
		   "<ello><ello><a,b><ab/?!><hello>");
		OK("ab/[a\"-\"c] ab/[\"!\"b]", 0, "<ab/a><ab/b>");
		OK("rb/[\"!\"a] rb/[a\"-\"c] rb/[x\"]\" rb/[x\\]] rb\"/\"[x\\]]", 0, "<rb/!><rb/c><rb/[x]><rb/x><rb/x>");
		OK("${V#['!'a]} ${V#[\\^a]} ${V#[a\"-\"c]} ${W#[x\"]\"} ${V#[[:alpha:]\"]\"]}", 0, "<bc><bc><bc><y><c>");
		for (size_t i = 0; i < sizeof bf / sizeof *bf; i++) unlink(bf[i]);
		rmdir("ab");
		rmdir("rb");

		/* ${x#p}: the value is read before the pattern is expanded, and an
		 * unset parameter does not expand the pattern at all */
		unsetenv("R");
		OK("${R##${R=xy}x} ${R%$((1/0))}", 0, "");
		CHECK(!getenv("R"), "unset R assigned by its pattern");
		ERR("${R##${R=xy}x}", WRDE_UNDEF, WRDE_BADVAL);
		setenv("R", "", 1);
		OK("${R%${R:=xy}y}", 0, "");
		CHECK_EQ_STR(getenv("R"), "xy");
		setenv("R", "5", 1);
		OK("${R%$((R=7))} $R", 0, "<5><7>");
		unsetenv("R");

		/* $\<newline>{ is ${ when finding where $(...) and $((...)) end */
		OK("\"$(echo $\\\n{WE_UNS:-)})\" $(echo $\\\n{WE_UNS:-)})", 0, "<)><)>");
		ERR("$(( $\\\n{WE_UNS:-)} ; touch LC ; $\\\n{WE_UNS:-(} ))", 0, WRDE_SYNTAX);
		CHECK(!exists("LC"), "a $(( read as arithmetic ran as a command");
		unlink("LC");
		OK("$(echo a \\\n# )\n)", 0, "<a>");          /* still a comment */
		OK("${WE_UNS:-$'}'} ${WE_UNS:-$'a\\'}'}", 0, "<}><a'}>");

		/* an unknown user's tilde prefix in an unquoted ${x:-w} is split */
		OK("${WE_UNS:-~ foo} ${WE_UNS:-~nosuchuser_wexyz foo} \"${WE_UNS:-~ foo}\"", WRDE_NOCMD,
		   "<~><foo><~nosuchuser_wexyz><foo><~ foo>");
		setenv("IFS", ":", 1);
		OK("${WE_UNS:-~nosuchuser_wexyz:b} ~nosuchuser_wexyz:b", 0, "<~nosuchuser_wexyz><b><~nosuchuser_wexyz:b>");
		unsetenv("IFS");

		/* an unterminated ${ is a syntax error, with WRDE_NOCMD too */
		ERR("abc${#x", WRDE_NOCMD, WRDE_SYNTAX);
		ERR("${#HOME", WRDE_NOCMD, WRDE_SYNTAX);
		ERR("${x@P", WRDE_NOCMD, WRDE_SYNTAX);
		ERR("${#x:-y}", WRDE_NOCMD, WRDE_CMDSUB);

		/* a lone sign is not an integer constant */
		static const char *const signs[] = { "-", "+", " - ", " + ", "--1", "- " };
		for (size_t i = 0; i < sizeof signs / sizeof *signs; i++) {
			setenv("AS", signs[i], 1);
			ERR("$((AS))", WRDE_NOCMD, WRDE_SYNTAX);
			ERR("$((AS+1))", WRDE_NOCMD, WRDE_SYNTAX);
		}
		setenv("AS", " -3 ", 1);
		OK("$((AS)) $((AS+1))", WRDE_NOCMD, "<-3><-2>");
		unsetenv("AS");

		/* POSIX.1-2024 dollar-single-quotes */
		OK("$'a\\tb' $'\\x41\\101' $'x\\'y' a$'b c'd $'' $'a\\0b'c $'\\x4a1\\1012'", 0,
		   "<a\tb><AA><x'y><ab cd><><ac><J1A2>");
		OK("$'\\cA\\c?\\c\\\\\\ca' $'\\q\\x\\c' $'\\a\\b\\e\\f\\n\\r\\v\\\"\\\\'", 0,
		   "<\x01\x7f\x1c\x01><\\q\\x\\c><\a\b\x1b\f\n\r\v\"\\>");
		OK("$'*' $'~' \"$'x'\" ${WE_UNS:-$'a b'} $'a'\\\n'b'", 0, "<*><~><$'x'><a b><ab>");
		ERR("$'abc", 0, WRDE_SYNTAX);
		ERR("$'a\\'", 0, WRDE_SYNTAX);
		ERR("$'a\\", 0, WRDE_SYNTAX);
	}

	/* --- characters, not bytes, in UTF-8 */
	if (setlocale(LC_ALL, "C.UTF-8")) {
		setenv("MB", "h\xc3\xa9llo", 1);
		OK("${#MB} ${MB#?} ${MB%?} ${MB#h?} ${MB%%l*} ${MB#*\xc3\xa9}", 0,
		   "<5><\xc3\xa9llo><h\xc3\xa9ll><llo><h\xc3\xa9><llo>");
		setlocale(LC_ALL, "C");
		OK("${#MB} ${MB#h?}", 0, "<6><\xa9llo>");
	}

	/* --- the positional parameters, in a run with arguments */
	{
		char *args[] = { (char *)"--params", (char *)"a b", (char *)"", (char *)"c*d", (char *)"-x", 0 };
		r = rerun(self, args);
		CHECK(r == 0, "positional parameters: run exited %d", r);
		char *c1[] = { (char *)"--colon", (char *)"a", (char *)":b", 0 };
		char *c2[] = { (char *)"--colon", (char *)"a:", (char *)":b", 0 };
		CHECK(!(r = rerun(self, c1)), "IFS=: \"a\" \":b\": run exited %d", r);
		CHECK(!(r = rerun(self, c2)), "IFS=: \"a:\" \":b\": run exited %d", r);
	}

	for (size_t i = 0; i < sizeof files / sizeof *files; i++) unlink(files[i]);
	rmdir("g");
	CHECK(!chdir("..") && !rmdir(dir), "remove temporary directory");
	free(self);
	return DONE();
}
