/*
 * lib-spfxd — process startup.
 *
 * _start (crt1.o) -> _start_c -> __libc_start_main -> main
 *
 * Static executables:  __init_libc parses the initial stack (environment,
 *   auxiliary vector), installs the initial thread's TLS and thread pointer
 *   and the stack-protector canary.
 * Dynamic executables: the dynamic linker has already done all of that
 *   (and run the libraries' constructors) and set __libc.initialized.
 *
 * Then the executable's own destructors are registered (so that they run
 * after every atexit handler registered later), its constructors run, and
 * main's return value is passed to exit().
 */
#include <elf.h>
#include <poll.h>
#include <fcntl.h>
#include <signal.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include "libc.h"
#include "pthread_impl.h"

hidden struct libc_state __libc;

char **__environ = 0;
weak_alias(__environ, ___environ);
weak_alias(__environ, _environ);
weak_alias(__environ, environ);

char *program_invocation_name = 0, *program_invocation_short_name = 0;

#define AUX_CNT 52


hidden void __init_libc(char **envp, char *pn)
{
	size_t i, *auxv, aux[AUX_CNT];

	__init_cpu();
	for (i = 0; i < AUX_CNT; i++) aux[i] = 0;
	__environ = envp;
	for (i = 0; envp[i]; i++);
	__libc.auxv = auxv = (size_t *)(envp + i + 1);
	for (i = 0; auxv[i]; i += 2)
		if (auxv[i] < AUX_CNT) aux[auxv[i]] = auxv[i + 1];
	__libc.hwcap = aux[AT_HWCAP];
	__libc.page_size = aux[AT_PAGESZ] ? aux[AT_PAGESZ] : ARCH_PAGE_SIZE;

	if (!pn) pn = (char *)aux[AT_EXECFN];
	if (!pn) pn = (char *)"";
	program_invocation_name = pn;
	program_invocation_short_name = pn;
	for (i = 0; pn[i]; i++)
		if (pn[i] == '/') program_invocation_short_name = pn + i + 1;
	__libc.progname = program_invocation_short_name;

	__init_tls(aux);
	__init_ssp((void *)aux[AT_RANDOM]);

	if (aux[AT_UID] == aux[AT_EUID] && aux[AT_GID] == aux[AT_EGID] && !aux[AT_SECURE]) {
		/* LIBSPFXD_CPU=baseline: ignore optional CPU features (testing
		 * and diagnosis; not honoured for privileged programs) */
		const char *cpu = getenv("LIBSPFXD_CPU");
		if (cpu && !strcmp(cpu, "baseline")) __cpu_features = 0;
		return;
	}

	/* Privileged (setuid/setgid) start: never let the standard descriptors
	 * be closed, or a later open() could become stdout/stderr. */
	struct pollfd pfd[3] = { { .fd = 0 }, { .fd = 1 }, { .fd = 2 } };
	struct timespec zero = { 0, 0 };
	if (__syscall(SYS_ppoll, pfd, 3, &zero, 0, _NSIG / 8) < 0) a_crash();
	for (i = 0; i < 3; i++)
		if ((pfd[i].revents & POLLNVAL) &&
		    __syscall(SYS_openat, AT_FDCWD, "/dev/null", O_RDWR) < 0)
			a_crash();
	__libc.secure = 1;
}

#ifndef SPFXD_SHARED
#include "reloc.h"

/* Static programs: no dynamic linker applies their IRELATIVE relocations
 * (GNU indirect functions, target_clones).  A non-PIE program has them in
 * .rela.iplt, delimited by linker-defined symbols; a static PIE has them
 * among its dynamic relocations, which rcrt1 leaves for this point.  The
 * resolvers may use the C runtime (TLS, getauxval, the stack-protector
 * canary), so they run once __init_libc is done and before any
 * constructor. */
extern const Elf64_Rela __rela_iplt_start[] __attribute__((__weak__, __visibility__("hidden")));
extern const Elf64_Rela __rela_iplt_end[] __attribute__((__weak__, __visibility__("hidden")));
extern const Elf64_Dyn _DYNAMIC[] __attribute__((__weak__, __visibility__("hidden")));

static void apply_irelative(const Elf64_Rela *r, size_t n, size_t base)
{
	for (; n; n--, r++)
		if (ELF64_R_TYPE(r->r_info) == REL_IRELATIVE)
			*(size_t *)(base + r->r_offset) = __ifunc_resolve(base + (size_t)r->r_addend, __libc.auxv);
}

static void static_irelative(void)
{
	/* a static PIE has a dynamic section (and _DYNAMIC is then defined:
	 * the address of an undefined weak symbol is not reliably 0) */
	size_t phdr = 0, phnum = 0, phent = sizeof(Elf64_Phdr), base = 0, dynamic = 0;
	for (size_t *a = __libc.auxv; a[0]; a += 2) {
		if (a[0] == AT_PHDR) phdr = a[1];
		else if (a[0] == AT_PHNUM) phnum = a[1];
		else if (a[0] == AT_PHENT) phent = a[1];
	}
	for (size_t i = 0; i < phnum; i++) {
		const Elf64_Phdr *ph = (const void *)(phdr + i * phent);
		if (ph->p_type == PT_DYNAMIC) {
			base = (size_t)_DYNAMIC - ph->p_vaddr;
			dynamic = 1;
		}
	}
	if (!dynamic) {
		apply_irelative(__rela_iplt_start, (size_t)(__rela_iplt_end - __rela_iplt_start), 0);
		return;
	}
	size_t rela = 0, relasz = 0, jmprel = 0, pltrelsz = 0;
	for (const Elf64_Dyn *d = _DYNAMIC; d->d_tag; d++) {
		if (d->d_tag == DT_RELA) rela = d->d_un.d_ptr;
		else if (d->d_tag == DT_RELASZ) relasz = d->d_un.d_val;
		else if (d->d_tag == DT_JMPREL) jmprel = d->d_un.d_ptr;
		else if (d->d_tag == DT_PLTRELSZ) pltrelsz = d->d_un.d_val;
	}
	if (rela) apply_irelative((const void *)(base + rela), relasz / sizeof(Elf64_Rela), base);
	if (jmprel) apply_irelative((const void *)(base + jmprel), pltrelsz / sizeof(Elf64_Rela), base);
}
#endif

static void call_fini(void *f)
{
	((void (*)(void))f)();
}

/* Kept out of line so that nothing touching TLS (errno, the canary) can be
 * scheduled before the thread pointer exists. */
static noinline int start_main_stage2(int (*main)(int, char **, char **), int argc,
	char **argv, void (*init)(void), void (*fini)(void))
{
	char **envp = argv + argc + 1;
	if (fini) __cxa_atexit(call_fini, (void *)fini, 0);
	if (init) init();
	exit(main(argc, argv, envp));
}

int __libc_start_main(int (*main)(int, char **, char **), int argc, char **argv,
	void (*init)(void), void (*fini)(void), void (*ldso_fini)(void))
{
	if (!__libc.initialized) {
		__init_libc(argv + argc + 1, argv[0]);
#ifndef SPFXD_SHARED
		static_irelative();
#endif
		__libc.initialized = 1;
	}
	__libc.argc = argc;
	__libc.argv = argv;
	/* Compiler barrier: stage 2 must observe the initialized runtime. */
	__asm__ __volatile__ ("" ::: "memory");
	return start_main_stage2(main, argc, argv, init, fini);
}
