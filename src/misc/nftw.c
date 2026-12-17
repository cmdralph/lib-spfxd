/* lib-spfxd — nftw / ftw: file tree walk with FTW_PHYS, FTW_DEPTH,
 * FTW_MOUNT and FTW_CHDIR.
 *
 * With FTW_CHDIR each object is examined and reported while the cwd is
 * the directory that contains it, so path + ftw->base names it relative
 * to the cwd; a directory's own report (also its FTW_DP one) happens in
 * its parent.  The walk returns to a parent through the descriptor of
 * the parent's open directory stream, so it never depends on "..". */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

struct walk {
	int (*fn)(const char *, const struct stat *, int, struct FTW *);
	int (*ftw_fn)(const char *, const struct stat *, int);   /* for ftw() */
	int flags;
	int top;                    /* FTW_CHDIR: directory containing the root */
	dev_t dev;
	char path[PATH_MAX];
};

struct ancestor {
	dev_t dev;
	ino_t ino;
	int fd;                     /* FTW_CHDIR: the open directory */
	const struct ancestor *up;
};

static size_t base_of(const char *path, size_t len)
{
	size_t base = len;
	while (base && path[base - 1] != '/') base--;
	if (len > 1 && path[len - 1] == '/') base = len;
	return base;
}

static int report(struct walk *w, const struct stat *st, int type, struct FTW *f)
{
	if (w->ftw_fn) return w->ftw_fn(w->path, st, type == FTW_DP ? FTW_D : type);
	return w->fn(w->path, st, type, f);
}

static int walk(struct walk *w, size_t len, int level, const struct ancestor *up)
{
	struct stat st;
	int type, r;
	int chd = w->flags & FTW_CHDIR;
	size_t base = base_of(w->path, len);
	/* with FTW_CHDIR the cwd is the containing directory (for the root
	 * only when it has a base name: "/" and "dir/" are used as given) */
	const char *name = chd && w->path[base] ? w->path + base : w->path;

	int sr = (w->flags & FTW_PHYS) ? lstat(name, &st) : stat(name, &st);
	if (sr) {
		if (!(w->flags & FTW_PHYS) && errno == ENOENT && !lstat(name, &st)) type = FTW_SLN;
		else if (errno != EACCES) return -1;
		else type = FTW_NS;
	} else if (S_ISDIR(st.st_mode)) {
		type = access(name, R_OK) ? FTW_DNR : (w->flags & FTW_DEPTH) ? FTW_DP : FTW_D;
	} else if (S_ISLNK(st.st_mode)) {
		type = (w->flags & FTW_PHYS) ? FTW_SL : FTW_SLN;
	} else {
		type = FTW_F;
	}
	if ((w->flags & FTW_MOUNT) && level && type != FTW_NS && st.st_dev != w->dev) return 0;

	/* do not follow a directory cycle */
	if (type == FTW_D || type == FTW_DP) {
		for (const struct ancestor *a = up; a; a = a->up)
			if (a->dev == st.st_dev && a->ino == st.st_ino) return 0;
	}

	struct FTW ftw = { (int)base, level };
	if (type != FTW_DP && (r = report(w, &st, type, &ftw))) return r;

	if (type == FTW_D || type == FTW_DP) {
		struct ancestor me = { st.st_dev, st.st_ino, -1, up };
		DIR *d = opendir(name);
		if (d) {
			struct dirent *de;
			if (chd) {
				me.fd = dirfd(d);
				if (fchdir(me.fd)) {
					closedir(d);
					return -1;
				}
			}
			if (len && w->path[len - 1] != '/') w->path[len++] = '/';
			while ((de = readdir(d))) {
				if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
				size_t nl = strlen(de->d_name);
				if (len + nl >= sizeof w->path) {
					closedir(d);
					errno = ENAMETOOLONG;
					return -1;
				}
				memcpy(w->path + len, de->d_name, nl + 1);
				if ((r = walk(w, len + nl, level + 1, &me))) {
					closedir(d);
					return r;
				}
			}
			/* back to the directory that contains this one */
			if (chd && fchdir(up ? up->fd : w->top)) {
				closedir(d);
				return -1;
			}
			closedir(d);
			w->path[len] = 0;
			if (len > 1 && w->path[len - 1] == '/' && len - 1 >= base && base != len) w->path[--len] = 0;
		}
	}
	if (type == FTW_DP) {
		w->path[len] = 0;
		if ((r = report(w, &st, type, &ftw))) return r;
	}
	return 0;
}

static int walk_tree(const char *path, struct walk *w)
{
	size_t l = strlen(path);
	if (l >= sizeof w->path) {
		errno = ENAMETOOLONG;
		return -1;
	}
	memcpy(w->path, path, l + 1);
	struct stat st;
	w->dev = stat(path, &st) ? 0 : st.st_dev;
	if (!(w->flags & FTW_CHDIR)) return walk(w, l, 0, 0);

	/* Remember the cwd to restore it, and enter the directory that
	 * contains the root when the root is named by a base name. */
	int r, cwd = open(".", O_PATH | O_DIRECTORY | O_CLOEXEC);
	if (cwd < 0) return -1;
	size_t base = base_of(w->path, l);
	w->top = cwd;
	if (base && w->path[base]) {
		char c = w->path[base];
		w->path[base] = 0;
		w->top = open(w->path, O_PATH | O_DIRECTORY | O_CLOEXEC);
		w->path[base] = c;
	}
	r = w->top < 0 || fchdir(w->top) ? -1 : walk(w, l, 0, 0);
	if (fchdir(cwd) && !r) r = -1;
	if (w->top != cwd && w->top >= 0) close(w->top);
	close(cwd);
	return r;
}

int nftw(const char *path, int (*fn)(const char *, const struct stat *, int, struct FTW *), int fds, int flags)
{
	struct walk w;
	(void)fds;
	w.fn = fn;
	w.ftw_fn = 0;
	w.flags = flags;
	return walk_tree(path, &w);
}

/* The callback travels in the walk state, not in a static, so ftw() may
 * be called again from inside a callback. */
int ftw(const char *path, int (*fn)(const char *, const struct stat *, int), int fds)
{
	struct walk w;
	(void)fds;
	w.fn = 0;
	w.ftw_fn = fn;
	w.flags = FTW_PHYS;
	return walk_tree(path, &w);
}
