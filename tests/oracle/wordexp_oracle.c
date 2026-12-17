/* lib-spfxd oracle test — wordexp.  Cases where POSIX and glibc agree;
 * the deliberate differences (see src/misc/wordexp.c) are checked in
 * tests/unit/wordexp.c instead. */
#include <stdio.h>
#include <stdlib.h>
#include <wordexp.h>
static void t(const char *s, int f)
{
	wordexp_t w;
	int r = wordexp(s, &w, f);
	printf("[%s] %#x -> %d", s, f, r);
	if (!r) { for (size_t i = 0; i < w.we_wordc; i++) printf(" <%s>", w.we_wordv[i]); wordfree(&w); }
	printf("\n");
}
int main(void)
{
	setenv("WX", "a b  c", 1);
	setenv("HOME", "/home/test", 1);
	setenv("E", "", 1);
	setenv("N", "12", 1);
	setenv("P", "a*b", 1);
	setenv("Q", "x:y::z", 1);
	setenv("PX", "*:", 1);
	unsetenv("IFS");
	unsetenv("UNDEFINED_VAR_X");
	t("hello world", 0); t("'a b' \"c d\" e\\ f", 0); t("$WX", 0); t("\"$WX\"", 0);
	t("${WX}x", 0); t("~/x", 0); t("$((1+2))", 0); t("$(echo hi there)", 0); t("`echo q`", 0);
	t("$(echo hi)", WRDE_NOCMD); t("`echo q`", WRDE_NOCMD); t("a|b", 0); t("a;b", 0); t("a>b", 0);
	t("'unterminated", 0); t("$UNDEFINED_VAR_X", 0); t("$UNDEFINED_VAR_X", WRDE_UNDEF);
	t("", 0); t("   ", 0); t("\"a|b\"", 0); t("a\\|b", 0); t("x{y}", 0); t("${WX:-d}", 0);

	/* quoting */
	t("  a\t b  ", 0); t("a\"b\"c'd'e", 0); t("\"\" ''", 0); t("a\"\"", 0); t("'a\\b' a\\\\b \\a", 0);
	t("\"a\\$b\" \"a\\`b\" \"a\\\"b\" \"a\\\\b\" \"a\\b\"", 0); t("\"a\\\nb\" a\\\nb", 0);
	t("'a\nb' \"c\nd\"", 0); t("\"a;b&c<d>e(f)g{h}\" 'i|j'", 0); t("$ a$ $/ \"$\"", 0);
	t("$\"y\"", 0); t("a#b #c", 0); t("\"'\" '\"'", 0); t("a=b a,b !a a^b", 0);
	/* operators and unterminated constructs */
	t("a&b", 0); t("a<b", 0); t("a(b", 0); t("a)b", 0); t("{", 0); t("}", 0); t("a\nb", 0);
	t("a\\", 0); t("\"a", 0); t("${WX", 0); t("$(echo", 0); t("$((1+2", 0); t("`echo", 0);
	t("${}", 0); t("${HOME:}", 0); t("${HOME/a/b}", 0); t("${!HOME}", 0); t("${1x}", 0);
	/* tilde */
	t("~", 0); t("~/", 0); t("'~'/x \"~\" \\~ a~", 0); t("~nosuchuser_wexyz/x", 0); t("~root/x", 0);
	/* parameters */
	t("${N:-d} ${UNDEFINED_VAR_X:-d} ${E:-d} ${E-d} ${UNDEFINED_VAR_X-d}", 0);
	t("${UNDEFINED_VAR_X:+x} ${N:+x} ${E:+x} ${E+x}", 0); t("${UNDEFINED_VAR_X:-$N}", 0);
	t("\"${UNDEFINED_VAR_X:-$WX}\"", 0); t("${UNDEFINED_VAR_X:-$WX}", 0);
	t("${#WX} ${#UNDEFINED_VAR_X} ${#E} ${#N}", 0); t("$N$N ${N}x $Nx", 0);
	t("$WX$WX x${WX}y \"x${WX}y\"", 0); t("$E $E x a$E", 0); t("$E\"\"", 0);
	t("${P%b} ${P%%b} ${P#a} ${P##a} ${P%\\*b} ${P%'*b'} ${P%*b}", 0);
	t("${Q%:*} ${Q%%:*} ${Q#*:} ${Q##*:}", 0); t("${Q#$PX} ${Q##$PX}", 0);
	t("${Q#[a-x]} ${Q%?} ${Q#??}", 0); t("\"${Q%:*}\" \"${P%*b}\"", 0);
	t("${N:?x} ${N?}", 0); t("$1", WRDE_UNDEF); t("$1 $2 $*", 0); t("$#", 0);
	t("${ORACLE_NEW:=a b} $ORACLE_NEW", 0); t("\"${ORACLE_NEW2:=x y}\" \"$ORACLE_NEW2\"", 0);
	/* arithmetic */
	t("$((1+2*3)) $(( (1+2)*3 )) $((7/2)) $((-7/2)) $((10-2-3)) $((100/10/5))", 0);
	t("$((0x10)) $((010)) $((-3)) $((2*-3))", 0); t("$(($N+1)) $((${N}0)) $((${UNDEFINED_VAR_X:-4}*2))", 0);
	t("$((1/0))", 0); t("$(( 1 + (2) )) \"$((3*(1+1)))\"", 0); t("$((9223372036854775807+1))", 0);
	/* command substitution */
	t("\"$(echo hi there)\" $(printf 'a\\n\\n\\n')x", 0); t("\"$(printf 'a\\n\\nb\\n\\n')\"", 0);
	t("$(printf 'a\\n\\nb\\n')", 0); t("`echo a\\`echo b\\``", 0); t("`echo \\\\$HOME`", 0);
	t("`echo \\$HOME`", 0); t("\"`echo \\\"q\\\"`\"", 0); t("$(echo ')') $(echo \"(\")", 0);
	t("$(echo $(echo nested)) $(echo ${HOME})", 0); t("$( (echo sub) ) $((echo sub) )", 0);
	t("$(exit 3)", 0); t("x$(echo)y $(echo) \"$(echo)\"", 0); t("$(echo err >&2; echo out)", 0);
	t("$(echo a)$(echo b)", 0); t("${UNDEFINED_VAR_X:-$(echo dflt)}", 0); t("$((1+$(echo 2)))", 0);
	t("\"$(echo a; echo; echo b)\"", 0);
	/* WRDE_NOCMD */
	t("\"$(echo hi)\"", WRDE_NOCMD); t("\"`echo hi`\"", WRDE_NOCMD); t("$((1+$(echo 2)))", WRDE_NOCMD);
	t("'$(echo hi)' \"\\$(x)\" \\`x\\`", WRDE_NOCMD); t("${UNDEFINED_VAR_X:-$(echo x)}", WRDE_NOCMD);
	t("$((1+2)) ${N:-x}", WRDE_NOCMD);
	/* field splitting */
	setenv("V1", " a  b ", 1);
	setenv("V2", ":a::b:", 1);
	setenv("V3", " :a: :b: ", 1);
	setenv("V4", "a:b", 1);
	t("$V1 $V2 $V3 $V4 x$V2 \"$V2\"", 0);
	setenv("IFS", ":", 1);
	t("$V1", 0); t("$V2", 0); t("$V3", 0); t("$V4 x$V2 ${V2}y a:b \"$V2\"", 0); t("$(echo a:b)", 0);
	setenv("IFS", " :", 1);
	t("$V1", 0); t("$V2", 0); t("$V3", 0); t("x$V2 ${V2}y", 0);
	setenv("IFS", "", 1);
	t("$V1 $V2 $V3", 0);
	unsetenv("IFS");
	/* pathname expansion */
	t("oracle/wordexp_o*.c 'oracle/wordexp_o*.c' oracle/wordexp_o\\*.c", 0);
	t("oracle/nosuch* \"oracle/\"wordexp_or?cle.c oracle/[w]ordexp_oracle.c", 0);

	wordexp_t w;
	w.we_offs = 2;
	wordexp("one two", &w, WRDE_DOOFFS);
	wordexp("three", &w, WRDE_DOOFFS | WRDE_APPEND);
	printf("offs: %zu %s %s %s %s %s\n", w.we_wordc, w.we_wordv[0] ? "?" : "NULL", w.we_wordv[1] ? "?" : "NULL",
	       w.we_wordv[2], w.we_wordv[3], w.we_wordv[4]);
	wordfree(&w);
	wordexp("a b", &w, 0);
	wordexp("c", &w, WRDE_REUSE);
	wordexp("d e", &w, WRDE_APPEND);
	printf("reuse/append: %zu %s %s %s\n", w.we_wordc, w.we_wordv[0], w.we_wordv[1], w.we_wordv[2]);
	wordfree(&w);
	return 0;
}
