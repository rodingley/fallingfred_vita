/* gfx_vita.c -- the screen, through vitaGL */

#include <psp2/io/fcntl.h>
#include <psp2/kernel/sysmem.h>
#include <string.h>
#include <vitaGL.h>

#include "gfx_vita.h"
#include "so_platform.h"
#include "trophies.h"
#include "updater.h"

static int file_exists(const char *p) {
  SceUID f = sceIoOpen(p, SCE_O_RDONLY, 0);
  if (f < 0)
    return 0;
  sceIoClose(f);
  return 1;
}

int gfx_init(int w, int h) {
  if (!file_exists("ur0:data/libshacccg.suprx") && !file_exists("ur0:data/external/libshacccg.suprx")) {
    so_log("ERROR: libshacccg.suprx is not in ur0:data/ -- shaders cannot be compiled.");
    so_log("Install it first (the same file the other vitaGL ports need), then start again.");
    return -1;
  }
  vglSetupRuntimeShaderCompiler(SHARK_OPT_UNSAFE, 0, 0, 0);
  vglUseExtraMem(GL_TRUE);
  so_log("vglInit %dx%d", w, h);
  /* first value: room for vitaGL's glBegin/glEnd style drawing (Unity's
   * OpenGL ES 1 path uses vertex arrays, so a little is enough). 24 MB of
   * main memory stays free, and 12 MB of video memory for the replay's
   * Export: Sony's recorder needs about 8 MB of physically contiguous memory
   * (its encoder, sound and pictures), and vitaGL would otherwise take it
   * all. The last threshold is vglInitExtended's own (vitaGL's common dialog
   * budget, its mem_utils.h). No multisampling: 2x took the video memory
   * Export needs (Export stopped working, 29 Nov 2026) */
  vglInitWithCustomThreshold(0x100000, w, h, 24 * 1024 * 1024, 12 * 1024 * 1024, 0, 0x8C6000,
                             SCE_GXM_MULTISAMPLE_NONE);
  SceKernelFreeMemorySizeInfo mi;
  mi.size = sizeof(mi);
  if (sceKernelGetFreeMemorySize(&mi) >= 0)
    so_log("free memory after vglInit: user %d KB, cdram %d KB, phycont %d KB", mi.size_user / 1024,
           mi.size_cdram / 1024, mi.size_phycont / 1024);
  return 0;
}

/* GL_TRUE also draws the system dialog that is up (the trophy setup) */
void gfx_swap(void) {
  int trophy = trophies_dialog(); /* every frame: it also moves the trophy setup along */
  vglSwapBuffers(trophy || updater_busy() ? GL_TRUE : GL_FALSE);
}
