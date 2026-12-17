/*
 * lib-spfxd — wordexp / wordfree.
 *
 * The words are first checked here: unquoted shell operators
 * (| & ; < > ( ) { } newline) give WRDE_BADCHAR and, with WRDE_NOCMD,
 * command substitution anywhere in the words, including inside ${...}
 * and $((...)), gives WRDE_CMDSUB (see nocmd()).  The expansion itself (tilde,
 * parameter, command and arithmetic expansion, field splitting, pathname
 * expansion, quote removal) is then performed by /bin/sh, exactly as a
 * shell would, with
 *     eval "printf '%s\0' x $words"
 * and the NUL-separated fields read back through a pipe.
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wordexp.h>

/* Find the end of a $(...), $((...)) or ${...} starting at s (just past
 * the opening bracket), honouring quotes and nesting. */
static const char *skip_group(const char *s, char open, char close)
{
	int depth = 1;
	while (*s) {
		char c = *s++;
		if (c == '\\' && *s) { s++; continue; }
		if (c == '\'') { while (*s && *s != '\'') s++; if (*s) s++; continue; }
		if (c == '"') {
			while (*s && *s != '"') { if (*s == '\\' && s[1]) s++; s++; }
			if (*s) s++;
			continue;
		}
		if (c == open) depth++;
		else if (c == close && !--depth) return s;
	}
	return 0;
}

/* End of the $((...)) whose body starts at s, by plain parenthesis
 * counting with no regard to quotes. */
static const char *skip_parens(const char *s)
{
	int depth = 1;
	for (; *s; s++) {
		if (*s == '\\' && s[1]) s++;
		else if (*s == '(') depth++;
		else if (*s == ')' && !--depth) return s + 1;
	}
	return 0;
}

static int isalpha_(char c) { return (c | 32) >= 'a' && (c | 32) <= 'z'; }
static int isdigit_(char c) { return c >= '0' && c <= '9'; }

/* Does s start with a parameter (a name, digits or a special parameter),
 * an optional [subscript], then '@', one letter and '}'?  A subscript
 * with quotes or a backslash in it, or with no end, counts as yes. */
static int param_op(const char *s)
{
	if (*s == '_' || isalpha_(*s)) {
		while (*s == '_' || isalpha_(*s) || isdigit_(*s)) s++;
	} else if (isdigit_(*s)) {
		while (isdigit_(*s)) s++;
	} else if (*s && strchr("@*#?-$!", *s)) {
		s++;
	}
	if (*s == '[') {
		int depth = 1;
		for (s++; depth; s++) {
			if (!*s || *s == '\'' || *s == '"' || *s == '\\') return 1;
			if (*s == '[') depth++;
			else if (*s == ']') depth--;
		}
	}
	return *s == '@' && isalpha_(s[1]) && s[2] == '}';
}

/* Is the ${...} whose body starts at s bash's ${parameter@op}, with an
 * optional '!' or '#' before the parameter? */
static int at_op(const char *s)
{
	return param_op(s) || ((*s == '!' || *s == '#') && param_op(s + 1));
}

/*
 * WRDE_NOCMD: is command substitution requested anywhere in s?  The
 * answer must err on the side of yes, since the words are handed to a
 * real shell, which may be bash.  A backtick, "$(" not starting "$((",
 * a backslash-newline (which the shell removes before it looks for
 * "$(", even inside double quotes), bash's $'...' (which can spell any
 * character), its $[...] arithmetic (whose single quotes do not quote)
 * and its ${name@op} transformations (@P expands a value as a prompt,
 * running any command substitution in it) are rejected wherever they
 * appear.  So are "<(" and ">(" (process substitution, which bash
 * performs even inside double-quoted ${...}), except inside plain
 * double quotes and inside a $((...)) known to be arithmetic.
 * The only text skipped is that inside single quotes in plain unquoted
 * context: within double quotes, ${...} and $((...)) shells disagree on
 * whether a single quote quotes, so their contents are always inspected.
 * Where such a group ends is certain only if it contains no quotes at
 * all; after one that does, single quotes are not trusted again.  A
 * backslash escapes the next character in every context that remains.
 * "$((" counts as arithmetic only when it ends in "))" both by
 * quote-aware and by plain parenthesis counting; otherwise a shell such
 * as bash may read it as a command substitution of a subshell.
 */
static int nocmd(const char *s)
{
	int dq = 0, always = 0, arith = 0;
	const char *gend = 0;            /* inside a ${...} or $((...)) up to here */
	while (*s) {
		if (gend && s >= gend) gend = 0;
		int grouped = always || gend;
		char c = *s++;
		switch (c) {
		case '\\':
			if (*s == '\n') return WRDE_CMDSUB;
			if (*s) s++;
			break;
		case '\'':
			if (dq || grouped) break;
			while (*s && *s != '\'') s++;
			if (*s) s++;
			break;
		case '"':
			dq = !dq;
			break;
		case '`':
			return WRDE_CMDSUB;
		case '<': case '>':
			if (*s == '(' && !(grouped ? gend && arith : dq)) return WRDE_CMDSUB;
			break;
		case '$': {
			const char *body, *e;
			int a = 0;
			if (*s == '\'' && (!dq || grouped)) return WRDE_CMDSUB;
			if (*s == '[') return WRDE_CMDSUB;
			if (*s == '{') {
				body = ++s;
				if (at_op(body)) return WRDE_CMDSUB;
				e = skip_group(body, '{', '}');
			} else if (*s == '(') {
				if (s[1] != '(') return WRDE_CMDSUB;
				body = s += 2;
				e = skip_group(body, '(', ')');
				if (!e || *e != ')' || skip_parens(body) != e) return WRDE_CMDSUB;
				e++;
				a = 1;
			} else {
				break;
			}
			if (grouped) break;
			/* arith: a ${...} nested in it may hold a process substitution */
			for (const char *q = body; e && q < e; q++) {
				if (*q == '\'' || *q == '"') e = 0;
				else if (*q == '$' && q[1] == '{') a = 0;
			}
			if (e) {
				gend = e;
				arith = a;
			} else {
				always = 1;
			}
			break;
		}
		}
	}
	return 0;
}

static int check(const char *s, int flags)
{
	if ((flags & WRDE_NOCMD) && nocmd(s)) return WRDE_CMDSUB;
	int dq = 0;
	while (*s) {
		char c = *s++;
		switch (c) {
		case '\\':
			if (*s) s++;
			break;
		case '\'':
			if (dq) break;
			while (*s && *s != '\'') s++;
			if (!*s) return WRDE_SYNTAX;
			s++;
			break;
		case '"':
			dq = !dq;
			break;
		case '`':
			if (flags & WRDE_NOCMD) return WRDE_CMDSUB;
			while (*s && *s != '`') { if (*s == '\\' && s[1]) s++; s++; }
			if (!*s) return WRDE_SYNTAX;
			s++;
			break;
		case '$':
			if (*s == '(') {
				if (s[1] == '(') {
					const char *e = skip_group(s + 2, '(', ')');
					if (!e || *e != ')') return WRDE_SYNTAX;
					s = e + 1;
				} else {
					if (flags & WRDE_NOCMD) return WRDE_CMDSUB;
					const char *e = skip_group(s + 1, '(', ')');
					if (!e) return WRDE_SYNTAX;
					s = e;
				}
			} else if (*s == '{') {
				const char *e = skip_group(s + 1, '{', '}');
				if (!e) return WRDE_SYNTAX;
				s = e;
			}
			break;
		case '|': case '&': case ';': case '<': case '>': case '(': case ')':
		case '{': case '}': case '\n':
			if (!dq) return WRDE_BADCHAR;
			break;
		}
	}
	return dq ? WRDE_SYNTAX : 0;
}

void wordfree(wordexp_t *we)
{
	if (!we->we_wordv) return;
	for (size_t i = 0; i < we->we_wordc; i++) free(we->we_wordv[we->we_offs + i]);
	free(we->we_wordv);
	we->we_wordv = 0;
	we->we_wordc = 0;
}

int wordexp(const char *restrict s, wordexp_t *restrict we, int flags)
{
	int r = check(s, flags);
	if (r) return r;
	if (flags & WRDE_REUSE) wordfree(we);
	if (!(flags & WRDE_APPEND)) {
		we->we_wordc = 0;
		we->we_wordv = 0;
		if (!(flags & WRDE_DOOFFS)) we->we_offs = 0;
	}

	int p[2];
	if (pipe2(p, O_CLOEXEC) < 0) return WRDE_NOSPACE;
	const char *script = (flags & WRDE_UNDEF) ? "set -u; eval \"printf '%s\\\\0' x $1\""
	                                          : "eval \"printf '%s\\\\0' x $1\"";
	pid_t pid = fork();
	if (pid < 0) {
		close(p[0]);
		close(p[1]);
		return WRDE_NOSPACE;
	}
	if (!pid) {
		dup2(p[1], 1);
		if (!(flags & WRDE_SHOWERR)) {
			int fd = open("/dev/null", O_WRONLY);
			if (fd >= 0) dup2(fd, 2);
		}
		execl("/bin/sh", "sh", "-c", script, "sh", s, (char *)0);
		_exit(127);
	}
	close(p[1]);
	size_t cap = 4096, len = 0;
	char *buf = malloc(cap);
	ssize_t k;
	while (buf && (k = read(p[0], buf + len, cap - len)) != 0) {
		if (k < 0) {
			if (errno == EINTR) continue;
			break;
		}
		len += (size_t)k;
		if (len == cap) {
			char *nb = realloc(buf, cap * 2);
			if (!nb) { free(buf); buf = 0; break; }
			buf = nb;
			cap *= 2;
		}
	}
	close(p[0]);
	int status;
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR);
	if (!buf) return WRDE_NOSPACE;
	if (!WIFEXITED(status) || WEXITSTATUS(status)) {
		free(buf);
		return (flags & WRDE_UNDEF) ? WRDE_BADVAL : WRDE_SYNTAX;
	}
	/* fields: "x\0" then one per word */
	size_t n = 0;
	for (size_t i = 0; i < len; i++) if (!buf[i]) n++;
	if (n) n--;
	size_t offs = (flags & WRDE_DOOFFS) ? we->we_offs : 0;
	size_t old = we->we_wordc;
	/* we_offs comes from the caller: the size must not wrap */
	char **v = offs >= SIZE_MAX / sizeof *v - old - n - 1 ? 0 :
		realloc(we->we_wordv, (offs + old + n + 1) * sizeof *v);
	if (!v) {
		free(buf);
		return WRDE_NOSPACE;
	}
	if (!we->we_wordv)
		for (size_t i = 0; i < offs; i++) v[i] = 0;
	we->we_wordv = v;
	char *f = buf + strlen(buf) + 1;               /* skip the "x" */
	for (size_t i = 0; i < n; i++) {
		v[offs + old + i] = strdup(f);
		if (!v[offs + old + i]) {
			we->we_wordc = old + i;
			v[offs + old + i] = 0;
			free(buf);
			return WRDE_NOSPACE;
		}
		f += strlen(f) + 1;
	}
	we->we_wordc = old + n;
	v[offs + we->we_wordc] = 0;
	free(buf);
	return 0;
}
