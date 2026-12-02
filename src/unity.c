/* unity.c -- runs Unity the way its Android Java side (UnityPlayer) does.
 *
 * On Android, Java creates the window and an OpenGL ES context, then calls
 * into libunity.so:
 *   UnityPlayer():      nativeFile(<path of the APK>)
 *   init(gles_mode):    initJni, nativeInitWWW, nativeInit(gles_mode, splash)
 *   surface changed:    nativeResize(w, h, w, h)
 *   each frame:         nativeRender(); after the first one also
 *                       unityAndroidInit("assets/bin/", <lib dir>),
 *                       unityAndroidPrepareGameLoop, nativeResize, nativeResume
 *   touches:            nativeTouch(id, x, y, action, time, source)
 *   accelerometer:      nativeSensor(x, y, z, time) in g, already turned
 *   sound:              a Java thread asks FMOD for audio (fmodProcess) and
 *                       plays it (FMODAudioDevice)
 * This file does the same on the Vita, on one thread (Unity's GL thread).
 */

#include <psp2/apputil.h>
#include <psp2/appmgr.h>
#include <psp2common/defs.h>
#include <psp2/audioout.h>
#include <psp2/ctrl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/motion.h>
#include <psp2/system_param.h>
#include <psp2/touch.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "config.h"
#include "export.h"
#include "gfx_vita.h"
#include "trophies.h"
#include "hd.h"
#include "mods.h"
#include "overlay.h"
#include "jni_fake.h"
#include "posix.h"
#include "prefs.h"
#include "so_platform.h"
#include "stage1.h"
#include "updater.h"
#include "unity.h"

volatile int unity_requested_orientation;
volatile int unity_wake_lock;
int unity_frame; /* for log lines */
char unity_lang[8] = "en", unity_country[8] = "US";

static void *env;
static jobj *player;

#define PLAYER "com/unity3d/player/UnityPlayer"

static void *native(const char *cls, const char *name) {
  void *f = jni_native(cls, name);
  if (!f)
    so_log("[unity] native %s.%s is MISSING", cls, name);
  return f;
}

/* ---- the Vita's language (for java.util.Locale) and its OK button ---- */

/* OK taps the highlighted button in menus, Back is Android's Back: ✕ and ◯,
 * or the other way round where the Vita is set so (Japan's ◯ for OK) */
static unsigned ok_button = SCE_CTRL_CROSS, back_button = SCE_CTRL_CIRCLE;

static void lang_init(void) {
  SceAppUtilInitParam ip;
  SceAppUtilBootParam bp;
  memset(&ip, 0, sizeof(ip));
  memset(&bp, 0, sizeof(bp));
  sceAppUtilInit(&ip, &bp);
  int l = 1;
  sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_LANG, &l);
  static const char *map[][2] = {
    { "ja", "JP" }, { "en", "US" }, { "fr", "FR" }, { "es", "ES" }, { "de", "DE" },
    { "it", "IT" }, { "nl", "NL" }, { "pt", "PT" }, { "ru", "RU" }, { "ko", "KR" },
    { "zh", "TW" }, { "zh", "CN" }, { "fi", "FI" }, { "sv", "SE" }, { "da", "DK" },
    { "no", "NO" }, { "pl", "PL" }, { "pt", "BR" }, { "en", "GB" }, { "tr", "TR" },
  };
  if (l >= 0 && l < (int)(sizeof(map) / sizeof(map[0]))) {
    snprintf(unity_lang, sizeof(unity_lang), "%s", map[l][0]);
    snprintf(unity_country, sizeof(unity_country), "%s", map[l][1]);
  }
  so_log("[unity] system language %d: %s_%s", l, unity_lang, unity_country);
  int enter = SCE_SYSTEM_PARAM_ENTER_BUTTON_CROSS;
  sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_ENTER_BUTTON, &enter);
  if (enter == SCE_SYSTEM_PARAM_ENTER_BUTTON_CIRCLE) {
    ok_button = SCE_CTRL_CIRCLE;
    back_button = SCE_CTRL_CROSS;
  }
  so_log("[unity] OK button: %s", ok_button == SCE_CTRL_CROSS ? "cross" : "circle");
}

/* ---- sound: what FMODAudioDevice.run() does in Java ---- */

static volatile int audio_run = 1;

static int fmod_thread(SceSize args, void *argp) {
  (void)args;
  (void)argp;
  so_module *u = &game_mods[MOD_UNITY];
  int (*fmod_init)(void *, void *) = (void *)so_symbol(u, "Java_org_fmod_FMODAudioDevice_fmodInitJni");
  int (*fmod_info)(void *, void *, int) = (void *)so_symbol(u, "Java_org_fmod_FMODAudioDevice_fmodGetInfo");
  int (*fmod_process)(void *, void *, void *) = (void *)so_symbol(u, "Java_org_fmod_FMODAudioDevice_fmodProcess");
  if (!fmod_init || !fmod_info || !fmod_process) {
    so_log("[audio] FMOD's Java entry points are missing");
    return 0;
  }
  jobj *dev = jni_new_object("org/fmod/FMODAudioDevice");
  fmod_init(env, dev);
  while (audio_run) {
    int rate = fmod_info(env, dev, 0);
    if (rate <= 0) {
      sceKernelDelayThread(1000);
      continue;
    }
    int block = fmod_info(env, dev, 1), blocks = fmod_info(env, dev, 2);
    int frames = (block + 63) & ~63;
    if (frames < 64)
      frames = 64;
    if (frames > 4096)
      frames = 4096;
    int port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_BGM, frames, rate, SCE_AUDIO_OUT_MODE_STEREO);
    so_log("[audio] FMOD output: %d Hz, block %d (x%d), port %08x", rate, block, blocks, (unsigned)port);
    if (port < 0) {
      sceKernelDelayThread(500000);
      continue;
    }
    if (block != frames)
      so_log("[audio] FMOD's block (%d) is not what the port plays (%d)", block, frames);
    static int16_t bufs[2][4096 * 2];
    jobj *bb[2] = { jni_new_direct_buffer(bufs[0], block * 4), jni_new_direct_buffer(bufs[1], block * 4) };
    int cur = 0;
    while (audio_run && fmod_info(env, dev, 3) == 1) {
      fmod_process(env, dev, bb[cur]);
      export_audio(bufs[cur], block, rate); /* the replay's Export records it too */
      sceAudioOutOutput(port, bufs[cur]);
      cur ^= 1;
    }
    sceAudioOutReleasePort(port);
    so_log("[audio] FMOD output stopped");
  }
  return 0;
}

static void audio_start(void) {
  SceUID t = sceKernelCreateThread("FMODAudioDevice", fmod_thread, 0x10000100 - 10, 0x10000, 0, 0, NULL);
  if (t >= 0)
    sceKernelStartThread(t, 0, NULL);
}

/* ---- input ---- */

typedef void (*touch_fn)(void *, void *, int, float, float, int, int64_t, int);
typedef void (*sensor_fn)(void *, void *, float, float, float, int64_t);
typedef void (*key_fn)(void *, void *, int, int, int, int, int);

#define MAX_TOUCH 6
static int touch_id[MAX_TOUCH]; /* Vita report id + 1, 0 = free, -1 the port's finger (menus' OK button) */
static int touch_ours[MAX_TOUCH]; /* on the port's own button (mods_claims): the game doesn't get it */
static float touch_x[MAX_TOUCH], touch_y[MAX_TOUCH];
static unsigned prev_buttons;
static int back_ours; /* this press of Back carried on a paused run (mods_back): the game doesn't get it */

static void input_init_vita(void) {
  sceMotionStartSampling();
  sceMotionSetDeadband(0);
  sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START);
  sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
}

static int64_t now_ms(void) { return (int64_t)(sceKernelGetProcessTimeWide() / 1000); }

static void input_frame(int frame) {
  static touch_fn touch;
  static sensor_fn sensor;
  static key_fn key;
  if (!touch) {
    touch = native(PLAYER, "nativeTouch");
    sensor = native(PLAYER, "nativeSensor");
    key = native(PLAYER, "nativeKeyState");
  }

  /* touch screen: Android's MotionEvent actions (0 down, 1 up, 2 move) */
  SceTouchData td;
  memset(&td, 0, sizeof(td));
  sceTouchPeek(SCE_TOUCH_PORT_FRONT, &td, 1);
  int seen[MAX_TOUCH] = { 0 };
  for (int i = 0; i < (int)td.reportNum && i < MAX_TOUCH; i++) {
    int id = td.report[i].id + 1;
    float x = td.report[i].x * ((float)SCREEN_W / 1920.0f);
    float y = td.report[i].y * ((float)SCREEN_H / 1088.0f);
    int s = -1, freeslot = -1;
    for (int k = 0; k < MAX_TOUCH; k++) {
      if (touch_id[k] == id)
        s = k;
      if (!touch_id[k] && freeslot < 0)
        freeslot = k;
    }
    if (s < 0) {
      if (freeslot < 0)
        continue;
      s = freeslot;
      int others = 0; /* fingers the game knows of */
      for (int k = 0; k < MAX_TOUCH; k++)
        others += touch_id[k] != 0 && !touch_ours[k];
      touch_id[s] = id;
      touch_ours[s] = others ? 0 : mods_claims(x, y); /* 1 its button, 2 any touch while Export records */
      if (touch && !touch_ours[s]) /* ACTION_DOWN, or ACTION_POINTER_DOWN for a second finger */
        touch(env, player, s, x, y, others ? 5 : 0, now_ms(), 0x1002);
      so_log("[input] touch down %d at %.0f,%.0f", s, (double)x, (double)y);
      mods_menu_touched(x, y); /* the menus' highlight goes, and comes back on what was touched */
    } else if (x != touch_x[s] || y != touch_y[s]) {
      if (touch && !touch_ours[s])
        touch(env, player, s, x, y, 2, now_ms(), 0x1002);
    }
    touch_x[s] = x;
    touch_y[s] = y;
    seen[s] = 1;
  }
  for (int k = 0; k < MAX_TOUCH; k++)
    if (touch_id[k] > 0 && !seen[k]) {
      touch_id[k] = 0;
      int others = 0;
      for (int j = 0; j < MAX_TOUCH; j++)
        others += touch_id[j] != 0 && !touch_ours[j];
      if (touch_ours[k]) { /* the port's: a tap on its own button where the finger lifted */
        int button = touch_ours[k] == 1;
        touch_ours[k] = 0;
        if (button)
          mods_tap(touch_x[k], touch_y[k]);
        continue;
      }
      if (touch) /* ACTION_UP, or ACTION_POINTER_UP while another finger stays */
        touch(env, player, k, touch_x[k], touch_y[k], others ? 6 : 1, now_ms(), 0x1002);
    }

  SceCtrlData pad;
  memset(&pad, 0, sizeof(pad));
  sceCtrlPeekBufferPositive(0, &pad, 1);

  /* tilt: Unity wants g, pointing the way gravity pulls */
  SceMotionState ms;
  memset(&ms, 0, sizeof(ms));
  int have_motion = sceMotionGetState(&ms) >= 0;
  if (!have_motion || (ms.acceleration.x == 0.0f && ms.acceleration.y == 0.0f && ms.acceleration.z == 0.0f)) {
    /* no motion sensor (PS TV): as if held at the usual 45 degrees, so the
     * left stick below can steer */
    ms.acceleration.x = 0.0f;
    ms.acceleration.y = -0.70710678f;
    ms.acceleration.z = -0.70710678f;
  }
  if (sensor) {
    float ax = ms.acceleration.x, ay = ms.acceleration.y, az = ms.acceleration.z;
    /* Unity's Java side hands over the accelerometer turned the way an iPhone
     * held sideways reports it: x = up the screen, y = to the left, z = out
     * of the screen.  The Vita's own axes are x right, y up, z out.
     *
     * The game steers by how far the reading has moved since the run began
     * (AvatarMovement.FixedUpdate keeps Input.acceleration at the start as
     * the middle).  A raw reading stops changing as the Vita nears upright,
     * and tilting on past upright turns it back: held more upright than a
     * phone usually is, either way of tilting then pushes Fred the same way,
     * into a corner he can't be brought back from.  So the game gets readings
     * that follow the tilt angle: the same as the raw ones at the usual
     * 45-degree hold (sin 45 degrees is the raw slope there), and still
     * steering both ways held upright, flat or tipped past upright. */
    float pitch = atan2f(-az, -ay);                    /* 0 upright, 90 degrees flat, screen up */
    float roll = atan2f(ax, sqrtf(ay * ay + az * az)); /* 0 level, + tipped to the right */
    const float k = 0.70710678f;
    float up = k * (pitch - 0.78539816f) - k;          /* = -cos(pitch) at a 45-degree hold */
    /* left stick: steers like tilting the Vita the way it is pushed. While
     * it is pushed, tilt is ignored. The game steers by how far the reading
     * is from the one it took when the run started (its middle), so the stick
     * steers from that middle: the stick's middle is always "go straight",
     * however the Vita is held. Outside a run (middle not known yet) it steers
     * from the Vita's angle when the stick was pushed. Let go and tilt steers
     * again. Full stick is STICK_TILT g, a little more than the 0.2 the game
     * gives its own arrow keys on a computer. */
    const float STICK_TILT = 0.25f, DEAD = 0.18f;
    static int stick_on;
    static float held_up, held_roll;
    float sx = (pad.lx - 128) / 127.0f, sy = (pad.ly - 128) / 127.0f;
    float mag = sqrtf(sx * sx + sy * sy);
    if (mag > DEAD) {
      if (!stick_on) {
        held_up = up;
        held_roll = roll;
        stick_on = 1;
      }
      float scale = ((mag > 1.0f ? 1.0f : mag) - DEAD) / (1.0f - DEAD) / mag;
      float mid[3];
      if (mods_tilt_center(mid)) { /* the game's middle is in what it reads: (up, -roll, z) */
        held_up = mid[0];
        held_roll = -mid[1];
      }
      up = held_up - sy * scale * STICK_TILT;     /* pushed up = top of the Vita tipped away */
      roll = held_roll + sx * scale * STICK_TILT; /* pushed right = tipped to the right */
    } else {
      stick_on = 0;
    }
    sensor(env, player, up, -roll, az, (int64_t)sceKernelGetProcessTimeWide() * 1000);
  }

  /* PS button (the home screen) or the Vita waking up: a run is paused, a
   * replay stops (mods.c), so the game never goes on without the player */
  /* the Quick Menu (PS button held), or another of the system's own screens,
   * over the game: a run pauses, as for the home screen. The Vita sets
   * isSystemUiOverlaid while one is up */
  static int overlaid;
  SceAppMgrAppState as;
  memset(&as, 0, sizeof(as));
  if (_sceAppMgrGetAppState(&as, sizeof(as), PSP2_SDK_VERSION) >= 0) {
    int on = as.isSystemUiOverlaid != 0;
    if (on != overlaid)
      so_log("[input] system screen over the game: %s", on ? "yes, pause" : "gone");
    if (on && !overlaid)
      mods_app_paused();
    overlaid = on;
  }
  SceAppMgrSystemEvent ev;
  while (sceAppMgrReceiveSystemEvent(&ev) >= 0) {
    /* ON_DEACTIVATE and ON_RESUME (not named in older SDK headers) */
    if (ev.systemEvent == 0x10000002 || ev.systemEvent == 0x10000003) {
      so_log("[input] %s: pause", ev.systemEvent == 0x10000002 ? "home screen" : "woke up");
      mods_app_paused();
    }
  }

  /* Back = Android's Back (Unity: KeyCode.Escape).  Not START: PS + START
   * is the Vita's screenshot */
  unsigned changed = pad.buttons ^ prev_buttons, pressed = pad.buttons & changed;
  prev_buttons = pad.buttons;
  if ((changed & back_button) && key) {
    int down = (pad.buttons & back_button) != 0;
    if (down)
      back_ours = mods_back();
    if (!back_ours) {
      key(env, player, 4, 0, down, 0, 0);
      so_log("[input] Back %s", down ? "down" : "up");
    }
  }

  /* START, as in the Vita's own games (mods.c): pauses a run and carries it
   * on, and on a menu starts the game (its Play), when pressed, as they do.
   * PS + START (the screenshot) doesn't reach it: with the PS button held
   * first the Vita keeps START from the game, as in Sony's games (START
   * pressed before PS reaches them too) */
  int start_go = (pressed & SCE_CTRL_START) != 0;

  /* menus, the way Sony's games use the buttons (mods.c finds what's where):
   *   D-pad, and the left stick where it isn't steering: move the highlight
   *     (held down, it repeats); left and right move a slider a step
   *   OK: touches what the highlight is on as a finger would, down while
   *     held and up when let go
   *   L and R: pick the previous or next character (a tap on it; the D-pad
   *     doesn't go to the characters)
   *   △ on a replay: asks to delete it (a finger held on it for a second)
   *   START on a menu: its Play
   * A step or Play is a short tap. The port's finger takes a
   * free touch slot, and only while no finger is on the screen. */
  const unsigned DPAD = SCE_CTRL_UP | SCE_CTRL_DOWN | SCE_CTRL_LEFT | SCE_CTRL_RIGHT;
  static unsigned rep_dir, dirs_before, stick_dir;
  static uint64_t rep_at;
  static int syn = -1, syn_frames, syn_hold; /* syn_hold: frames to hold, or -1 while OK is */
  /* the stick as a D-pad: pushed most of the way (0.6), let go below 0.4 */
  float jx = (pad.lx - 128) / 127.0f, jy = (pad.ly - 128) / 127.0f;
  float ax = jx < 0 ? -jx : jx, ay = jy < 0 ? -jy : jy;
  if (!mods_menu_stick()) {
    stick_dir = 0;
  } else if (stick_dir && (stick_dir & (SCE_CTRL_LEFT | SCE_CTRL_RIGHT) ? ax : ay) >= 0.4f) {
    /* still pushed that way */
  } else if (ax >= 0.6f && ax >= ay) {
    stick_dir = jx > 0 ? SCE_CTRL_RIGHT : SCE_CTRL_LEFT;
  } else if (ay >= 0.6f) {
    stick_dir = jy > 0 ? SCE_CTRL_DOWN : SCE_CTRL_UP;
  } else {
    stick_dir = 0;
  }
  unsigned dirs = (pad.buttons & DPAD) | stick_dir, dirs_pressed = dirs & ~dirs_before;
  dirs_before = dirs;
  uint64_t t = sceKernelGetProcessTimeWide();
  unsigned d = 0;
  if (dirs_pressed) {
    d = dirs_pressed;
    rep_dir = d & (0u - d); /* one of them */
    rep_at = t + 400000;
  } else if (rep_dir && !(dirs & rep_dir)) {
    rep_dir = 0;
  } else if (rep_dir && t >= rep_at) {
    d = rep_dir;
    rep_at = t + 120000;
  }
  /* L and R wait (up to half a second) while the last pick's tap is still
   * down, so a quick press isn't lost */
  static int sh_dir;
  static uint64_t sh_until;
  int sh_r = 0;
  if (pressed & (SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER)) {
    sh_dir = pressed & SCE_CTRL_LTRIGGER ? 3 : 4;
    sh_until = t + 500000;
  } else if (sh_dir && t >= sh_until) {
    sh_dir = 0;
  }
  int fingers = 0;
  for (int k = 0; k < MAX_TOUCH; k++)
    fingers += touch_id[k] > 0;
  int dir = d & SCE_CTRL_UP ? 1 : d & SCE_CTRL_DOWN ? 2 : d & SCE_CTRL_LEFT ? 3 : d & SCE_CTRL_RIGHT ? 4 : 0;
  float mx, my;
  int hold = 0;
  const char *what = "";
  /* while the game fades to another screen a tap is not passed on: a second
   * Play then lost the first one's character (mods_scene_changing) */
  int changing = mods_scene_changing();
  if (changing && (pressed & (ok_button | SCE_CTRL_START | SCE_CTRL_TRIANGLE | SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER)))
    so_log("[input] a press while the screen changes: not passed on");
  int free_finger = syn < 0 && !fingers && !changing;
  if (start_go) {
    int r = mods_start(&mx, &my);
    so_log("[input] START: %s", r == 1 ? "done" : r == 2 ? "Play" : "nothing to do here");
    if (r == 2 && free_finger)
      hold = 2, what = "START";
  }
  if (hold) {
  } else if (dir && syn < 0 && mods_menu_move(dir, &mx, &my) && !fingers) {
    hold = 2, what = "slider step";
  } else if ((pressed & ok_button) && free_finger && mods_menu_ok(&mx, &my)) {
    hold = -1, what = "OK";
  } else if (sh_dir && free_finger && (sh_r = mods_menu_shoulder(sh_dir, &mx, &my)) != 0) {
    if (sh_r == 1)
      hold = 2, what = sh_dir == 3 ? "L" : "R"; /* picks the character, as a tap */
    sh_dir = 0;
  } else if ((pressed & SCE_CTRL_TRIANGLE) && free_finger && mods_menu_triangle(&mx, &my)) {
    hold = 90, what = "triangle"; /* the game asks after a second held */
  }
  if (hold) {
    int s = -1, others = 0;
    for (int k = 0; k < MAX_TOUCH; k++) {
      if (!touch_id[k] && s < 0)
        s = k;
      others += touch_id[k] != 0 && !touch_ours[k];
    }
    if (s >= 0) {
      touch_id[s] = -1;
      touch_ours[s] = 0;
      touch_x[s] = mx;
      touch_y[s] = my;
      syn = s;
      syn_frames = 0;
      syn_hold = hold;
      if (touch)
        touch(env, player, s, mx, my, others ? 5 : 0, now_ms(), 0x1002);
      so_log("[input] %s: touch %d at %.0f,%.0f", what, s, (double)mx, (double)my);
    }
  }
  /* up after at least two frames, so the game sees it down */
  if (syn >= 0 && ++syn_frames >= 2 &&
      (syn_hold < 0 ? !(pad.buttons & ok_button) : syn_frames >= syn_hold)) {
    int others = 0;
    for (int k = 0; k < MAX_TOUCH; k++)
      others += k != syn && touch_id[k] != 0 && !touch_ours[k];
    touch_id[syn] = 0;
    if (touch)
      touch(env, player, syn, touch_x[syn], touch_y[syn], others ? 6 : 1, now_ms(), 0x1002);
    syn = -1;
  }
}

#define SPLASH_FRAMES 3 /* the frames Unity starts and loads its first screen in */

/* ---- start-up and frames ---- */

void unity_run(void) {
  thr_set_main();
  lang_init();
  sceIoMkdir(DATA_PATH "/files", 0777);
  sceIoMkdir(DATA_PATH "/cache", 0777);
  prefs_load();
  jni_init();
  env = jni_env();
  player = jni_new_object(PLAYER);

  int (*onload)(void *, void *) = (void *)so_symbol(&game_mods[MOD_UNITY], "JNI_OnLoad");
  so_log("[unity] JNI_OnLoad ...");
  int ver = onload(jni_vm(), NULL);
  so_log("[unity] JNI_OnLoad -> %08x", (unsigned)ver);

  void (*nativeFile)(void *, void *, void *) = native(PLAYER, "nativeFile");
  void (*initJni)(void *, void *) = native(PLAYER, "initJni");
  void (*nativeInitWWW)(void *, void *, void *) = native(PLAYER, "nativeInitWWW");
  void (*nativeInit)(void *, void *, int, int) = native(PLAYER, "nativeInit");
  void (*nativeSetExtras)(void *, void *, void *) = native(PLAYER, "nativeSetExtras");
  void (*nativeResize)(void *, void *, int, int, int, int) = native(PLAYER, "nativeResize");
  void (*nativeSetTouchDeltaY)(void *, void *, float) = native(PLAYER, "nativeSetTouchDeltaY");
  void (*nativeFocusChanged)(void *, void *, int) = native(PLAYER, "nativeFocusChanged");
  void (*nativeResume)(void *, void *) = native(PLAYER, "nativeResume");
  int (*nativeRender)(void *, void *) = native(PLAYER, "nativeRender");
  void (*androidInit)(void *, void *, void *, void *) = native(PLAYER, "unityAndroidInit");
  void (*prepareLoop)(void *, void *) = native(PLAYER, "unityAndroidPrepareGameLoop");
  void (*initPrefs)(void *, void *) = jni_native("com/unity3d/player/PlayerPrefs", "InitPlayerPrefs");
  if (!nativeFile || !initJni || !nativeInit || !nativeRender || !androidInit || !prepareLoop || !nativeResize)
    so_fatal("Unity's start-up functions were not registered");

  /* new UnityPlayer(activity) */
  so_log("[unity] nativeFile(%s)", ANDROID_APK);
  nativeFile(env, player, jni_new_string(ANDROID_APK));

  /* UnityPlayer.init(gles_mode = 1 from settings.xml) */
  so_log("[unity] initJni");
  initJni(env, player);
  if (initPrefs) {
    so_log("[unity] InitPlayerPrefs");
    initPrefs(env, jni_new_object("com/unity3d/player/PlayerPrefs"));
  }
  if (nativeInitWWW)
    nativeInitWWW(env, player, jni_find_class("com/unity3d/player/WWW"));

  /* the GL thread: surface created, then the queued nativeInit */
  if (gfx_init(SCREEN_W, SCREEN_H) < 0)
    so_fatal("graphics could not start");
  trophies_start();
  credit_preload();
  hd_init();
  input_init_vita();
  so_log("[unity] nativeInit(1, 0)");
  nativeInit(env, player, 1, 0);
  if (nativeSetExtras)
    nativeSetExtras(env, player, NULL);
  so_log("[unity] nativeResize %dx%d", SCREEN_W, SCREEN_H);
  nativeResize(env, player, SCREEN_W, SCREEN_H, SCREEN_W, SCREEN_H);
  if (nativeSetTouchDeltaY)
    nativeSetTouchDeltaY(env, player, 0.0f);
  if (nativeFocusChanged)
    nativeFocusChanged(env, player, 1);

  uint64_t t_fps = sceKernelGetProcessTimeWide();
  int frames_fps = 0;
  for (int frame = 0;; frame++) {
    unity_frame = frame;
    /* the auto-updater: asks GitHub once at the start, then its pop-ups
     * (updater.c); the game gets no input while one is up */
    updater_frame();
    if (frame > 0 && !updater_busy())
      input_frame(frame);
    if (frame < 3)
      so_log("[unity] nativeRender frame %d ...", frame);
    int keep = nativeRender(env, player);
    if (frame < 3)
      so_log("[unity] nativeRender frame %d -> %d", frame, keep);
    if (!keep) {
      so_log("[unity] nativeRender returned false: the game is quitting");
      break;
    }
    if (frame == 0) {
      /* the game's start-up picture while Unity starts (and loads its first
       * screen, in the next frames: the last picture shown stays up) */
      splash_draw();
      gfx_swap();
      so_log("[unity] unityAndroidInit");
      androidInit(env, player, jni_new_string("assets/bin/"), jni_new_string(ANDROID_DATA "/lib"));
      so_log("[unity] unityAndroidPrepareGameLoop");
      prepareLoop(env, player);
      nativeResize(env, player, SCREEN_W, SCREEN_H, SCREEN_W, SCREEN_H);
      if (nativeResume)
        nativeResume(env, player);
      if (nativeFocusChanged)
        nativeFocusChanged(env, player, 1);
      extern void posix_log_icalls(void);
      posix_log_icalls();
      so_log("[unity] start-up done, starting sound");
      audio_start();
    }
    mods_frame(frame);
    /* tilt and touch don't count as activity for the Vita's sleep timer:
     * while the game keeps the screen on, tell the Vita it is in use */
    if (unity_wake_lock)
      sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT);
    if (frame > 0) { /* frame 0 was shown above */
      if (frame < SPLASH_FRAMES)
        splash_draw();
      else if (frame == SPLASH_FRAMES)
        splash_free();
      gfx_swap();
    }

    frames_fps++;
    uint64_t now = sceKernelGetProcessTimeWide();
    if (now - t_fps >= 5000000) {
      extern void posix_log_memory(void);
      SceKernelFreeMemorySizeInfo mi;
      mi.size = sizeof(mi);
      sceKernelGetFreeMemorySize(&mi);
      so_log("[fps] %.1f fps, frame %d, free user %d KB", (double)frames_fps * 1000000.0 / (double)(now - t_fps), frame,
             mi.size_user / 1024);
      posix_log_memory();
      t_fps = now;
      frames_fps = 0;
    }
    prefs_save_if_due();
  }
  audio_run = 0;
  prefs_save();
}
