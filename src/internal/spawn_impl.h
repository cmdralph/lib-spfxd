/* lib-spfxd — posix_spawn internals shared with system(). */
#ifndef _SPFXD_SPAWN_IMPL_H
#define _SPFXD_SPAWN_IMPL_H

#include <spawn.h>
#include "libc.h"

/* posix_spawn without file actions; when it fails, *exec_failed is 1 if
 * the child was created (and has been reaped) but failed before or in
 * exec, 0 if no child could be created. */
hidden int __posix_spawn_child_err(pid_t *restrict, const char *restrict,
	const posix_spawnattr_t *restrict, char *const [restrict], char *const [restrict], int *);

#endif
