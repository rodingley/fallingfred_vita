/* apk.c -- reads single files out of the game's APK (a zip file).
 *
 * The loader needs Unity's two libraries (assets/libs/armeabi-v7a/libmono.so
 * and libunity.so).  So the user only has to copy the APK, they are unpacked
 * from it once into ux0:data/fallingfred/lib.  Unity reads everything else
 * from the APK itself.
 */

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "apk.h"
#include "so_platform.h"
#include "zlib/zlib.h"

static uint32_t rd16(const uint8_t *p) { return p[0] | (p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

static int read_at(SceUID fd, uint32_t off, void *buf, uint32_t n) {
  if (sceIoLseek(fd, off, SCE_SEEK_SET) != (SceOff)off)
    return -1;
  return sceIoRead(fd, buf, n) == (int)n ? 0 : -1;
}

/* finds an entry: its data offset, sizes and method (0 stored, 8 deflate) */
static int find_entry(SceUID fd, const char *name, uint32_t *data_off, uint32_t *csize, uint32_t *usize,
                      int *method) {
  SceOff len = sceIoLseek(fd, 0, SCE_SEEK_END);
  if (len < 22)
    return -1;
  /* the end-of-central-directory record is in the last 64 KB */
  uint32_t tail = len > 65557 ? 65557 : (uint32_t)len;
  uint8_t *t = malloc(tail);
  if (!t || read_at(fd, (uint32_t)(len - tail), t, tail) < 0) {
    free(t);
    return -1;
  }
  int eocd = -1;
  for (int i = (int)tail - 22; i >= 0; i--)
    if (rd32(t + i) == 0x06054b50) {
      eocd = i;
      break;
    }
  if (eocd < 0) {
    free(t);
    return -1;
  }
  uint32_t cd_size = rd32(t + eocd + 12), cd_off = rd32(t + eocd + 16);
  free(t);

  uint8_t *cd = malloc(cd_size);
  if (!cd || read_at(fd, cd_off, cd, cd_size) < 0) {
    free(cd);
    return -1;
  }
  size_t nl = strlen(name);
  int found = -1;
  for (uint32_t p = 0; p + 46 <= cd_size;) {
    if (rd32(cd + p) != 0x02014b50)
      break;
    uint32_t fn = rd16(cd + p + 28), ex = rd16(cd + p + 30), cm = rd16(cd + p + 32);
    if (fn == nl && !memcmp(cd + p + 46, name, nl)) {
      *method = (int)rd16(cd + p + 10);
      *csize = rd32(cd + p + 20);
      *usize = rd32(cd + p + 24);
      uint32_t lho = rd32(cd + p + 42);
      uint8_t lh[30];
      if (read_at(fd, lho, lh, 30) == 0 && rd32(lh) == 0x04034b50) {
        *data_off = lho + 30 + rd16(lh + 26) + rd16(lh + 28);
        found = 0;
      }
      break;
    }
    p += 46 + fn + ex + cm;
  }
  free(cd);
  return found;
}

int apk_extract(const char *apk, const char *entry, const char *out_path) {
  SceUID fd = sceIoOpen(apk, SCE_O_RDONLY, 0);
  if (fd < 0)
    return fd;
  uint32_t off = 0, csize = 0, usize = 0;
  int method = -1;
  if (find_entry(fd, entry, &off, &csize, &usize, &method) < 0) {
    sceIoClose(fd);
    so_log("[apk] %s is not in the APK", entry);
    return -2;
  }

  /* already unpacked (same size)? */
  SceIoStat st;
  if (sceIoGetstat(out_path, &st) >= 0 && st.st_size == (SceOff)usize) {
    sceIoClose(fd);
    return 0;
  }

  uint8_t *in = malloc(csize ? csize : 1), *out = malloc(usize ? usize : 1);
  int res = -3;
  if (in && out && read_at(fd, off, in, csize) == 0) {
    if (method == 0 && csize == usize) {
      memcpy(out, in, usize);
      res = 0;
    } else if (method == 8) {
      z_stream z;
      memset(&z, 0, sizeof(z));
      z.next_in = in;
      z.avail_in = csize;
      z.next_out = out;
      z.avail_out = usize;
      if (inflateInit2(&z, -MAX_WBITS) == Z_OK) {
        int r = inflate(&z, Z_FINISH);
        if (r == Z_STREAM_END && z.total_out == usize)
          res = 0;
        inflateEnd(&z);
      }
    }
  }
  sceIoClose(fd);
  if (res == 0) {
    SceUID o = sceIoOpen(out_path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    if (o < 0 || sceIoWrite(o, out, usize) != (int)usize)
      res = -4;
    if (o >= 0)
      sceIoClose(o);
    if (res != 0)
      sceIoRemove(out_path);
  }
  free(in);
  free(out);
  so_log("[apk] unpacked %s (%u bytes): %s", entry, (unsigned)usize, res == 0 ? "ok" : "FAILED");
  return res;
}
