#ifndef APKZIP_H
#define APKZIP_H

#include <stdint.h>

/* The APK as the game is shown it (apkzip.c): the same zip, with chosen
 * compressed files shown stored (as they are once unzipped). */

enum { SEG_RAW, SEG_BYTES, SEG_ENTRY };

typedef struct {
  uint32_t vstart, vlen; /* where it is in the file the game sees */
  uint32_t kind;         /* SEG_RAW: real APK bytes from src; SEG_BYTES: z->bytes + src; SEG_ENTRY: entry src, unzipped */
  uint32_t src;
} apkzip_seg;

typedef struct {
  char *name;
  uint32_t lho, data_off, csize, usize, crc; /* in the real APK (data_off: 0 until apkzip_data_off) */
} apkzip_entry;

typedef struct {
  apkzip_seg *segs;
  int n_segs;
  apkzip_entry *entries; /* only the ones shown stored */
  int n_entries;
  uint8_t *bytes; /* the rewritten headers, central directory and its end */
  uint32_t n_bytes;
  uint32_t size; /* of the file the game sees */
} apkzip;

typedef int (*apkzip_read)(void *ctx, uint32_t off, void *buf, uint32_t n); /* 0: read */
typedef int (*apkzip_want)(const char *name, uint32_t usize);              /* 1: show it stored */

/* 0, or negative: not a zip this understands (then show the APK as it is) */
int apkzip_build(apkzip *z, uint32_t real_size, apkzip_read read, void *ctx, apkzip_want want);
/* where entry i's compressed data starts in the real APK (reads its local header once); 0: unreadable */
uint32_t apkzip_data_off(apkzip *z, int i, apkzip_read read, void *ctx);
/* the segment holding byte pos of the file the game sees (-1: past the end) */
int apkzip_find(const apkzip *z, uint32_t pos);

#endif
