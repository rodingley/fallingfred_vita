/* hd.c -- HD textures: the game's own textures, upscaled 2x.
 *
 * private/tools/make_hd.py upscales the textures and packs them, compressed for the
 * Vita's GPU (DXT1/DXT5, with their mipmaps), into hd.pak. A pack in the
 * game's data folder (ux0:data/fallingfred/hd.pak) is used first, else one
 * inside the app (own-Vita builds carry it). As the game
 * uploads a texture, the bytes it hands over are fingerprinted; when the pack
 * has that texture, the HD one goes to the GPU instead, and the game's own
 * mipmap uploads for it are skipped. Any texture not in the pack, or a build
 * without hd.pak, is left exactly as the game made it.
 */
#include <malloc.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <psp2/gxm.h>
#include <psp2/io/fcntl.h>
#include <vitaGL.h>

#include "config.h"
#include "hd.h"
#include "so_platform.h"
#include "zlib/zlib.h"

/* where a texture pack can be: the data folder first (a player can add or
 * remove one there), then inside the app */
static const char *const pak_paths[] = { DATA_PATH "/hd.pak", "app0:hd.pak" };
static const char *pak_path = "hd.pak";

/* vitaGL's own swizzlers (its texture_swizzler.c), in blocks of 8 and 16
 * bytes; weak, so a vitaGL without them builds and uploads the usual way */
void SwizzleTexData64Bpp(uint8_t *dst, uint8_t *src, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                         uint32_t stride, uint32_t tileSize) __attribute__((weak));
void SwizzleTexData128Bpp(uint8_t *dst, uint8_t *src, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                          uint32_t stride, uint32_t tileSize) __attribute__((weak));
#define MAX_ID 65536 /* vitaGL's texture names are small numbers */

typedef struct {
  uint64_t fp;
  uint32_t format, w, h, levels, offset, size;
} entry; /* as in the file: 32 bytes */

static entry *entries;
static int count;
static FILE *pak;
static SceUID pak_fd = -1; /* the same file, read in one go: through stdio it was read 1 KB at a time (slow loads) */
/* the sizes of the game's textures the pack has (half the HD sizes): any
 * other texture isn't fingerprinted at all (a 1024 x 1024 one took 20 ms) */
static uint32_t sizes_in[64][2];
static int n_sizes;
static uint8_t replaced[MAX_ID / 8]; /* textures that are HD now */

/* The HD pictures read this session stay in memory, the least recently used
 * going first: a menu's come back every time the menu does, and each read
 * from the memory card took 20 to 30 ms (the main menu's 13 took a third of a
 * second). Only while the C heap has plenty to spare, so the game never runs
 * short because of them. */
#define CACHE_MAX (24u << 20)
#define HEAP_SPARE (64u << 20)
extern int _newlib_heap_size_user;
static uint8_t **kept;     /* per entry: its bytes, or NULL */
static uint32_t *kept_use; /* per entry: when it was last used */
static uint32_t kept_bytes, kept_tick;

static uint32_t heap_spare(void) {
  struct mallinfo mi = mallinfo();
  uint32_t used = (uint32_t)mi.uordblks, total = (uint32_t)_newlib_heap_size_user;
  return used < total ? total - used : 0;
}

/* frees the least recently used, but never the entry "but" (in use now) */
static int drop_oldest(int but) {
  int old = -1;
  for (int i = 0; i < count; i++)
    if (kept[i] && i != but && (old < 0 || kept_use[i] < kept_use[old]))
      old = i;
  if (old < 0)
    return 0;
  free(kept[old]);
  kept[old] = NULL;
  kept_bytes -= entries[old].size;
  return 1;
}

/* the entry's bytes: from memory, or read from the card (and kept if there's room) */
static uint8_t *hd_bytes(int i, int *own) {
  const entry *e = &entries[i];
  *own = 0;
  if (kept && kept[i]) {
    kept_use[i] = ++kept_tick;
    return kept[i];
  }
  /* aligned: the GPU copies DXT5 in 16-byte blocks straight from here, and
   * from a buffer on an 8-byte boundary it read every block half off (the
   * run's signs and faces came out as dotted noise) */
  uint8_t *buf = memalign(64, e->size);
  int got = !buf ? -1
            : pak_fd >= 0 ? sceIoPread(pak_fd, buf, e->size, e->offset)
            : (fseek(pak, e->offset, SEEK_SET) ? -1 : (int)fread(buf, 1, e->size, pak));
  if (got != (int)e->size) {
    free(buf);
    return NULL;
  }
  if (kept) {
    while ((kept_bytes + e->size > CACHE_MAX || heap_spare() < HEAP_SPARE) && drop_oldest(i))
      ;
    if (kept_bytes + e->size <= CACHE_MAX && heap_spare() >= HEAP_SPARE) {
      kept[i] = buf;
      kept_use[i] = ++kept_tick;
      kept_bytes += e->size;
      return buf;
    }
  }
  *own = 1;
  return buf;
}

/* all of the bytes: many of the game's pictures start with the same
 * see-through rows, and matching only a part of them swapped the characters */
uint64_t hd_fingerprint(const void *data, size_t n, int w, int h) {
  uLong c = crc32(0L, (const Bytef *)data, (uInt)n);
  uint32_t tail[3] = { (uint32_t)n, (uint32_t)w, (uint32_t)h };
  uLong d = crc32(c, (const Bytef *)tail, sizeof(tail));
  return (uint64_t)(uint32_t)c << 32 | (uint32_t)d;
}

static int by_fp(const void *a, const void *b) {
  uint64_t x = ((const entry *)a)->fp, y = ((const entry *)b)->fp;
  return x < y ? -1 : x > y;
}

void hd_init(void) {
  struct { char magic[4]; uint32_t version, count; } head;
  for (unsigned i = 0; !pak && i < sizeof(pak_paths) / sizeof(pak_paths[0]); i++)
    if ((pak = fopen(pak_paths[i], "rb")))
      pak_path = pak_paths[i];
  if (!pak) {
    so_log("[hd] no texture pack: the game's own textures");
    return;
  }
  if (fread(&head, sizeof(head), 1, pak) != 1 || memcmp(head.magic, "FFHD", 4) || head.version != 1 ||
      !(entries = malloc(head.count * sizeof(entry))) ||
      fread(entries, sizeof(entry), head.count, pak) != head.count) {
    so_log("[hd] %s isn't one this build reads: the game's own textures", pak_path);
    free(entries);
    entries = NULL;
    fclose(pak);
    pak = NULL;
    return;
  }
  count = (int)head.count;
  qsort(entries, count, sizeof(entry), by_fp);
  for (int i = 0; i < count; i++) {
    uint32_t w = entries[i].w / 2, h = entries[i].h / 2;
    int k = 0;
    while (k < n_sizes && (sizes_in[k][0] != w || sizes_in[k][1] != h))
      k++;
    if (k == n_sizes && n_sizes < 64) {
      sizes_in[n_sizes][0] = w;
      sizes_in[n_sizes][1] = h;
      n_sizes++;
    }
  }
  if (n_sizes == 64)
    n_sizes = 0; /* too many to list: fingerprint them all, as before */
  pak_fd = sceIoOpen(pak_path, SCE_O_RDONLY, 0);
  kept = calloc(count, sizeof(*kept));
  kept_use = calloc(count, sizeof(*kept_use));
  if (!kept || !kept_use) {
    free(kept);
    kept = NULL;
  }
  so_log("[hd] %d HD textures (%d sizes), C heap spare %u MB", count, n_sizes, (unsigned)(heap_spare() >> 20));
}

static int size_in_pack(uint32_t w, uint32_t h) {
  if (!n_sizes)
    return 1;
  for (int k = 0; k < n_sizes; k++)
    if (sizes_in[k][0] == w && sizes_in[k][1] == h)
      return 1;
  return 0;
}

static void mark(GLint id, int on) {
  if (id > 0 && id < MAX_ID) {
    if (on)
      replaced[id >> 3] |= 1 << (id & 7);
    else
      replaced[id >> 3] &= ~(1 << (id & 7));
  }
}

static int marked(GLint id) { return id > 0 && id < MAX_ID && (replaced[id >> 3] >> (id & 7) & 1); }

/* the game changing a texture that is HD now (glTexSubImage2D, mipmaps
 * made by the GPU): its own pixels would be written into the HD texture's
 * compressed blocks, as noise. Returns 1 to leave the HD texture as it is. */
int hd_keep(const char *what, GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h) {
  static int logged;
  if (!count || target != GL_TEXTURE_2D)
    return 0;
  GLint id = 0;
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &id);
  if (!marked(id))
    return 0;
  if (logged++ < 300)
    so_log("[hd] %s on HD texture %d (level %d, %d,%d %dx%d): the HD picture stays", what, id, level, x, y, w, h);
  return 1;
}

int hd_upload(GLenum target, GLint level, const void *data, size_t n, GLsizei w, GLsizei h) {
  static int logged;
  if (!count || target != GL_TEXTURE_2D)
    return 0;
  GLint id = 0;
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &id);
  if (level > 0)
    return marked(id); /* the HD texture came with its own mipmaps */
  if (marked(id) && logged++ < 1000)
    so_log("[hd] texture %d made again by the game (%dx%d, %s)", id, w, h, data ? "new picture" : "empty");
  mark(id, 0);
  if (!data || !n || !size_in_pack((uint32_t)w, (uint32_t)h))
    return 0;
  entry key = { .fp = hd_fingerprint(data, n, w, h) };
  const entry *e = bsearch(&key, entries, count, sizeof(entry), by_fp);
  if (!e)
    return 0;
  int i = (int)(e - entries), own, was_kept = kept && kept[i];
  uint8_t *buf = hd_bytes(i, &own);
  if (!buf) {
    so_log("[hd] %016llx couldn't be read from %s", (unsigned long long)e->fp, pak_path);
    return 0;
  }
  /* The levels are made empty first (no copying), then filled by the CPU
   * with vitaGL's own swizzling, the way it fills textures itself when it
   * can't use the GPU's copy. The GPU's copy (sceGxmTransferCopy, straight
   * from buf) left the see-through textures of a run as noise (their faces,
   * signs, blood and pause button), while the menus' came out right. */
  uint32_t block = e->format == GL_COMPRESSED_RGBA_S3TC_DXT5_EXT ? 16 : 8, lw = e->w, lh = e->h, total = 0;
  uint32_t sizes[16];
  uint32_t levels = e->levels < 16 ? e->levels : 16;
  for (uint32_t i = 0; i < levels; i++) {
    sizes[i] = (lw + 3) / 4 * ((lh + 3) / 4) * block;
    if (total + sizes[i] > e->size) {
      levels = i;
      break;
    }
    glCompressedTexImage2D(GL_TEXTURE_2D, i, e->format, lw, lh, 0, sizes[i], NULL);
    total += sizes[i];
    lw = lw > 1 ? lw / 2 : 1;
    lh = lh > 1 ? lh / 2 : 1;
  }
  uint8_t *base = vglGetTexDataPointer(GL_TEXTURE_2D);
  int cpu = base && SwizzleTexData64Bpp && SwizzleTexData128Bpp;
  lw = e->w;
  lh = e->h;
  for (uint32_t i = 0, off = 0; i < levels; i++) {
    uint32_t bw = (lw + 3) / 4, bh = (lh + 3) / 4, tile = bw < bh ? bw : bh;
    if (cpu && block == 16)
      SwizzleTexData128Bpp(base + off, buf + off, 0, 0, bw, bh, bw, tile);
    else if (cpu)
      SwizzleTexData64Bpp(base + off, buf + off, 0, 0, bw, bh, bw, tile);
    else { /* this vitaGL has no swizzler to call: its own upload */
      glCompressedTexImage2D(GL_TEXTURE_2D, i, e->format, lw, lh, 0, sizes[i], buf + off);
      sceGxmTransferFinish();
    }
    off += sizes[i];
    lw = lw > 1 ? lw / 2 : 1;
    lh = lh > 1 ? lh / 2 : 1;
  }
  if (own)
    free(buf);
  mark(id, 1);
  if (logged++ < 1000)
    so_log("[hd] %016llx %dx%d -> %ux%u (%u levels, texture %d, %s, %s; %u KB kept)", (unsigned long long)e->fp, w, h,
           (unsigned)e->w, (unsigned)e->h, (unsigned)levels, id, cpu ? "filled by the CPU" : "vitaGL's upload",
           was_kept ? "from memory" : "from the card", (unsigned)(kept_bytes >> 10));
  return 1;
}
