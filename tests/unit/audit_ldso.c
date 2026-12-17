/* lib-spfxd test — dynamic linker and startup regressions:
 *   IRELATIVE relocations in static, static-PIE and dynamic programs, and
 *     the arguments IFUNC resolvers receive (AArch64, RISC-V); in dynamic
 *     objects they are applied after the others (resolvers that call
 *     through the PLT)
 *   DT_PREINIT_ARRAY: runs once, before every other initializer
 *   LD_PRELOAD constructors/destructors; $ORIGIN of the program when argv[0]
 *     does not name it
 *   dlopen: one copy of libc.so whatever path names it, the caller's
 *     DT_RUNPATH, a dependency's own scope as a handle, RTLD_NEXT scope,
 *     concurrent dlopen waits for constructors and never overlaps them,
 *     the architecture's glibc interpreter name maps to libc.so; a startup
 *     constructor may wait for a thread that calls dlopen.
 *
 * The dynamic-loading checks build small helper objects at run time with
 * spfxd-gcc (SPFXD_GCC, or found from this program's location in
 * tests/out*), in a scratch directory under the current directory; child
 * programs run under $RUN (qemu) when cross-testing. */
#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <sys/auxv.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "t.h"

/* ------------------------------------------------ IFUNC in this program */

static unsigned long res_a0, res_a1, res_a2, res_arg[3];
static int res_calls;
static int impl42(void) { return 42; }

#if defined(__aarch64__)
static void *resolve_f(unsigned long a0, const unsigned long *a1)
{
	res_calls++;
	res_a0 = a0;
	res_a1 = (unsigned long)a1;
	if (a1) { res_arg[0] = a1[0]; res_arg[1] = a1[1]; res_arg[2] = a1[2]; }
	return (void *)impl42;
}
#elif defined(__riscv)
static void *resolve_f(unsigned long a0, void *a1, void *a2)
{
	res_calls++;
	res_a0 = a0;
	res_a1 = (unsigned long)a1;
	res_a2 = (unsigned long)a2;
	return (void *)impl42;
}
#else
static void *resolve_f(void)
{
	res_calls++;
	return (void *)impl42;
}
#endif
int ifunc_f(void) __attribute__((ifunc("resolve_f")));

/* only_a0: the other arguments were not recorded */
static void check_resolver_args(const char *what, int only_a0, unsigned long a0, unsigned long a1,
                                unsigned long a2, const unsigned long *arg)
{
#if defined(__aarch64__)
	/* AArch64 ELF ABI: x0 = AT_HWCAP | _IFUNC_ARG_HWCAP, x1 -> __ifunc_arg_t */
	unsigned long hw = getauxval(AT_HWCAP);
	CHECK(a0 == (hw | 1UL << 62), "%s: resolver x0 %#lx, expected %#lx", what, a0, hw | 1UL << 62);
	CHECK(only_a0 || a1 != 0, "%s: resolver x1 is NULL", what);
	if (!only_a0) {
		CHECK(arg[0] >= 24 && arg[1] == hw && arg[2] == getauxval(AT_HWCAP2),
		      "%s: __ifunc_arg_t {%lu, %#lx, %#lx}", what, arg[0], arg[1], arg[2]);
	}
#elif defined(__riscv)
	/* RISC-V: a0 = AT_HWCAP, a1 = __riscv_hwprobe or NULL, a2 = NULL */
	CHECK(a0 == getauxval(AT_HWCAP), "%s: resolver a0 %#lx, expected %#lx", what, a0, getauxval(AT_HWCAP));
	CHECK(only_a0 || (a1 == 0 && a2 == 0), "%s: resolver a1 %#lx a2 %#lx", what, a1, a2);
	(void)arg;
#else
	(void)what; (void)only_a0; (void)a0; (void)a1; (void)a2; (void)arg;
#endif
}

/* -------------------------------------------- preinit / init ordering */

static int preinit_runs, preinit_saw_ctor, ctor_ran;
static void preinit_fn(int argc, char **argv, char **envp)
{
	(void)argc; (void)argv; (void)envp;
	preinit_runs++;
	preinit_saw_ctor = ctor_ran;
}
__attribute__((section(".preinit_array"), used)) static void (*preinit_ptr)(int, char **, char **) = preinit_fn;
__attribute__((constructor)) static void ctor_fn(void) { ctor_ran = 1; }

/* ------------------------------------------------------ helper builds */

static char cc[PATH_MAX + 32], tdir[1024];   /* tdir: kept short */
static int emulated;

static int find_cc(void)
{
	const char *e = getenv("SPFXD_GCC");
	if (e) {
		snprintf(cc, sizeof cc, "%s", e);
		return access(cc, X_OK) == 0;
	}
	char self[PATH_MAX];
	ssize_t l = readlink("/proc/self/exe", self, sizeof self - 1);
	if (l <= 0) return 0;
	self[l] = 0;
	/* <top>/tests/out[-arch]/<mode>/audit_ldso */
	for (int i = 0; i < 4; i++) {
		char *s = strrchr(self, '/');
		if (!s) return 0;
		*s = 0;
	}
#if defined(__aarch64__)
	const char *ld = "lib-aarch64";
#elif defined(__riscv)
	const char *ld = "lib-riscv64";
#else
	const char *ld = "lib";
#endif
	snprintf(cc, sizeof cc, "%s/%s/spfxd-gcc", self, ld);
	return access(cc, X_OK) == 0;
}

static int write_file(const char *name, const char *text)
{
	char p[PATH_MAX];
	snprintf(p, sizeof p, "%s/%s", tdir, name);
	FILE *f = fopen(p, "w");
	if (!f) return -1;
	fputs(text, f);
	return fclose(f);
}

static int sh(const char *fmt, ...)
{
	char cmd[8192];
	va_list ap;
	va_start(ap, fmt);
	int n = snprintf(cmd, sizeof cmd, "cd '%s' && ", tdir);
	vsnprintf(cmd + n, sizeof cmd - n, fmt, ap);
	va_end(ap);
	int st = system(cmd);
	return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/* Run a program with argv[0] = argv0 (and LD_PRELOAD = preload if set) in
 * directory `cwd`; its standard output goes to out.  Returns the exit
 * status, or 128 + signal. */
static int run_prog(const char *path, const char *argv0, const char *preload, const char *cwd,
                    char *out, size_t outsz)
{
	int fd[2];
	if (pipe(fd)) return -1;
	pid_t pid = fork();
	if (pid < 0) return -1;
	if (!pid) {
		dup2(fd[1], 1);
		close(fd[0]);
		close(fd[1]);
		if (chdir(cwd)) _exit(126);
		char *av[32], pre[PATH_MAX + 16];
		int n = 0;
		char *run = getenv("RUN");
		if (run && *run) {
			/* qemu-<arch> [opts]: -0 sets the guest argv[0], -E its environment */
			run = strdup(run);
			for (char *s = run, *t; (t = strtok_r(s, " ", &s)) && n < 20;) av[n++] = t;
			av[n++] = (char *)"-0";
			av[n++] = (char *)argv0;
			if (preload) {
				snprintf(pre, sizeof pre, "LD_PRELOAD=%s", preload);
				av[n++] = (char *)"-E";
				av[n++] = pre;
			}
			av[n++] = (char *)path;
			av[n] = 0;
			execvp(av[0], av);
			_exit(126);
		}
		if (preload) setenv("LD_PRELOAD", preload, 1);
		av[0] = (char *)argv0;
		av[1] = 0;
		execv(path, av);
		_exit(126);
	}
	close(fd[1]);
	size_t got = 0;
	ssize_t l;
	while ((l = read(fd[0], out + got, outsz - 1 - got)) > 0) got += (size_t)l;
	out[got] = 0;
	close(fd[0]);
	int st;
	while (waitpid(pid, &st, 0) < 0 && errno == EINTR);
	return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

/* ------------------------------------------------------- helper sources */

static const char src_ifc[] =
	"#include <stdio.h>\n#include <sys/auxv.h>\n"
	"static unsigned long a0; static int impl(void) { return 42; }\n"
	"static void *res(unsigned long x) { a0 = x; return (void *)impl; }\n"
	"int f(void) __attribute__((ifunc(\"res\")));\n"
	"int main(void) {\n"
	"#if defined(__aarch64__)\n"
	"  if (a0 != (getauxval(AT_HWCAP) | 1UL << 62)) return 3;\n"
	"#elif defined(__riscv)\n"
	"  if (a0 != getauxval(AT_HWCAP)) return 3;\n"
	"#endif\n"
	"  printf(\"f=%d\\n\", f()); return f() == 42 ? 0 : 2; }\n";

/* program with a $ORIGIN runpath, a preinit function and a library whose
 * constructor checks that preinit already ran */
static const char src_prog[] =
	"#include <dlfcn.h>\n#include <stdio.h>\n"
	"int pre_flag; extern int libo_val(void); extern int libo_saw_preinit;\n"
	"static void pre(int c, char **v, char **e) { (void)c; (void)v; (void)e; pre_flag++; }\n"
	"__attribute__((section(\".preinit_array\"), used)) static void (*pp)(int, char **, char **) = pre;\n"
	"int main(void) { int *m = dlsym(RTLD_DEFAULT, \"pre_marker\");\n"
	"  printf(\"val=%d preinit=%d saw=%d marker=%d\\n\", libo_val(), pre_flag, libo_saw_preinit, m ? *m : -1);\n"
	"  fflush(stdout); return 0; }\n";
static const char src_libo[] =
	"extern int pre_flag __attribute__((weak));\n"
	"int libo_saw_preinit = -1;\n"
	"__attribute__((constructor)) static void c(void) { libo_saw_preinit = &pre_flag ? pre_flag : -2; }\n"
	"int libo_val(void) { return 7; }\n";
static const char src_libpre[] =
	"#include <unistd.h>\n"
	"int pre_marker;\n"
	"__attribute__((constructor)) static void c(void) { pre_marker = 1; }\n"
	"__attribute__((destructor)) static void d(void) { write(1, \"preload dtor\\n\", 13); }\n";

/* liba needs libb; libb is first loaded as liba's dependency */
static const char src_libb[] =
	"int dup_sym(void) { return 2; }\n"
	"unsigned long b_a0 = 1;\n"
	"static int bimpl(void) { return 5; }\n"
	"static void *bres(unsigned long x) { b_a0 = x; return (void *)bimpl; }\n"
	"int b_ifunc(void) __attribute__((ifunc(\"bres\")));\n";
static const char src_liba[] =
	"int dup_sym(void) { return 1; }\n"
	"int only_a(void) { return 1; }\n";
static const char src_libwrap[] =
	"#include <dlfcn.h>\n"
	"void *wrap_next(const char *s) { return dlsym(RTLD_NEXT, s); }\n";
static const char src_libhost[] =
	"#include <dlfcn.h>\n"
	"void *host_load(void) { return dlopen(\"libplugin.so\", RTLD_NOW); }\n";
static const char src_libplugin[] = "int plugin_val(void) { return 99; }\n";
/* constructor that signals its start through the fd in SLOW_FD, then takes
 * a while to finish */
static const char src_libslow[] =
	"#include <stdlib.h>\n#include <time.h>\n#include <unistd.h>\n"
	"static volatile int ready;\n"
	"__attribute__((constructor)) static void c(void) {\n"
	"  const char *f = getenv(\"SLOW_FD\"); if (f) write(atoi(f), \"s\", 1);\n"
	"  struct timespec t = { 0, 300000000 }; nanosleep(&t, 0); ready = 1; }\n"
	"int slow_ready(void) { return ready; }\n";
/* libcount: shared by librv1/librv2, records how many constructors run at
 * the same time */
static const char src_libcount[] =
	"static int active, maxact;\n"
	"void cnt_enter(void) { int a = __atomic_add_fetch(&active, 1, __ATOMIC_SEQ_CST);\n"
	"  int m = __atomic_load_n(&maxact, __ATOMIC_SEQ_CST);\n"
	"  while (a > m && !__atomic_compare_exchange_n(&maxact, &m, a, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST));\n}\n"
	"void cnt_leave(void) { __atomic_sub_fetch(&active, 1, __ATOMIC_SEQ_CST); }\n"
	"int cnt_active(void) { return __atomic_load_n(&active, __ATOMIC_SEQ_CST); }\n"
	"int cnt_max(void) { return __atomic_load_n(&maxact, __ATOMIC_SEQ_CST); }\n";
/* constructors wait (bounded) for each other: when the loader lets them
 * overlap they meet, and both finish together */
static const char src_librv[] =
	"#include <time.h>\n#include <unistd.h>\n"
	"void cnt_enter(void), cnt_leave(void); int cnt_active(void);\n"
	"__attribute__((constructor)) static void c(void) { cnt_enter();\n"
	"  for (int i = 0; i < 100 && cnt_active() < 2; i++) { struct timespec t = { 0, 2000000 }; nanosleep(&t, 0); }\n"
	"  cnt_leave(); }\n"
	"__attribute__((destructor)) static void d(void) { write(1, \"D\", 1); }\n";

/* IFUNC resolvers that call libc through the PLT, with the functions'
 * addresses taken in data (IRELATIVE in .rela.dyn, before the JUMP_SLOT
 * relocations of .rela.plt): in a dynamic PIE, in a library loaded at
 * startup and in one loaded by dlopen */
static const char src_libifr[] =
	"#include <stdlib.h>\n"
	"static int i1(void) { return 1; }\nstatic int i2(void) { return 2; }\n"
	"static int (*res(void))(void) { return getenv(\"AUDIT_LDSO_NO_SUCH_VAR\") ? i2 : i1; }\n"
	"static int lf(void) __attribute__((ifunc(\"res\")));\n"
	"int (*lfp)(void) = lf;\n"
	"int ifr_val(void) { return lf() + lfp(); }\n";
static const char src_pieifc[] =
	"#include <dlfcn.h>\n#include <stdio.h>\n#include <stdlib.h>\n"
	"static int i1(void) { return 1; }\nstatic int i2(void) { return 2; }\n"
	"static int (*res(void))(void) { return getenv(\"AUDIT_LDSO_NO_SUCH_VAR\") ? i2 : i1; }\n"
	"int f(void) __attribute__((ifunc(\"res\")));\n"
	"int (*fp)(void) = f;\nint ifr_val(void);\n"
	"int main(void) { void *h = dlopen(\"libifr2.so\", RTLD_NOW);\n"
	"  int (*v)(void) = h ? (int (*)(void))dlsym(h, \"ifr_val\") : 0;\n"
	"  printf(\"f=%d fp=%d lib=%d dl=%d\\n\", f(), fp(), ifr_val(), v ? v() : -1); return 0; }\n";
/* a startup library whose constructor waits for a thread that calls
 * dlopen: of libc, of a new library, and of the library itself (its
 * initializer is running: returned at once, as there is no waiting for
 * it); alarm turns a deadlock into a failure */
static const char src_libthr[] =
	"#include <dlfcn.h>\n#include <pthread.h>\n#include <unistd.h>\n"
	"static char res[4] = \"---\";\n"
	"static void *worker(void *a) { (void)a;\n"
	"  void *m = dlopen(\"libm.so.6\", RTLD_NOW); if (m && dlsym(m, \"cos\")) res[0] = 'm';\n"
	"  void *p = dlopen(\"libplugin.so\", RTLD_NOW);\n"
	"  int (*pv)(void) = p ? (int (*)(void))dlsym(p, \"plugin_val\") : 0; if (pv && pv() == 99) res[1] = 'p';\n"
	"  if (dlopen(\"libthr.so\", RTLD_NOW | RTLD_NOLOAD)) res[2] = 's';\n"
	"  return 0; }\n"
	"__attribute__((constructor)) static void c(void) { pthread_t t; alarm(30);\n"
	"  if (!pthread_create(&t, 0, worker, 0)) pthread_join(t, 0); alarm(0); }\n"
	"const char *thr_result(void) { return res; }\n";
static const char src_thrprog[] =
	"#include <stdio.h>\nconst char *thr_result(void);\n"
	"int main(void) { printf(\"%s\\n\", thr_result()); return 0; }\n";

/* ----------------------------------------------------- dlopen checks */

static void *slow_open(void *path)
{
	return dlopen(path, RTLD_NOW);
}

static void check_concurrent_ctor(void)
{
	char lib[PATH_MAX], fdbuf[16];
	int fd[2];
	snprintf(lib, sizeof lib, "%s/libslow.so", tdir);
	if (pipe(fd)) { SKIP("pipe"); return; }
	snprintf(fdbuf, sizeof fdbuf, "%d", fd[1]);
	setenv("SLOW_FD", fdbuf, 1);
	pthread_t t;
	pthread_create(&t, 0, slow_open, lib);
	char c;
	CHECK(read(fd[0], &c, 1) == 1, "constructor started");
	/* the first dlopen is now inside the constructor */
	void *h = dlopen(lib, RTLD_NOW);
	int (*ready)(void) = h ? (int (*)(void))dlsym(h, "slow_ready") : 0;
	CHECK(ready && ready() == 1, "second dlopen returned before the constructor finished");
	void *h1;
	pthread_join(t, &h1);
	CHECK(h1 == h, "same handle");
	unsetenv("SLOW_FD");
	close(fd[0]);
	close(fd[1]);
}

static void *rv_open(void *path)
{
	return dlopen(path, RTLD_NOW);
}

/* two threads dlopen two libraries at once: constructors must not run
 * concurrently, and both destructors must be registered (they run in a
 * child process, whose output is checked) */
static void check_ctor_serialization(void)
{
	int fd[2];
	if (pipe(fd)) { SKIP("pipe"); return; }
	fflush(stdout);
	pid_t pid = fork();
	if (!pid) {
		dup2(fd[1], 1);
		close(fd[0]);
		char p1[PATH_MAX], p2[PATH_MAX];
		snprintf(p1, sizeof p1, "%s/librv1.so", tdir);
		snprintf(p2, sizeof p2, "%s/librv2.so", tdir);
		pthread_t t1, t2;
		void *h1, *h2;
		pthread_create(&t1, 0, rv_open, p1);
		pthread_create(&t2, 0, rv_open, p2);
		pthread_join(t1, &h1);
		pthread_join(t2, &h2);
		void *hc = dlopen("libcount.so", RTLD_NOW | RTLD_NOLOAD);
		int (*mx)(void) = hc ? (int (*)(void))dlsym(hc, "cnt_max") : 0;
		int m = mx ? mx() : -1;
		write(1, m == 1 ? "S" : "X", 1);
		exit(h1 && h2 ? 0 : 3);
	}
	close(fd[1]);
	char buf[64];
	size_t got = 0;
	ssize_t l;
	while ((l = read(fd[0], buf + got, sizeof buf - 1 - got)) > 0) got += (size_t)l;
	buf[got] = 0;
	close(fd[0]);
	int st;
	waitpid(pid, &st, 0);
	CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "child status %#x", st);
	CHECK(buf[0] == 'S', "library constructors ran concurrently (output \"%s\")", buf);
	CHECK(!strcmp(buf + (got ? 1 : 0), "DD"), "destructors at exit: \"%s\", expected \"DD\"", buf + (got ? 1 : 0));
}

static void check_libc_paths(void)
{
	void *real_malloc = dlsym(RTLD_DEFAULT, "malloc");
	Dl_info di;
	if (!dladdr(real_malloc, &di) || !di.dli_fname || di.dli_fname[0] != '/') {
		SKIP("libc.so path unknown");
		return;
	}
	/* <dir>/../<last component of dir>/libc.so and a symbolic link */
	char dir[PATH_MAX], alt[PATH_MAX + 64], lnk[PATH_MAX];
	snprintf(dir, sizeof dir, "%s", di.dli_fname);
	*strrchr(dir, '/') = 0;
	const char *last = strrchr(dir, '/') + 1;
	snprintf(alt, sizeof alt, "%s/../%s/libc.so", dir, last);
	void *h = dlopen(alt, RTLD_NOW);
	CHECK(h && dlsym(h, "malloc") == real_malloc, "dlopen(%s) loaded another libc.so", alt);
	snprintf(lnk, sizeof lnk, "%s/libc-link.so", tdir);
	if (symlink(di.dli_fname, lnk) == 0) {
		h = dlopen(lnk, RTLD_NOW);
		CHECK(h && dlsym(h, "malloc") == real_malloc, "dlopen through a symbolic link loaded another libc.so");
	}
}

static void check_dlopen(void)
{
	char p[PATH_MAX];

	/* the glibc interpreter name of this architecture is libc.so itself */
#if defined(__aarch64__)
	const char *interp = "ld-linux-aarch64.so.1";
#elif defined(__riscv)
	const char *interp = "ld-linux-riscv64-lp64d.so.1";
#else
	const char *interp = "ld-linux-x86-64.so.2";
#endif
	void *h = dlopen(interp, RTLD_NOW);
	CHECK(h && dlsym(h, "malloc") == dlsym(RTLD_DEFAULT, "malloc"), "dlopen(%s): %s", interp, h ? "other object" : dlerror());

	check_libc_paths();

	/* a dependency opened by itself searches its own closure */
	snprintf(p, sizeof p, "%s/liba.so", tdir);
	void *ha = dlopen(p, RTLD_NOW | RTLD_LOCAL);
	CHECK(ha, "dlopen liba: %s", dlerror());
	snprintf(p, sizeof p, "%s/libb.so", tdir);
	void *hb = dlopen(p, RTLD_NOW | RTLD_LOCAL);
	CHECK(hb, "dlopen libb: %s", dlerror());
	if (ha && hb) {
		CHECK(dlsym(hb, "only_a") == 0, "dlsym(libb, only_a) found liba's symbol");
		int (*d)(void) = (int (*)(void))dlsym(hb, "dup_sym");
		CHECK(d && d() == 2, "dlsym(libb, dup_sym) is not libb's");
		/* STT_GNU_IFUNC through dlsym: the resolver's arguments */
		int (*bi)(void) = (int (*)(void))dlsym(hb, "b_ifunc");
		unsigned long *ba0 = dlsym(hb, "b_a0");
		CHECK(bi && bi() == 5, "ifunc via dlsym");
		if (ba0) check_resolver_args("dlsym ifunc", 1, *ba0, 0, 0, 0);
		/* RTLD_NEXT from the program never sees RTLD_LOCAL objects */
		CHECK(dlsym(RTLD_NEXT, "only_a") == 0, "RTLD_NEXT from the program found an RTLD_LOCAL symbol");
	}

	/* RTLD_NEXT from a dlopen'ed library reaches libc */
	snprintf(p, sizeof p, "%s/libwrap.so", tdir);
	void *hw = dlopen(p, RTLD_NOW | RTLD_LOCAL);
	CHECK(hw, "dlopen libwrap: %s", dlerror());
	if (hw) {
		void *(*wn)(const char *) = (void *(*)(const char *))dlsym(hw, "wrap_next");
		CHECK(wn && wn("puts") == dlsym(RTLD_DEFAULT, "puts"), "RTLD_NEXT puts from a dlopen'ed library");
	}

	/* dlopen from a library uses that library's DT_RUNPATH */
	snprintf(p, sizeof p, "%s/libhost.so", tdir);
	void *hh = dlopen(p, RTLD_NOW);
	CHECK(hh, "dlopen libhost: %s", dlerror());
	if (hh) {
		void *(*hl)(void) = (void *(*)(void))dlsym(hh, "host_load");
		void *pl = hl ? hl() : 0;
		CHECK(pl, "dlopen from libhost with its $ORIGIN runpath: %s", dlerror());
		int (*pv)(void) = pl ? (int (*)(void))dlsym(pl, "plugin_val") : 0;
		CHECK(pv && pv() == 99, "plugin");
	}

	check_concurrent_ctor();
	check_ctor_serialization();
}

/* child programs: IRELATIVE in static and static-PIE programs; LD_PRELOAD,
 * $ORIGIN and preinit order in a dynamic one */
static void check_programs(void)
{
	char out[512], path[PATH_MAX], pre[PATH_MAX];
	int st;
	snprintf(path, sizeof path, "%s/ifc_static", tdir);
	st = run_prog(path, "ifc_static", 0, tdir, out, sizeof out);
	CHECK(st == 0 && !strcmp(out, "f=42\n"), "static ifunc program: status %d output \"%s\"", st, out);
	snprintf(path, sizeof path, "%s/ifc_spie", tdir);
	st = run_prog(path, "ifc_spie", 0, tdir, out, sizeof out);
	CHECK(st == 0 && !strcmp(out, "f=42\n"), "static-PIE ifunc program: status %d output \"%s\"", st, out);

	snprintf(path, sizeof path, "%s/bin/prog", tdir);
	snprintf(pre, sizeof pre, "%s/libpre.so", tdir);
	const char *want = "val=7 preinit=1 saw=1 marker=1\npreload dtor\n";
	/* argv[0] without a slash (as when found through PATH), run elsewhere */
	st = run_prog(path, "prog", pre, tdir, out, sizeof out);
	CHECK(st == 0 && !strcmp(out, want), "prog via PATH name: status %d output \"%s\"", st, out);
	/* an argv[0] that names nothing */
	st = run_prog(path, "fakename", 0, tdir, out, sizeof out);
	CHECK(st == 0 && !strcmp(out, "val=7 preinit=1 saw=1 marker=-1\n"), "prog with a fake argv[0]: status %d output \"%s\"", st, out);

	snprintf(path, sizeof path, "%s/pieifc", tdir);
	st = run_prog(path, "pieifc", 0, tdir, out, sizeof out);
	CHECK(st == 0 && !strcmp(out, "f=1 fp=1 lib=2 dl=2\n"),
	      "IFUNC resolvers calling through the PLT: status %d output \"%s\"", st, out);

	snprintf(path, sizeof path, "%s/thrprog", tdir);
	st = run_prog(path, "thrprog", 0, tdir, out, sizeof out);
	CHECK(st == 0 && !strcmp(out, "mps\n"),
	      "startup constructor joining a thread that calls dlopen: status %d output \"%s\"", st, out);
}

static int build_helpers(void)
{
	static const struct { const char *name, *src; } srcs[] = {
		{ "ifc.c", src_ifc }, { "prog.c", src_prog }, { "libo.c", src_libo }, { "libpre.c", src_libpre },
		{ "liba.c", src_liba }, { "libb.c", src_libb }, { "libwrap.c", src_libwrap },
		{ "libhost.c", src_libhost }, { "libplugin.c", src_libplugin }, { "libslow.c", src_libslow },
		{ "libcount.c", src_libcount }, { "librv.c", src_librv },
		{ "libifr.c", src_libifr }, { "pieifc.c", src_pieifc },
		{ "libthr.c", src_libthr }, { "thrprog.c", src_thrprog },
	};
	for (size_t i = 0; i < sizeof srcs / sizeof *srcs; i++)
		if (write_file(srcs[i].name, srcs[i].src)) return -1;
	return sh("C='%s'; mkdir -p bin/lib sub && "
	          "$C -O1 -static -o ifc_static ifc.c && $C -O1 -static-pie -o ifc_spie ifc.c && "
	          "$C -fPIC -shared -o bin/lib/libo.so libo.c && "
	          "$C -rdynamic -o bin/prog prog.c -Lbin/lib -lo -Wl,-rpath,'$ORIGIN/lib' && "
	          "$C -fPIC -shared -o libpre.so libpre.c && "
	          "$C -fPIC -shared -o libb.so libb.c && "
	          "$C -fPIC -shared -o liba.so liba.c -L. -lb -Wl,-rpath,'$ORIGIN' && "
	          "$C -fPIC -shared -o libwrap.so libwrap.c && "
	          "$C -fPIC -shared -o sub/libplugin.so libplugin.c && "
	          "$C -fPIC -shared -o libhost.so libhost.c -Wl,--enable-new-dtags,-rpath,'$ORIGIN/sub' && "
	          "$C -fPIC -shared -o libslow.so libslow.c && "
	          "$C -fPIC -shared -o libcount.so libcount.c && "
	          "$C -fPIC -shared -o librv1.so librv.c -L. -lcount -Wl,-rpath,'$ORIGIN' && "
	          "cp librv1.so librv2.so && "
	          "$C -O1 -fPIC -shared -o libifr.so libifr.c && cp libifr.so libifr2.so && "
	          "$C -O1 -fPIE -pie -o pieifc pieifc.c -L. -lifr -Wl,-rpath,'$ORIGIN' && "
	          "$C -fPIC -shared -o libthr.so libthr.c -pthread -Wl,-rpath,'$ORIGIN/sub' && "
	          "$C -o thrprog thrprog.c -L. -lthr -Wl,-rpath,'$ORIGIN'", cc);
}

int main(void)
{
	emulated = getenv("SPFXD_EMULATED") != 0;
	(void)emulated;

	/* IRELATIVE: the resolver ran before main, with the ABI's arguments */
	CHECK(res_calls >= 1, "IFUNC resolver calls: %d", res_calls);
	CHECK(ifunc_f() == 42, "ifunc call");
	check_resolver_args("IRELATIVE", 0, res_a0, res_a1, res_a2, res_arg);

	/* preinit runs exactly once, before the constructors */
	CHECK(preinit_runs == 1, "preinit array ran %d times", preinit_runs);
	CHECK(!preinit_saw_ctor, "preinit ran after a constructor");

	if (!getauxval(AT_BASE)) {
		/* static program: no loader checks */
		return DONE();
	}
	if (!find_cc()) {
		SKIP("spfxd-gcc not found (set SPFXD_GCC): dynamic loading checks skipped");
		return DONE();
	}
	/* an absolute name: child programs run in other directories */
	char cwd[900], name[] = "audit_ldso.XXXXXX";
	if (!mkdtemp(name) || !getcwd(cwd, sizeof cwd)) {
		SKIP("mkdtemp/getcwd");
		return DONE();
	}
	snprintf(tdir, sizeof tdir, "%s/%s", cwd, name);
	if (build_helpers()) {
		CHECK(0, "building the helper objects with %s failed", cc);
	} else {
		check_programs();
		check_dlopen();
	}
	char rm[sizeof tdir + 16];
	snprintf(rm, sizeof rm, "rm -rf '%s'", tdir);
	system(rm);
	return DONE();
}
