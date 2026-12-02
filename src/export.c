/* export.c -- the replay screen's "Export": records the replay as it plays
 * into an MP4 for the Video app, with Sony's own MP4 recorder
 * (SceLibMp4Recorder: hardware H.264 + AAC sound, 640x368, 29.97 frames a
 * second; it saves the finished video into ux0:video, where the Video app
 * finds it). The same recorder and approach as VitaCapture's.
 *
 *   export_start()  load the recorder, take its memory, start the picture thread
 *   export_audio()  from the sound thread: the game's mix, made 48 kHz
 *   export_stop()   finish the file and say so with a Vita notification
 *
 * While it records, the PS button waits, as in Sony's games while they save:
 * the Vita shows its no-entry sign instead of going to the home screen (the
 * game keeps running behind the home screen and the clip would stutter).
 * PS + START screenshots still work; the button is free again as soon as the
 * clip is saved, or if it can't be.
 *
 * The picture thread takes the picture on show 29.97 times a second
 * (sceDisplayGetFrameBuf), lets Sony's converter shrink it to 640x368 and
 * turn it into the encoder's format, adds it, then adds the sound up to the
 * same time. A late slot repeats the picture, so sound and picture stay in step.
 */

#include <psp2/display.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/mp4rec.h>
#include <psp2/notificationutil.h>
#include <psp2/shellutil.h>
#include <psp2/sysmodule.h>
#include <stdint.h>
#include <string.h>

#include "export.h"
#include "so_platform.h"

#ifdef CRASH_HANDLER
void crash_note_modules(void);
void crash_log_modules(void);
#else
static void crash_note_modules(void) {}
static void crash_log_modules(void) {}
#endif

#define MB (1024 * 1024)
#define ALIGN(x, a) (((x) + ((a) - 1)) & ~((a) - 1))
#define W 640
#define H 368
#define BLOCK 1024        /* sound frames per sample: SCE_MP4REC_AUDIO_BUFFER_SIZE / 4 */
#define RING (48000 * 2)  /* two seconds of 48 kHz stereo frames */

static struct {
  volatile int state; /* 0 off, 1 recording, 2 finishing */
  int module;
  SceMp4RecRecorder rec;
  SceUID base_blk, enc_blk, av_blk, pic_blk, thread;
  void *yuv, *small;
  uint32_t yuv_size;
  int cpu_shrink; /* the converter would not shrink: shrink by hand */
  uint64_t video_t, audio_t; /* Sony's units: 1/30000 s and 1/48000 s */
  int16_t block[BLOCK * 2];
  uint32_t fill;
  uint32_t frames, repeats, errors;
  int last_error;
} x = { .base_blk = -1, .enc_blk = -1, .av_blk = -1, .pic_blk = -1, .thread = -1 };

static int16_t ring[RING * 2];
static volatile uint32_t ring_w, ring_r; /* frames written / read, one writer, one reader */

static void error(const char *what, int code) {
  x.errors++;
  if (code != x.last_error) {
    x.last_error = code;
    so_log("[export] %s failed: 0x%08X", what, code);
  }
}

/* ---- sound: the game's mix (any rate) made 48 kHz stereo, into the ring ---- */
void export_audio(const int16_t *pcm, int frames, int rate) {
  if (x.state != 1 || rate <= 0)
    return;
  static uint32_t pos; /* 16.16 position for rates other than 48 kHz */
  uint32_t step = (uint32_t)(((uint64_t)rate << 16) / 48000);
  uint32_t w = ring_w;
  for (;;) {
    int i = (int)(pos >> 16);
    if (i >= frames)
      break;
    if (w - ring_r >= RING)
      break; /* the picture thread is far behind: drop the rest */
    int16_t *d = ring + (w % RING) * 2;
    d[0] = pcm[i * 2];
    d[1] = pcm[i * 2 + 1];
    w++;
    pos += step;
  }
  /* carry the fraction into the next buffer (all of it was used) */
  pos = (pos >> 16) >= (uint32_t)frames ? pos - ((uint32_t)frames << 16) : 0;
  __sync_synchronize(); /* the frames before the count */
  ring_w = w;
}

static int ring_take(int16_t *dst, int n) {
  uint32_t r = ring_r, have = ring_w - r;
  if ((uint32_t)n > have)
    n = (int)have;
  for (int i = 0; i < n; i++, r++)
    memcpy(dst + i * 2, ring + (r % RING) * 2, 4);
  ring_r = r;
  return n;
}

/* sound up to the picture's time, in 1024-frame samples; the last is padded */
static void add_sound(int final) {
  /* 240000 counts a second: a picture is 1001 * 8 of them, a sound frame 5 */
  while (x.audio_t * 5 < x.video_t * 8) {
    x.fill += ring_take(x.block + x.fill * 2, BLOCK - x.fill);
    if (x.fill < BLOCK) {
      if (!final)
        return;
      memset(x.block + x.fill * 2, 0, (BLOCK - x.fill) * 4);
    }
    int ret = sceMp4RecAddAudioSample(&x.rec, x.block, SCE_MP4REC_AUDIO_BUFFER_SIZE);
    if (ret < 0)
      error("add sound", ret);
    x.audio_t += BLOCK;
    x.fill = 0;
  }
}

/* ---- pictures ---- */

/* nearest-pixel shrink of the screen to 640x368 (only if the converter won't) */
static void shrink(const uint32_t *src, int pitch, int sw, int sh, uint32_t *dst) {
  for (int y = 0; y < H; y++) {
    const uint32_t *row = src + (y * sh / H) * pitch;
    for (int i = 0; i < W; i++)
      dst[y * W + i] = row[i * sw / W];
  }
}

static int convert(const SceDisplayFrameBuf *fb) {
  SceMp4RecFrame dst, in;
  memset(&dst, 0, sizeof(dst));
  memset(&in, 0, sizeof(in));
  dst.size = in.size = sizeof(dst);
  dst.pixelformat = SCE_MP4REC_PIXELFORMAT_YUV420_PACKED;
  in.pixelformat = SCE_MP4REC_PIXELFORMAT_A8B8G8R8;
  dst.stride = dst.width = W;
  dst.height = H;
  dst.buffer = x.yuv;
  if (!x.cpu_shrink) {
    in.stride = fb->pitch;
    in.width = fb->width;
    in.height = fb->height;
    in.buffer = fb->base;
    int ret = sceMp4RecCsc(&dst, &in);
    if (ret >= 0)
      return 0;
    so_log("[export] the converter won't shrink the screen (0x%08X): shrinking by hand", ret);
    x.cpu_shrink = 1;
  }
  shrink(fb->base, fb->pitch, fb->width, fb->height, x.small);
  in.stride = in.width = W;
  in.height = H;
  in.buffer = x.small;
  return sceMp4RecCsc(&dst, &in);
}

static void add_picture(int fresh) {
  if (fresh) {
    SceDisplayFrameBuf fb;
    memset(&fb, 0, sizeof(fb));
    fb.size = sizeof(fb);
    int ret = sceDisplayGetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME);
    if (ret >= 0 && fb.base && fb.pixelformat == SCE_DISPLAY_PIXELFORMAT_A8B8G8R8) {
      ret = convert(&fb);
      if (ret < 0)
        error("convert", ret);
      else
        x.frames++;
    } else {
      error("read the screen", ret < 0 ? ret : (int)fb.pixelformat);
      x.repeats++;
    }
  } else {
    x.repeats++;
  }
  int ret = sceMp4RecAddVideoSample(&x.rec, x.yuv, x.yuv_size);
  if (ret < 0)
    error("add picture", ret);
  x.video_t += SCE_MP4REC_VIDEO_SAMPLE_DURATION;
  add_sound(0);
}

static int picture_thread(SceSize args, void *argp) {
  (void)args;
  (void)argp;
  uint64_t t0 = sceKernelGetProcessTimeWide(), slot = 0;
  while (x.state == 1) {
    /* slots are 1001/30000 s apart */
    uint64_t now = sceKernelGetProcessTimeWide();
    uint64_t due = (now - t0) * 30000 / (1001 * 1000000ULL) + 1;
    if (slot >= due) {
      uint64_t next = t0 + (slot * 1001 * 1000000ULL) / 30000;
      if (next > now)
        sceKernelDelayThread((SceUInt)(next - now));
      continue;
    }
    add_picture(1);
    for (slot++; slot < due && x.state == 1; slot++)
      add_picture(0); /* late: repeat, so the video keeps real time */
  }
  return 0;
}

/* ---- memory ---- */

static SceUID alloc(const char *name, SceKernelMemBlockType type, unsigned size, void **base) {
  SceUID uid = sceKernelAllocMemBlock(name, type, size, NULL);
  if (uid >= 0 && sceKernelGetMemBlockBase(uid, base) < 0) {
    sceKernelFreeMemBlock(uid);
    uid = -1;
  }
  return uid;
}

/* physically contiguous (the encoder and converter need it): main memory,
 * else video memory */
static SceUID alloc_contig(const char *name, unsigned size, void **base) {
  SceUID uid = alloc(name, SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW, ALIGN(size, MB), base);
  if (uid >= 0)
    return uid;
  return alloc(name, SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, ALIGN(size, 256 * 1024), base);
}

static void free_all(void) {
  SceUID *b[] = { &x.pic_blk, &x.av_blk, &x.enc_blk, &x.base_blk };
  for (int i = 0; i < 4; i++) {
    if (*b[i] >= 0)
      sceKernelFreeMemBlock(*b[i]);
    *b[i] = -1;
  }
}

static void log_free_memory(void) {
  SceKernelFreeMemorySizeInfo m;
  memset(&m, 0, sizeof(m));
  m.size = sizeof(m);
  if (sceKernelGetFreeMemorySize(&m) >= 0)
    so_log("[export] free memory: main %u KB, video %u KB, contiguous %u KB", (unsigned)m.size_user / 1024,
           (unsigned)m.size_cdram / 1024, (unsigned)m.size_phycont / 1024);
}

/* ---- start / stop ---- */

static int start(void) {
  if (x.state)
    return -1;
  int ret;
  if (!x.module) {
    /* Sony's recorder makes its memory pool with Sony's own C library
     * (SceLibc), which games have loaded and homebrew doesn't: without it the
     * recorder calls nothing and crashes. Load it (and the file library it
     * needs) first, so the recorder finds it when it is loaded. */
    SceUID fios = sceKernelLoadStartModule("vs0:sys/external/libfios2.suprx", 0, NULL, 0, NULL, NULL);
    SceUID libc = sceKernelLoadStartModule("vs0:sys/external/libc.suprx", 0, NULL, 0, NULL, NULL);
    so_log("[export] Sony's C library: libfios2 0x%08X, libc 0x%08X", (unsigned)fios, (unsigned)libc);
    ret = sceSysmoduleLoadModule(SCE_SYSMODULE_MP4_RECORDER);
    if (ret < 0) {
      so_log("[export] can't load Sony's MP4 recorder: 0x%08X", ret);
      return ret;
    }
    x.module = 1;
    /* (test: where Sony's modules sit, so a crash in one can be named) */
    crash_note_modules();
    crash_log_modules();
  }
  so_log("[export] starting");
  x.yuv_size = W * H * 3 / 2;
  x.base_blk = alloc("FF export recorder", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, 4 * MB, &x.rec.base);
  if (x.base_blk < 0) {
    so_log("[export] no memory for the recorder: 0x%08X", x.base_blk);
    log_free_memory();
    return x.base_blk;
  }
  x.rec.size = sizeof(x.rec);
  x.rec.base_size = 4 * MB;
  so_log("[export] recorder memory at %p; creating the recorder", x.rec.base);
  so_log_flush();
  ret = sceMp4RecCreateRecorder(&x.rec);
  if (ret < 0) {
    so_log("[export] create recorder: 0x%08X", ret);
    free_all();
    return ret;
  }
  uint32_t enc_size = 0, av_size = 0;
  void *enc = NULL, *av = NULL, *pic = NULL;
  int mode = SCE_MP4REC_MODE_640_368_2MBPS;
  ret = sceMp4RecQueryPhysicalMemSize(&x.rec, mode, &enc_size, &av_size);
  if (ret >= 0) {
    x.enc_blk = alloc_contig("FF export encoder", enc_size, &enc);
    x.av_blk = alloc_contig("FF export sound", av_size, &av);
    /* the converted picture, then a 640x368 picture for shrinking by hand */
    x.pic_blk = alloc_contig("FF export pictures", ALIGN(x.yuv_size, 4096) + W * H * 4, &pic);
    if (x.pic_blk >= 0) {
      x.yuv = pic;
      x.small = (uint8_t *)pic + ALIGN(x.yuv_size, 4096);
    }
  }
  if (ret < 0 || x.enc_blk < 0 || x.av_blk < 0 || x.pic_blk < 0) {
    so_log("[export] memory: needs %u + %u KB: 0x%08X, encoder 0x%08X, sound 0x%08X, pictures 0x%08X",
           (unsigned)enc_size / 1024, (unsigned)av_size / 1024, ret, x.enc_blk, x.av_blk, x.pic_blk);
    log_free_memory();
    sceMp4RecDeleteRecorder(&x.rec);
    free_all();
    return ret < 0 ? ret : -1;
  }
  memset(x.yuv, 0, x.yuv_size);
  so_log("[export] encoder %u KB at %p, sound %u KB at %p; starting the recorder", (unsigned)enc_size / 1024, enc,
         (unsigned)av_size / 1024, av);
  so_log_flush();

  /* the recorder's own thread: any of the app's cores, else the system core.
   * A failed start leaves the recorder half set up (its lock still held, so a
   * second try on it fails with 0x80028182, "lock already held"): each try
   * gets a fresh recorder. */
  static const int cores[] = { 0, 0x80000 };
  for (int k = 0; k < 2; k++) {
    if (k) {
      sceMp4RecDeleteRecorder(&x.rec);
      ret = sceMp4RecCreateRecorder(&x.rec);
      if (ret < 0) {
        so_log("[export] create recorder again: 0x%08X", ret);
        free_all();
        return ret;
      }
    }
    SceMp4RecInitParam p;
    memset(&p, 0, sizeof(p));
    p.size = sizeof(p);
    p.mode = mode;
    p.encoder_mem = enc;
    p.encoder_size = enc_size;
    p.av_mem = av;
    p.av_size = av_size;
    p.affinity = cores[k];
    p.priority = 0x10000100;
    ret = sceMp4RecInit(&x.rec, &p);
    so_log("[export] start recording (cores 0x%X): 0x%08X", cores[k], ret);
    so_log_flush();
    if (ret >= 0)
      break;
  }
  if (ret < 0) {
    sceMp4RecDeleteRecorder(&x.rec);
    free_all();
    return ret;
  }
  x.video_t = x.audio_t = 0;
  x.fill = 0;
  x.frames = x.repeats = x.errors = 0;
  x.last_error = 0;
  ring_r = ring_w = 0;
  x.state = 1;
  /* Sony's converter and encoder calls run on this thread and need a deep
   * stack: 16 KB overflowed (one call alone takes over 37 KB) */
  x.thread = sceKernelCreateThread("FF export pictures", picture_thread, 0x10000100 - 20, 512 * 1024, 0, 0, NULL);
  if (x.thread < 0 || sceKernelStartThread(x.thread, 0, NULL) < 0) {
    so_log("[export] picture thread: 0x%08X", x.thread);
    x.state = 0;
    SceMp4RecTermParam tp;
    memset(&tp, 0, sizeof(tp));
    tp.size = sizeof(tp);
    tp.discard = 1;
    sceMp4RecTerm(&x.rec, &tp);
    sceMp4RecDeleteRecorder(&x.rec);
    free_all();
    return -1;
  }
  so_log("[export] recording: 640x368, encoder %u KB, sound %u KB", (unsigned)enc_size / 1024,
         (unsigned)av_size / 1024);
  static int events;
  if (!events)
    events = sceShellUtilInitEvents(0) >= 0 ? 1 : -1;
  ret = sceShellUtilLock(SCE_SHELL_UTIL_LOCK_TYPE_PS_BTN);
  if (ret < 0)
    so_log("[export] PS button lock: 0x%08X", ret);
  return 0;
}

static void notify(const char *msg) {
  static int loaded;
  if (!loaded)
    loaded = sceSysmoduleLoadModule(SCE_SYSMODULE_NOTIFICATION_UTIL) >= 0 ? 1 : -1;
  if (loaded < 0)
    return;
  SceWChar16 w[64];
  int i = 0;
  for (; msg[i] && i < 63; i++)
    w[i] = (unsigned char)msg[i];
  w[i] = 0;
  int ret = sceNotificationUtilSendNotification(w);
  if (ret < 0)
    so_log("[export] notification: 0x%08X", ret);
}

int export_stop(void) {
  if (x.state != 1)
    return -1;
  x.state = 2;
  if (x.thread >= 0) {
    sceKernelWaitThreadEnd(x.thread, NULL, NULL);
    sceKernelDeleteThread(x.thread);
    x.thread = -1;
  }
  add_sound(1);
  SceMp4RecTermParam tp;
  memset(&tp, 0, sizeof(tp));
  tp.size = sizeof(tp);
  tp.discard = x.frames == 0;
  uint64_t t0 = sceKernelGetProcessTimeWide();
  int ret = sceMp4RecTerm(&x.rec, &tp);
  so_log("[export] saving took %u ms", (unsigned)((sceKernelGetProcessTimeWide() - t0) / 1000));
  sceMp4RecDeleteRecorder(&x.rec);
  free_all();
  sceShellUtilUnlock(SCE_SHELL_UTIL_LOCK_TYPE_PS_BTN);
  x.state = 0;
  so_log("[export] finished: %u pictures + %u repeats, %s, %u errors: 0x%08X", (unsigned)x.frames,
         (unsigned)x.repeats, x.cpu_shrink ? "shrunk by hand" : "shrunk by the converter", (unsigned)x.errors, ret);
  notify(ret >= 0 && x.frames ? "Replay saved to Video." : "The replay could not be saved.");
  return ret;
}

int export_running(void) { return x.state != 0; }

/* a start that fails says so, so a tap on Export never seems to do nothing */
int export_start(void) {
  int ret = start();
  if (ret < 0)
    notify("The replay could not be recorded.");
  return ret;
}
