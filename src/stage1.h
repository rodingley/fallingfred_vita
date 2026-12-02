#ifndef STAGE1_H
#define STAGE1_H

#include "config.h"
#include "so_util.h"

enum { MOD_MONO = 0, MOD_UNITY = 1 };
extern so_module game_mods[NUM_GAME_LIBS];

/* hand-written replacements (imports.c, posix.c), OpenGL wrappers (gl_real.c)
 * and generated direct links (direct_imports.c) */
extern const so_default_dynlib shim_dynlib[];
extern const int shim_dynlib_count;
extern const so_default_dynlib posix_dynlib[];
extern const int posix_dynlib_count;
extern const so_default_dynlib direct_dynlib[];
extern const int direct_dynlib_count;
extern const so_default_dynlib gl_dynlib[];
extern const int gl_dynlib_count;
void imports_init(void);

/* Unpacks libmono.so and libunity.so from the APK (first start only), loads,
 * relocates and links them, and logs every import that could not be
 * resolved. Runs none of the game's code.
 * Returns the number of unresolved imports, or -1 on an error. */
int stage1_run(void);

/* Runs the libraries' static constructors (libmono, then libunity). */
void stage2a_run_inits(void);

/* Address -> "libunity.so+0x1234" (buf), for log lines */
const char *mod_where(uintptr_t addr, char *buf, unsigned n);

#endif
