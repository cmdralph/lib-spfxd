/* lib-spfxd — AArch64 dynamic relocation types, under the names the
 * dynamic linker uses for every architecture. */
#ifndef _SPFXD_RELOC_H
#define _SPFXD_RELOC_H
#include <elf.h>

#define ARCH_NAME     "aarch64"
#define ELF_MACHINE   EM_AARCH64
#define REL_NONE      R_AARCH64_NONE
#define REL_SYMBOLIC  R_AARCH64_ABS64
#define REL_GOT       R_AARCH64_GLOB_DAT
#define REL_PLT       R_AARCH64_JUMP_SLOT
#define REL_RELATIVE  R_AARCH64_RELATIVE
#define REL_COPY      R_AARCH64_COPY
#define REL_DTPMOD    R_AARCH64_TLS_DTPMOD64
#define REL_DTPOFF    R_AARCH64_TLS_DTPREL64
#define REL_TPOFF     R_AARCH64_TLS_TPREL64
#define REL_TLSDESC   R_AARCH64_TLSDESC
#define REL_IRELATIVE R_AARCH64_IRELATIVE


#define LDSO_GLIBC_NAME "ld-linux-aarch64.so.1"  /* glibc's interpreter name */

/* AArch64 ELF ABI: a resolver is called with x0 = AT_HWCAP |
 * _IFUNC_ARG_HWCAP and x1 = a pointer to __ifunc_arg_t (its own size
 * first, then AT_HWCAP, AT_HWCAP2, AT_HWCAP3, AT_HWCAP4), valid for the
 * duration of the call.  `auxv` is the auxiliary vector (may be 0). */
static __inline unsigned long __ifunc_resolve(unsigned long fn, const unsigned long *auxv)
{
	struct { unsigned long size, hwcap, hwcap2, hwcap3, hwcap4; } arg = { sizeof arg, 0, 0, 0, 0 };
	for (; auxv && auxv[0]; auxv += 2) {
		if (auxv[0] == AT_HWCAP) arg.hwcap = auxv[1];
		else if (auxv[0] == AT_HWCAP2) arg.hwcap2 = auxv[1];
		else if (auxv[0] == 29) arg.hwcap3 = auxv[1];    /* AT_HWCAP3 */
		else if (auxv[0] == 30) arg.hwcap4 = auxv[1];    /* AT_HWCAP4 */
	}
	return ((unsigned long (*)(unsigned long, const void *))fn)(arg.hwcap | 1UL << 62, &arg);
}

#endif
