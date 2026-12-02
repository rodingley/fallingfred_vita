/* main.c -- Falling Fred for PS Vita: runs the Android version's own Unity
 * engine (libunity.so, libmono.so) from the user's APK. */

#include <psp2/screenshot.h>
#include <psp2/sysmodule.h>
#include <vitasdk.h>
#include <kubridge.h>

#include <stdint.h>

#if defined(__has_include)
#if __has_include(<psp2/vshbridge.h>)
#include <psp2/vshbridge.h>
#define HAVE_VSHBRIDGE_HEADER 1
#endif
#endif
#ifndef HAVE_VSHBRIDGE_HEADER
int _vshKernelSearchModuleByName(const char *name, int *unk);
#endif

#include "config.h"
#include "so_platform.h"
#include "stage1.h"
#include "unity.h"

void so_log_reset(void);
#ifdef CRASH_HANDLER
void crash_handler_install(void);
#endif

/* Unity, Mono and the game's data live in this heap (the garbage collector's
 * heap is a piece of it too, see posix.c) */
int _newlib_heap_size_user = 210 * 1024 * 1024;

static int game_thread(SceSize args, void *argp) {
  (void)args;
  (void)argp;
  unity_run();
  return 0;
}

static void run_game_thread(void) {
  /* Mono and Unity need far more stack than the main thread has */
  SceUID t = sceKernelCreateThread("unity", game_thread, 0x10000100, 8 * 1024 * 1024, 0, 0, NULL);
  if (t < 0) {
    so_log("cannot create the game thread (%08x)", (unsigned)t);
    return;
  }
  sceKernelStartThread(t, 0, NULL);
  /* watchdog: if the game stops writing to the log but this line keeps
   * appearing, the game is stuck; if it stops too, the app crashed */
  int seconds = 0;
  for (;;) {
    SceUInt to = 5 * 1000 * 1000;
    int r = sceKernelWaitThreadEnd(t, NULL, &to);
    if (r >= 0)
      break;
    seconds += 5;
    if (seconds <= 30 || seconds % 60 == 0)
      so_log("[watchdog] game thread still running after %d s", seconds);
  }
}

/* PS + START screenshots carry the game's name, as Sony's games' do, so the
 * Photo app shows where they're from. The title is UTF-8: the headers call it
 * SceWChar32, but a UTF-32 title came out as "F" (its first byte, then a 0) */
static void screenshot_name(void) {
  static const SceWChar32 *name = (const SceWChar32 *)"Falling Fred";
  int ret = sceSysmoduleLoadModule(SCE_SYSMODULE_SCREEN_SHOT);
  if (ret >= 0) {
    SceScreenShotParam p = { name, name, NULL, NULL };
    ret = sceScreenShotSetParam(&p);
  }
  so_log("screenshots named Falling Fred: 0x%08X", ret);
}

int main(int argc, char *argv[]) {
  (void)argc;
  (void)argv;
  so_log_reset();
  so_log("Falling Fred Vita %s", PORT_VERSION);

  int unk[2];
  if (_vshKernelSearchModuleByName("kubridge", unk) < 0)
    so_fatal("kubridge.skprx is not installed");
  so_log("kubridge found");
  scePowerSetArmClockFrequency(444);
  scePowerSetBusClockFrequency(222);
  scePowerSetGpuClockFrequency(222);
  scePowerSetGpuXbarClockFrequency(166);
  so_log("clocks: cpu %d MHz, bus %d MHz, gpu %d MHz", scePowerGetArmClockFrequency(),
         scePowerGetBusClockFrequency(), scePowerGetGpuClockFrequency());
#ifdef CRASH_HANDLER
  crash_handler_install();
#endif
  screenshot_name();

  int missing = stage1_run();
  if (missing < 0) {
    so_log("LOADING FAILED: is your APK at " APK_PATH " ?");
  } else {
    so_log("loader done (%d imports still missing)", missing);
    stage2a_run_inits();
    run_game_thread();
    so_log("game thread ended");
  }

  so_log_flush();
  sceKernelExitProcess(0);
  return 0;
}
