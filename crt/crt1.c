/*
 * lib-spfxd — crt1.o / Scrt1.o: the executable's entry point.
 *
 * This object is linked into every executable.  Besides _start it owns the
 * executable's own constructor/destructor tables (.preinit_array,
 * .init_array, .fini_array, legacy .init/.fini), which it hands to
 * __libc_start_main as two callbacks.  Keeping this logic here means the
 * same code works for static executables and for executables using libc.so,
 * where the library cannot see the executable's linker-defined symbols.
 */
#include <features.h>
#include <elf.h>
#include "libc.h"

#ifndef START
#define START "_start"
#endif
#include "crt_arch.h"

int main(int, char **, char **);

extern void _init(void) __attribute__((__weak__));
extern void _fini(void) __attribute__((__weak__));
extern void (*const __preinit_array_start[])(int, char **, char **) __attribute__((__weak__, __visibility__("hidden")));
extern void (*const __preinit_array_end[])(int, char **, char **) __attribute__((__weak__, __visibility__("hidden")));
extern void (*const __init_array_start[])(int, char **, char **) __attribute__((__weak__, __visibility__("hidden")));
extern void (*const __init_array_end[])(int, char **, char **) __attribute__((__weak__, __visibility__("hidden")));
extern void (*const __fini_array_start[])(void) __attribute__((__weak__, __visibility__("hidden")));
extern void (*const __fini_array_end[])(void) __attribute__((__weak__, __visibility__("hidden")));

static int s_argc;
static char **s_argv;
static int s_preinit;

/* Order mandated by the System V gABI: preinit array, DT_INIT, init array.
 * The preinit array must run before every other object's initializers: in
 * a dynamically linked program the dynamic linker runs it (from
 * DT_PREINIT_ARRAY) before the libraries' constructors, so it runs here
 * only in static programs.  Constructors receive (argc, argv, envp) as GNU
 * toolchains expect. */
static void run_init(void)
{
	char **envp = s_argv + s_argc + 1;
	size_t n = (size_t)(__preinit_array_end - __preinit_array_start);
	if (s_preinit)
		for (size_t i = 0; i < n; i++) __preinit_array_start[i](s_argc, s_argv, envp);
	if (_init) _init();
	n = (size_t)(__init_array_end - __init_array_start);
	for (size_t i = 0; i < n; i++) __init_array_start[i](s_argc, s_argv, envp);
}

/* Destructors run in reverse order of construction. */
static void run_fini(void)
{
	size_t n = (size_t)(__fini_array_end - __fini_array_start);
	while (n) __fini_array_start[--n]();
	if (_fini) _fini();
}

#ifndef RCRT1_SELF_RELOCATE
/* Whether the program has a dynamic section, i.e. the dynamic linker
 * started it.  (The _DYNAMIC address _start passes cannot tell: on AArch64
 * an undefined weak symbol's PC-relative address is not 0 in a static
 * program.)  p is the initial stack pointer. */
static int dynamically_linked(long *p)
{
	const size_t *a = (const size_t *)(p + 1 + p[0] + 1);
	size_t phdr = 0, phnum = 0, phent = sizeof(Elf64_Phdr);
	while (*a) a++;
	for (a++; a[0]; a += 2) {
		if (a[0] == AT_PHDR) phdr = a[1];
		else if (a[0] == AT_PHNUM) phnum = a[1];
		else if (a[0] == AT_PHENT) phent = a[1];
	}
	for (size_t i = 0; i < phnum; i++)
		if (((const Elf64_Phdr *)(phdr + i * phent))->p_type == PT_DYNAMIC) return 1;
	return 0;
}
#endif

#ifndef START_C_ATTR
#define START_C_ATTR
void _start_c(long *, void *);
#endif

START_C_ATTR __attribute__((__used__, __noreturn__)) void _start_c(long *p, void *dyn)
{
#ifdef RCRT1_SELF_RELOCATE
	RCRT1_SELF_RELOCATE(p, dyn);
	s_preinit = 1;                   /* static PIE: no dynamic linker */
#else
	s_preinit = !dynamically_linked(p);
#endif
	s_argc = (int)p[0];
	s_argv = (char **)(p + 1);
	__libc_start_main(main, s_argc, s_argv, run_init, run_fini, 0);
	for (;;) __arch_crash();
}
