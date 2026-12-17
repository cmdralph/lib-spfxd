/*
 * lib-spfxd — wordexp / wordfree.
 *
 * Word expansion is done here, in the calling process, following
 * POSIX.1-2024 (XSH wordexp, XCU 2.6 Word Expansions).  A shell is used for
 * one thing only: to run the text of a command substitution, $(...) or
 * `...`, as "/bin/sh -c text", and only without WRDE_NOCMD.  Expansion
 * results are never parsed again, so a value can never smuggle in a
 * command: the text of a variable is data wherever it is used.
 *
 * Two passes.  The whole string is first parsed into a tree: words made
 * of parts (literal text, quoted or not; a tilde prefix; parameter,
 * command and arithmetic expansions, each holding the word or expression
 * inside it).  Every WRDE_BADCHAR, every syntax error except those in
 * arithmetic expressions (which exist only once expanded) and, with
 * WRDE_NOCMD, every command substitution, used or not, is found in this
 * pass, so nothing is assigned or run for a malformed string, and with
 * WRDE_NOCMD nothing is ever forked.  The second pass expands the
 * parts left to right into fields: unquoted results of parameter, command
 * and arithmetic expansion are split at IFS characters, then fields with
 * unquoted * ? [ go through glob() (quoted characters escaped so they
 * match literally; a field that matches nothing stays as it is).
 *
 * Parsing is iterative except for nesting (${...}, $(...), $((...)),
 * parentheses in expressions), which is limited to MAXDEPTH levels
 * (WRDE_SYNTAX beyond).  The end of a $(...) is found with the shell's
 * lexical rules (quotes, backslashes, nested $( ${ `, comments) and plain
 * parenthesis counting, so "case x in x)" inside one is not understood.
 * "$((" starts an arithmetic expansion when the first unbalanced ')'
 * after it is followed by another ')', otherwise a command substitution of
 * a subshell ("$((cd /; ls) )"), as in the shell.
 *
 * Arithmetic is signed long, computed through unsigned long so that
 * overflow wraps instead of being undefined, with shift counts taken
 * modulo the width of long.  A variable named in an expression must hold
 * an integer constant (blanks and one sign allowed around it); unset or
 * empty is 0; anything else is WRDE_SYNTAX: values are never evaluated
 * as expressions (bash does, and runs the commands such a value spells).
 * Division or remainder by zero and LONG_MIN / -1 are WRDE_SYNTAX
 * (LONG_MIN % -1 is 0).  Integer constants: decimal, 0x hex, leading-0
 * octal, at most ULONG_MAX (converted to long by wrapping).  The comma,
 * ++ and -- operators are not part of POSIX arithmetic ("--1" is two
 * minus signs).
 *
 * Special parameters (decided against glibc's wordexp):
 *   $0 $1 ... ${10} $# $@ $*  the program's own arguments (main's argv),
 *                    as in glibc; an argument beyond argc is unset
 *   $$               getpid(), as in glibc
 *   $? $- $!         "0", "" and unset: the values in a shell that has
 *                    run nothing (glibc leaves the three unexpanded)
 *
 * Other deliberate differences from glibc (which this file follows POSIX
 * on; tests/unit/wordexp.c checks them):
 *   - arithmetic has every POSIX operator, variables by name and the
 *     assignment operators; glibc has no comparisons, shifts, ?:, names
 *     or assignments, accepts "1,2" and "08", and 1/0 or 5%0 differently
 *   - unquoted results of expansions undergo pathname expansion
 *   - ${x?w} and ${x:?w} fail with WRDE_BADVAL (glibc returns 0, no words)
 *   - WRDE_UNDEF does not apply to ${x-w} ${x:-w} ${x+w} ${x:+w} ${x=w}
 *     ${x:=w} (glibc fails them with WRDE_BADVAL); it does apply to a
 *     name in an arithmetic expression
 *   - "$x" with x empty is one empty field (glibc: WRDE_NOSPACE)
 *   - "$@" with no arguments gives no field, "$*" gives one empty field
 *     and joins the arguments with the first character of IFS (glibc:
 *     one empty field, WRDE_NOSPACE, a space)
 *   - ${#} ${?} ${-} ... are accepted
 *   - tilde expansion only at the start of a word and up to the first
 *     '/' (glibc also after '=' and ':' in the first word); a tilde prefix
 *     with quoted characters is not expanded, and its quotes are removed;
 *     in an unquoted ${x:-w} the prefix runs to '/' or '}', and the text
 *     of one naming an unknown user is field-split like the rest of w
 *     (${x:-~a b} gives "~a" "b"; glibc ends the prefix at the blank)
 *   - POSIX.1-2024 dollar-single-quotes $'...' are decoded (\n \t \xHH
 *     \ddd \cX...; glibc keeps the '$' and quote-removes the rest)
 *   - with IFS=: unquoted $@ and $* split each positional parameter on
 *     its own, so a parameter ":b" gives an empty field before b (glibc
 *     splits the arguments joined with a space)
 *   - ${x%p} ${x%%p} ${x#p} ${x##p} take the value of x before p is
 *     expanded, and when x is unset expand to nothing without expanding
 *     p, as the shells do (glibc expands p first, so ${R%${R=a}} trims
 *     the value just assigned and ${R%$((1/0))} is an error)
 *   - the quoted parts of the word in ${x:-w} are not field-split
 *   - '#' starts a comment inside $(...) as in the shell
 *   - with WRDE_NOCMD, a command substitution anywhere is refused, even in
 *     a word that would not be expanded (${HOME:-$(cmd)}); so are the
 *     spellings with which bash runs commands, in case the caller later
 *     hands the words to bash: <( and >( inside ${...}, $[...], $'...'
 *     where bash decodes it and POSIX does not (a ${...} word inside
 *     "...", $((...))) and the terminated ${...} forms that POSIX does not
 *     define (${x@P}, ${!x}, ${x[0]}, ${x/a/b}...; an unterminated one is
 *     WRDE_SYNTAX)
 *   - the whole string is parsed before anything is expanded, so a
 *     syntax error anywhere wins over WRDE_BADVAL in an earlier word
 *   - ${x%p} and friends on $@ and $* (unspecified) apply to "$*"
 *   - on WRDE_NOSPACE the words expanded before the failure are dropped
 *     (POSIX and glibc leave them in we_wordv): we_wordc is 0 and
 *     we_wordv NULL, or with WRDE_APPEND *we is as before the call; on
 *     the other errors *we is not modified
 *
 * Limits: IFS characters are single bytes (in a multibyte locale, bytes
 * above 0x7f in IFS are ignored); command substitutions are found with
 * parenthesis counting, so a "case" pattern needs its optional '(';
 * pattern removal tries the cuts one by one like a shell does, which is
 * quadratic for some patterns (${v%?*y*} on a long value whose only y is
 * near the start).
 */
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <glob.h>
#include <limits.h>
#include <paths.h>
#include <pwd.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wchar.h>
#include <wordexp.h>
#include "libc.h"

#define MAXDEPTH 250

static int isdig(int c) { return c >= '0' && c <= '9'; }
static int isnm0(int c) { return c == '_' || ((c | 32) >= 'a' && (c | 32) <= 'z'); }
static int isnm(int c) { return isnm0(c) || isdig(c); }

/* ------------------------------------------------------------------ */
/* Parse tree, allocated from an arena freed in one go                 */

struct blk { struct blk *next; size_t used, cap; };
#define HDR ((sizeof(struct blk) + 15) & ~(size_t)15)

static void *aalloc(struct blk **a, size_t n)
{
	struct blk *b = *a;
	if (n > SIZE_MAX - HDR - 4096) return 0;
	n = (n + 15) & ~(size_t)15;
	if (!b || b->cap - b->used < n) {
		size_t cap = n > 4096 ? n : 4096;
		b = malloc(HDR + cap);
		if (!b) return 0;
		b->used = 0;
		b->cap = cap;
		b->next = *a;
		*a = b;
	}
	void *p = (char *)b + HDR + b->used;
	b->used += n;
	return p;
}

static void afree(struct blk *b)
{
	while (b) {
		struct blk *n = b->next;
		free(b);
		b = n;
	}
}

enum { P_LIT, P_TILDE, P_PARAM, P_CMD, P_ARITH };

struct part;
struct word { struct part *v; size_t n, cap; };

struct part {
	unsigned char kind;
	unsigned char q;      /* quoted text, or an expansion inside "..." */
	unsigned char split;  /* LIT, TILDE: unquoted text of a ${...} word, field-split */
	unsigned char op;     /* PARAM: 0, 'L' ${#x}, - = ? +, % P(%%) # H(##) */
	unsigned char colon;  /* PARAM: the ':' forms */
	char *s;              /* LIT, TILDE: text; PARAM: name; CMD: command */
	size_t n, cap;        /* length and room of s while it grows */
	struct word w;        /* PARAM: its word; ARITH: the expression */
};

/* append k bytes to an arena string, doubling its room as needed */
static int grow(struct blk **a, char **s, size_t *n, size_t *cap, const char *src, size_t k)
{
	if (*cap - *n <= k) {
		size_t c = *cap ? *cap : 16;
		while (c - *n <= k) {
			if (c > SIZE_MAX / 2) return WRDE_NOSPACE;
			c *= 2;
		}
		char *t = aalloc(a, c);
		if (!t) return WRDE_NOSPACE;
		if (*n) memcpy(t, *s, *n);
		*s = t;
		*cap = c;
	}
	memcpy(*s + *n, src, k);
	*n += k;
	(*s)[*n] = 0;
	return 0;
}

static struct part *newpart(struct blk **a, struct word *w, int kind, int q)
{
	if (w->n == w->cap) {
		size_t cap = w->cap ? 2 * w->cap : 4;
		if (cap > SIZE_MAX / sizeof *w->v) return 0;
		struct part *v = aalloc(a, cap * sizeof *v);
		if (!v) return 0;
		if (w->n) memcpy(v, w->v, w->n * sizeof *v);
		w->v = v;
		w->cap = cap;
	}
	struct part *p = &w->v[w->n++];
	memset(p, 0, sizeof *p);
	p->kind = kind;
	p->q = q;
	return p;
}

/* ------------------------------------------------------------------ */
/* Pass 1: parsing                                                     */

struct ps {
	const char *p;
	struct blk *a;
	int nocmd;
	int depth;
};

/* contexts: top level, "...", a ${...} word outside and inside "...",
 * the expression of a $((...)) */
enum { C_TOP, C_DQ, C_BR, C_DQBR, C_AR };

/* backslash-newline is removed before anything else, outside single
 * quotes, even between '$' and '(' */
static const char *lc(const char *p)
{
	while (*p == '\\' && p[1] == '\n') p += 2;
	return p;
}

/* lexical modes for finding where a construct ends */
enum { L_CMD, L_DQ, L_BR, L_AR };

/* End of a `...` or $'...' whose text starts at p: the closing c (where
 * a backslash quotes the next character), or 0. */
static const char *qend(const char *p, int c)
{
	for (; *p && *p != c; p++)
		if (*p == '\\' && p[1]) p++;
	return *p ? p : 0;
}

/*
 * Find the end of the construct whose text starts at p with the shell's
 * lexical rules: for L_CMD the ')' closing a $(, for L_AR the first
 * unbalanced ')' of a $((, for L_BR the '}' closing a ${ (dq: inside
 * double quotes or an expression, where single quotes quote only in the
 * pattern forms), for L_DQ the closing '"'.  Returns a pointer to the
 * closing character, or 0 if there is none or nesting is too deep.
 */
static const char *lex(const char *p, int mode, int depth, int dq)
{
	int par = 0, sq = mode == L_CMD, wstart = 1;
	if (++depth > MAXDEPTH) return 0;
	if (mode == L_BR) {
		/* the parameter, then whether this is a pattern form; "${#x}"
		 * has no word, so its '#' can be taken as the parameter $# */
		const char *s = lc(p);
		if (isnm0(*s)) while (isnm(*s)) s = lc(s + 1);
		else if (isdig(*s)) while (isdig(*s)) s = lc(s + 1);
		else if (*s && strchr("@*#?-$!", *s)) s = lc(s + 1);
		sq = !dq || *s == '%' || *s == '#';
	}
	for (;;) {
		int ws = 0;
		switch (*p) {
		case 0:
			return 0;
		case '\\':
			if (!p[1]) return 0;
			p += 2;
			if (p[-1] == '\n') continue;   /* a line continuation: still at a word start */
			break;
		case '\'':
			if (sq) {
				p = strchr(p + 1, '\'');
				if (!p) return 0;
			}
			p++;
			break;
		case '"':
			if (mode == L_DQ) return p;
			if (mode != L_AR) {
				p = lex(p + 1, L_DQ, depth, 1);
				if (!p) return 0;
			}
			p++;
			break;
		case '`':
			p = qend(p + 1, '`');
			if (!p) return 0;
			p++;
			break;
		case '$': {
			/* line continuations are removed first: $\<newline>{ is ${ */
			const char *d = lc(p + 1);
			if (*d == '(' || *d == '{') {
				p = lex(d + 1, *d == '(' ? L_CMD : L_BR, depth,
				        mode == L_CMD ? 0 : mode == L_BR ? dq : 1);
				if (!p) return 0;
			} else if (*d == '\'' && sq) {
				/* $'...', where \' does not end the string */
				p = qend(d + 1, '\'');
				if (!p) return 0;
			}
			p++;
			break;
		}
		case '(':
			if (mode == L_CMD || mode == L_AR) par++;
			p++;
			ws = 1;
			break;
		case ')':
			if ((mode == L_CMD || mode == L_AR) && !par--) return p;
			p++;
			ws = 1;
			break;
		case '}':
			if (mode == L_BR) return p;
			p++;
			break;
		case '#':
			if (mode == L_CMD && wstart) {
				while (*p && *p != '\n') p++;
				break;
			}
			p++;
			break;
		case ' ': case '\t': case '\n': case ';': case '&': case '|':
			ws = 1;
			p++;
			break;
		default:
			p++;
		}
		wstart = ws;
	}
}

static int addlit(struct ps *ps, struct word *w, const char *s, size_t n, int q, int split)
{
	struct part *p = w->n ? &w->v[w->n - 1] : 0;
	if (!p || p->kind != P_LIT || p->q != q || p->split != split) {
		p = newpart(&ps->a, w, P_LIT, q);
		if (!p) return WRDE_NOSPACE;
		p->split = split;
	}
	return grow(&ps->a, &p->s, &p->n, &p->cap, s, n);
}

static int parse(struct ps *ps, struct word *w, int ctx, const char *end);

/* A tilde prefix at the start of a word: '~' and the characters up to the
 * first '/'; if any of them is quoted or not plain text, there is no tilde
 * expansion and the '~' is an ordinary character. */
static int tilde(struct ps *ps, struct word *w, int ctx)
{
	const char *p = lc(ps->p), *s = p + 1;
	size_t n;
	if (*p != '~') return 0;
	for (n = 0; s[n] && s[n] != '/'; n++) {
		if (ctx == C_TOP && (s[n] == ' ' || s[n] == '\t')) break;
		if (ctx == C_BR && s[n] == '}') break;
		if (strchr("\\'\"$`|&;<>(){}\n", s[n])) return 0;
	}
	struct part *t = newpart(&ps->a, w, P_TILDE, 1);
	if (!t || grow(&ps->a, &t->s, &t->n, &t->cap, s, n)) return WRDE_NOSPACE;
	t->split = ctx == C_BR;
	ps->p = s + n;
	return 0;
}

/* A parameter name, a number or a special parameter at *pp, with
 * line continuations removed; 0 if there is none. */
static int pname(struct ps *ps, const char **pp, char **name)
{
	const char *p = lc(*pp);
	size_t n = 0, cap = 0;
	*name = 0;
	if (isnm0(*p) || isdig(*p)) {
		int dig = isdig(*p);
		while (dig ? isdig(*p) : isnm(*p)) {
			if (grow(&ps->a, name, &n, &cap, p, 1)) return WRDE_NOSPACE;
			p = lc(p + 1);
		}
	} else if (*p && strchr("@*#?-$!", *p)) {
		if (grow(&ps->a, name, &n, &cap, p, 1)) return WRDE_NOSPACE;
		p++;
	}
	*pp = p;
	return 0;
}

/* After "${": the parameter, the operator, and its word up to '}'. */
static int parse_brace(struct ps *ps, struct word *w, int ctx)
{
	int q = ctx != C_TOP && ctx != C_BR, op = 0, colon = 0, r;
	const char *p = lc(ps->p), *t;
	char *name, *nm;
	if (*p == '#') {
		/* ${#param} if a parameter follows and then '}', else $# */
		t = lc(p + 1);
		if (*t != '}') {
			if ((r = pname(ps, &t, &nm))) return r;
			if (nm && *lc(t) == '}') {
				op = 'L';
				p = t;
				name = nm;
				goto have;
			}
		}
	}
	if ((r = pname(ps, &p, &name))) return r;
	if (!name) return WRDE_SYNTAX;
have:
	p = lc(p);
	if (*p == '}') {
		ps->p = p + 1;
		struct part *x = newpart(&ps->a, w, P_PARAM, q);
		if (!x) return WRDE_NOSPACE;
		x->s = name;
		x->op = op;
		return 0;
	}
	if (op) return WRDE_SYNTAX;
	if (*p == ':') {
		colon = 1;
		p = lc(p + 1);
		if (!*p || !strchr("-=?+", *p)) goto bad;
	}
	if (*p && strchr("-=?+", *p)) {
		op = *p++;
	} else if (*p == '%' || *p == '#') {
		op = *p;
		t = lc(p + 1);
		if (*t == op) {
			op = op == '%' ? 'P' : 'H';
			t++;
		}
		p = t;
	} else {
		goto bad;
	}
	/* only a variable can be assigned to */
	if (op == '=' && !isnm0(*name)) return WRDE_SYNTAX;
	struct part *x = newpart(&ps->a, w, P_PARAM, q);
	if (!x) return WRDE_NOSPACE;
	x->s = name;
	x->op = op;
	x->colon = colon;
	ps->p = p;
	/* A pattern's own quoting decides what is literal, inside "..." too;
	 * in the other forms inside "...", single quotes are ordinary. */
	r = parse(ps, &x->w, op == '%' || op == 'P' || op == '#' || op == 'H' || !q ? C_BR : C_DQBR, 0);
	if (r) return r;
	ps->p++;                 /* the '}' */
	return 0;
bad:
	/* ${x@P}, ${x/a/b}, ${x:1}, ${x[0]}, ${!x}...: bash forms, some of
	 * which run commands; but one that does not even end ("${#x") is
	 * just a syntax error */
	return ps->nocmd && lex(ps->p, L_BR, ps->depth, q) ? WRDE_CMDSUB : WRDE_SYNTAX;
}

/* After '`': the command text with \$ \` \\ (and \" inside "...")
 * unescaped and backslash-newline removed. */
static int parse_bq(struct ps *ps, struct word *w, int q)
{
	const char *p = ps->p + 1;
	char *s = 0;
	size_t n = 0, cap = 0;
	if (ps->nocmd) return WRDE_CMDSUB;
	if (grow(&ps->a, &s, &n, &cap, "", 0)) return WRDE_NOSPACE;
	for (; *p != '`'; p++) {
		if (!*p) return WRDE_SYNTAX;
		if (*p == '\\') {
			if (!p[1]) return WRDE_SYNTAX;
			if (p[1] == '\n') {
				p++;
				continue;
			}
			if (strchr("$`\\", p[1]) || (q && p[1] == '"')) p++;
			else if (grow(&ps->a, &s, &n, &cap, p++, 1)) return WRDE_NOSPACE;
		}
		if (grow(&ps->a, &s, &n, &cap, p, 1)) return WRDE_NOSPACE;
	}
	struct part *x = newpart(&ps->a, w, P_CMD, q);
	if (!x) return WRDE_NOSPACE;
	x->s = s;
	ps->p = p + 1;
	return 0;
}

/* After "$'": a dollar-single-quoted string (XCU 2.2.4) with its escape
 * sequences decoded, as quoted text.  The unspecified cases: an unknown
 * escape, \c before a character other than @ A-Z [ \\ ] ^ _ a-z ? or \x
 * without a hex digit stays as written; \xHH takes at most two digits;
 * \ddd above 0377 is taken modulo 256; a NUL byte ends the text (the
 * rest up to the closing quote is dropped). */
static int parse_dsq(struct ps *ps, struct word *w, const char *p)
{
	char *s = 0, ch;
	size_t n = 0, cap = 0;
	unsigned c, d, k;
	int nul = 0;
	if (grow(&ps->a, &s, &n, &cap, "", 0)) return WRDE_NOSPACE;
	for (; *p != '\''; p++) {
		if (!*p) return WRDE_SYNTAX;
		c = (unsigned char)*p;
		if (c == '\\') switch (*++p) {
		case 0: return WRDE_SYNTAX;
		case '"': case '\'': case '\\': c = (unsigned char)*p; break;
		case 'a': c = 7; break;
		case 'b': c = 8; break;
		case 'e': c = 033; break;
		case 'f': c = '\f'; break;
		case 'n': c = '\n'; break;
		case 'r': c = '\r'; break;
		case 't': c = '\t'; break;
		case 'v': c = '\v'; break;
		case 'c':
			d = (unsigned char)p[1];
			if (d == '\\' && p[2] == '\\') {
				c = 034;           /* \c\\ */
				p += 2;
			} else if ((d >= '@' && d <= '_' && d != '\\') || (d >= 'a' && d <= 'z') || d == '?') {
				c = d == '?' ? 0177 : d & 037;
				p++;
			} else {
				c = '\\';
				p--;
			}
			break;
		case 'x':
			for (c = 0, k = 0; k < 2; k++, p++) {
				d = (unsigned char)p[1];
				if (isdig(d)) d -= '0';
				else if ((d | 32) >= 'a' && (d | 32) <= 'f') d = (d | 32) - 'a' + 10;
				else break;
				c = c * 16 + d;
			}
			if (!k) {
				c = '\\';
				p--;
			}
			break;
		case '0': case '1': case '2': case '3': case '4': case '5': case '6': case '7':
			for (c = 0, k = 0; k < 3 && *p >= '0' && *p <= '7'; k++) c = c * 8 + (*p++ - '0');
			p--;
			c &= 0377;
			break;
		default:
			/* unknown: the backslash stays, the character is read again */
			c = '\\';
			p--;
		}
		if (!c) nul = 1;
		ch = (char)c;
		if (!nul && grow(&ps->a, &s, &n, &cap, &ch, 1)) return WRDE_NOSPACE;
	}
	ps->p = p + 1;
	return addlit(ps, w, s, n, 1, 0);
}

static int parse_dollar(struct ps *ps, struct word *w, int ctx)
{
	int q = ctx != C_TOP && ctx != C_BR, r;
	const char *p = lc(ps->p + 1), *b, *e;
	struct part *x;
	if (*p == '{') {
		ps->p = p + 1;
		return parse_brace(ps, w, ctx);
	}
	if (*p == '(') {
		b = lc(p + 1);
		if (*b == '(') {
			e = lex(b + 1, L_AR, ps->depth, 1);
			if (!e) return WRDE_SYNTAX;
			if (*lc(e + 1) == ')') {
				x = newpart(&ps->a, w, P_ARITH, q);
				if (!x) return WRDE_NOSPACE;
				ps->p = b + 1;
				if ((r = parse(ps, &x->w, C_AR, e))) return r;
				ps->p = lc(e + 1) + 1;
				return 0;
			}
			/* "$((cmd) )": a command substitution of a subshell */
		}
		if (ps->nocmd) return WRDE_CMDSUB;
		e = lex(p + 1, L_CMD, ps->depth, 0);
		if (!e) return WRDE_SYNTAX;
		x = newpart(&ps->a, w, P_CMD, q);
		if (!x || grow(&ps->a, &x->s, &x->n, &x->cap, p + 1, e - p - 1)) return WRDE_NOSPACE;
		ps->p = e + 1;
		return 0;
	}
	if (*p == '\'' && (ctx == C_TOP || ctx == C_BR)) return parse_dsq(ps, w, p + 1);
	/* inside $[...], bash's single quotes do not quote; and bash also
	 * decodes $'...' where POSIX does not (a ${...} word inside "...",
	 * $((...))) */
	if (ps->nocmd && ((*p == '\'' && ctx != C_DQ) || *p == '[')) return WRDE_CMDSUB;
	if (isnm0(*p) || isdig(*p) || (*p && strchr("@*#?-$!", *p))) {
		char *name = 0;
		size_t n = 0, cap = 0;
		if (isdig(*p)) {
			/* $10 is ${1}0 */
			r = grow(&ps->a, &name, &n, &cap, p++, 1);
		} else if ((r = pname(ps, &p, &name))) {
			return r;
		}
		x = r ? 0 : newpart(&ps->a, w, P_PARAM, q);
		if (!x) return WRDE_NOSPACE;
		x->s = name;
		ps->p = p;
		return 0;
	}
	/* a '$' that starts nothing is itself */
	ps->p++;
	return addlit(ps, w, "$", 1, q, ctx == C_BR);
}

/*
 * Parse one word, or the inside of a "...", ${...} word or $((...))
 * (which ends at 'end'), appending its parts to w.  Stops at the end of
 * the word: a blank or the end of the string at top level, the closing
 * '"' (consumed), '}' (not consumed) or 'end'.
 */
static int parse(struct ps *ps, struct word *w, int ctx, const char *end)
{
	int q = ctx != C_TOP && ctx != C_BR, split = ctx == C_BR, r = 0;
	size_t mark = w->n;
	if (++ps->depth > MAXDEPTH) return WRDE_SYNTAX;
	/* "" is an empty field: a zero-length quoted part says so */
	if (ctx == C_DQ) r = addlit(ps, w, "", 0, 1, 0);
	else if (ctx == C_TOP || ctx == C_BR) r = tilde(ps, w, ctx);
	while (!r) {
		const char *p = ps->p = lc(ps->p);
		char c = *p;
		if (ctx == C_AR && p >= end) {
			if (p > end) r = WRDE_SYNTAX;   /* a nested expansion crossed the end */
			break;
		}
		if (!c) {
			if (ctx != C_TOP) r = WRDE_SYNTAX;
			break;
		}
		switch (c) {
		case '\\':
			if (!p[1]) return WRDE_SYNTAX;
			if (!q || strchr(ctx == C_DQBR ? "$`\"\\}" : "$`\"\\", p[1])) {
				r = addlit(ps, w, p + 1, 1, 1, 0);
				ps->p = p + 2;
			} else {
				r = addlit(ps, w, p, 1, 1, 0);
				ps->p = p + 1;
			}
			continue;
		case '\'':
			if (q) break;
			{
				const char *e = strchr(p + 1, '\'');
				if (!e) return WRDE_SYNTAX;
				r = addlit(ps, w, p + 1, e - p - 1, 1, 0);
				ps->p = e + 1;
			}
			continue;
		case '"':
			if (ctx == C_DQ) {
				ps->p = p + 1;
				goto out;
			}
			if (ctx == C_AR) break;
			ps->p = p + 1;
			r = parse(ps, w, C_DQ, 0);
			continue;
		case '`':
			r = parse_bq(ps, w, q);
			continue;
		case '$':
			r = parse_dollar(ps, w, ctx);
			continue;
		case '}':
			if (ctx == C_BR || ctx == C_DQBR) goto out;
			if (ctx == C_TOP) return WRDE_BADCHAR;
			break;
		case ' ': case '\t':
			if (ctx == C_TOP) goto out;
			break;
		case '<': case '>':
			/* bash's process substitution, which it performs in a
			 * ${...} word even inside double quotes */
			if ((ctx == C_BR || ctx == C_DQBR) && ps->nocmd && *lc(p + 1) == '(') return WRDE_CMDSUB;
			/* fall through */
		case '|': case '&': case ';': case '(': case ')': case '{': case '\n':
			if (ctx == C_TOP) return WRDE_BADCHAR;
			break;
		}
		r = addlit(ps, w, p, 1, q, split);
		ps->p = p + 1;
	}
	if (r) return r;
out:
	/* but "$@" with no arguments is no field at all */
	if (ctx == C_DQ && w->n > mark + 1 && w->v[mark].kind == P_LIT && !w->v[mark].n) {
		size_t i;
		for (i = mark + 1; i < w->n; i++)
			if (w->v[i].kind != P_PARAM || w->v[i].op || strcmp(w->v[i].s, "@")) break;
		if (i == w->n) {
			memmove(&w->v[mark], &w->v[mark + 1], (w->n - mark - 1) * sizeof *w->v);
			w->n--;
		}
	}
	ps->depth--;
	return 0;
}

struct words { struct word *v; size_t n, cap; };

static int parse_all(struct ps *ps, struct words *ws)
{
	for (;;) {
		const char *p = lc(ps->p);
		while (*p == ' ' || *p == '\t') p = lc(p + 1);
		if (!*p) return 0;
		ps->p = p;
		if (ws->n == ws->cap) {
			size_t cap = ws->cap ? 2 * ws->cap : 8;
			if (cap > SIZE_MAX / sizeof *ws->v) return WRDE_NOSPACE;
			struct word *v = aalloc(&ps->a, cap * sizeof *v);
			if (!v) return WRDE_NOSPACE;
			if (ws->n) memcpy(v, ws->v, ws->n * sizeof *v);
			ws->v = v;
			ws->cap = cap;
		}
		struct word *w = &ws->v[ws->n++];
		memset(w, 0, sizeof *w);
		int r = parse(ps, w, C_TOP, 0);
		if (r) return r;
	}
}

/* ------------------------------------------------------------------ */
/* Pass 2: expansion                                                   */

struct str { char *p; size_t n, cap; };

/* room for k more bytes and a NUL */
static int sroom(struct str *s, size_t k)
{
	if (k >= SIZE_MAX - s->n) return WRDE_NOSPACE;
	if (s->n + k >= s->cap) {
		size_t cap = s->cap > 16 ? s->cap : 16;
		while (cap <= s->n + k) cap = cap > SIZE_MAX / 2 ? SIZE_MAX : 2 * cap;
		char *t = realloc(s->p, cap);
		if (!t) return WRDE_NOSPACE;
		s->p = t;
		s->cap = cap;
	}
	return 0;
}

static int sput(struct str *s, const char *p, size_t n)
{
	if (sroom(s, n)) return WRDE_NOSPACE;
	if (n) memcpy(s->p + s->n, p, n);
	s->n += n;
	s->p[s->n] = 0;
	return 0;
}

struct field { char *val, *pat; int glob; };

/*
 * A field builder.  val is the field after quote removal, pat the same
 * text as a glob pattern (quoted * ? [ \ escaped), glob whether it has an
 * unquoted * ? or [.  pending: the field exists even if empty (it has a
 * character or a quoted part).  sep: the last delimiter was IFS white
 * space, which a following non-white IFS character joins.  one: no field
 * splitting, everything goes into a single string.
 */
struct fb {
	struct str val, pat;
	int pending, glob, sep, one;
	struct field *f;
	size_t nf, cap;
};

static void fb_free(struct fb *b)
{
	for (size_t i = 0; i < b->nf; i++) {
		free(b->f[i].val);
		free(b->f[i].pat);
	}
	free(b->f);
	free(b->val.p);
	free(b->pat.p);
}

static int fb_emit(struct fb *b)
{
	if (sput(&b->val, "", 0) || sput(&b->pat, "", 0)) return WRDE_NOSPACE;
	if (b->nf == b->cap) {
		size_t cap = b->cap ? 2 * b->cap : 4;
		struct field *f = cap > SIZE_MAX / sizeof *f ? 0 : realloc(b->f, cap * sizeof *f);
		if (!f) return WRDE_NOSPACE;
		b->f = f;
		b->cap = cap;
	}
	b->f[b->nf++] = (struct field){ b->val.p, b->pat.p, b->glob };
	b->val = b->pat = (struct str){ 0 };
	b->pending = b->glob = 0;
	return 0;
}

/* text that is not split: quoted, or unquoted literal text of the word.
 * A quoted character matches itself, inside a bracket expression too, so
 * the pattern escapes ] ! ^ - as well as * ? [ \ (not '/', which glob
 * must see bare, nor other bytes, which may be part of a character). */
static int fb_lit(struct fb *b, const char *s, size_t n, int q)
{
	if (sput(&b->val, s, n)) return WRDE_NOSPACE;
	if (q) {
		for (size_t i = 0, j; i < n; i = j + 1) {
			for (j = i; j < n && !strchr("*?[]\\!^-", s[j]); j++);
			if (sput(&b->pat, s + i, j - i)) return WRDE_NOSPACE;
			if (j < n && (sput(&b->pat, "\\", 1) || sput(&b->pat, s + j, 1))) return WRDE_NOSPACE;
		}
	} else {
		if (sput(&b->pat, s, n)) return WRDE_NOSPACE;
		for (size_t i = 0; i < n; i++)
			if (s[i] == '*' || s[i] == '?' || s[i] == '[') b->glob = 1;
	}
	if (q || n) b->pending = 1, b->sep = 0;
	return 0;
}

/* the result of an expansion: split at IFS characters unless quoted */
static int fb_exp(struct fb *b, const char *s, size_t n, int q)
{
	if (q || b->one) return fb_lit(b, s, n, q);
	const unsigned char *ifs = (const unsigned char *)getenv("IFS");
	unsigned char cls[256] = { 0 };
	int mb = MB_CUR_MAX > 1;
	if (!ifs) ifs = (const unsigned char *)" \t\n";
	for (; *ifs; ifs++)
		if (*ifs < 0x80 || !mb)    /* only single-byte characters delimit */
			cls[*ifs] = strchr(" \t\n\v\f\r", *ifs) ? 1 : 2;
	for (size_t i = 0, j; i < n; i++) {
		int k = cls[(unsigned char)s[i]];
		if (!k) {
			for (j = i; j < n && !cls[(unsigned char)s[j]]; j++);
			if (fb_lit(b, s + i, j - i, 0)) return WRDE_NOSPACE;
			i = j - 1;
		} else if (k == 1) {
			/* white space ends a field that has begun */
			if (b->pending) {
				if (fb_emit(b)) return WRDE_NOSPACE;
				b->sep = 1;
			}
		} else if (b->sep) {
			/* ":" after " " is one delimiter */
			b->sep = 0;
		} else if (fb_emit(b)) {
			return WRDE_NOSPACE;
		}
	}
	return 0;
}

struct ex {
	int flags;
	char **w;
	size_t nw, cap;
};

static int ev_word(struct ex *x, const struct word *w, struct fb *b);

/* expand a word into one string: its value, or for a pattern the glob
 * pattern with the quoted characters escaped */
static int ev_str(struct ex *x, const struct word *w, int pat, char **out)
{
	struct fb b = { .one = 1 };
	int r = ev_word(x, w, &b);
	if (!r) r = sput(&b.val, "", 0) || sput(&b.pat, "", 0) ? WRDE_NOSPACE : 0;
	if (r) {
		fb_free(&b);
		return r;
	}
	*out = pat ? b.pat.p : b.val.p;
	free(pat ? b.val.p : b.pat.p);
	return 0;
}

static size_t nparams(void)
{
	return __libc.argc > 1 && __libc.argv ? (size_t)__libc.argc - 1 : 0;
}

/* The value of a parameter other than $@ and $*, or 0 if unset; nb holds
 * the numeric ones. */
static const char *pvalue(const char *name, char nb[static 24])
{
	switch (*name) {
	case '#':
		snprintf(nb, 24, "%zu", nparams());
		return nb;
	case '$':
		snprintf(nb, 24, "%ld", (long)getpid());
		return nb;
	case '?':
		return "0";
	case '-':
		return "";
	case '!':
		return 0;
	}
	if (isdig(*name)) {
		size_t i = 0;
		for (; isdig(*name); name++) {
			if (i > (SIZE_MAX - 9) / 10) return 0;
			i = i * 10 + (*name - '0');
		}
		return __libc.argv && i < (size_t)__libc.argc ? __libc.argv[i] : 0;
	}
	return getenv(name);
}

/* the first character of IFS, which joins "$*" */
static size_t ifs0(const char **s)
{
	const char *ifs = getenv("IFS");
	if (!ifs) ifs = " ";
	*s = ifs;
	if (!*ifs) return 0;
	int k = mblen(ifs, MB_CUR_MAX);
	return k > 0 ? (size_t)k : 1;
}

/* "$*" as one string */
static int join(char **out)
{
	struct str s = { 0 };
	const char *sep;
	size_t k = ifs0(&sep);
	int r = sput(&s, "", 0);
	for (size_t i = 1; !r && i <= nparams(); i++) {
		if (i > 1) r = sput(&s, sep, k);
		if (!r) r = sput(&s, __libc.argv[i], strlen(__libc.argv[i]));
	}
	if (r) free(s.p);
	else *out = s.p;
	return r;
}

/* $@ and $* */
static int ev_params(struct fb *b, int c, int q)
{
	size_t np = nparams(), i;
	int r = 0;
	if (b->one || (q && c == '*')) {
		/* one string: "$*", or either in a word expanded to one string */
		const char *sep = " ";
		size_t k = c == '*' ? ifs0(&sep) : 1;
		r = fb_lit(b, "", 0, q);
		for (i = 1; !r && i <= np; i++) {
			if (i > 1) r = fb_lit(b, sep, k, q);
			if (!r) r = fb_lit(b, __libc.argv[i], strlen(__libc.argv[i]), q);
		}
		return r;
	}
	for (i = 1; !r && i <= np; i++) {
		const char *a = __libc.argv[i];
		if (i > 1) {
			/* each argument is a field of its own */
			if (q || b->pending) r = fb_emit(b);
			/* and is split on its own: a leading non-white IFS
			 * character delimits an empty field */
			b->sep = 0;
		}
		if (!r) r = fb_exp(b, a, strlen(a), q);
	}
	return r;
}

/* characters in s (bytes in single-byte locales; an invalid byte is one) */
static size_t nchars(const char *s)
{
	size_t n = 0, len = strlen(s);
	if (MB_CUR_MAX == 1) return len;
	mbstate_t st = { 0 };
	while (len) {
		size_t k = mbrlen(s, len, &st);
		if (k == (size_t)-1 || k == (size_t)-2 || !k) {
			k = 1;
			memset(&st, 0, sizeof st);
		}
		s += k;
		len -= k;
		n++;
	}
	return n;
}

/*
 * The first and last element of a pattern when it is one ASCII character
 * that must match itself, else -1.  A match of the pattern must then
 * begin or end with that byte, which rules out most positions without
 * calling fnmatch: ${x##*\/} on a long value tries only the positions
 * after a '/'.  After a '[' the last element is not known.
 */
static void pends(const char *p, int *first, int *last)
{
	int n = 0, br = 0, lit = -1;
	*first = -1;
	while (*p) {
		if (*p == '\\' && p[1]) lit = (unsigned char)p[1], p += 2;
		else if (*p == '*' || *p == '?' || *p == '[') br |= *p == '[', lit = -1, p++;
		else lit = (unsigned char)*p++;
		if (lit >= 0x80) lit = -1;
		if (!n++) *first = lit;
	}
	*last = br ? -1 : lit;
}

/* does p end in a backslash that escapes nothing? */
static int oddbs(const char *p, size_t n)
{
	size_t k = 0;
	while (k < n && p[n - 1 - k] == '\\') k++;
	return k & 1;
}

/*
 * ${v%pat} ${v%%pat} ${v#pat} ${v##pat}: the part [*b, *e) of v kept.
 * Each cut is tried with fnmatch, longest or shortest first, as in the
 * shell.  To keep the usual forms linear: a match must start (prefix
 * forms) or end (suffix forms) with the pattern's first or last literal
 * character, one test of "pat*" or "*pat" against the whole value rules
 * out values with no match at all, and "*R" has the same shortest
 * matching suffix as R ("R*" the same shortest matching prefix).
 */
static int trim(char *v, char *pat, int op, size_t *b, size_t *e)
{
	size_t n = strlen(v), k, i, pl;
	int first, last, pre = op == '#' || op == 'H';
	unsigned char *bd = 0;
	char *any;
	*b = 0;
	*e = n;
	if (op == '%') while (*pat == '*') pat++;
	pl = strlen(pat);
	if (op == '#')
		while (pl && pat[pl - 1] == '*' && !oddbs(pat, pl - 1)) pat[--pl] = 0;
	pends(pat, &first, &last);
	if (pre ? first >= 0 && (!n || (unsigned char)*v != first)
	        : last >= 0 && (!n || (unsigned char)v[n - 1] != last))
		return 0;
	if (!oddbs(pat, pl)) {
		if (!(any = malloc(pl + 2))) return WRDE_NOSPACE;
		memcpy(any + !pre, pat, pl);
		any[pre ? pl : 0] = '*';
		any[pl + 1] = 0;
		int m = !fnmatch(any, v, 0);
		free(any);
		if (!m) return 0;
	}
	if (MB_CUR_MAX > 1) {
		/* only cut between characters */
		mbstate_t st = { 0 };
		if (!(bd = calloc(n + 1, 1))) return WRDE_NOSPACE;
		for (i = 0; i < n;) {
			size_t l = mbrlen(v + i, n - i, &st);
			bd[i] = 1;
			if (l == (size_t)-1 || l == (size_t)-2 || !l) {
				l = 1;
				memset(&st, 0, sizeof st);
			}
			i += l;
		}
		bd[n] = 1;
	}
	for (k = 0; k <= n; k++) {
		if (pre) {
			i = op == '#' ? k : n - k;
			if ((bd && !bd[i]) || (last >= 0 && (!i || (unsigned char)v[i - 1] != last))) continue;
			char c = v[i];
			v[i] = 0;
			int m = !fnmatch(pat, v, 0);
			v[i] = c;
			if (m) {
				*b = i;
				break;
			}
		} else {
			i = op == 'P' ? k : n - k;
			if ((bd && !bd[i]) || (first >= 0 && (i == n || (unsigned char)v[i] != first))) continue;
			if (!fnmatch(pat, v + i, 0)) {
				*e = i;
				break;
			}
		}
	}
	free(bd);
	return 0;
}

static int ev_param(struct ex *x, struct fb *b, const struct part *pt)
{
	const char *name = pt->s, *v = 0;
	int op = pt->op, q = pt->q, pos = *name == '@' || *name == '*', r;
	int unset, null;
	char nb[24], *pat = 0, *s = 0;

	if (op == '%' || op == 'P' || op == '#' || op == 'H') {
		/* The value is taken before the pattern is expanded (which may
		 * assign to the variable), as a private copy; an unset parameter
		 * expands to nothing without expanding the pattern, as in the
		 * shells (glibc still expands it). */
		size_t from, to;
		if (pos) {
			if ((r = join(&s))) return r;
		} else if (!(v = pvalue(name, nb))) {
			return x->flags & WRDE_UNDEF ? WRDE_BADVAL : 0;
		} else if (!(s = strdup(v))) {
			return WRDE_NOSPACE;
		}
		r = ev_str(x, &pt->w, 1, &pat);
		if (!r) r = trim(s, pat, op, &from, &to);
		if (!r) r = fb_exp(b, s + from, to - from, q);
		free(pat);
		free(s);
		return r;
	}
	if (pos) {
		unset = !nparams();
		null = unset || (nparams() == 1 && !*__libc.argv[1]);
	} else {
		v = pvalue(name, nb);
		unset = !v;
		null = unset || !*v;
	}
	switch (op) {
	case 0: case 'L':
		if (unset && !pos && (x->flags & WRDE_UNDEF)) return WRDE_BADVAL;
		if (op == 'L') {
			int k = snprintf(nb, sizeof nb, "%zu", pos ? nparams() : v ? nchars(v) : 0);
			return fb_exp(b, nb, k, q);
		}
		break;
	case '-':
		if (unset || (pt->colon && null)) return ev_word(x, &pt->w, b);
		break;
	case '+':
		if (unset || (pt->colon && null)) return 0;
		return ev_word(x, &pt->w, b);
	case '=':
		if (unset || (pt->colon && null)) {
			if ((r = ev_str(x, &pt->w, 0, &s))) return r;
			r = setenv(name, s, 1) ? WRDE_NOSPACE : fb_exp(b, s, strlen(s), q);
			free(s);
			return r;
		}
		break;
	case '?':
		if (unset || (pt->colon && null)) {
			if ((r = ev_str(x, &pt->w, 0, &s))) return r;
			if (x->flags & WRDE_SHOWERR)
				fprintf(stderr, "%s: %s\n", name, *s ? s : "parameter null or not set");
			free(s);
			return WRDE_BADVAL;
		}
		break;
	}
	if (pos) return ev_params(b, *name, q);
	return v ? fb_exp(b, v, strlen(v), q) : 0;
}

static int ev_tilde(struct fb *b, const struct part *pt)
{
	const char *home = pt->n ? 0 : getenv("HOME");
	struct passwd pw, *res = 0;
	char *buf = 0;
	int r = 0;
	/* the _r functions, so as not to overwrite the caller's getpwnam() */
	for (size_t size = 1024; !home && size <= 1 << 20; size *= 2) {
		char *nb = realloc(buf, size);
		if (!nb) {
			r = WRDE_NOSPACE;
			break;
		}
		buf = nb;
		int e = pt->n ? getpwnam_r(pt->s, &pw, buf, size, &res) : getpwuid_r(getuid(), &pw, buf, size, &res);
		if (e != ERANGE) {
			if (!e && res) home = pw.pw_dir;
			break;
		}
	}
	/* as if quoted: not split, not a pattern; for an unknown user the
	 * text stays, and in an unquoted ${x:-~a b} it is split like the rest
	 * of the word (the prefix there runs to '/' or '}') */
	if (!r && home) {
		r = fb_lit(b, home, strlen(home), 1);
	} else if (!r) {
		int (*add)(struct fb *, const char *, size_t, int) = pt->split ? fb_exp : fb_lit;
		r = add(b, "~", 1, 0) || add(b, pt->s, pt->n, 0) ? WRDE_NOSPACE : 0;
	}
	free(buf);
	return r;
}

/* Run a command substitution: /bin/sh -c cmd with our environment and
 * stdin, its stdout read through a pipe, stderr to /dev/null unless
 * WRDE_SHOWERR.  The exit status does not matter. */
static int run(const char *cmd, int flags, struct str *out)
{
	int p[2], e, r = 0, st;
	pid_t pid;
	posix_spawn_file_actions_t fa;
	if (flags & WRDE_NOCMD) return WRDE_CMDSUB;   /* never: the parser refuses */
	if (pipe2(p, O_CLOEXEC)) return WRDE_NOSPACE;
	if (!(e = posix_spawn_file_actions_init(&fa))) {
		e = posix_spawn_file_actions_adddup2(&fa, p[1], 1);
		if (!e && !(flags & WRDE_SHOWERR))
			e = posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
		if (!e) {
			char *argv[] = { (char *)"sh", (char *)"-c", (char *)cmd, 0 };
			e = posix_spawn(&pid, _PATH_BSHELL, &fa, 0, argv, __environ);
		}
		posix_spawn_file_actions_destroy(&fa);
	}
	close(p[1]);
	if (e) {
		close(p[0]);
		return WRDE_NOSPACE;
	}
	for (;;) {
		if (sroom(out, 4096)) {
			r = WRDE_NOSPACE;   /* the child gets SIGPIPE */
			break;
		}
		ssize_t k = read(p[0], out->p + out->n, out->cap - out->n - 1);
		if (k < 0 && errno == EINTR) continue;
		if (k <= 0) break;
		out->n += k;
	}
	close(p[0]);
	while (waitpid(pid, &st, 0) < 0 && errno == EINTR);
	if (r || !out->p) return r ? r : sput(out, "", 0);
	/* a NUL cannot be part of a word: drop them, as shells do; then the
	 * trailing newlines */
	size_t j = 0;
	for (size_t i = 0; i < out->n; i++)
		if (out->p[i]) out->p[j++] = out->p[i];
	while (j && out->p[j - 1] == '\n') j--;
	out->n = j;
	out->p[j] = 0;
	return 0;
}

static int arith(const char *s, int flags, long *out);

static int ev_word(struct ex *x, const struct word *w, struct fb *b)
{
	int r = 0;
	for (size_t i = 0; !r && i < w->n; i++) {
		const struct part *pt = &w->v[i];
		switch (pt->kind) {
		case P_LIT:
			r = pt->split ? fb_exp(b, pt->s, pt->n, 0) : fb_lit(b, pt->s, pt->n, pt->q);
			break;
		case P_TILDE:
			r = ev_tilde(b, pt);
			break;
		case P_PARAM:
			r = ev_param(x, b, pt);
			break;
		case P_CMD: {
			struct str o = { 0 };
			r = run(pt->s, x->flags, &o);
			if (!r) r = fb_exp(b, o.p, o.n, pt->q);
			free(o.p);
			break;
		}
		case P_ARITH: {
			char *s, nb[24];
			long v;
			if ((r = ev_str(x, &pt->w, 0, &s))) break;
			r = arith(s, x->flags, &v);
			free(s);
			if (!r) r = fb_exp(b, nb, snprintf(nb, sizeof nb, "%ld", v), pt->q);
			break;
		}
		}
	}
	return r;
}

static int addword(struct ex *x, char *s)
{
	if (!s) return WRDE_NOSPACE;
	if (x->nw == x->cap) {
		size_t cap = x->cap ? 2 * x->cap : 8;
		char **v = cap > SIZE_MAX / sizeof *v ? 0 : realloc(x->w, cap * sizeof *v);
		if (!v) {
			free(s);
			return WRDE_NOSPACE;
		}
		x->w = v;
		x->cap = cap;
	}
	x->w[x->nw++] = s;
	return 0;
}

/* expand one word of the input into words of the result */
static int ev_top(struct ex *x, const struct word *w)
{
	struct fb b = { 0 };
	int r = ev_word(x, w, &b);
	if (!r && b.pending) r = fb_emit(&b);
	for (size_t i = 0; !r && i < b.nf; i++) {
		struct field *f = &b.f[i];
		glob_t g = { 0 };
		int gr = f->glob ? glob(f->pat, 0, 0, &g) : GLOB_NOMATCH;
		if (!gr) {
			for (size_t j = 0; !r && j < g.gl_pathc; j++) r = addword(x, strdup(g.gl_pathv[j]));
		} else if (gr == GLOB_NOSPACE) {
			r = WRDE_NOSPACE;
		} else {
			/* no match: the field stays, after quote removal */
			r = addword(x, f->val);
			f->val = 0;
		}
		if (f->glob) globfree(&g);
	}
	fb_free(&b);
	return r;
}

/* ------------------------------------------------------------------ */
/* Arithmetic                                                          */

struct ar {
	const char *p;
	int depth, flags, err;
};

#define LBITS (sizeof(long) * CHAR_BIT)

static void aws(struct ar *a)
{
	while (*a->p == ' ' || *a->p == '\t' || *a->p == '\n') a->p++;
}

/* an integer constant at *pp: decimal, 0x hex or leading-0 octal */
static int number(const char **pp, unsigned long *out)
{
	const char *p = *pp;
	unsigned long v = 0;
	unsigned base = 10, d;
	if (*p == '0') {
		base = 8;
		if ((p[1] | 32) == 'x') {
			base = 16;
			p += 2;
			if (!isdig(*p) && ((*p | 32) < 'a' || (*p | 32) > 'f')) return -1;
		}
	}
	for (;; p++) {
		if (isdig(*p)) d = *p - '0';
		else if (base == 16 && (*p | 32) >= 'a' && (*p | 32) <= 'f') d = (*p | 32) - 'a' + 10;
		else break;
		if (d >= base || v > (ULONG_MAX - d) / base) return -1;
		v = v * base + d;
	}
	if (isnm(*p)) return -1;
	*pp = p;
	*out = v;
	return 0;
}

/* The value of a variable used in an expression.  It is never evaluated
 * as an expression: it must be an integer constant. */
static long var(struct ar *a, const char *name, size_t n, int ev)
{
	char **e;
	const char *s = 0;
	unsigned long u;
	int neg = 0;
	if (!ev || a->err) return 0;
	for (e = __environ; e && *e; e++)
		if (!strncmp(*e, name, n) && (*e)[n] == '=') {
			s = *e + n + 1;
			break;
		}
	if (!s) {
		if (a->flags & WRDE_UNDEF) a->err = WRDE_BADVAL;
		return 0;
	}
	while (*s == ' ' || *s == '\t' || *s == '\n') s++;
	if (!*s) return 0;
	if (*s == '-' || *s == '+') neg = *s++ == '-';
	/* number() takes "" as 0: a lone sign is no constant */
	if (!isdig(*s) || number(&s, &u)) goto bad;
	while (*s == ' ' || *s == '\t' || *s == '\n') s++;
	if (*s) goto bad;
	return (long)(neg ? 0 - u : u);
bad:
	a->err = WRDE_SYNTAX;
	return 0;
}

static void setvar(struct ar *a, const char *name, size_t n, long v)
{
	char nb[24], *s = malloc(n + 1);
	if (!s) {
		a->err = WRDE_NOSPACE;
		return;
	}
	memcpy(s, name, n);
	s[n] = 0;
	snprintf(nb, sizeof nb, "%ld", v);
	if (setenv(s, nb, 1)) a->err = WRDE_NOSPACE;
	free(s);
}

static long binop(struct ar *a, int op, long l, long r, int ev)
{
	unsigned long ul = l, ur = r;
	switch (op) {
	case '*': return (long)(ul * ur);
	case '/': case '%':
		if (!ev) return 0;
		if (!r || (op == '/' && r == -1 && l == LONG_MIN)) {
			a->err = WRDE_SYNTAX;
			return 0;
		}
		if (r == -1) return op == '/' ? -l : 0;
		return op == '/' ? l / r : l % r;
	case '+': return (long)(ul + ur);
	case '-': return (long)(ul - ur);
	case 'l': return (long)(ul << (ur & (LBITS - 1)));
	case 'r': {
		unsigned s = ur & (LBITS - 1);
		return l < 0 ? ~(long)(~ul >> s) : (long)(ul >> s);
	}
	case '<': return l < r;
	case 'L': return l <= r;
	case '>': return l > r;
	case 'G': return l >= r;
	case 'e': return l == r;
	case 'n': return l != r;
	case '&': return l & r;
	case '^': return l ^ r;
	case '|': return l | r;
	}
	return 0;
}

/* the binary operator at p (not an assignment operator), its length */
static int binop_at(const char *p, int *len)
{
	*len = 1;
	switch (*p) {
	case '*': case '/': case '%': case '+': case '-': case '^':
		return p[1] == '=' ? 0 : *p;
	case '<': case '>':
		if (p[1] == *p) {
			*len = 2;
			return p[2] == '=' ? 0 : *p == '<' ? 'l' : 'r';
		}
		if (p[1] == '=') {
			*len = 2;
			return *p == '<' ? 'L' : 'G';
		}
		return *p;
	case '=': case '!':
		*len = 2;
		return p[1] == '=' ? (*p == '=' ? 'e' : 'n') : 0;
	case '&': case '|':
		if (p[1] == *p) {
			*len = 2;
			return *p == '&' ? 'a' : 'o';
		}
		return p[1] == '=' ? 0 : *p;
	}
	return 0;
}

static int prec(int op)
{
	switch (op) {
	case '*': case '/': case '%': return 10;
	case '+': case '-': return 9;
	case 'l': case 'r': return 8;
	case '<': case 'L': case '>': case 'G': return 7;
	case 'e': case 'n': return 6;
	case '&': return 5;
	case '^': return 4;
	case '|': return 3;
	case 'a': return 2;
	default: return 1;    /* 'o' */
	}
}

static long assign(struct ar *a, int ev);

static int deeper(struct ar *a)
{
	if (++a->depth <= MAXDEPTH) return 1;
	a->err = WRDE_SYNTAX;
	return 0;
}

static long unary(struct ar *a, int ev)
{
	char c;
	long v;
	aws(a);
	c = *a->p;
	if (c == '+' || c == '-' || c == '~' || c == '!' || c == '(') {
		if (!deeper(a)) return 0;
		a->p++;
		if (c == '(') {
			v = assign(a, ev);
			aws(a);
			if (!a->err && *a->p++ != ')') a->err = WRDE_SYNTAX;
		} else {
			v = unary(a, ev);
			v = c == '-' ? (long)(0 - (unsigned long)v) : c == '~' ? ~v : c == '!' ? !v : v;
		}
		a->depth--;
		return v;
	}
	if (isdig(c)) {
		unsigned long u;
		if (number(&a->p, &u)) a->err = WRDE_SYNTAX;
		return (long)u;
	}
	if (isnm0(c)) {
		const char *s = a->p;
		while (isnm(*a->p)) a->p++;
		return var(a, s, a->p - s, ev);
	}
	a->err = WRDE_SYNTAX;
	return 0;
}

/* binary operators of precedence minp and above; && || short-circuit */
static long binary(struct ar *a, int minp, int ev)
{
	long l = unary(a, ev), r;
	int op, len;
	for (;;) {
		if (a->err) return 0;
		aws(a);
		if (!(op = binop_at(a->p, &len)) || prec(op) < minp) return l;
		a->p += len;
		if (op == 'a') {
			r = binary(a, prec(op) + 1, ev && l);
			l = l && r;
		} else if (op == 'o') {
			r = binary(a, prec(op) + 1, ev && !l);
			l = l || r;
		} else {
			r = binary(a, prec(op) + 1, ev);
			if (!a->err) l = binop(a, op, l, r, ev);
		}
	}
}

static long cond(struct ar *a, int ev)
{
	long c = binary(a, 1, ev), t, f;
	if (a->err) return 0;
	aws(a);
	if (*a->p != '?') return c;
	if (!deeper(a)) return 0;
	a->p++;
	t = assign(a, ev && c);
	aws(a);
	if (a->err || *a->p++ != ':') {
		if (!a->err) a->err = WRDE_SYNTAX;
		return 0;
	}
	f = cond(a, ev && !c);
	a->depth--;
	return c ? t : f;
}

static long assign(struct ar *a, int ev)
{
	const char *s, *t;
	int op = 0, len = 0;
	long v;
	aws(a);
	s = t = a->p;
	if (isnm0(*s)) {
		while (isnm(*t)) t++;
		size_t n = t - s;
		while (*t == ' ' || *t == '\t' || *t == '\n') t++;
		if (t[0] == '=' && t[1] != '=') op = '=', len = 1;
		else if (t[0] && t[1] == '=' && strchr("*/%+-&^|", t[0])) op = t[0], len = 2;
		else if ((t[0] == '<' || t[0] == '>') && t[1] == t[0] && t[2] == '=')
			op = t[0] == '<' ? 'l' : 'r', len = 3;
		if (op) {
			if (!deeper(a)) return 0;
			a->p = t + len;
			v = assign(a, ev);
			a->depth--;
			if (op != '=') v = binop(a, op, var(a, s, n, ev), v, ev);
			if (!a->err && ev) setvar(a, s, n, v);
			return a->err ? 0 : v;
		}
	}
	return cond(a, ev);
}

static int arith(const char *s, int flags, long *out)
{
	struct ar a = { .p = s, .flags = flags };
	long v = assign(&a, 1);
	aws(&a);
	if (!a.err && *a.p) a.err = WRDE_SYNTAX;
	*out = v;
	return a.err;
}

/* ------------------------------------------------------------------ */

void wordfree(wordexp_t *we)
{
	if (!we->we_wordv) return;
	for (size_t i = 0; i < we->we_wordc; i++) free(we->we_wordv[we->we_offs + i]);
	free(we->we_wordv);
	we->we_wordv = 0;
	we->we_wordc = 0;
}

/* add the new words to *we (all or none) */
static int merge(wordexp_t *we, struct ex *x, int flags)
{
	size_t offs = (flags & WRDE_DOOFFS) ? we->we_offs : 0;
	size_t old = (flags & WRDE_APPEND) ? we->we_wordc : 0, n = x->nw;
	size_t lim = SIZE_MAX / sizeof(char *);
	char **ov = (flags & WRDE_APPEND) ? we->we_wordv : 0, **v;
	/* we_offs and we_wordc come from the caller: the size must not wrap */
	if (old >= lim || n >= lim - old || offs >= lim - old - n) return WRDE_NOSPACE;
	if (!(v = realloc(ov, (offs + old + n + 1) * sizeof *v))) return WRDE_NOSPACE;
	if (!ov)
		for (size_t i = 0; i < offs; i++) v[i] = 0;
	if (n) memcpy(v + offs + old, x->w, n * sizeof *v);
	v[offs + old + n] = 0;
	we->we_wordv = v;
	we->we_wordc = old + n;
	if (!(flags & (WRDE_APPEND | WRDE_DOOFFS))) we->we_offs = 0;
	return 0;
}

int wordexp(const char *restrict s, wordexp_t *restrict we, int flags)
{
	struct ps ps = { .p = s, .nocmd = !!(flags & WRDE_NOCMD) };
	struct words ws = { 0 };
	struct ex x = { .flags = flags };
	int r;

	/* WRDE_REUSE is wordfree followed by wordexp, whatever happens next */
	if (flags & WRDE_REUSE) wordfree(we);
	r = parse_all(&ps, &ws);
	for (size_t i = 0; !r && i < ws.n; i++) r = ev_top(&x, &ws.v[i]);
	afree(ps.a);
	if (!r) r = merge(we, &x, flags);
	if (r) {
		for (size_t i = 0; i < x.nw; i++) free(x.w[i]);
		/* POSIX: after WRDE_NOSPACE *we holds the words expanded, here
		 * none; after the other errors it is not modified */
		if (r == WRDE_NOSPACE && !(flags & WRDE_APPEND)) {
			we->we_wordc = 0;
			we->we_wordv = 0;
			if (!(flags & WRDE_DOOFFS)) we->we_offs = 0;
		}
	}
	free(x.w);
	return r;
}
