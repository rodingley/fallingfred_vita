/* apkzip.c -- the APK as the game is shown it.
 *
 * The game's data files sit compressed in the APK, and Unity unzipped them
 * again on every screen it loaded (a third of a second for the main menu,
 * more than half a second for others). Here the APK is shown as the same zip
 * with those files stored instead: their headers say "stored" with the
 * unzipped size, the central directory points at the new places, and
 * apkcache.c hands over their unzipped bytes, unzipped once and kept. All
 * other bytes are the APK's own. Pure C, no Vita calls, so it can be checked
 * on a computer against the real APK (every file the same). */
#include <stdlib.h>
#include <string.h>

#include "apkzip.h"

static uint32_t rd16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr16(uint8_t *p, uint32_t v) { p[0] = v, p[1] = v >> 8; }
static void wr32(uint8_t *p, uint32_t v) { p[0] = v, p[1] = v >> 8, p[2] = v >> 16, p[3] = v >> 24; }

typedef struct {
  uint32_t cd_pos, lho, next; /* its central directory record (in cd), local header, next local header */
  int shown;                  /* index in z->entries, or -1 */
} rec;

static int by_lho(const void *a, const void *b) {
  uint32_t x = ((const rec *)a)->lho, y = ((const rec *)b)->lho;
  return x < y ? -1 : x > y;
}

static int add_seg(apkzip *z, int *cap, uint32_t vstart, uint32_t vlen, uint32_t kind, uint32_t src) {
  if (!vlen)
    return 0;
  if (z->n_segs == *cap) {
    *cap = *cap ? *cap * 2 : 256;
    apkzip_seg *s = realloc(z->segs, *cap * sizeof(*s));
    if (!s)
      return -1;
    z->segs = s;
  }
  z->segs[z->n_segs++] = (apkzip_seg){ vstart, vlen, kind, src };
  return 0;
}

static int add_bytes(apkzip *z, uint32_t *cap, const void *p, uint32_t n) {
  if (z->n_bytes + n > *cap) {
    while (z->n_bytes + n > *cap)
      *cap = *cap ? *cap * 2 : 65536;
    uint8_t *b = realloc(z->bytes, *cap);
    if (!b)
      return -1;
    z->bytes = b;
  }
  memcpy(z->bytes + z->n_bytes, p, n);
  z->n_bytes += n;
  return 0;
}

int apkzip_build(apkzip *z, uint32_t real_size, apkzip_read read, void *ctx, apkzip_want want) {
  memset(z, 0, sizeof(*z));
  uint8_t *cd = NULL, *tail = NULL;
  rec *recs = NULL;
  int ret = -1;
  /* the end of central directory record, in the last 64 KB */
  uint32_t tail_n = real_size < 65557 ? real_size : 65557, tail_at = real_size - tail_n;
  if (!(tail = malloc(tail_n)) || read(ctx, tail_at, tail, tail_n))
    goto out;
  int eocd = -1;
  for (int i = (int)tail_n - 22; i >= 0; i--)
    if (rd32(tail + i) == 0x06054b50 && i + 22 + rd16(tail + i + 20) == (int)tail_n) {
      eocd = i;
      break;
    }
  if (eocd < 0)
    goto out;
  uint32_t n_cd = rd16(tail + eocd + 10), cd_size = rd32(tail + eocd + 12), cd_off = rd32(tail + eocd + 16);
  if (rd16(tail + eocd + 8) != n_cd || cd_off + cd_size > tail_at + eocd || !n_cd)
    goto out;
  if (!(cd = malloc(cd_size)) || read(ctx, cd_off, cd, cd_size) || !(recs = calloc(n_cd, sizeof(*recs))))
    goto out;
  /* each file: its record and local header */
  uint32_t pos = 0, shown_cap = 0;
  for (uint32_t i = 0; i < n_cd; i++) {
    if (pos + 46 > cd_size || rd32(cd + pos) != 0x02014b50)
      goto out;
    uint32_t nlen = rd16(cd + pos + 28), elen = rd16(cd + pos + 30), clen = rd16(cd + pos + 32);
    if (pos + 46 + nlen + elen + clen > cd_size)
      goto out;
    recs[i].cd_pos = pos;
    recs[i].lho = rd32(cd + pos + 42);
    recs[i].shown = -1;
    uint32_t method = rd16(cd + pos + 10), flags = rd16(cd + pos + 8), csize = rd32(cd + pos + 20),
             usize = rd32(cd + pos + 24);
    char name[512];
    uint32_t nn = nlen < sizeof(name) - 1 ? nlen : sizeof(name) - 1;
    memcpy(name, cd + pos + 46, nn);
    name[nn] = 0;
    if (method == 8 && !(flags & 1) && usize && want(name, usize)) {
      if (z->n_entries == (int)shown_cap) {
        shown_cap = shown_cap ? shown_cap * 2 : 64;
        apkzip_entry *e = realloc(z->entries, shown_cap * sizeof(*e));
        if (!e)
          goto out;
        z->entries = e;
      }
      apkzip_entry *e = &z->entries[z->n_entries];
      e->name = strdup(name);
      e->lho = recs[i].lho;
      e->data_off = 0; /* known once its local header is read (apkzip_data_off) */
      e->csize = csize;
      e->usize = usize;
      e->crc = rd32(cd + pos + 16);
      recs[i].shown = z->n_entries++;
    }
    pos += 46 + nlen + elen + clen;
  }
  /* the files in the order they sit in the APK */
  qsort(recs, n_cd, sizeof(*recs), by_lho);
  for (uint32_t i = 0; i < n_cd; i++)
    recs[i].next = i + 1 < n_cd ? recs[i + 1].lho : cd_off;
  uint32_t *vlho = calloc(n_cd, sizeof(*vlho)); /* by position in cd */
  if (!vlho)
    goto out;
  int seg_cap = 0;
  uint32_t bytes_cap = 0, v = 0;
  if (recs[0].lho > 0 && add_seg(z, &seg_cap, 0, recs[0].lho, SEG_RAW, 0)) /* anything before the first file */
    goto out_v;
  v = recs[0].lho;
  for (uint32_t i = 0; i < n_cd; i++) {
    rec *r = &recs[i];
    if (r->shown < 0) { /* as it is: its header, data and whatever follows up to the next */
      if (add_seg(z, &seg_cap, v, r->next - r->lho, SEG_RAW, r->lho))
        goto out_v;
      vlho[i] = v;
      v += r->next - r->lho;
      continue;
    }
    apkzip_entry *e = &z->entries[r->shown];
    /* its local header, made from its central directory record (the APK's
     * own isn't read: one small read each would slow the start; for these
     * compressed files the two say the same, extra field included) */
    const uint8_t *c = cd + r->cd_pos;
    uint32_t nlen = rd16(c + 28), elen = rd16(c + 30), hlen = 30 + nlen + elen;
    uint8_t *h = malloc(hlen);
    if (!h)
      goto out_v;
    wr32(h, 0x04034b50);
    wr16(h + 4, rd16(c + 6));       /* version needed */
    wr16(h + 6, rd16(c + 8) & ~8u); /* flags, without a data descriptor after it */
    wr16(h + 8, 0);                 /* stored */
    wr16(h + 10, rd16(c + 12));     /* time */
    wr16(h + 12, rd16(c + 14));     /* date */
    wr32(h + 14, e->crc);
    wr32(h + 18, e->usize);
    wr32(h + 22, e->usize);
    wr16(h + 26, nlen);
    wr16(h + 28, elen);
    memcpy(h + 30, c + 46, nlen + elen);
    uint32_t at = z->n_bytes;
    int bad = add_bytes(z, &bytes_cap, h, hlen);
    free(h);
    if (bad || add_seg(z, &seg_cap, v, hlen, SEG_BYTES, at) || add_seg(z, &seg_cap, v + hlen, e->usize, SEG_ENTRY, r->shown))
      goto out_v;
    vlho[i] = v;
    v += hlen + e->usize;
  }
  /* the central directory, pointing at the new places */
  uint32_t vcd = v, cd_at = z->n_bytes;
  /* records sorted back by cd_pos */
  for (uint32_t i = 1; i < n_cd; i++)
    for (uint32_t j = i; j > 0 && recs[j - 1].cd_pos > recs[j].cd_pos; j--) {
      rec t = recs[j];
      recs[j] = recs[j - 1];
      recs[j - 1] = t;
      uint32_t tv = vlho[j];
      vlho[j] = vlho[j - 1];
      vlho[j - 1] = tv;
    }
  for (uint32_t i = 0; i < n_cd; i++) {
    uint8_t *c = cd + recs[i].cd_pos;
    uint32_t len = 46 + rd16(c + 28) + rd16(c + 30) + rd16(c + 32);
    uint32_t at = z->n_bytes;
    if (add_bytes(z, &bytes_cap, c, len))
      goto out_v;
    uint8_t *w = z->bytes + at;
    if (recs[i].shown >= 0) {
      apkzip_entry *e = &z->entries[recs[i].shown];
      wr16(w + 8, rd16(w + 8) & ~8u);
      wr16(w + 10, 0);
      wr32(w + 20, e->usize);
      wr32(w + 24, e->usize);
    }
    wr32(w + 42, vlho[i]);
  }
  uint32_t vcd_size = z->n_bytes - cd_at;
  uint32_t eocd_at = z->n_bytes;
  if (add_bytes(z, &bytes_cap, tail + eocd, tail_n - eocd))
    goto out_v;
  wr32(z->bytes + eocd_at + 12, vcd_size);
  wr32(z->bytes + eocd_at + 16, vcd);
  if (add_seg(z, &seg_cap, vcd, z->n_bytes - cd_at, SEG_BYTES, cd_at))
    goto out_v;
  z->size = vcd + (z->n_bytes - cd_at);
  ret = 0;
out_v:
  free(vlho);
out:
  free(tail);
  free(cd);
  free(recs);
  if (ret) {
    for (int i = 0; i < z->n_entries; i++)
      free(z->entries[i].name);
    free(z->entries);
    free(z->segs);
    free(z->bytes);
    memset(z, 0, sizeof(*z));
  }
  return ret;
}

uint32_t apkzip_data_off(apkzip *z, int i, apkzip_read read, void *ctx) {
  apkzip_entry *e = &z->entries[i];
  uint8_t lh[30];
  if (!e->data_off && !read(ctx, e->lho, lh, 30) && rd32(lh) == 0x04034b50)
    e->data_off = e->lho + 30 + rd16(lh + 26) + rd16(lh + 28);
  return e->data_off;
}

int apkzip_find(const apkzip *z, uint32_t pos) {
  int lo = 0, hi = z->n_segs - 1;
  while (lo <= hi) {
    int mid = (lo + hi) / 2;
    const apkzip_seg *s = &z->segs[mid];
    if (pos < s->vstart)
      hi = mid - 1;
    else if (pos >= s->vstart + s->vlen)
      lo = mid + 1;
    else
      return mid;
  }
  return -1;
}
