/* lib-spfxd test — audit regressions: allocator page-heap concurrency and
 * kernel page granularity, mprotect of an empty range, x86-64 FE_ALL_EXCEPT
 * and ucontext MXCSR slot, AArch64 ucontext record terminator. */
#include <errno.h>
#include <fenv.h>
#include <float.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <ucontext.h>
#include <unistd.h>
#include "t.h"

static int emulated;

/* ---- page heap under concurrency ------------------------------------- */

/* Threads create small spans (multi-page classes) while others free their
 * page-heap neighbours; a span merged away while still being set up shows
 * up as two live blocks sharing memory, i.e. a pattern overwritten. */
#define NT 4
static volatile int corrupt;
static unsigned stress_iters;

static void *churn(void *arg)
{
	static const size_t smalls[] = { 32768, 28672, 24576, 20480, 16384, 12288, 10240 };
	enum { K = 24 };
	unsigned long s = (uintptr_t)arg * 0x9e3779b97f4a7c15UL + 1;
	unsigned char *p[K] = { 0 }, t[K];
	size_t n[K];
	for (unsigned it = 0; it < stress_iters && !corrupt; it++) {
		s ^= s << 13; s ^= s >> 7; s ^= s << 17;
		unsigned k = (unsigned)(s % K);
		if (p[k]) {
			for (size_t i = 0; i < n[k]; i += 256)
				if (p[k][i] != t[k]) corrupt = 1;
			if (p[k][n[k] - 1] != t[k]) corrupt = 1;
			free(p[k]);
			p[k] = 0;
		} else {
			n[k] = (s >> 8) & 1 ? smalls[(s >> 12) % 7] : 4096 * (9 + (s >> 16) % 32);
			p[k] = malloc(n[k]);
			if (!p[k]) { corrupt = 1; break; }
			t[k] = (unsigned char)(s >> 24);
			memset(p[k], t[k], n[k]);
		}
	}
	for (unsigned k = 0; k < K; k++) free(p[k]);
	return 0;
}

static void test_heap_race(void)
{
	stress_iters = emulated ? 300 : 3000;
	unsigned rounds = emulated ? 3 : 30;
	for (unsigned r = 0; r < rounds && !corrupt; r++) {
		/* fresh threads each round: exiting flushes their caches, so
		 * small spans keep returning to and leaving the page heap */
		pthread_t th[NT];
		for (unsigned i = 0; i < NT; i++)
			pthread_create(&th[i], 0, churn, (void *)(uintptr_t)(r * NT + i + 1));
		for (unsigned i = 0; i < NT; i++) pthread_join(th[i], 0);
	}
	CHECK(!corrupt, "live blocks overlapped under concurrent malloc/free");
}

/* ---- purge must not claim zeroed pages it could not discard ----------- */

/* With 16/64 KiB kernel pages (or mlocked memory) madvise(MADV_DONTNEED)
 * fails for the allocator's 4 KiB-granular spans.  A seccomp filter makes
 * every madvise fail the same way; calloc must still return zeros. */
struct sock_filter_ { uint16_t code; uint8_t jt, jf; uint32_t k; };
struct sock_fprog_ { unsigned short len; struct sock_filter_ *filter; };

static int purge_child(void)
{
	struct sock_filter_ f[] = {
		{ 0x20, 0, 0, 0 },                      /* ld [nr] */
		{ 0x15, 0, 1, SYS_madvise },            /* jeq madvise */
		{ 0x06, 0, 0, 0x00050000u | EINVAL },   /* SECCOMP_RET_ERRNO */
		{ 0x06, 0, 0, 0x7fff0000u },            /* SECCOMP_RET_ALLOW */
	};
	struct sock_fprog_ prog = { sizeof f / sizeof f[0], f };
	if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) || prctl(PR_SET_SECCOMP, 2, &prog, 0, 0))
		return 77;
	if (madvise(0, 0, MADV_NORMAL) != -1 || errno != EINVAL) return 77;
	enum { N = 18, BIG = 1 << 20 };
	char *a[N];
	for (int i = 0; i < N; i++) {
		if (!(a[i] = malloc(BIG))) return 3;
		memset(a[i], 0xAA, BIG);
	}
	/* keep one block per segment, free the rest: well over the purge
	 * threshold of dirty free pages */
	for (int i = 0; i < N; i++) if (i % 3 != 2) free(a[i]);
	for (int i = 0; i < 12; i++) {
		unsigned char *c = calloc(1, BIG);
		if (!c) return 3;
		for (size_t j = 0; j < BIG; j += 64)
			if (c[j]) return 1;
	}
	return 0;
}

static void test_purge_failure(void)
{
	if (emulated) { SKIP("seccomp under user-mode emulation"); return; }
	pid_t pid = fork();
	if (!pid) _exit(purge_child());
	int st = 0;
	waitpid(pid, &st, 0);
	if (WIFEXITED(st) && WEXITSTATUS(st) == 77) { SKIP("seccomp unavailable"); return; }
	CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "calloc after failed purge: status %#x", st);
}

/* the paths that trim and move whole mappings (kernel-page granular) */
static void test_huge_paths(void)
{
	size_t al = (size_t)4 << 20, n = (size_t)5 << 20;
	unsigned char *p = 0;
	CHECK(!posix_memalign((void **)&p, al, n) && p && !((uintptr_t)p & (al - 1)), "memalign 4 MiB");
	if (!p) return;
	for (size_t i = 0; i < n; i += 4096) p[i] = (unsigned char)(i >> 12);
	p = realloc(p, (size_t)3 << 20);           /* shrink in place */
	CHECK(p && !((uintptr_t)p & (al - 1)), "huge shrink keeps alignment");
	if (!p) return;
	p = realloc(p, (size_t)40 << 20);          /* grow, perhaps moving */
	CHECK(p && !((uintptr_t)p & (al - 1)), "huge grow keeps alignment");
	if (!p) return;
	int ok = 1;
	for (size_t i = 0; i < ((size_t)3 << 20); i += 4096) ok &= p[i] == (unsigned char)(i >> 12);
	CHECK(ok, "huge realloc kept the contents");
	p[((size_t)40 << 20) - 1] = 1;
	free(p);
	void *q = malloc((size_t)9 << 20);
	CHECK(q != 0, "huge malloc");
	if (q) memset(q, 1, (size_t)9 << 20);
	q = realloc(q, ((size_t)9 << 20) - 12345);
	CHECK(q && ((unsigned char *)q)[((size_t)9 << 20) - 12346] == 1, "huge shrink by a partial page");
	free(q);
}

/* ---- mprotect of an empty range --------------------------------------- */

static void test_mprotect_empty(void)
{
	long pg = sysconf(_SC_PAGESIZE);
	unsigned char *p = mmap(0, (size_t)pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	CHECK(p != MAP_FAILED, "mmap");
	if (p == MAP_FAILED) return;
	int r = mprotect(p + 100, 0, PROT_NONE);
	CHECK(r == 0 || errno == EINVAL, "mprotect(p+100, 0) = %d errno %d", r, errno);
	/* probe through the kernel: EFAULT instead of a crash */
	int fd[2];
	if (pipe(fd)) { CHECK(0, "pipe"); return; }
	char c = 'x';
	CHECK(write(fd[1], &c, 1) == 1 && read(fd[0], p, 1) == 1, "page writable after empty mprotect");
	CHECK(write(fd[1], p, 1) == 1 && read(fd[0], &c, 1) == 1 && c == 'x', "page readable after empty mprotect");
	/* an unaligned non-empty range still covers its whole page */
	CHECK(mprotect(p + 100, 1, PROT_READ) == 0, "mprotect(p+100, 1)");
	CHECK(write(fd[1], p, 1) == 1 && read(fd[0], &c, 1) == 1, "page readable");
	errno = 0;
	CHECK(write(fd[1], &c, 1) == 1 && read(fd[0], p, 1) == -1 && errno == EFAULT, "page read-only");
	close(fd[0]);
	close(fd[1]);
	munmap(p, (size_t)pg);
}

/* ---- floating-point exceptions ---------------------------------------- */

static volatile double sub = DBL_MIN / 4;

static void test_fenv(void)
{
#if defined(__x86_64__)
	CHECK(FE_ALL_EXCEPT == (FE_INVALID | FE_DIVBYZERO | FE_OVERFLOW | FE_UNDERFLOW | FE_INEXACT),
	      "FE_ALL_EXCEPT = %#x", FE_ALL_EXCEPT);
#endif
	/* an exact operation on a subnormal raises no ISO C exception */
	feclearexcept(FE_ALL_EXCEPT);
	volatile double r = sub * 2.0;
	CHECK(r == DBL_MIN / 2, "subnormal product");
	CHECK(fetestexcept(FE_ALL_EXCEPT) == 0, "fetestexcept = %#x", fetestexcept(FE_ALL_EXCEPT));
	fexcept_t fl;
	fegetexceptflag(&fl, FE_ALL_EXCEPT);
	CHECK(fl == 0, "fegetexceptflag = %#x", (unsigned)fl);
#if defined(__x86_64__)
	/* enabling every exception must not unmask the denormal-operand trap */
	pid_t pid = fork();
	if (!pid) {
		feenableexcept(FE_ALL_EXCEPT);
		if (fegetexcept() != FE_ALL_EXCEPT) _exit(2);
		volatile double q = sub * 8.0;
		_exit(q == DBL_MIN * 2 ? 0 : 3);
	}
	int st = 0;
	waitpid(pid, &st, 0);
	CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "exact subnormal op with all traps enabled: status %#x", st);
#endif
}

/* ---- ucontext ---------------------------------------------------------- */

#if defined(__x86_64__)
static unsigned get_mxcsr(void) { unsigned v; __asm__ __volatile__ ("stmxcsr %0" : "=m"(v)); return v; }

static void resume(int sig, siginfo_t *si, void *ctx)
{
	(void)sig; (void)si;
	setcontext((ucontext_t *)ctx);
}
#endif

static void test_ucontext(void)
{
#if defined(__x86_64__)
	static ucontext_t uc;
	static volatile int pass;
	static unsigned live;
	fesetround(FE_TOWARDZERO);
	live = get_mxcsr();
	getcontext(&uc);
	if (!pass) {
		CHECK(uc.uc_mcontext.fpregs->mxcsr == live, "fpregs->mxcsr = %#x, live %#x",
		      uc.uc_mcontext.fpregs->mxcsr, live);
		uc.uc_mcontext.fpregs->mxcsr = (live & ~0x6000u) | 0x4000u;   /* upward */
		pass = 1;
		setcontext(&uc);
	}
	CHECK((get_mxcsr() & 0x6000) == 0x4000, "edited MXCSR applied: %#x", get_mxcsr());
	fesetround(FE_TONEAREST);
	/* resuming a signal handler's context keeps MXCSR (in a child: that
	 * context's x87 image is not in fnstenv form) */
	pid_t pid = fork();
	if (!pid) {
		struct sigaction sa;
		memset(&sa, 0, sizeof sa);
		sa.sa_sigaction = resume;
		sa.sa_flags = SA_SIGINFO;
		sigaction(SIGUSR1, &sa, 0);
		unsigned before = get_mxcsr();
		raise(SIGUSR1);
		_exit(get_mxcsr() == before ? 0 : 1);
	}
	int st = 0;
	waitpid(pid, &st, 0);
	CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "MXCSR after setcontext from a handler: status %#x", st);
#elif defined(__aarch64__)
	static ucontext_t uc;
	memset(&uc, 0xa5, sizeof uc);
	getcontext(&uc);
	unsigned char *p = (unsigned char *)uc.uc_mcontext.__reserved;
	uint32_t h[4];
	memcpy(h, p, 8);
	memcpy(h + 2, p + h[1], 8);
	CHECK(h[0] == 0x46508001 && h[1] == 528, "FPSIMD record %#x/%u", h[0], h[1]);
	CHECK(h[2] == 0 && h[3] == 0, "record list terminator %#x/%u", h[2], h[3]);
#endif
}

int main(void)
{
	emulated = getenv("SPFXD_EMULATED") != 0;
	test_heap_race();
	test_purge_failure();
	test_huge_paths();
	test_mprotect_empty();
	test_fenv();
	test_ucontext();
	return DONE();
}
