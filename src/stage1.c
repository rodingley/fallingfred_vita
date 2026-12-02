/* stage1.c -- unpack, load and link Unity's two libraries */

#include <psp2/io/stat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <kubridge.h>

#include "apk.h"
#include "so_platform.h"
#include "stage1.h"

so_module game_mods[NUM_GAME_LIBS];

static const char *lib_names[NUM_GAME_LIBS] = { "libmono.so", "libunity.so" };
static const uintptr_t lib_addrs[NUM_GAME_LIBS] = { LOAD_ADDR_MONO, LOAD_ADDR_UNITY };

static const char *probe_symbols[] = {
  "JNI_OnLoad",
  "mono_jit_init_version",
  "Java_org_fmod_FMODAudioDevice_fmodProcess",
};

const char *mod_where(uintptr_t a, char *buf, unsigned n) {
  for (int i = 0; i < NUM_GAME_LIBS; i++) {
    uintptr_t b = game_mods[i].text_base;
    if (b && a >= b && a < b + game_mods[i].text_size + game_mods[i].data_size) {
      snprintf(buf, n, "%s+0x%x", game_mods[i].name, (unsigned)(a - b));
      return buf;
    }
  }
  snprintf(buf, n, "0x%08x", (unsigned)a);
  return buf;
}

/* ---- code patches -------------------------------------------------------
 * Each one overwrites the start of a function with a jump to ours
 * (ldr pc, [pc, #-4]; .word target), after checking the original bytes, so a
 * different build of the libraries is left alone. */

/* Mono writes compiled code and then asks Linux to flush the CPU caches with
 * a raw system call (svc 0, r7 = 0xf0002), which the Vita does not have. */
static void ff_flush_icache(void *code, int size) {
  if (size > 0)
    kuKernelFlushCaches(code, (SceSize)size);
}

static const struct {
  int mod;
  uint32_t off;
  uint32_t old[2];
  void *target;
  const char *what;
} jump_patches[] = {
  { MOD_MONO, 0x117980, { 0xe92d0890, 0xe28db008 }, (void *)ff_flush_icache, "mono_arch_flush_icache" },
};

/* Old Android code does atomic operations through Linux's "kernel user
 * helpers": fixed addresses at the top of memory (0xffff0fc0 compare-and-swap,
 * 0xffff0fa0 memory barrier) that the Vita does not have.  libgcc's helpers
 * in libunity load those addresses from a constant next to their code; each
 * such constant is pointed at our own version instead. */
static int ff_kernel_cmpxchg(int oldval, int newval, volatile int *ptr) {
  return __sync_bool_compare_and_swap(ptr, oldval, newval) ? 0 : 1;
}
static void ff_kernel_dmb(void) { __sync_synchronize(); }

static void kuser_helpers_patch(so_module *m) {
  uint32_t *text = (uint32_t *)m->text_base;
  uint32_t n = m->text_size / 4;
  int done = 0;
  for (uint32_t i = 0; i < n; i++) {
    uint32_t w = text[i], repl;
    if (w == 0xffff0fc0)
      repl = (uint32_t)(uintptr_t)ff_kernel_cmpxchg;
    else if (w == 0xffff0fa0)
      repl = (uint32_t)(uintptr_t)ff_kernel_dmb;
    else if (w == 0xffff0fe0 || w == 0xffff0f60) {
      so_log("[patch] %s+0x%x uses a kernel helper (%08x) we do not have", m->name, (unsigned)(i * 4), (unsigned)w);
      continue;
    } else
      continue;
    /* only a constant that an ARM "ldr rX, [pc, #n]" up to 4 KB before loads */
    int loaded = 0;
    for (uint32_t back = 1; back < 1024 && back <= i && !loaded; back++) {
      uint32_t ins = text[i - back];
      if ((ins & 0x0f7f0000) == 0x051f0000 && (ins >> 28) != 0xf) {
        uint32_t imm = ins & 0xfff;
        int32_t at = (int32_t)((i - back) * 4 + 8) + ((ins >> 23) & 1 ? (int32_t)imm : -(int32_t)imm);
        if (at == (int32_t)(i * 4))
          loaded = 1;
      }
    }
    if (!loaded)
      continue;
    so_plat_write(&text[i], &repl, 4);
    done++;
  }
  if (done)
    so_log("[patch] %s: %d kernel helper calls now use ours", m->name, done);
}

static void patches_apply(void) {
  for (int i = 0; i < NUM_GAME_LIBS; i++)
    kuser_helpers_patch(&game_mods[i]);
  for (unsigned i = 0; i < sizeof(jump_patches) / sizeof(jump_patches[0]); i++) {
    so_module *m = &game_mods[jump_patches[i].mod];
    uint32_t *at = (uint32_t *)(m->text_base + jump_patches[i].off);
    if (at[0] != jump_patches[i].old[0] || at[1] != jump_patches[i].old[1]) {
      so_log("[patch] %s: different code (%08x %08x), not patched", jump_patches[i].what, (unsigned)at[0],
             (unsigned)at[1]);
      continue;
    }
    uint32_t code[2] = { 0xe51ff004, (uint32_t)(uintptr_t)jump_patches[i].target };
    so_plat_write(at, code, sizeof(code));
    so_log("[patch] %s -> our function", jump_patches[i].what);
  }
}

int stage1_run(void) {
  char path[256], entry[128];

  sceIoMkdir(LIB_PATH, 0777);
  for (int i = 0; i < NUM_GAME_LIBS; i++) {
    snprintf(entry, sizeof(entry), "assets/libs/armeabi-v7a/%s", lib_names[i]);
    snprintf(path, sizeof(path), "%s/%s", LIB_PATH, lib_names[i]);
    int r = apk_extract(APK_PATH, entry, path);
    if (r < 0) {
      so_log("cannot get %s from %s (error %d)", entry, APK_PATH, r);
      return -1;
    }
  }

  for (int i = 0; i < NUM_GAME_LIBS; i++) {
    snprintf(path, sizeof(path), "%s/%s", LIB_PATH, lib_names[i]);
    int res = so_load(&game_mods[i], path, lib_addrs[i]);
    if (res < 0) {
      so_log("LOAD FAILED %s (error %08x)", path, (unsigned)res);
      return -1;
    }
    so_module *m = &game_mods[i];
    so_log("loaded %-12s text %08x +%06x  data %08x +%06x  exidx %08x (%d)", m->name, (unsigned)m->text_base,
           (unsigned)m->text_size, (unsigned)m->data_base, (unsigned)m->data_size, (unsigned)m->exidx,
           m->num_exidx);
  }

  for (int i = 0; i < NUM_GAME_LIBS; i++)
    so_relocate(&game_mods[i]);
  so_log("relocated all modules");

  /* the table: hand-written shims first (they win), then OpenGL, then direct links,
   * then the few values only known now that the libraries are in memory */
  int table_count = shim_dynlib_count + posix_dynlib_count + gl_dynlib_count + direct_dynlib_count + 4;
  so_default_dynlib *table = malloc(sizeof(so_default_dynlib) * table_count);
  if (!table) {
    so_log("out of memory for the import table");
    return -1;
  }
  int tn = 0;
  for (int i = 0; i < shim_dynlib_count; i++)
    table[tn++] = shim_dynlib[i];
  for (int i = 0; i < posix_dynlib_count; i++)
    table[tn++] = posix_dynlib[i];
  for (int i = 0; i < gl_dynlib_count; i++)
    table[tn++] = gl_dynlib[i];
  for (int i = 0; i < direct_dynlib_count; i++)
    if (direct_dynlib[i].func)
      table[tn++] = direct_dynlib[i];
  /* The garbage collector scans the "main program's" data from data_start to
   * libmono's own end of data: point it at libmono's data block. */
  table[tn].symbol = "data_start";
  table[tn++].func = game_mods[MOD_MONO].data_base;
  so_log("import table: %d entries", tn);

  int missing = 0;
  for (int i = 0; i < NUM_GAME_LIBS; i++) {
    int n = so_resolve(&game_mods[i], table, tn);
    so_log("resolved %-12s missing imports: %d", game_mods[i].name, n);
    missing += n;
  }

  patches_apply();
  for (int i = 0; i < NUM_GAME_LIBS; i++)
    so_flush_caches(&game_mods[i]);

  for (unsigned s = 0; s < sizeof(probe_symbols) / sizeof(probe_symbols[0]); s++)
    for (int i = 0; i < NUM_GAME_LIBS; i++) {
      uintptr_t a = so_symbol(&game_mods[i], probe_symbols[s]);
      if (a)
        so_log("symbol %s in %s at %08x", probe_symbols[s], game_mods[i].name, (unsigned)a);
    }

  free(table);
  so_log("total missing imports: %d", missing);
  return missing;
}

void stage2a_run_inits(void) {
  imports_init();
  for (int i = 0; i < NUM_GAME_LIBS; i++) {
    so_log("running init array of %s", game_mods[i].name);
    so_initialize(&game_mods[i]);
  }
  so_log("ALL INITS DONE");
}
