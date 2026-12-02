/* prefs.c -- Unity's PlayerPrefs, where Falling Fred keeps its progress.
 *
 * On Android they live in a SharedPreferences XML file.  Here they are a
 * plain text file, one value a line:  <type> TAB <key> TAB <value>
 * (type i = int, f = float, s = string; TAB, newline and \ written as \t \n \\).
 * The file is written when the game asks (PlayerPrefs.Save) and a few seconds
 * after any change, through a temporary file so a crash never leaves half a save.
 */

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "prefs.h"
#include "so_platform.h"
#include "trophies.h"

#define PREFS_FILE DATA_PATH "/files/playerprefs.txt"
#define PREFS_TMP DATA_PATH "/files/playerprefs.tmp"

typedef struct {
  char type;
  char *key;
  char *val; /* as text; ints and floats too */
} pref_t;

static pref_t *prefs;
static int num_prefs, cap_prefs;
static int dirty;
static uint64_t dirty_since;
static SceKernelLwMutexWork lock;
static int lock_ready;

static void lk(void) {
  if (!lock_ready) {
    sceKernelCreateLwMutex(&lock, "prefs", SCE_KERNEL_MUTEX_ATTR_RECURSIVE, 0, NULL);
    lock_ready = 1;
  }
  sceKernelLockLwMutex(&lock, 1, NULL);
}
static void ulk(void) { sceKernelUnlockLwMutex(&lock, 1); }

static int find(const char *key) {
  for (int i = 0; i < num_prefs; i++)
    if (!strcmp(prefs[i].key, key))
      return i;
  return -1;
}

static void set(char type, const char *key, const char *val) {
  if (!key)
    return;
  lk();
  int i = find(key);
  if (i < 0) {
    if (num_prefs == cap_prefs) {
      cap_prefs = cap_prefs ? cap_prefs * 2 : 64;
      prefs = realloc(prefs, cap_prefs * sizeof(pref_t));
    }
    i = num_prefs++;
    prefs[i].key = strdup(key);
    prefs[i].val = NULL;
  }
  if (prefs[i].type != type || !prefs[i].val || strcmp(prefs[i].val, val)) {
    prefs[i].type = type;
    free(prefs[i].val);
    prefs[i].val = strdup(val);
    if (!dirty)
      dirty_since = sceKernelGetProcessTimeWide();
    dirty = 1;
  }
  ulk();
}

/* ---- the file ---- */

static void put_escaped(FILE *f, const char *s) {
  for (; *s; s++) {
    if (*s == '\\') fputs("\\\\", f);
    else if (*s == '\t') fputs("\\t", f);
    else if (*s == '\n') fputs("\\n", f);
    else if (*s == '\r') fputs("\\r", f);
    else fputc(*s, f);
  }
}

static void unescape(char *s) {
  char *o = s;
  for (; *s; s++) {
    if (*s == '\\' && s[1]) {
      s++;
      *o++ = *s == 't' ? '\t' : *s == 'n' ? '\n' : *s == 'r' ? '\r' : *s;
    } else {
      *o++ = *s;
    }
  }
  *o = 0;
}

void prefs_load(void) {
  sceIoMkdir(DATA_PATH "/files", 0777);
  FILE *f = fopen(PREFS_FILE, "rb");
  if (!f) {
    so_log("[prefs] no saved data yet");
    return;
  }
  static char line[16384];
  int n = 0;
  while (fgets(line, sizeof(line), f)) {
    size_t l = strlen(line);
    while (l && (line[l - 1] == '\n' || line[l - 1] == '\r'))
      line[--l] = 0;
    char *t1 = strchr(line, '\t');
    if (!t1 || t1 != line + 1)
      continue;
    char *t2 = strchr(t1 + 1, '\t');
    if (!t2)
      continue;
    *t1 = *t2 = 0;
    char *key = t1 + 1, *val = t2 + 1;
    unescape(key);
    unescape(val);
    set(line[0], key, val);
    n++;
  }
  fclose(f);
  dirty = 0;
  so_log("[prefs] loaded %d values", n);
}

void prefs_save(void) {
  lk();
  if (!dirty) {
    ulk();
    return;
  }
  FILE *f = fopen(PREFS_TMP, "wb");
  int ok = f != NULL;
  for (int i = 0; ok && i < num_prefs; i++) {
    fputc(prefs[i].type, f);
    fputc('\t', f);
    put_escaped(f, prefs[i].key);
    fputc('\t', f);
    put_escaped(f, prefs[i].val);
    fputc('\n', f);
  }
  if (f && fclose(f) != 0)
    ok = 0;
  if (ok) {
    sceIoRemove(PREFS_FILE);
    ok = sceIoRename(PREFS_TMP, PREFS_FILE) >= 0;
  }
  if (ok)
    dirty = 0;
  so_log("[prefs] saved %d values: %s", num_prefs, ok ? "ok" : "FAILED");
  ulk();
}

void prefs_save_if_due(void) {
  if (dirty && sceKernelGetProcessTimeWide() - dirty_since > 3 * 1000000)
    prefs_save();
}

/* ---- PlayerPrefs ---- */

int prefs_get_int(const char *key, int def) {
  if (!key)
    return def;
  lk();
  int i = find(key), v = def;
  if (i >= 0 && prefs[i].type == 'i')
    v = (int)strtol(prefs[i].val, NULL, 10);
  ulk();
  return v;
}

float prefs_get_float(const char *key, float def) {
  if (!key)
    return def;
  lk();
  int i = find(key);
  float v = def;
  if (i >= 0 && prefs[i].type == 'f')
    v = strtof(prefs[i].val, NULL);
  ulk();
  return v;
}

const char *prefs_get_string(const char *key) {
  if (!key)
    return NULL;
  lk();
  int i = find(key);
  const char *v = (i >= 0 && prefs[i].type == 's') ? prefs[i].val : NULL;
  ulk();
  return v;
}

int prefs_has(const char *key) {
  if (!key)
    return 0;
  lk();
  int r = find(key) >= 0;
  ulk();
  return r;
}

void prefs_set_int(const char *key, int v) {
  char b[16];
  snprintf(b, sizeof(b), "%d", v);
  set('i', key, b);
  trophies_pref(key, v);
}

void prefs_each_int(void (*fn)(const char *key, int value)) {
  lk();
  for (int i = 0; i < num_prefs; i++)
    if (prefs[i].type == 'i')
      fn(prefs[i].key, atoi(prefs[i].val));
  ulk();
}

void prefs_set_float(const char *key, float v) {
  char b[32];
  snprintf(b, sizeof(b), "%.9g", (double)v);
  set('f', key, b);
}

void prefs_set_string(const char *key, const char *v) { set('s', key, v ? v : ""); }

void prefs_delete(const char *key) {
  if (!key)
    return;
  lk();
  int i = find(key);
  if (i >= 0) {
    free(prefs[i].key);
    free(prefs[i].val);
    prefs[i] = prefs[--num_prefs];
    if (!dirty)
      dirty_since = sceKernelGetProcessTimeWide();
    dirty = 1;
  }
  ulk();
}

void prefs_delete_all(void) {
  lk();
  for (int i = 0; i < num_prefs; i++) {
    free(prefs[i].key);
    free(prefs[i].val);
  }
  num_prefs = 0;
  dirty = 1;
  dirty_since = sceKernelGetProcessTimeWide();
  ulk();
}
