# lib-spfxd

### 🧩 Note on Development

This repository is part of a series of parallel projects designed to push the boundaries of AI-assisted engineering and explore what is possible with advanced prompting.

* The Goal: Test the execution limits of Claude Code while mapping out complex system architectures.

* The Approach: I strictly focus on ownership of the design, architectural decisions, and precise prompt steering—ensuring the claude can execute clean, production-grade code exactly as architected rather than relying on automated guesswork, aka vibecoding.

---

**lib-spfxd** (Standard Primitive Framework & eXtensions / Definitions) is a
complete C standard library for Linux on **x86-64**, **AArch64
(ARM64)** and **RISC-V 64**, written from first principles. It has its own public headers, raw system-call layer, program
startup objects, dynamic linker, allocator, stdio, math library, threads,
locales, time zones and networking. It does not use the host C library or
its headers, and it contains no code taken or ported from glibc, musl, the
BSD libcs, Newlib, uClibc, Bionic, dietlibc, Cosmopolitan or LLVM libc.

The host C library is used in exactly one place: the test suite, where it
serves as an *oracle* that lib-spfxd's output is compared against.

```
$ make -j"$(nproc)"                 # lib/libc.a, lib/libc.so, crt objects, lib/spfxd-gcc
$ lib/spfxd-gcc -O2 -o hello hello.c            # dynamically linked against lib-spfxd
$ lib/spfxd-gcc -static -O2 -o hello hello.c    # statically linked
$ make check                         # unit, oracle, dynamic-linking and libm accuracy tests
$ make bench                         # benchmarks against the host C library
$ make audit                         # nm/readelf/objdump/loader-trace audit of the outputs

$ make ARCH=aarch64 -j"$(nproc)"     # ARM64: lib-aarch64/ (cross-built on x86-64)
$ make ARCH=aarch64 check            # the same test suite, under qemu-aarch64
$ make ARCH=riscv64 check            # RISC-V 64 (lib-riscv64/), under qemu-riscv64
```

---

## Contents

1. [Building and using](#building-and-using)
2. [Repository layout](#repository-layout)
3. [What is implemented](#what-is-implemented)
4. [Design notes](#design-notes)
5. [Testing](#testing)
6. [Benchmarks](#benchmarks)
7. [Audit](#audit)
8. [AArch64 (ARM64) port](#aarch64-arm64-port)
9. [RISC-V 64 port](#risc-v-64-port)
10. [Unsupported features and documented differences](#unsupported-features-and-documented-differences)
11. [Self-audit checklist](#self-audit-checklist)
12. [License](#license)

---

## Building and using

Requirements: GCC (or a GCC-compatible compiler driver) targeting
x86-64, AArch64 or RISC-V 64 Linux, GNU make, binutils. Python 3 is needed only to regenerate
tables (`tools/gen-*.py`). The libm accuracy tests additionally use mpmath.

| Command | Result |
|---|---|
| `make` | `lib/libc.a`, `lib/libc.so`, `lib/crt1.o`, `lib/Scrt1.o`, `lib/rcrt1.o`, `lib/crti.o`, `lib/crtn.o`, empty `libm.a`/`libpthread.a`/… (everything lives in libc), and the compiler wrapper `lib/spfxd-gcc` with its specs file |
| `make check` | full test suite, static and dynamic (`tests/run.sh`) |
| `make bench` | benchmark lib-spfxd against the host C library (`bench/`) |
| `make audit` | build/ELF/dependency audit (`tools/audit.sh`) |
| `make headers-check` | every public header compiles on its own |
| `make install PREFIX=/opt/spfxd` | install headers, libraries and `bin/spfxd-gcc` |
| `make ARCH=aarch64 …` | any of the above for AArch64, into `build-aarch64/` and `lib-aarch64/` (see [AArch64 port](#aarch64-arm64-port)) |
| `make ARCH=riscv64 …` | the same for RISC-V 64, into `build-riscv64/` and `lib-riscv64/` (see [RISC-V 64 port](#risc-v-64-port)) |

`ARCH` defaults to the host's architecture; x86-64 builds go to `build/`
and `lib/`.

`lib/spfxd-gcc` passes everything through to the real compiler with a specs
file that replaces the host headers with lib-spfxd's (`-nostdinc`, then
`include/`), replaces the startup files and libraries, and sets the dynamic
linker to lib-spfxd's `libc.so`. The compiler's own include directory stays
on the search path *after* lib-spfxd's headers, so only compiler-specific
headers such as `<immintrin.h>` come from it. `libgcc` is linked as with
any C library.

```
lib/spfxd-gcc -O2 prog.c -o prog              # PIE, interpreter = lib/libc.so
lib/spfxd-gcc -static -O2 prog.c -o prog      # static (crt1.o)
lib/spfxd-gcc -static-pie -O2 prog.c -o prog  # static PIE (rcrt1.o, self-relocating)
lib/spfxd-gcc -shared -fPIC lib.c -o lib.so   # shared libraries
```

`libc.so` is its own dynamic linker: the kernel maps it as the program
interpreter, it relocates itself, loads the program's dependencies and
starts the program. Run directly it acts as a launcher and as `ldd`:

```
lib/libc.so ./prog args...                    # run prog with lib-spfxd's loader
lib/libc.so --list ./prog                     # list prog's dependencies
LD_TRACE_LOADED_OBJECTS=1 ./prog              # same, the ldd convention
```

Runtime environment variables: `LD_LIBRARY_PATH`, `LD_PRELOAD` (both ignored
for setuid/setgid programs), `TZ`, `TZDIR`, `LANG`/`LC_*`, and
`LIBSPFXD_CPU=baseline`, which disables the AVX2/FMA code paths (for testing
and diagnosis; also ignored for setuid programs).

---

## Repository layout

```
Makefile            build system (dependency tracking with -MMD)
include/            public headers (ISO C, POSIX, Linux)
arch/<arch>/        x86_64, aarch64 and riscv64
  include/bits/     architecture parts of the public headers
  internal/         syscall/atomic/CPU-feature/relocation internals
  src/<dir>/        assembly and C that replaces src/<dir>/<same name>.c
src/<subsystem>/    portable implementation, one directory per area
ldso/               the dynamic linker (built into libc.so only)
crt/                crt1, Scrt1, rcrt1, crti, crtn
tests/              unit tests, host-oracle tests, dynamic-loading tests,
                    libm accuracy, exhaustive float and rounding-mode checks
bench/              benchmarks (one source built for both libraries)
tools/              table generators (mpmath; Unicode, CLDR locale and
                    collation data), header check, audit, compiler
                    wrapper templates
```

About 35,000 lines of C and assembly and 8,800 lines of headers (both
architectures).

---

## What is implemented

**ISO C (C11/C17)**: all of `<assert.h>` `<complex.h>` `<ctype.h>`
`<errno.h>` `<fenv.h>` `<float.h>` `<inttypes.h>` `<iso646.h>` `<limits.h>`
`<locale.h>` `<math.h>` `<setjmp.h>` `<signal.h>` `<stdalign.h>`
`<stdarg.h>` `<stdatomic.h>` `<stdbool.h>` `<stddef.h>` `<stdint.h>`
`<stdio.h>` `<stdlib.h>` `<stdnoreturn.h>` `<string.h>` `<tgmath.h>`
`<threads.h>` `<time.h>` `<uchar.h>` `<wchar.h>` `<wctype.h>`.

**POSIX / X/Open**: `<aio.h>` `<arpa/inet.h>` `<cpio.h>` `<dirent.h>`
`<dlfcn.h>` `<fcntl.h>` `<fmtmsg.h>` `<fnmatch.h>` `<ftw.h>` `<glob.h>`
`<grp.h>` `<iconv.h>` `<langinfo.h>` `<libgen.h>` `<monetary.h>`
`<mqueue.h>` `<net/if.h>` `<netdb.h>` `<netinet/in.h>` `<netinet/tcp.h>`
`<nl_types.h>` `<poll.h>` `<pthread.h>` `<pwd.h>` `<regex.h>` `<sched.h>`
`<search.h>` `<semaphore.h>` `<spawn.h>` `<strings.h>` `<sys/ipc.h>`
`<sys/mman.h>` `<sys/msg.h>` `<sys/resource.h>` `<sys/select.h>`
`<sys/sem.h>` `<sys/shm.h>` `<sys/socket.h>` `<sys/stat.h>`
`<sys/statvfs.h>` `<sys/time.h>` `<sys/times.h>` `<sys/types.h>`
`<sys/uio.h>` `<sys/un.h>` `<sys/utsname.h>` `<sys/wait.h>` `<syslog.h>`
`<tar.h>` `<termios.h>` `<ulimit.h>` `<unistd.h>` `<utime.h>` `<utmpx.h>`
`<wordexp.h>`.

**Linux and common extensions**: `<sys/epoll.h>` `<sys/eventfd.h>`
`<sys/inotify.h>` `<sys/signalfd.h>` `<sys/timerfd.h>` `<sys/random.h>`
`<sys/prctl.h>` `<sys/mount.h>` `<sys/sendfile.h>` `<sys/statfs.h>`
`<sys/sysinfo.h>` `<sys/auxv.h>` `<sys/file.h>` `<sys/ioctl.h>`
`<sys/syscall.h>` `<sys/sysmacros.h>` `<sys/param.h>` `<elf.h>` `<link.h>`
`<endian.h>` `<byteswap.h>` `<err.h>` `<getopt.h>` `<malloc.h>`
`<alloca.h>` `<stdio_ext.h>` `<ucontext.h>` `<paths.h>`, plus the usual
GNU/BSD additions (`strlcpy`, `asprintf`, `getline`, `memmem`, `qsort_r`,
`reallocarray`, `explicit_bzero`, `getrandom`, `pthread_setname_np`, …).

`libc.so` exports 1,488 symbols on x86-64 (1,489 on AArch64 and RISC-V
64, which add `__stack_chk_guard` and `__getauxval` for the ABI and
libgcc). Everything (math, threads, real-time,
dynamic loading, sockets) lives in the one library; `libm.a`,
`libpthread.a`, `libdl.a`, `librt.a`, … are empty archives so existing build
lines keep working.

---

## Design notes

### System calls, startup, TLS
Inline-assembly `syscall` wrappers (`arch/x86_64/internal/syscall_arch.h`)
with errno translation in one place; cancellation points use a separate
entry (`__syscall_cp`) with a program-counter window so that "check, then
block" is race-free. `clock_gettime` (and with it `time` and `gettimeofday`)
goes through the vDSO when the kernel provides it. The thread control block sits at
`%fs:0` with the stack-protector canary at `%fs:0x28` (the x86-64 ABI
position GCC emits code for). Static executables lay out TLS for the
program; dynamic ones get static TLS for every module present at startup
and dynamic TLS (`__tls_get_addr`) for modules loaded with `dlopen`.

### Dynamic linker
`libc.so` relocates itself in two stages, then maps dependencies (search
order: `DT_RPATH` when no `DT_RUNPATH`, `LD_LIBRARY_PATH`, `DT_RUNPATH`,
system directories), resolves symbols through GNU or SysV hash tables,
handles copy relocations, `IRELATIVE`, TLS relocations (including TLS
descriptors, `-mtls-dialect=gnu2`: a static resolver, and for `dlopen`ed
modules a resolver that reads the dtv directly and otherwise saves the
full register and `xsave` state around `__tls_get_addr`;
`arch/x86_64/src/ldso/tlsdesc.S`) and RELRO, runs
constructors in dependency order, and provides `dlopen`/`dlsym`/`dlclose`/
`dladdr`/`dl_iterate_phdr`, `r_debug` for debuggers, and
`_dl_find_object` for the unwinder. Requests for `libc.so.6`, `libm.so.6`,
`libpthread.so.0`, each architecture's glibc interpreter name and similar
names, or any path naming the running `libc.so`, resolve to lib-spfxd
itself. Details:
- `dlopen` searches the calling object's `DT_RPATH`/`DT_RUNPATH`, then the
  executable's `DT_RPATH`, `LD_LIBRARY_PATH` and the system directories.
  `$ORIGIN` of the program comes from `/proc/self/exe` (else `AT_EXECFN`).
- `LD_PRELOAD` objects run their constructors and destructors. The
  executable's `DT_PREINIT_ARRAY` runs before any library initializer.
- `IRELATIVE` relocations (ifunc, `target_clones`) work in static and
  static-PIE programs too. In every object they are applied after its
  other relocations, so a resolver may call through the PLT. Resolvers get
  the psABI arguments: on AArch64 `AT_HWCAP | _IFUNC_ARG_HWCAP` and a
  `__ifunc_arg_t`, on RISC-V `AT_HWCAP` and two null pointers (no
  `__riscv_hwprobe` pointer is provided), none on x86-64.
- Startup constructors run without a lock, as in glibc, so a constructor
  may start a thread that calls `dlopen` and wait for it. `dlopen`
  returns only after the object's initializers have finished, even when
  another thread is running them.
- `RTLD_NEXT` searches the caller's own lookup order, and `dlsym` on a
  handle searches that object's dependency tree.

### Runtime CPU dispatch
`__init_cpu` (the first thing at startup) records AVX2 and FMA, reported
only when the OS saves the YMM state, plus ERMS and FSRM. Before that, and
with `LIBSPFXD_CPU=baseline`, every routine takes its SSE2 baseline path,
which every x86-64 CPU has.

### Strings
`memcpy`, `memmove`, `memset`, `strlen`, `strchr`/`strchrnul`, `memchr`,
`strcmp` and `memcmp` are hand-written assembly with SSE2 and AVX2
variants. They use aligned loads that never touch a page the operand does
not reach, 128 bytes per iteration in the AVX2 loops, overlapping head and
tail moves instead of byte loops, and `rep movsb` for large copies.
`strstr`/`memmem` use the two-way algorithm (linear time, constant space).

### Allocator ("spfxd-alloc")
Memory comes in 4 MiB-aligned segments. Small objects (≤ 32 KiB, 40 size
classes) live in spans of one class with no per-object header: `free`
finds the span with one AND and two table lookups. Large objects get whole
page runs that grow and shrink in place. Huge ones (> 2 MiB) get their own
mapping, resized with `mremap`. Per-thread caches serve the common path
with no atomics; batches move to and from per-class shared state under
per-class locks, and locks are elided while single-threaded. Hardening:
XOR-mangled, validated free-list links; segment magic; slot-boundary
checks (a multiply-shift exactness test); double-free detection in the
thread cache; aborts on invalid frees. The allocator's own page is 4 KiB,
but `madvise`, `munmap` and `mremap` follow the kernel's page size
(`AT_PAGESZ`), so it also works on 16 KiB and 64 KiB AArch64 kernels.

### stdio
Four function pointers per stream (read/write/seek/close) serve file
descriptors, memory streams (`fmemopen`, `open_memstream`,
`open_wmemstream`), `fopencookie` and `sprintf`/`sscanf` alike. `getc`/`putc`
are a pointer compare plus a load or store. printf formats integers from a
digit-pair table and floating point **exactly**: `%e %f %g %a` produce
correctly rounded output at any precision, in every rounding mode,
including `long double`. scanf implements every ISO conversion,
positional arguments, `%m` allocation and wide conversions, and follows
C11 7.21.6.2p9 for numeral prefixes. The wide functions (`fwprintf`,
`swprintf`, `fwscanf`, …) run the same engines in a wide mode that counts
wide characters for the result, `%n`, field widths and precisions (a
multi-byte thousands separator counts as one), and scans `%c`/`%s`/`%[`
by whole characters. `fflush(NULL)` also gives back the read-ahead of
seekable input streams, as POSIX specifies (glibc flushes only output).
A `fmemopen` stream opened for writing only keeps the last byte of the
buffer for the terminating null byte, so the buffer stays a string even
when output is truncated; update streams use the whole buffer.

### Numeric conversion
`strtod`/`strtof`/`strtold` are correctly rounded in every rounding mode.
They take Clinger's fast path when the significand and power of ten are
exact. Otherwise, for doubles in round-to-nearest, they use the
Eisel–Lemire algorithm (a 128-bit product with a generated table of powers
of five, which declines when the truncation could matter). Everything else
uses exact big-integer arithmetic over at most the number of digits that
can affect rounding. `strtol` and family check overflow without division.
`qsort` is a merge sort into a stack or heap buffer, which needs about
n log₂ n − n comparisons. When no buffer can be allocated it falls back to
an in-place introsort with ninther pivots and heapsort protection
(O(n log n) worst case).

### Math library
- **Accuracy.** Every double function is built on double-double kernels
  (error-free transformations, minimax polynomials and tables generated
  from first principles with mpmath by `tools/gen-math.py`). Arguments are
  reduced exactly: Cody–Waite for moderate inputs, a 256-bit Payne–Hanek
  window of 2/π for huge ones. Measured worst cases are ≤ 0.6 ulp for the
  elementary double functions, ≤ 2 ulp for x87 `long double` and ≤ 1.4 ulp
  for binary128 `long double` (AArch64, RISC-V 64). `float`
  results are the double result rounded once: correctly rounded except
  in extremely rare double-rounding cases. lib-spfxd is correctly rounded on inputs where
  glibc is off by one ulp (examples verified with mpmath: `asinh`, `sinh`,
  `cbrt`, `expm1`, `erfc`, `log1p`, `tgamma`).
- **Speed (Ziv fast paths).** `exp`, `exp2`, `exp10`, `log`, `log2`,
  `log10`, `pow` and `atan` first compute a cheap approximation hi + lo with
  a proven error bound ε (`src/math/fastpath.h` documents each bound). If
  hi + (lo − ε) and hi + (lo + ε) round to the same double, that is the
  correctly rounded result and it is returned; otherwise the accurate path
  runs. These functions are therefore correctly rounded in all four
  rounding modes, and the fast path never changes a result.
- **FMA clones.** Those functions, and the `float` fast paths below, also
  have a clone compiled for FMA3, selected at run time.
- **float.** `expf`, `exp2f`, `logf`, `log2f`, `log10f`, `powf`, `sinf`,
  `cosf`, `sincosf` and `tanf` compute in double with relative error below
  2^-49 and round to float unless the value lies within 64 double ulps of
  a float rounding boundary. The rest use the double function rounded
  once.
- **Other.** `fma`/`fmaf` use the FMA instruction when the CPU has it,
  and are otherwise computed exactly in software (256-bit integer
  arithmetic); `fmal` is always exact in software, in both `long double`
  formats. `<complex.h>` follows Kahan's branch-cut
  formulas. `<fenv.h>` drives both SSE (MXCSR) and x87 state;
  `FE_ALL_EXCEPT` covers the five ISO exceptions (0x3d on x86-64), so the
  denormal-operand flag is neither reported nor unmasked.
  `math_errhandling` is `MATH_ERRNO | MATH_ERREXCEPT`.

### Threads
1:1 threads via `clone`. Each thread's stack, TLS and control block share
one mapping. Mutexes (normal, recursive, error-checking) and condition
variables are futex-based. The library also provides rwlocks, barriers,
spinlocks, semaphores (named and unnamed), `pthread_once`, TSD keys,
deferred and asynchronous cancellation, `pthread_kill`/`sigqueue`, C11
`<threads.h>`, and `<stdatomic.h>` via compiler builtins. Mutexes do not
spin before sleeping; on current x86 (where `pause` costs over 100 cycles)
and under virtualization, measurement showed spinning only delayed the
hand-off.

Every mutex protocol is implemented:
- **Robust mutexes.** The lock word is in the kernel's robust-futex format
  (owner tid, waiters and owner-died bits). Held mutexes are linked into
  the thread's robust list, registered with `set_robust_list` on first use
  and covered during each lock and unlock by its `list_op_pending` slot.
  - When the owner dies, the next locker gets `EOWNERDEAD`, including
    through `pthread_cond_wait`.
  - `pthread_mutex_consistent` repairs the mutex. Unlocking it without
    that makes it permanently `ENOTRECOVERABLE`, and every waiter is woken
    to see that.
  - Thread exit marks the mutexes it holds in user space, because a
    detached thread unmaps its own control block before the final `exit`.
    The kernel handles process death, including for process-shared
    mutexes.
- **Priority inheritance.** Uses `FUTEX_LOCK_PI`/`FUTEX_UNLOCK_PI`/
  `FUTEX_TRYLOCK_PI`; `FUTEX_LOCK_PI2` serves `CLOCK_MONOTONIC`
  deadlines, with a fallback for older kernels. It combines with robust.
- **Priority protection.** Each thread counts the ceilings of the
  mutexes it holds and runs at the highest of them and its own base
  priority. `pthread_setschedparam`/`setschedprio` while boosted change
  the base priority. Locking returns `EINVAL` when a real-time caller's
  priority exceeds the ceiling.

Other details:
- `PTHREAD_EXPLICIT_SCHED` is honoured: the new thread waits until its
  creator has applied the attribute's policy and priority, and if the
  kernel refuses them `pthread_create` fails (`EPERM`/`EINVAL`) without
  the thread ever running.
- Timed waits treat an absolute deadline before 1970 as already passed
  (`ETIMEDOUT`; `clock_nanosleep` returns 0, `mq_timed*` complete if they
  can without blocking).
- Unlock, post, signal and broadcast never touch the object after
  releasing it, and `pthread_cond_destroy` waits for woken waiters to
  leave, so an object may be destroyed and freed as soon as the call that
  hands it over returns.
- `sem_t` keeps a "waited" flag in bit 31 of its value word; process-shared
  and named semaphores are therefore not compatible with programs built
  against releases before this change.
- A thread's own `pthread_cancel(pthread_self())` acts at the next
  cancellation point even in a single-threaded process. `sigtimedwait` and
  `sigwaitinfo` return `EINTR` when a caught signal interrupts them.
- A non-robust PI mutex handed over by an exiting owner is simply owned
  by the waiter that receives it (no `EOWNERDEAD`, which is for robust
  mutexes); one whose owner is gone without waiters stays locked, and
  timed lockers time out.

### Locales, wide characters, iconv
- **Locales.** Besides C/POSIX and C.UTF-8, twenty named locales are built
  in, generated from Unicode CLDR 49: `cs_CZ da_DK de_DE en_GB en_US
  es_ES fi_FI fr_FR it_IT ja_JP ko_KR nb_NO nl_NL pl_PL pt_BR pt_PT ru_RU
  sv_SE tr_TR zh_CN`. A name is `lang_TERRITORY`, optionally followed by
  `.UTF-8` or `.utf8`; every locale uses UTF-8. No files are read at run
  time, so `setlocale` cannot fail for an environment reason. Every
  category is implemented:
  - `LC_NUMERIC`: the radix character in `printf` (`%f %e %g %a`),
    `scanf`, `strtod` and `wcstod`; thousands grouping for the `'` flag
    (`%'d %'i %'u` and the integer part of `%'f %'g`, as POSIX specifies;
    precision and padding zeros are not grouped).
  - `LC_TIME`: day, month and AM/PM names and the `%c %x %X %r` formats in
    `strftime` and `strptime`. Month names come in the form used inside
    dates (`%B`, `MON_n`, genitive in e.g. Russian and Polish) and the
    stand-alone form (`%OB`, `ALTMON_n`, POSIX.1-2024). `strptime` matches
    names without regard to case (by Unicode character), accepts the
    English names too (as glibc does), and treats the no-break spaces in
    CLDR formats as white space. `%^` upper-cases by Unicode character.
  - `LC_MONETARY`: `localeconv`, `nl_langinfo(CRNCYSTR)` and `strfmon`,
    with all sign and symbol positions of POSIX.
  - `LC_COLLATE`: `strcoll`, `strxfrm`, `wcscoll` and `wcsxfrm` (and
    their `_l` forms) implement the Unicode Collation Algorithm (UTS #10)
    with the CLDR root order (UCA 18.0.0) and each language's CLDR
    tailoring: contractions (Czech *ch*, Danish and Norwegian *aa*),
    Japanese prefix contexts (length and iteration marks), script
    reordering (Cyrillic first for Russian, Hangul first for Korean, Han
    first for Chinese), Chinese pinyin order and Danish upper-case first. Comparison goes through
    primary, secondary and tertiary levels, then NFD code points, so only
    canonically equivalent strings compare equal. `strxfrm` keys never
    contain a NUL byte. The tables take about 1 MB of the library.
  - `LC_CTYPE`: UTF-8 everywhere except plain C; Turkish casing in
    `tr_TR` (`towupper('i')` is U+0130, `towlower('I')` is U+0131, and
    `toupper`/`tolower` leave `i`/`I` alone, as in glibc).
  - `LC_MESSAGES`: `YESEXPR`/`NOEXPR` (and `YESSTR`/`NOSTR`) in the
    language; message texts (`strerror`, …) stay English.

  The generators (`tools/gen-locales.py` through Python's Babel;
  `tools/gen-collation.py` with the model in `tools/collation/`) are
  checked before they write anything: the collation model sorts CLDR's
  UCA conformance test (210,186 strings) without an error, agreed with
  ICU (CLDR 44) on 20,000 random word pairs per language except for a
  pinyin change between CLDR 44 and 49, and the C collator reproduces
  the model's sort keys for 8,400 random strings.
- **Wide characters.** Multibyte conversion is strict RFC 3629 UTF-8.
  Wide-character classification and case mapping use Unicode tables
  generated by `tools/gen-unicode.py` from `UnicodeData.txt` (simple case
  mappings). Every upper- or lower-case character is `iswalpha` (e.g. the
  circled letters), U+001C..U+001F are not spaces, and `wcwidth` is -1 for
  every code point `iswprint` rejects (unassigned, surrogates,
  noncharacters).
- **iconv.** Converts between UTF-8, UTF-16, UTF-32 (with and without
  BOM), UCS-2/UCS-4, ASCII, ISO-8859-1 to -16, Windows-1250 to -1258,
  KOI8-R/U, CP437/850/866 and MacRoman. It supports `//TRANSLIT` and
  `//IGNORE`.

### Time
TZif v1–v4 files (including leap-second "right/" zones and the POSIX footer
rule) and POSIX TZ strings. Time zone names are tried as zoneinfo files
first, then as POSIX strings (the same order as glibc), and instants before
a zone's first transition use its time type 0 (LMT); `mktime` is exact in
leap-second zones, `tm_sec` 60 included. `strftime`/`strptime` implement all
POSIX and common GNU conversions, including the POSIX `+` flag (a sign on
years wider than four digits; with a width, `%F` pads its year part), and
saturate impossible field widths. `getdate` fills fields its template
leaves out by the XSI rules from the current local time (a weekday alone
is the next such day, a time alone the next such hour, a month alone the
next such month on its first day).

### Regular expressions, glob, wordexp
- **Regular expressions.** POSIX BRE/ERE (with the GNU `\+ \? \|` and word
  operators), compiled to a small instruction set. Without
  back-references a Pike VM matches in O(length × program) time with POSIX
  leftmost-longest semantics. With back-references a bounded backtracking
  engine is used, which reports `REG_ESPACE` instead of running
  exponentially.
- **fnmatch/glob.** In UTF-8 locales patterns match characters, not
  bytes (`?`, bracket expressions, ranges, classes, `FNM_CASEFOLD`); an
  undecodable byte is one character that matches itself.
- **wordexp.** Every expansion is done in process, following POSIX
  (tilde, parameter expansion with all the POSIX `${...}` forms, signed
  `long` arithmetic with every POSIX operator and assignment, field
  splitting with the IFS white-space rules, pathname expansion with
  `glob`, quote removal). A shell is used only to run the text of a
  command substitution (`/bin/sh -c`); with `WRDE_NOCMD` the whole string
  is parsed first and any command substitution, even one that would not
  be expanded, gives `WRDE_CMDSUB`, so nothing is ever forked. Values are
  never re-parsed: a variable named in `$((...))` must hold an integer
  constant, so bash's recursive evaluation of values (`x='a[$(cmd)]'`)
  cannot run anything. POSIX.1-2024 dollar-single-quotes (`$'…'`) are
  decoded as quoting. `WRDE_NOCMD` also refuses bash's command-capable
  spellings (`<(`, `$[`, `$'…'` inside `"${x:-…}"` or `$((…))`, `${x@P}`,
  `${!x}`, …) in case the words later reach bash.

### Networking
A stub resolver reads `/etc/resolv.conf` (search, ndots, timeout,
attempts). It queries A and AAAA records in parallel over UDP, falling back
to TCP on truncation, and matches answers by id, question and source.
`/etc/hosts`, `/etc/services`, `/etc/protocols` and `/etc/networks` are
read directly. `getaddrinfo` orders results by RFC 6724 rules.
`getnameinfo`, `gethostbyname*`, `if_nameindex` and `inet_*` are included.
`NI_NOFQDN` shortens only names in the local domain (the host name's
domain, else the resolv.conf domain or first search entry), and undefined
`NI_` flags give `EAI_BADFLAGS`. With `ai_socktype` 0, `IPPROTO_SCTP` and
`IPPROTO_UDPLITE` give one entry of that protocol. A name with addresses
of the other family only sets `h_errno` to `NO_DATA`.

---

## Testing

`make check` runs `tests/run.sh`, which builds every test twice, static
and dynamic:

| Suite | What it checks |
|---|---|
| `tests/unit/*.c` (32 programs) | self-checking tests per subsystem: strings (including a fuzzer that covers every alignment, page-boundary cases with a `PROT_NONE` guard page, and multi-page operands), ctype, stdlib, stdio, scanf, malloc (hardening included), threads, mutex protocols (robust: owner death by thread exit, detached exit, process death, while others wait, inside `pthread_cond_wait`; priority inheritance; priority ceilings), signals, processes, file systems, time, locale, named locales (locale data, `printf`/`scanf`/`strtod` radix and grouping, `strftime`/`strptime` round trips in all 21 locales, `strfmon`, Turkish casing, collation orders of 19 word lists produced by ICU), setjmp, fenv, startup, stack protector, network, IPC, wordexp; and nine `audit_*.c` programs with a regression check for every bug fixed after the bug-hunt audit (see below) |
| baseline-CPU runs | the string tests again with `LIBSPFXD_CPU=baseline`, so the SSE2 paths stay covered on AVX2 machines |
| `tests/oracle/*.c` (11 programs) | built with the host compiler and C library and with lib-spfxd; outputs must be **byte-identical**: printf, strtod (plus 400,000 generated inputs aimed at the fast paths), math special cases (errno and exception flags included), the exactly specified `long double` functions (`fmal`, `sqrtl`, `rintl`, `fmodl`, `remquol`, … on random bit patterns in all four rounding modes), time zones (20 zones, 1900–2100), regex, iconv, netdb, strfmon, wordexp |
| `tests/dynamic/` | shared-library dependency chains, `dlopen`/`dlsym`/`dlclose`, dynamic TLS, constructors and destructors; built twice, with traditional TLS and with TLS descriptors, and an assembly check that the descriptor resolvers (static, dynamic fast path, dynamic first-access path) preserve every general and vector register they must |
| `tests/math/ulp_check.py` | mpmath-verified accuracy of libm (86 function/range cases; the `long double` format is taken from the build) |
| `tests/math/judge.py` | correct rounding of `exp exp2 log log2 log10 pow atan` in all four rounding modes (mpmath) |

x86-64 and AArch64 each run 94 test programs/cases, including the
dynamic-loading test once per TLS dialect. RISC-V 64 runs 93, because it
has only the traditional TLS dialect. All three currently pass every case;
AArch64 and RISC-V run under qemu user-mode emulation (see their port
sections).

Additional verification run during development (not part of `make check`
because of its run time):

* `tests/math/float_exhaustive.c` compared every one of the 2^32 inputs of
  `expf exp2f logf log2f log10f sinf cosf tanf` with the double function
  rounded once, on both the FMA and the baseline code paths: 0
  mismatches.
* `tests/math/mdump.c` dumps 2 million arguments and results per function.
  Every libm optimization was checked bit for bit against the dump of the
  previous accurate implementation, with differences judged by mpmath.
  Those differences were all fixes of previously wrong subnormal results.

### Bug-hunt audit

A multi-agent audit read every subsystem through eighteen lenses (one per
area, plus overflow, errno, concurrency and boundary lenses) and wrote a
reproducer for each suspected bug, which an independent verifier then
tried to refute. 137 reports survived (about 100 distinct bugs, from a
`%.Nls` over-read and a `setvbuf` size overflow to IRELATIVE relocations
in static programs, a `pthread_cond_destroy` use-after-free and
`WRDE_NOCMD` bypasses); 12 were refuted. Every bug was fixed with a
regression check in `tests/unit/audit_*.c` that fails before its fix. A
second, adversarial review of the fixes found 17 regressions or
incomplete fixes (for example multi-byte thousands separators counted
as bytes in `swprintf`, and a deadlock between the thread-exit and
`set*id` signal masks); those were fixed the same way.

Where the oracle comparison excludes something, it is documented in the
test itself. One example is glibc's `%#g` of 999999.5, which glibc gets
wrong. Another is glibc evaluating POSIX TZ rules before 1970 with the 1970
transition dates, which lib-spfxd does not do.

---

## Benchmarks

`make bench` builds `bench/bench.c` against both libraries and prints
nanoseconds per operation, best of 7 runs. Measured on an Intel Xeon
(Sapphire Rapids class, 2.1 GHz, 4 vCPUs, shared cloud VM, so timings
fluctuate by about ±10%) against the host glibc. Both binaries are
dynamically linked. A ratio above 1 means lib-spfxd is faster.

| Benchmark (ns/op) | lib-spfxd | glibc | ratio |
|---|---:|---:|---:|
| memcpy/16 | 2.31 | 3.33 | 1.44 |
| memcpy/256 | 4.57 | 3.36 | 0.74 |
| memcpy/4096 | 35.37 | 36.18 | 1.02 |
| memcpy/1M | 38619.62 | 39867.11 | 1.03 |
| memmove/4096 | 41.30 | 38.69 | 0.94 |
| memset/64 | 2.65 | 2.52 | 0.95 |
| memset/4096 | 25.92 | 26.29 | 1.01 |
| strlen/16 | 3.52 | 2.98 | 0.85 |
| strlen/1024 | 10.92 | 12.51 | 1.15 |
| strchr/1024 | 14.51 | 11.52 | 0.79 |
| memchr/1024 | 9.99 | 9.49 | 0.95 |
| strcmp/1024 | 18.70 | 14.81 | 0.79 |
| memcmp/1024 | 12.51 | 13.02 | 1.04 |
| strstr/4096 | 55.74 | 77.46 | 1.39 |
| malloc+free/32 | 8.76 | 8.68 | 0.99 |
| malloc+free/512 | 8.38 | 8.77 | 1.05 |
| malloc+free/64K | 27.99 | 21.81 | 0.78 |
| malloc/mixed | 13.77 | 20.43 | 1.48 |
| realloc/grow | 177.04 | 304.69 | 1.72 |
| malloc/4threads | 3.32 | 2.79 | 0.84 |
| snprintf/int | 114.79 | 110.26 | 0.96 |
| snprintf/str | 136.99 | 85.13 | 0.62 |
| snprintf/%g | 124.09 | 257.29 | 2.07 |
| snprintf/%.17g | 284.19 | 510.41 | 1.80 |
| strtod | 44.36 | 99.59 | 2.25 |
| strtol | 14.23 | 17.66 | 1.24 |
| sscanf | 165.42 | 129.56 | 0.78 |
| fputs/devnull | 22.21 | 22.91 | 1.03 |
| fprintf/devnull | 103.07 | 109.42 | 1.06 |
| qsort/100 | 5507.90 | 5295.12 | 0.96 |
| qsort/100000 | 12307110.60 | 12343066.65 | 1.00 |
| sin | 18.38 | 8.72 | 0.47 |
| cos | 18.40 | 15.21 | 0.83 |
| tan | 30.30 | 14.79 | 0.49 |
| exp | 7.07 | 8.62 | 1.22 |
| log | 8.20 | 4.86 | 0.59 |
| log2 | 9.01 | 5.20 | 0.58 |
| pow | 27.48 | 15.02 | 0.55 |
| atan | 22.67 | 7.67 | 0.34 |
| sqrt | 1.86 | 1.88 | 1.01 |
| cbrt | 20.73 | 17.05 | 0.82 |
| erf | 43.49 | 13.25 | 0.30 |
| tgamma | 100.54 | 61.97 | 0.62 |
| sinf | 15.38 | 4.75 | 0.31 |
| mutex/uncontended | 17.74 | 19.52 | 1.10 |
| mutex/4threads | 65.69 | 52.46 | 0.80 |
| pthread_create+join | 42758.53 | 42620.68 | 1.00 |
| getenv | 126.45 | 107.02 | 0.85 |
| localtime_r | 258.10 | 513.96 | 1.99 |
| **geometric mean** | | | **0.91** |

Reading the numbers:
- **Ahead of glibc.** `strtod` (2.3×, Eisel–Lemire), floating-point printing
  (1.8–2.1×, exact digit generation is cheaper than glibc's multi-precision
  path), `localtime_r` (2×), `realloc` growth and mixed allocation
  (1.5–1.7×, thread caches and in-place growth), `strstr` (two-way) and
  `strtol`.
- **About even.** The AVX2 string routines, memcpy/memset, malloc/free
  pairs, `qsort`, thread creation, `fprintf`, integer `snprintf` and the
  uncontended mutex. Several individual string rows move by ±20% between
  runs on this shared VM.
- **Behind glibc.** Most libm functions, by design. Results are correctly
  rounded (or within 0.6 ulp) through an error-bounded fast path plus a
  rounding test, while glibc returns a slightly less accurate result
  directly. `exp` is now level with glibc. `tan`, `erf`, `tgamma`, `atan`
  and `sinf` remain 2–3× slower. Also behind: `snprintf` with string
  padding, `sscanf`, contended mutexes, and 64 KiB malloc/free (lock
  cost).

---

## Audit

`make audit` (`tools/audit.sh`) rebuilds from scratch and checks:

* the build is free of compiler and assembler warnings;
* `libc.so`: no `DT_NEEDED`, no undefined dynamic symbols, no `TEXTREL`,
  `BIND_NOW` with RELRO, non-executable stack, no glibc symbol versions,
  and no internal helpers among the exported `__` names;
* `libc.a`: every undefined reference is satisfied inside the archive,
  except the linker's `_GLOBAL_OFFSET_TABLE_` and libgcc helpers;
* the crt objects reference only `main`, `__libc_start_main` and
  linker-defined symbols, and all mark a non-executable stack;
* a static test program has no interpreter or dynamic section. A dynamic
  one names `lib/libc.so` as interpreter and `libc.so` as its only
  `DT_NEEDED`, and the loader trace (`LD_TRACE_LOADED_OBJECTS`, the `ldd`
  mechanism) lists nothing else. Both programs run correctly;
* headers never reach for host headers, and each compiles on its own;
* the source tree contains no copyright notices of other C libraries.

Current result: 35 checks passed, 0 failed, for each of `make audit`,
`make ARCH=aarch64 audit` and `make ARCH=riscv64 audit`. The last two
use the cross binutils and run the test programs, and the loader trace,
under qemu.

---

## AArch64 (ARM64) port

lib-spfxd builds for AArch64 Linux from the same sources: the portable
code in `src/` is shared, and `arch/aarch64/` holds what differs.

```
make ARCH=aarch64 -j"$(nproc)"          # cross: needs aarch64-linux-gnu-gcc
lib-aarch64/spfxd-gcc -O2 prog.c -o prog
qemu-aarch64 ./prog                     # on an x86-64 host
make ARCH=aarch64 check                 # tests under qemu-aarch64
make ARCH=aarch64 audit
```

On an ARM64 Linux machine (including a Linux VM or container on Apple
Silicon), plain `make`, `make check` and `make audit` build and test
natively.

**Apple Silicon / macOS.** lib-spfxd cannot replace the C library of macOS
itself: macOS has no stable system-call ABI (only `libSystem` is
supported, and Apple changes the raw interface between releases), every
process must be started by `dyld` and link `libSystem`, and executables
are Mach-O rather than ELF. On a Mac, use lib-spfxd inside an ARM64 Linux
VM or container (for example Docker Desktop, UTM, Lima or OrbStack); there
it runs natively at full speed.

What the port contains:

| Area | AArch64 implementation |
|---|---|
| System calls | `svc #0` with the number in `x8` (`arch/aarch64/internal/syscall_arch.h`); the table is generated from the kernel's `asm/unistd.h` by `tools/gen-syscall.sh`. The generic table has no `open`, `stat`, `poll`, `dup2`, `pause` or `fork`; the portable code uses `openat`, `fstatat`, `ppoll`, `dup3` and `clone` everywhere. vDSO: `__kernel_clock_gettime`, `__kernel_gettimeofday`, `__kernel_clock_getres`. |
| Startup | `_start`, `crti`/`crtn` and the dynamic linker's entry in assembly (`arch/aarch64/internal/crt_arch.h`, `arch/aarch64/crt/`). |
| TLS | Variant I: the thread pointer (`TPIDR_EL0`) points just past `struct pthread`, followed by a 16-byte TCB and the TLS blocks (`TLS_ABOVE_TP`). The stack-protector canary is the global `__stack_chk_guard`, as the AArch64 compiler expects. |
| Threads, signals | `clone` wrapper, cancellable-syscall window, `rt_sigreturn` trampoline, `vfork` in assembly. |
| setjmp / ucontext | x19–x30, sp and d8–d15 (plus the signal mask for `sigsetjmp`); `getcontext`/`setcontext`/`swapcontext`/`makecontext` against the kernel's `struct sigcontext` (FP/SIMD state in the `fpsimd_context` record). |
| fenv | FPCR (rounding, trap enables) and FPSR (flags); `feenableexcept` reports failure on cores without trapping support, as the hardware does. |
| Dynamic linker | `R_AARCH64_*` relocations, including TLS descriptors (`R_AARCH64_TLSDESC`, GCC's default dialect on AArch64): a static resolver for modules present at startup and a register-preserving dynamic resolver for `dlopen`ed ones (`arch/aarch64/src/ldso/tlsdesc.S`). |
| Atomics | The library is built with `-mno-outline-atomics` (LSE or LL/SC inline). Programs built with GCC's default outline atomics work too: libgcc's helpers find `__getauxval`. |
| `long double` | IEEE binary128 (113-bit significand), implemented in software (see below). |
| Strings | NEON assembly for `memcpy`, `memmove`, `memset`, `memchr`, `memrchr`, `memcmp`, `strlen`, `strchr`, `strchrnul`, `strcmp` and `strncmp` (`arch/aarch64/src/string/`). The routines built on them (`strnlen`, `strrchr`, `rawmemchr`, `strcat`, `bcmp`, `mempcpy`, `stpcpy`/`strcpy`) gain with them. NEON is part of the base architecture, so there is no run-time dispatch. Scans use aligned 16/32-byte loads that never cross into another page. A compare result is narrowed to 4 bits per byte (`shrn #4`) and located with `rbit`+`clz`. Copies use overlapping head and tail vectors around a 64-byte aligned loop. The string fuzzer checks them at every alignment and next to inaccessible pages on both sides. They have not been timed on real ARM64 hardware (only qemu was available). |
| Math | The double/float libm is shared, with `fsqrt`, `fmadd` and `frintx` used directly. |

**binary128 `long double`.** printf and strtold handle the 113-bit
significand exactly (the formatting and Eisel-Lemire/big-number paths
work with 128-bit integers). The `long double` math library
(`src/math/ldbl128.c`) is new code for the format: exact functions
(rounding to integer, `frexpl`/`scalbnl`/`nextafterl`, `fmodl`/`remquol`
by integer long division, `sqrtl` digit by digit and correctly rounded in
the current mode, `fmal` with a 256-bit accumulator) work on the bit
pattern; trigonometric reduction is an integer Payne–Hanek product with a
448-bit window of 2/π; `exp`/`log`/`pow`/`atan` and relatives use
table-driven reduction with double-binary128 leading terms. Tables and
Taylor coefficients come from `tools/gen-ldbl128.py` (mpmath). The
hardware has no binary128 arithmetic, so every operation is a libgcc
soft-float call (tens of instructions); these functions are accurate but
much slower than their double counterparts.

**Testing under emulation.** On an x86-64 host the tests run under
`qemu-aarch64` (user mode); the oracle's reference programs are built with
`aarch64-linux-gnu-gcc` and run against the cross toolchain's glibc. Three
`process` checks that exec a program by path (`execl`, `execle`, and
`posix_spawn` of a missing file) are skipped when `SPFXD_EMULATED` is set,
because qemu's user-mode `execve` behaves differently there; glibc fails the
same three checks under qemu. The iconv oracle takes its reference from
the native glibc, since the cross toolchain's glibc has no converter
modules (`ORACLE_PORTABLE`). Benchmarks are not reported for AArch64:
timings under an emulator say nothing about real hardware.

---

## RISC-V 64 port

The third architecture is RV64GC Linux with the LP64D ABI:

```
make ARCH=riscv64 -j"$(nproc)"          # cross: needs riscv64-linux-gnu-gcc
lib-riscv64/spfxd-gcc -O2 prog.c -o prog
qemu-riscv64 ./prog                     # on an x86-64 host
make ARCH=riscv64 check                 # tests under qemu-riscv64
make ARCH=riscv64 audit
```

It shares everything portable with the other two ports. It reuses:
- the generic system-call table handling from the AArch64 port (no
  `open`, `stat`, `poll`, `dup2`, `pause` or `fork`);
- the variant-I TLS layout;
- the binary128 `long double` library.

`arch/riscv64/` holds what is specific:

| Area | RISC-V 64 implementation |
|---|---|
| System calls | `ecall` with the number in `a7` and arguments in `a0`–`a5`. The table is generated by `tools/gen-syscall.sh riscv64`. `clone` takes `(flags, stack, ptid, tls, ctid)`, the same order as AArch64; this was checked under qemu before `__clone` was written. vDSO: `__vdso_clock_gettime`, `__vdso_gettimeofday`, `__vdso_clock_getres` (`LINUX_4.15`). |
| Startup | A program's `_start` first loads `gp` from `__global_pointer$` with linker relaxation switched off for that instruction pair. The dynamic linker's entry leaves `gp` to the program. `crti`/`crtn` in `arch/riscv64/crt/`. |
| TLS | Variant I with no TCB gap: `tp` points at the executable's TLS block, and `struct pthread` sits just below it. dtv-relative offsets (`R_RISCV_TLS_DTPREL64`) carry the psABI bias of −0x800, which `__tls_get_addr`, the dynamic linker and `dlsym` of TLS symbols undo (`TLS_DTV_OFFSET`). The canary is the global `__stack_chk_guard`. |
| Signals | No `SA_RESTORER`: the kernel returns from handlers through its vDSO `rt_sigreturn`, and its `struct sigaction` has no restorer field (`ARCH_SIGRETURN_VDSO`). `ucontext_t` matches the kernel frame, with `uc_mcontext` at offset 176: 32 general registers with the pc in slot 0, then the 528-byte F/D/Q floating-point union. |
| setjmp / ucontext | `ra`, `sp`, `s0`–`s11`, `fs0`–`fs11` (and the mask for `sigsetjmp`); `getcontext`/`setcontext`/`swapcontext`/`makecontext` with eight register arguments. `tp` and `gp` are never reloaded from a context. |
| fenv | `fcsr` (flags in `fflags`, rounding in `frm`). RISC-V floating point never traps, so `feenableexcept` reports failure. The extra mode RMM, ties away from zero, is reported as `FLT_ROUNDS` 4. |
| Dynamic linker | `R_RISCV_*` relocations. There is no `GLOB_DAT`: GOT entries carry `R_RISCV_64`. GCC 13 has no TLS-descriptor dialect for RISC-V, so the dynamic-loading test runs with traditional TLS only. |
| Math | `fsqrt`, `fmadd` and `fcvt` with the dynamic rounding mode for `sqrt`, `fma` and `lrint`. `long double` is binary128 in software, as on AArch64. |
| Strings | The portable C routines (no vector extension is assumed for RV64GC). |

The same test suite runs under `qemu-riscv64`, with the same three
emulator skips as AArch64, and the audit passes. The audit's libgcc
allow-list includes `__clzdi2`, `__ctzdi2` and `__bswapsi2`: without the
Zbb extension, RV64GC has no instructions for them.

---

## Unsupported features and documented differences

Nothing below is a silent stub: unsupported operations fail with the
documented error.

| Area | Behaviour |
|---|---|
| Message catalogs | `catopen` always fails with `ENOENT`; `catgets` returns the default string. |
| Locales | The twenty built-in CLDR locales plus C/POSIX and C.UTF-8 (see [Locales](#locales-wide-characters-iconv)); other names, codesets other than UTF-8 and `@modifier`s are rejected by `setlocale`/`newlocale` (`ENOENT`). Locale data follows CLDR 49, so it differs in places from glibc's (e.g. `de_DE` uses `PM`, Japanese puts the minus sign before the currency symbol). No eras or alternative digits (`%E*`/`%O*` other than `%OB`/`%Ob` behave as without the modifier). Collation has no backwards-secondary ordering (no supported locale uses it in CLDR). The radix character of every supported locale is a single byte; `printf` field widths count bytes, so a multi-byte thousands separator (U+202F in `fr_FR`) widens the output (the wide functions count it as one character). `%'x` is not grouped (POSIX groups only decimal conversions; glibc groups it). Message catalogs and `strerror` texts are English only. |
| iconv | No multi-byte East Asian encodings (Shift_JIS, EUC-*, GB*, Big5): `iconv_open` fails with `EINVAL`. BOM-less UTF-16/32 input is read in host byte order. |
| Mutexes | `PTHREAD_PRIO_PROTECT` raises the priority only of threads with a real-time policy (`SCHED_FIFO`/`SCHED_RR`); other policies have no static priority to raise. Under qemu-user, robust mutexes survive thread exit but not the death of a whole process (the emulator does not support `set_robust_list`). `PTHREAD_SCOPE_PROCESS`: `ENOTSUP`. |
| Dynamic linking | `dlclose` never unmaps a library (constructors' state stays valid). `dlopen` in statically linked programs fails with a `dlerror` message. A library initializer run by `dlopen` that waits for another thread which itself calls `dlopen` deadlocks (as with glibc). |
| wordexp | Follows POSIX where glibc does not (the header of `src/misc/wordexp.c` lists each case): full POSIX arithmetic (glibc lacks comparisons, shifts, `?:`, variable names and assignments); unquoted expansion results are globbed; `${x?}` fails with `WRDE_BADVAL`; `WRDE_UNDEF` spares `${x:-w}` and the other default forms; `"$x"` with `x` empty is one empty field; `"$@"` with no arguments is no field and `"$*"` joins with the first IFS character; tilde expansion only at the start of a word; `$'…'` is decoded; `${x%p}` and the other pattern forms read `x` before expanding `p`; unquoted `$@` splits each argument on its own; on `WRDE_NOSPACE` the words already expanded are dropped; `$?` `$-` `$!` expand to `0`, empty and unset (glibc leaves them as text). `$0`, `$1`… and `$#` are the program's own arguments, as in glibc. The end of a `$(...)` is found by parenthesis counting, so a `case` pattern inside one needs its optional `(`. IFS characters are single bytes. |
| stdio | `fflush(NULL)` syncs seekable input streams (POSIX), which costs an `lseek` and a re-read of the buffer per call for programs that read a file while calling `fflush(NULL)` often. `setvbuf` with a size hint above `SIZE_MAX - 8` fails and keeps the old buffer. Short `%c`/`%lc` fields are an input failure (glibc accepts them). In the C locale `swprintf` cannot format wide characters above 0xFF (`EILSEQ`). |
| aio | Each request runs on its own thread. Requests on one descriptor may complete in any order, as POSIX allows. In-progress requests cannot be cancelled (`AIO_NOTCANCELED`). |
| getaddrinfo | Returns no `SOCK_RAW` entries. Numeric ports above 65535 are rejected. |
| scanf | Follows ISO C for numeral prefixes: `"1.5e"` is a matching failure (glibc accepts it). |
| strtol | Follows C17: no `0b` binary prefix (C23 adds it; recent glibc accepts it under `_GNU_SOURCE`). |
| qsort | Merge sort (stable in practice) with a temporary buffer; in-place introsort when the buffer cannot be allocated. Stability is not guaranteed by the interface. |
| utmpx | Uses the system's record layout with 32-bit times (as the files on disk are written). |
| long double libm | `erfl`, `erfcl`, `lgammal`, `tgammal` and the Bessel functions are computed in double precision (both formats). On AArch64 and RISC-V, binary128 arithmetic is software-emulated and slow. |
| Bessel `jn` | Returns a correctly signed zero with `ERANGE` whenever a bound proves the result underflows. For x within about 3e-5·n of n with n in the billions it is correct but takes minutes (a backward recurrence of up to 2^31 steps). |
| Architectures | x86-64, AArch64 and RISC-V 64 Linux only. macOS (including Apple Silicon) cannot be targeted: see [AArch64 port](#aarch64-arm64-port). The AArch64 string routines use NEON only (no SVE variants). The RISC-V string routines are portable C (no RVV). Both non-x86 ports were tested under qemu-user, not on real hardware. |
| Accuracy limits | Bessel functions and `lgamma` for negative arguments lose relative accuracy close to their zeros. |
| Rounding modes | The Ziv-path functions are correctly rounded in all modes. Other libm functions are designed for round-to-nearest; in directed modes they stay within about one ulp. |
| NaN sign | Invalid operations return the hardware's default NaN: sign bit set on x86, clear on AArch64 and RISC-V (as glibc does on each). The sign of a NaN is unspecified by C. |

---

## Self-audit checklist

| Requirement | Status |
|---|---|
| Written from first principles, no code from other C libraries | Yes. Tables and polynomials are generated by the scripts in `tools/` from mpmath; the audit scans for foreign copyright notices. |
| No dependency on the host C library or its headers | Yes. `-nostdinc -ffreestanding` build; the audit verifies no `DT_NEEDED`, no glibc versions, and no undefined references outside the archive. |
| Own public headers, raw syscall layer, crt objects | Yes: `include/`, `arch/<arch>/internal/syscall_arch.h`, `crt/`. |
| ARM64 support | AArch64 Linux port (cross-built, tested under qemu; native on ARM64 Linux). macOS is not a possible target; see the port section. |
| RISC-V support | RISC-V 64 (RV64GC, LP64D) Linux port, cross-built and tested under qemu. |
| `libc.a`, `libc.so`, `crt1.o`, `crti.o`, `crtn.o` (plus `Scrt1.o`, `rcrt1.o`) | Built by `make`. |
| Full ISO C; substantial POSIX and Linux | Yes; see [What is implemented](#what-is-implemented). |
| Own allocator | spfxd-alloc (`src/memory/`). |
| Optimized string routines (assembly) | x86-64: SSE2 and AVX2, runtime dispatch (`arch/x86_64/src/string/`). AArch64: NEON (`arch/aarch64/src/string/`). |
| stdio with printf/scanf | Exact floating-point formatting, full scanf (`src/stdio/`). |
| Robust strto* | Correctly rounded in all rounding modes; overflow-safe integer parsing. |
| qsort | Merge sort with an in-place introsort fallback; O(n log n) worst case. |
| Time zones | TZif v1–v4, leap seconds, POSIX rules. |
| Accurate libm with fenv | Double-double kernels; correctly rounded fast paths; full `<fenv.h>`. |
| setjmp, signals | Yes, including `sigsetjmp`/`siglongjmp` and `ucontext`. |
| pthreads with TLS, atomics | Yes: static and dynamic TLS, `<stdatomic.h>`, C11 threads. |
| Locales / UTF-8, wide characters | Twenty CLDR locales with every category, Unicode Collation Algorithm with CLDR tailorings; Unicode classification tables. |
| Automated tests (host libc only as oracle) | `make check`: 94/94 on x86-64; `make ARCH=aarch64 check`: 94/94 and `make ARCH=riscv64 check`: 93/93 under qemu. |
| Benchmarks | `make bench`; results above. |
| Audit with nm/readelf/objdump/ldd | `make audit`, `make ARCH=aarch64 audit` and `make ARCH=riscv64 audit`: 35/35 checks pass for each. |
| Warnings fixed | The audit's full rebuild has no warnings. |
| No fake stubs; unsupported parts documented | See the table above. |

---

## License

MIT; see [LICENSE](LICENSE). The tables generated from Unicode data
(`src/locale/coll_data.c`, `src/locale/locale_data.c`,
`src/ctype/unicode_data.c`) are under the Unicode License v3; see
[LICENSE-UNICODE](LICENSE-UNICODE).
