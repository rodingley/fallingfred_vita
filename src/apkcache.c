/* apkcache.c -- the game's APK, read through one shared cache.
 *
 * Unity opens the APK again for each thing it loads (373 times for a run's
 * screen) and reads small pieces from all over it. Through stdio each of
 * those openings read 64 KB of its own from the memory card (a run's screen
 * read 16.7 MB from the card for the 8.3 MB it used), and every menu read the
 * same 3 MB again (the card gives about 10 MB a second) each time it came
 * back. Here every opening of the APK shares one file and one cache of 64 KB
 * blocks, the least recently used going first, kept only while the C heap has
 * plenty to spare (as the HD pictures are, hd.c).
 *
 * And the game is shown the APK with its data files stored, not compressed
 * (apkzip.c): Unity unzipped them again on every screen it loaded (a third of
 * a second for the main menu, more for others). Each is unzipped here once,
 * when first read, and kept while there's room, so coming back to a screen
 * doesn't unzip anything.
 */
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include "apkcache.h"
#include "apkzip.h"
#include "zlib/zlib.h"
#include "so_platform.h"

#define BLOCK (64 * 1024)
#define CACHE_MAX (16u << 20)  /* the APK's own bytes (what isn't shown unzipped) */
#define UNZIP_MAX (48u << 20)  /* the data files, unzipped */
#define UNZIP_LIMIT (12u << 20) /* bigger files stay as they are (the start-up's 18 MB one) */
#define HEAP_SPARE (64u << 20)
#define MAX_OPEN 64
extern int _newlib_heap_size_user;

static int apk_fd = -2; /* -2: not opened yet, -1: couldn't be */
static char apk_name[256];
static uint32_t apk_size, n_blocks, kept_bytes, tick;
static apkzip view;        /* the APK as the game is shown it */
static int has_view;
static uint32_t view_size; /* its size (apk_size without it) */
static uint8_t **unzipped; /* per file shown stored: its bytes, or NULL */
static uint32_t *unzipped_use, unzipped_bytes;
static uint8_t **blocks;
static uint32_t *block_use;
static SceKernelLwMutexWork lock;
static FILE *open_files[MAX_OPEN]; /* for fileno */

typedef struct {
  uint32_t pos;
  FILE *f;
} handle;

static uint32_t heap_spare(void) {
  struct mallinfo mi = mallinfo();
  uint32_t used = (uint32_t)mi.uordblks, total = (uint32_t)_newlib_heap_size_user;
  return used < total ? total - used : 0;
}

static int read_real(void *ctx, uint32_t off, void *buf, uint32_t n) {
  (void)ctx;
  return pread(apk_fd, buf, n, (off_t)off) == (ssize_t)n ? 0 : -1;
}

/* the game's data files, compressed, up to UNZIP_LIMIT */
static int show_unzipped(const char *name, uint32_t usize) {
  return !strncmp(name, "assets/bin/Data/", 16) && usize <= UNZIP_LIMIT;
}

static int setup(const char *vita_path) {
  if (apk_fd != -2)
    return apk_fd >= 0 && !strcmp(vita_path, apk_name);
  apk_fd = -1;
  struct stat st;
  int fd = open(vita_path, O_RDONLY);
  if (fd < 0 || fstat(fd, &st) < 0 || st.st_size <= 0) {
    so_log("[apk] %s couldn't be opened for the shared cache: stdio as before", vita_path);
    if (fd >= 0)
      close(fd);
    return 0;
  }
  apk_size = (uint32_t)st.st_size;
  n_blocks = (apk_size + BLOCK - 1) / BLOCK;
  blocks = calloc(n_blocks, sizeof(*blocks));
  block_use = calloc(n_blocks, sizeof(*block_use));
  if (!blocks || !block_use) {
    free(blocks);
    free(block_use);
    close(fd);
    return 0;
  }
  sceKernelCreateLwMutex(&lock, "apk", 0, 0, NULL);
  snprintf(apk_name, sizeof(apk_name), "%s", vita_path);
  apk_fd = fd;
  view_size = apk_size;
  if (apkzip_build(&view, apk_size, read_real, NULL, show_unzipped) == 0 &&
      (unzipped = calloc(view.n_entries, sizeof(*unzipped))) &&
      (unzipped_use = calloc(view.n_entries, sizeof(*unzipped_use)))) {
    has_view = 1;
    view_size = view.size;
  }
  so_log("[apk] %s: %u KB, read through a shared cache (up to %u MB); %d data files shown unzipped (%u KB as the game "
         "sees it)",
         vita_path, (unsigned)(apk_size >> 10), (unsigned)(CACHE_MAX >> 20), has_view ? view.n_entries : 0,
         (unsigned)(view_size >> 10));
  return 1;
}

/* frees the least recently used block, but never block "but" */
static int drop_oldest(uint32_t but) {
  int64_t old = -1;
  for (uint32_t i = 0; i < n_blocks; i++)
    if (blocks[i] && i != but && (old < 0 || block_use[i] < block_use[old]))
      old = i;
  if (old < 0)
    return 0;
  free(blocks[old]);
  blocks[old] = NULL;
  kept_bytes -= BLOCK;
  return 1;
}

/* n bytes of block b from off, into dst; returns n, or -1 */
static int from_block(uint32_t b, uint8_t *dst, uint32_t off, uint32_t n) {
  uint8_t *p = blocks[b];
  int own = 0;
  if (!p) {
    uint32_t len = apk_size - b * BLOCK < BLOCK ? apk_size - b * BLOCK : BLOCK;
    p = memalign(64, BLOCK);
    if (!p || pread(apk_fd, p, len, (off_t)b * BLOCK) != (ssize_t)len) {
      free(p);
      return -1;
    }
    while ((kept_bytes + BLOCK > CACHE_MAX || heap_spare() < HEAP_SPARE) && drop_oldest(b))
      ;
    if (kept_bytes + BLOCK <= CACHE_MAX && heap_spare() >= HEAP_SPARE) {
      blocks[b] = p;
      kept_bytes += BLOCK;
    } else {
      own = 1;
    }
  }
  block_use[b] = ++tick;
  memcpy(dst, p + off, n);
  if (own)
    free(p);
  return (int)n;
}

/* n of the APK's own bytes from off (through the blocks) */
static int from_real(uint32_t off, uint8_t *dst, uint32_t n) {
  uint32_t done = 0;
  while (done < n) {
    uint32_t b = (off + done) / BLOCK, o = (off + done) % BLOCK, take = BLOCK - o;
    if (take > n - done)
      take = n - done;
    if (from_block(b, dst + done, o, take) != (int)take)
      return -1;
    done += take;
  }
  return 0;
}

/* frees the least recently used unzipped file, but never file "but" */
static int drop_oldest_unzipped(int but) {
  int old = -1;
  for (int i = 0; i < view.n_entries; i++)
    if (unzipped[i] && i != but && (old < 0 || unzipped_use[i] < unzipped_use[old]))
      old = i;
  if (old < 0)
    return 0;
  free(unzipped[old]);
  unzipped[old] = NULL;
  unzipped_bytes -= view.entries[old].usize;
  return 1;
}

/* file i, unzipped: kept from before, or unzipped now (in one go, from the
 * APK's own bytes) */
static uint8_t *unzipped_file(int i) {
  apkzip_entry *e = &view.entries[i];
  if (unzipped[i]) {
    unzipped_use[i] = ++tick;
    return unzipped[i];
  }
  while ((unzipped_bytes + e->usize > UNZIP_MAX || heap_spare() < HEAP_SPARE + e->usize) && drop_oldest_unzipped(i))
    ;
  uint64_t t = sceKernelGetProcessTimeWide();
  uint32_t data_off = apkzip_data_off(&view, i, read_real, NULL);
  uint8_t *in = malloc(e->csize), *out = malloc(e->usize);
  int ok = data_off && in && out && pread(apk_fd, in, e->csize, (off_t)data_off) == (ssize_t)e->csize;
  if (ok) {
    z_stream z;
    memset(&z, 0, sizeof(z));
    ok = inflateInit2(&z, -MAX_WBITS) == Z_OK;
    if (ok) {
      z.next_in = in;
      z.avail_in = e->csize;
      z.next_out = out;
      z.avail_out = e->usize;
      ok = inflate(&z, Z_FINISH) == Z_STREAM_END && z.total_out == e->usize;
      inflateEnd(&z);
    }
  }
  free(in);
  if (!ok) {
    free(out);
    so_log("[apk] %s couldn't be unzipped", e->name);
    return NULL;
  }
  static int logged;
  if (logged++ < 60)
    so_log("[apk] unzipped %s once: %u KB in %.1f ms (%u KB kept)", e->name, (unsigned)(e->usize >> 10),
           (sceKernelGetProcessTimeWide() - t) / 1000.0, (unsigned)((unzipped_bytes + e->usize) >> 10));
  unzipped[i] = out;
  unzipped_use[i] = ++tick;
  unzipped_bytes += e->usize;
  return out;
}

/* n bytes of the APK as the game sees it, from pos */
static int from_view(uint32_t pos, uint8_t *dst, uint32_t n) {
  if (!has_view)
    return from_real(pos, dst, n);
  uint32_t done = 0;
  while (done < n) {
    int k = apkzip_find(&view, pos + done);
    if (k < 0)
      return -1;
    const apkzip_seg *s = &view.segs[k];
    uint32_t in = pos + done - s->vstart, take = s->vlen - in;
    if (take > n - done)
      take = n - done;
    if (s->kind == SEG_RAW) {
      if (from_real(s->src + in, dst + done, take))
        return -1;
    } else if (s->kind == SEG_BYTES) {
      memcpy(dst + done, view.bytes + s->src + in, take);
    } else {
      uint8_t *p = unzipped_file((int)s->src);
      if (!p)
        return -1;
      memcpy(dst + done, p + in, take);
    }
    done += take;
  }
  return 0;
}

static int apk_read(void *c, char *buf, int n) {
  handle *h = c;
  if (n <= 0 || h->pos >= view_size)
    return 0;
  uint32_t take = (uint32_t)n < view_size - h->pos ? (uint32_t)n : view_size - h->pos;
  sceKernelLockLwMutex(&lock, 1, NULL);
  int bad = from_view(h->pos, (uint8_t *)buf, take);
  sceKernelUnlockLwMutex(&lock, 1);
  if (bad) {
    errno = EIO;
    return -1;
  }
  h->pos += take;
  return (int)take;
}

static int apk_write(void *c, const char *buf, int n) {
  (void)c, (void)buf, (void)n;
  errno = EBADF;
  return -1;
}

static fpos_t apk_seek(void *c, fpos_t off, int whence) {
  handle *h = c;
  int64_t p = whence == SEEK_SET ? off : whence == SEEK_CUR ? (int64_t)h->pos + off
                                     : whence == SEEK_END   ? (int64_t)view_size + off
                                                            : -1;
  if (p < 0 || p > 0xffffffffLL) {
    errno = EINVAL;
    return -1;
  }
  h->pos = (uint32_t)p;
  return p;
}

static int apk_close(void *c) {
  handle *h = c;
  sceKernelLockLwMutex(&lock, 1, NULL);
  for (int i = 0; i < MAX_OPEN; i++)
    if (open_files[i] == h->f)
      open_files[i] = NULL;
  sceKernelUnlockLwMutex(&lock, 1);
  free(h);
  return 0;
}

FILE *apk_fopen(const char *vita_path, const char *mode) {
  size_t len = strlen(vita_path);
  if (len < 4 || strcmp(vita_path + len - 4, ".apk") || !mode || mode[0] != 'r' || strchr(mode, '+') ||
      !setup(vita_path))
    return NULL;
  handle *h = calloc(1, sizeof(*h));
  FILE *f = h ? funopen(h, apk_read, apk_write, apk_seek, apk_close) : NULL;
  if (!f) {
    free(h);
    return NULL;
  }
  h->f = f;
  /* no buffer of its own: a read goes straight to the cache */
  setvbuf(f, NULL, _IONBF, 0);
  sceKernelLockLwMutex(&lock, 1, NULL);
  for (int i = 0; i < MAX_OPEN; i++)
    if (!open_files[i]) {
      open_files[i] = f;
      break;
    }
  sceKernelUnlockLwMutex(&lock, 1);
  return f;
}

int apk_fileno(FILE *f) {
  if (apk_fd < 0 || !f || has_view) /* the real file's bytes aren't the ones the game is shown */
    return -1;
  int found = 0;
  sceKernelLockLwMutex(&lock, 1, NULL);
  for (int i = 0; i < MAX_OPEN && !found; i++)
    found = open_files[i] == f;
  sceKernelUnlockLwMutex(&lock, 1);
  return found ? apk_fd : -1;
}
