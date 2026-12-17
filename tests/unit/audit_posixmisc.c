/* lib-spfxd test — regressions from the POSIX-misc audit: passwd/group
 * iterator buffers, getopt_long permutation of short-option clusters,
 * realpath through non-directories, nftw FTW_CHDIR, nested ftw,
 * lio_listio per-request errors, fdopendir, scandir and errno,
 * readlink/ttyname_r with a zero-sized buffer, wcwidth of non-printables. */
#include <aio.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <getopt.h>
#include <grp.h>
#include <limits.h>
#include <locale.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>
#include "t.h"

static char root[64];

/* ---- passwd / group ---- */
static void test_pwgr(void)
{
	char pwf[PATH_MAX];
	snprintf(pwf, sizeof pwf, "%s/passwd", root);

	/* find a group with a member (for getgrouplist) and the first two
	 * group names (for the "does not reset getgrent" check) */
	char member[256] = "", first[256] = "", second[256] = "";
	gid_t mgid = 0;
	struct group *g;
	setgrent();
	for (int i = 0; (g = getgrent()); i++) {
		if (i == 0) snprintf(first, sizeof first, "%s", g->gr_name);
		if (i == 1) snprintf(second, sizeof second, "%s", g->gr_name);
		if (!*member && g->gr_mem[0] && strlen(g->gr_mem[0]) < 200) {
			snprintf(member, sizeof member, "%s", g->gr_mem[0]);
			mgid = g->gr_gid;
		}
	}
	endgrent();

	FILE *f = fopen(pwf, "w");
	CHECK(f != NULL, "create passwd file");
	if (!f) return;
	fprintf(f, "%s:x:4242:4242:gecos:/home/dir:/bin/sh\n", *member ? member : "alice");
	fclose(f);

	f = fopen(pwf, "r");
	struct passwd *pw = f ? fgetpwent(f) : 0;
	CHECK(pw != NULL, "fgetpwent");
	if (!pw) {
		if (f) fclose(f);
		return;
	}
	if (*first) {
		/* a group read must not overwrite the passwd record */
		setgrent();
		g = getgrent();
		CHECK(g != NULL, "getgrent");
		endgrent();
		CHECK_EQ_STR(pw->pw_dir, "/home/dir");
		CHECK_EQ_STR(pw->pw_shell, "/bin/sh");
	} else {
		SKIP("/etc/group is empty");
	}
	if (*member) {
		/* the usual getgrouplist(pw->pw_name, ...) pattern */
		gid_t groups[256];
		int n = 256, found = 0;
		int r = getgrouplist(pw->pw_name, 4242, groups, &n);
		CHECK(r >= 1 && groups[0] == 4242, "getgrouplist r=%d", r);
		for (int i = 1; i < r; i++) if (groups[i] == mgid) found = 1;
		CHECK(found, "getgrouplist(%s) lacks gid %u", member, (unsigned)mgid);
		CHECK_EQ_STR(pw->pw_name, member);
	} else {
		SKIP("no group with members in /etc/group");
	}
	fclose(f);

	if (*second) {
		/* getgrouplist must not disturb the caller's getgrent iteration */
		setgrent();
		g = getgrent();
		CHECK(g && !strcmp(g->gr_name, first), "getgrent first");
		gid_t groups[64];
		int n = 64;
		getgrouplist("nobody-spfxd", 4242, groups, &n);
		g = getgrent();
		CHECK(g && !strcmp(g->gr_name, second), "getgrent after getgrouplist = %s, expected %s",
			g ? g->gr_name : "(null)", second);
		endgrent();
	}
}

/* ---- getopt_long permutation with clusters ---- */
static void test_getopt(void)
{
	static const struct option lo[] = { { "verbose", no_argument, 0, 'v' }, { 0, 0, 0, 0 } };
	char *av1[] = { "prog", "file", "-ab", 0 };
	char got[16];
	int c, k = 0;
	optind = 0;
	opterr = 0;
	while ((c = getopt_long(3, av1, "ab", lo, 0)) != -1 && k < 10) got[k++] = (char)c;
	got[k] = 0;
	CHECK_EQ_STR(got, "ab");
	CHECK_EQ_INT(optind, 2);
	CHECK(!strcmp(av1[1], "-ab") && !strcmp(av1[2], "file"), "permuted argv: %s %s", av1[1], av1[2]);

	/* the last letter of the cluster takes the following element */
	char *av2[] = { "prog", "file", "-ac", "val", "x", 0 };
	char *carg = 0;
	k = 0;
	optind = 0;
	while ((c = getopt_long(5, av2, "ac:", lo, 0)) != -1 && k < 10) {
		got[k++] = (char)c;
		if (c == 'c') carg = optarg;
	}
	got[k] = 0;
	CHECK_EQ_STR(got, "ac");
	CHECK_EQ_STR(carg, "val");
	CHECK_EQ_INT(optind, 3);
	CHECK(!strcmp(av2[1], "-ac") && !strcmp(av2[2], "val") && !strcmp(av2[3], "file") && !strcmp(av2[4], "x"),
		"permuted argv: %s %s %s %s", av2[1], av2[2], av2[3], av2[4]);

	/* two clusters behind non-options */
	char *av3[] = { "prog", "f1", "-ab", "f2", "-ba", "--verbose", 0 };
	k = 0;
	optind = 0;
	while ((c = getopt_long(6, av3, "ab", lo, 0)) != -1 && k < 10) got[k++] = (char)c;
	got[k] = 0;
	CHECK_EQ_STR(got, "abbav");
	CHECK_EQ_INT(optind, 4);
	CHECK(!strcmp(av3[1], "-ab") && !strcmp(av3[2], "-ba") && !strcmp(av3[3], "--verbose") &&
		!strcmp(av3[4], "f1") && !strcmp(av3[5], "f2"), "permuted argv: %s %s %s %s %s",
		av3[1], av3[2], av3[3], av3[4], av3[5]);
	opterr = 1;
	optind = 1;
}

/* ---- realpath ---- */
static void test_realpath(void)
{
	char p[PATH_MAX], out[PATH_MAX], want[PATH_MAX];
	snprintf(p, sizeof p, "%s/rp", root);
	mkdir(p, 0755);
	snprintf(p, sizeof p, "%s/rp/f", root);
	close(open(p, O_WRONLY | O_CREAT, 0644));
	static const char *bad[] = { "rp/f/.", "rp/f/..", "rp/f/../f", "rp/f/./", "rp/f/" };
	for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
		snprintf(p, sizeof p, "%s/%s", root, bad[i]);
		errno = 0;
		char *r = realpath(p, out);
		CHECK(!r && errno == ENOTDIR, "realpath(%s) = %s errno=%d", bad[i], r ? r : "NULL", errno);
	}
	snprintf(p, sizeof p, "%s/rp/./f", root);
	snprintf(want, sizeof want, "%s/rp/f", root);
	CHECK(realpath(p, out) && !strcmp(out, want), "realpath(rp/./f)");
	snprintf(p, sizeof p, "%s/rp/../rp/.", root);
	snprintf(want, sizeof want, "%s/rp", root);
	CHECK(realpath(p, out) && !strcmp(out, want), "realpath(rp/../rp/.)");
}

/* ---- nftw FTW_CHDIR, nested ftw ---- */
static int chdir_seen, chdir_bad;
static int chdir_cb(const char *p, const struct stat *st, int type, struct FTW *f)
{
	(void)type;
	chdir_seen++;
	struct stat a, b;
	/* the base name is reachable from the cwd ... */
	if (lstat(p + f->base, &a) || a.st_ino != st->st_ino) {
		chdir_bad++;
		printf("FTW_CHDIR: %s not reachable as %s\n", p, p + f->base);
	}
	/* ... because the cwd is the directory that contains the object */
	if (p[0] == '/' && f->base > 1) {
		char dir[PATH_MAX];
		snprintf(dir, sizeof dir, "%.*s", f->base, p);
		if (stat(".", &a) || stat(dir, &b) || a.st_ino != b.st_ino) {
			chdir_bad++;
			printf("FTW_CHDIR: cwd is not %s for %s\n", dir, p);
		}
	}
	return 0;
}

static int ftw_outer_n, ftw_inner_n, ftw_bad;
static char ftw_inner_root[PATH_MAX], ftw_outer_root[PATH_MAX];
static int ftw_inner(const char *p, const struct stat *st, int t)
{
	(void)st; (void)t;
	ftw_inner_n++;
	if (strncmp(p, ftw_inner_root, strlen(ftw_inner_root))) ftw_bad++;
	return 0;
}
static int ftw_outer(const char *p, const struct stat *st, int t)
{
	(void)st;
	ftw_outer_n++;
	if (strncmp(p, ftw_outer_root, strlen(ftw_outer_root))) ftw_bad++;
	if (t == FTW_D && !strcmp(p, ftw_outer_root)) ftw(ftw_inner_root, ftw_inner, 4);
	return 0;
}

static void test_nftw(void)
{
	char p[PATH_MAX], cwd0[PATH_MAX], cwd1[PATH_MAX];
	snprintf(p, sizeof p, "%s/w", root); mkdir(p, 0755);
	snprintf(p, sizeof p, "%s/w/sub", root); mkdir(p, 0755);
	snprintf(p, sizeof p, "%s/w/sub/deep", root); mkdir(p, 0755);
	snprintf(p, sizeof p, "%s/w/sub/file", root); close(open(p, O_WRONLY | O_CREAT, 0644));
	snprintf(p, sizeof p, "%s/w/sub/deep/f2", root); close(open(p, O_WRONLY | O_CREAT, 0644));
	snprintf(p, sizeof p, "%s/w/top", root); close(open(p, O_WRONLY | O_CREAT, 0644));
	getcwd(cwd0, sizeof cwd0);

	static const int fl[] = { FTW_CHDIR | FTW_PHYS, FTW_CHDIR | FTW_PHYS | FTW_DEPTH, FTW_CHDIR };
	for (size_t i = 0; i < sizeof fl / sizeof *fl; i++) {
		chdir_seen = chdir_bad = 0;
		snprintf(p, sizeof p, "%s/w", root);
		CHECK_EQ_INT(nftw(p, chdir_cb, 8, fl[i]), 0);
		CHECK(chdir_seen == 6 && chdir_bad == 0, "FTW_CHDIR flags %#x: seen %d bad %d", fl[i], chdir_seen, chdir_bad);
		CHECK(getcwd(cwd1, sizeof cwd1) && !strcmp(cwd0, cwd1), "cwd restored: %s", cwd1);
	}
	/* a relative start path works too */
	chdir_seen = chdir_bad = 0;
	CHECK(!chdir(root), "chdir root");
	CHECK_EQ_INT(nftw("w/sub", chdir_cb, 8, FTW_CHDIR | FTW_PHYS), 0);
	CHECK(chdir_seen == 4 && chdir_bad == 0, "FTW_CHDIR relative: seen %d bad %d", chdir_seen, chdir_bad);
	CHECK(getcwd(cwd1, sizeof cwd1) && !strcmp(root, cwd1), "cwd restored: %s", cwd1);
	CHECK(!chdir(cwd0), "chdir back");

	/* ftw called from an ftw callback keeps each walk's own callback */
	snprintf(ftw_outer_root, sizeof ftw_outer_root, "%s/w", root);
	snprintf(ftw_inner_root, sizeof ftw_inner_root, "%s/rp", root);
	ftw_outer_n = ftw_inner_n = ftw_bad = 0;
	CHECK_EQ_INT(ftw(ftw_outer_root, ftw_outer, 4), 0);
	CHECK(ftw_outer_n == 6 && ftw_inner_n == 2 && !ftw_bad, "nested ftw: outer %d inner %d bad %d",
		ftw_outer_n, ftw_inner_n, ftw_bad);
}

/* ---- lio_listio ---- */
static void test_lio(void)
{
	char p[PATH_MAX], buf[16];
	snprintf(p, sizeof p, "%s/aio", root);
	int fd = open(p, O_RDWR | O_CREAT, 0644);
	CHECK(fd >= 0 && write(fd, "0123456789", 10) == 10, "aio file");
	struct aiocb a, b, c;
	memset(&a, 0, sizeof a);
	memset(&b, 0, sizeof b);
	memset(&c, 0, sizeof c);
	a.aio_fildes = b.aio_fildes = c.aio_fildes = fd;
	a.aio_lio_opcode = LIO_READ;
	a.aio_offset = -1;              /* invalid */
	a.aio_buf = buf;
	a.aio_nbytes = 4;
	b.aio_lio_opcode = 4242;        /* invalid opcode */
	b.aio_buf = buf;
	b.aio_nbytes = 4;
	c.aio_lio_opcode = LIO_READ;    /* valid */
	c.aio_buf = buf;
	c.aio_nbytes = 4;
	c.aio_offset = 2;
	struct aiocb *list[] = { &a, &b, &c };
	errno = 0;
	CHECK(lio_listio(LIO_WAIT, list, 3, 0) == -1 && errno == EIO, "lio_listio errno=%d", errno);
	CHECK_EQ_INT(aio_error(&a), EINVAL);
	CHECK_EQ_INT(aio_return(&a), -1);
	CHECK_EQ_INT(aio_error(&b), EINVAL);
	CHECK_EQ_INT(aio_return(&b), -1);
	CHECK_EQ_INT(aio_error(&c), 0);
	CHECK(aio_return(&c) == 4 && !memcmp(buf, "2345", 4), "valid request in the list");
	close(fd);
}

/* ---- fdopendir / scandir ---- */
static int sel_errno(const struct dirent *d)
{
	(void)d;
	struct stat st;
	stat("/nonexistent/spfxd", &st);        /* leaves errno = ENOENT */
	return 1;
}

static void test_dir(void)
{
	char p[PATH_MAX];
	snprintf(p, sizeof p, "%s/rp/f", root);
	int fd = open(p, O_RDONLY);
	CHECK(fd >= 0, "open file");
	errno = 0;
	DIR *d = fdopendir(fd);
	CHECK(!d && errno == ENOTDIR, "fdopendir(file) = %p errno=%d", (void *)d, errno);
	CHECK(fcntl(fd, F_GETFD) == 0, "fdopendir changed FD_CLOEXEC on failure");
	if (d) closedir(d);
	else close(fd);

	snprintf(p, sizeof p, "%s/rp", root);
	fd = open(p, O_RDONLY | O_DIRECTORY);
	d = fdopendir(fd);
	CHECK(d != NULL, "fdopendir(dir)");
	if (d) closedir(d);

	struct dirent **names;
	int n = scandir(p, &names, sel_errno, alphasort);
	CHECK(n == 3, "scandir with an errno-setting selector = %d errno=%d", n, errno);
	if (n > 0) {
		CHECK_EQ_STR(names[2]->d_name, "f");
		while (n--) free(names[n]);
		free(names);
	}
}

/* ---- readlink / ttyname_r with bufsize 0 ---- */
static void test_readlink(void)
{
	char p[PATH_MAX], buf[4] = "QQQ";
	snprintf(p, sizeof p, "%s/lnk", root);
	CHECK(!symlink("target", p), "symlink");
	errno = 0;
	ssize_t r = readlink(p, buf, 0);
	CHECK(r == -1 && errno == EINVAL, "readlink(bufsize 0) = %zd errno=%d", r, errno);
	errno = 0;
	r = readlinkat(AT_FDCWD, p, buf, 0);
	CHECK(r == -1 && errno == EINVAL, "readlinkat(bufsize 0) = %zd errno=%d", r, errno);
	CHECK(!strcmp(buf, "QQQ"), "buffer untouched");
	CHECK(readlink(p, buf, 3) == 3 && !memcmp(buf, "tar", 3), "readlink truncates");

	int m = posix_openpt(O_RDWR | O_NOCTTY);
	if (m < 0 || grantpt(m) || unlockpt(m)) {
		SKIP("no pseudo-terminals");
		if (m >= 0) close(m);
		return;
	}
	int s = open(ptsname(m), O_RDWR | O_NOCTTY);
	if (s < 0) {
		SKIP("cannot open the pty slave");
		close(m);
		return;
	}
	char tb[2] = { 'Q', 'Q' };
	CHECK_EQ_INT(ttyname_r(s, tb, 0), ERANGE);
	CHECK(tb[0] == 'Q' && tb[1] == 'Q', "ttyname_r(buflen 0) wrote to the buffer");
	char nb[PATH_MAX];
	if (!ttyname_r(s, nb, sizeof nb)) {
		size_t l = strlen(nb);
		CHECK_EQ_INT(ttyname_r(s, nb, l), ERANGE);
		CHECK_EQ_INT(ttyname_r(s, nb, l + 1), 0);
	}
	close(s);
	close(m);
}

/* ---- wcwidth ---- */
static void test_wcwidth(void)
{
	setlocale(LC_CTYPE, "C.UTF-8");
	static const wchar_t np[] = { 0x378, 0xd800, 0xdfff, 0xfffe, 0x10ffff, 0xe0000 + 0x80 };
	for (size_t i = 0; i < sizeof np / sizeof *np; i++)
		CHECK(wcwidth(np[i]) == -1, "wcwidth(U+%04X) = %d", (unsigned)np[i], wcwidth(np[i]));
	CHECK(wcwidth(L'a') == 1 && wcwidth(0x4e2d) == 2 && wcwidth(0x301) == 0 && wcwidth(0) == 0 &&
	      wcwidth(0x200b) == 0 && wcwidth(0xa0) == 1, "wcwidth of printables");
	wchar_t s[] = { 'a', 0x378, 'b', 0 };
	CHECK(wcswidth(s, 3) == -1, "wcswidth with a non-printable");
	/* every code point iswprint rejects has no width */
	int bad = 0;
	for (wint_t c = 1; c < 0x110000; c++)
		if (!iswprint(c) && wcwidth((wchar_t)c) != -1 && !bad++)
			printf("wcwidth(U+%04X) = %d for a non-printable\n", (unsigned)c, wcwidth((wchar_t)c));
	CHECK(!bad, "%d non-printables with a width", bad);
	setlocale(LC_CTYPE, "C");
}

static int rm(const char *p, const struct stat *st, int type, struct FTW *f)
{
	(void)st; (void)type; (void)f;
	return remove(p);
}

int main(void)
{
	strcpy(root, "/tmp/spfxd_pmXXXXXX");
	if (!mkdtemp(root)) {
		printf("mkdtemp failed\n");
		return 1;
	}
	test_pwgr();
	test_getopt();
	test_realpath();
	test_nftw();
	test_lio();
	test_dir();
	test_readlink();
	test_wcwidth();
	nftw(root, rm, 8, FTW_DEPTH | FTW_PHYS);
	return DONE();
}
