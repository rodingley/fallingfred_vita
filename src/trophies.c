/* trophies.c -- the game's own achievements as PS Vita trophies.
 *
 * The game keeps each achievement it gives as a PlayerPrefs int,
 * "<player>_ACH_<id>" = 1 (BeLordLocal.SaveAchievement); prefs.c passes every
 * int it saves through trophies_pref(), and the id unlocks its trophy, the
 * moment the game gives the achievement. Achievements already in the save
 * unlock when the trophies are ready. The Android version gives none itself:
 * mods.c switches its achievements back on (ach_*) and passes each one here
 * (trophies_give).
 *
 * The pack, sce_sys/trophy/FRED00001_00/TROPHY.TRP, is made by
 * private/tools/make_trophies.py in the order of TROPHY_IDS (trophy 0 is the
 * Platinum, which the Vita gives by itself). It isn't signed, so the Vita only
 * takes it with Rinnegatamante's NoTrpDrm plugin; without the plugin, or in a
 * build without the pack, the game runs as before, without trophies.
 *
 * The trophy setup dialog is drawn over the game's first frames: gfx_swap()
 * draws vitaGL's dialogs while trophies_dialog() says it's up. */

#include <psp2/common_dialog.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/sysmodule.h>
#include <psp2common/defs.h>
#include <stdint.h>
#include <string.h>

#include "prefs.h"
#include "so_platform.h"
#include "trophies.h"

#define PACK "app0:sce_sys/trophy/FRED00001_00/TROPHY.TRP"

/* the game's achievement ids, in its own order: trophy n is TROPHY_IDS[n - 1]
 * (private/tools/make_trophies.py checks the pack against this list) */
static const char *const TROPHY_IDS[] = {
  "accordionlegs", "airhead", "armpit", "athletesfoot", "weightloss", "pegleg", "shoediscount",
  "silentapplause", "spine", "spleen", "skull", "hips", "onesided", "childsperspective",
  "fullmonty", "knee", "elbow", "scatteredpersonality", "piano", "handoff", "nohands", "bowel",
  "injuryproc1", "injuryproc2", "injuryproc3", "deepplunger1", "deepplunger2", "deepplunger3",
  "injuryproc1medium", "injuryproc2medium", "injuryproc3normal",
  "deepplunger1normal", "deepplunger2normal", "deepplunger3normal",
  "injuryproc1hard", "injuryproc2hard", "injuryproc3hard",
  "deepplunger1hard", "deepplunger2hard", "deepplunger3hard",
  "shishkebab", "piercinggonewrong",
};
#define NUM_IDS ((int)(sizeof(TROPHY_IDS) / sizeof(*TROPHY_IDS)))

/* SceNpTrophy (no header in the SDK) */
typedef struct {
  int sdkVersion;
  SceCommonDialogParam commonParam;
  int context;
  int options;
  uint8_t reserved[128];
} TrophySetupParam;

int sceNpTrophyInit(void *unk);
int sceNpTrophyCreateContext(int *context, const void *comm_id, const void *comm_sign, uint64_t options);
int sceNpTrophySetupDialogInit(TrophySetupParam *param);
int sceNpTrophySetupDialogGetStatus(void);
int sceNpTrophySetupDialogTerm(void);
int sceNpTrophyCreateHandle(int *handle);
int sceNpTrophyDestroyHandle(int handle);
int sceNpTrophyUnlockTrophy(int context, int handle, int id, int *platinum_id);
int sceNpTrophyGetTrophyUnlockState(int context, int handle, uint32_t state[4], uint32_t *count);

/* the communication id ("FRED00001", then the pack number 00) and a blank
 * signature: NoTrpDrm turns the signature check off */
static const char comm_id[12] = "FRED00001";
static const uint8_t comm_sign[160] = { 0xb9, 0xdd, 0xe1, 0x3b, 0x01, 0x00 };

enum { OFF, SETTING_UP, FINISHING, READY_SOON, READY };
static volatile int state = OFF;
static int ctx;
static uint32_t unlocked[4]; /* a bit per trophy */

/* unlocking waits on the system (and shows its notice), so a thread of its
 * own does it; the game thread only queues the ids */
#define QUEUE 64
static int queue[QUEUE];
static volatile unsigned q_in, q_out;
static SceUID q_sema = -1;

static int unlocker(SceSize args, void *argp) {
  (void)args;
  (void)argp;
  for (;;) {
    if (sceKernelWaitSema(q_sema, 1, NULL) < 0)
      return 0;
    int id = queue[q_out % QUEUE];
    q_out++;
    int handle = -1, platinum = -1;
    sceNpTrophyCreateHandle(&handle);
    int r = sceNpTrophyUnlockTrophy(ctx, handle, id, &platinum);
    sceNpTrophyDestroyHandle(handle);
    so_log("[trophy] %d %s unlocked: 0x%08X%s", id, TROPHY_IDS[id - 1], (unsigned)r,
           platinum == 0 ? ", and the Platinum" : "");
  }
}

static void unlock(int id) {
  if (state != READY || id < 1 || id > NUM_IDS)
    return;
  if (unlocked[id >> 5] & (1u << (id & 31)))
    return;
  if (q_in - q_out >= QUEUE)
    return;
  unlocked[id >> 5] |= 1u << (id & 31);
  queue[q_in % QUEUE] = id;
  q_in++;
  sceKernelSignalSema(q_sema, 1);
}

static void unlock_achievement(const char *key, int value) {
  const char *id = key ? strstr(key, "_ACH_") : NULL;
  if (value != 1 || !id)
    return;
  id += 5; /* "<player>_ACH_<id>_SENT" (sent to the game's server) doesn't match any id */
  for (int i = 0; i < NUM_IDS; i++)
    if (!strcmp(id, TROPHY_IDS[i])) {
      unlock(i + 1);
      return;
    }
}

static int ready(void) {
  int handle = -1;
  uint32_t count = 0;
  sceNpTrophyCreateHandle(&handle);
  int r = sceNpTrophyGetTrophyUnlockState(ctx, handle, unlocked, &count);
  sceNpTrophyDestroyHandle(handle);
  q_sema = sceKernelCreateSema("trophies", 0, 0, QUEUE, NULL);
  SceUID t = sceKernelCreateThread("trophies", unlocker, 0x10000100, 0x10000, 0, 0, NULL);
  if (r < 0 || q_sema < 0 || t < 0) {
    so_log("[trophy] not ready: unlock state 0x%08X, sema 0x%08X, thread 0x%08X", (unsigned)r, (unsigned)q_sema,
           (unsigned)t);
    return 0;
  }
  sceKernelStartThread(t, 0, NULL);
  int have = 0;
  for (int i = 0; i <= NUM_IDS; i++)
    have += (unlocked[i >> 5] >> (i & 31)) & 1;
  so_log("[trophy] ready: %d of %u unlocked", have, (unsigned)count); /* count: the list's size */
  return 1;
}

/* the setup dialog's end, off the game's thread: closing it and reading the
 * unlocked trophies held the main menu still for 44 + 106 ms on the frames
 * it happened (the log, 1 Dec 2026) */
static volatile int setup_status;
static int setup_end(SceSize args, void *argp) {
  (void)args;
  (void)argp;
  sceNpTrophySetupDialogTerm();
  if (setup_status == SCE_COMMON_DIALOG_STATUS_FINISHED && ready()) {
    state = READY_SOON;
  } else {
    if (setup_status != SCE_COMMON_DIALOG_STATUS_FINISHED)
      so_log("[trophy] the setup dialog ended with status %d: no trophies", setup_status);
    state = OFF;
  }
  return sceKernelExitDeleteThread(0);
}

void trophies_start(void) {
  SceIoStat st;
  if (sceIoGetstat(PACK, &st) < 0) {
    so_log("[trophy] this build has no trophies");
    return;
  }
  int r = sceSysmoduleLoadModule(SCE_SYSMODULE_NP_TROPHY);
  if (r >= 0)
    r = sceNpTrophyInit(NULL);
  if (r >= 0)
    r = sceNpTrophyCreateContext(&ctx, comm_id, comm_sign, 0);
  if (r < 0) {
    so_log("[trophy] no trophies (0x%08X): is NoTrpDrm in ur0:tai/config.txt?", (unsigned)r);
    return;
  }
  TrophySetupParam p;
  memset(&p, 0, sizeof(p));
  _sceCommonDialogSetMagicNumber(&p.commonParam);
  p.sdkVersion = PSP2_SDK_VERSION;
  p.context = ctx;
  r = sceNpTrophySetupDialogInit(&p);
  if (r < 0) {
    so_log("[trophy] the setup dialog didn't start (0x%08X)", (unsigned)r);
    return;
  }
  state = SETTING_UP;
  so_log("[trophy] setting up");
}

int trophies_dialog(void) {
  if (state == READY_SOON) { /* the achievements already in the save, on the game's thread (it owns the prefs) */
    state = READY;
    prefs_each_int(unlock_achievement);
    return 0;
  }
  if (state != SETTING_UP)
    return 0;
  int s = sceNpTrophySetupDialogGetStatus();
  if (s == SCE_COMMON_DIALOG_STATUS_RUNNING)
    return 1;
  setup_status = s;
  state = FINISHING;
  SceUID t = sceKernelCreateThread("trophy setup end", setup_end, 0x10000100, 0x10000, 0, 0, NULL);
  if (t < 0 || sceKernelStartThread(t, 0, NULL) < 0) { /* no thread: as before, here */
    sceNpTrophySetupDialogTerm();
    state = s == SCE_COMMON_DIALOG_STATUS_FINISHED && ready() ? READY_SOON : OFF;
  }
  return 0;
}

static int trophy_of(const char *id) { /* the trophy for a game's achievement id, or 0 */
  for (int i = 0; id && i < NUM_IDS; i++)
    if (!strcmp(id, TROPHY_IDS[i]))
      return i + 1;
  return 0;
}

int trophies_on(void) { return state == READY; }
/* the setup pop-up is up, or closing on its own thread: another system pop-up
 * (the updater's) must wait, the Vita shows one at a time */
int trophies_busy(void) { return state == SETTING_UP || state == FINISHING; }

int trophies_has(const char *id) {
  int n = trophy_of(id);
  return n && state == READY && (unlocked[n >> 5] & (1u << (n & 31)));
}

void trophies_give(const char *id) { unlock(trophy_of(id)); }

void trophies_pref(const char *key, int value) {
  if (key && strstr(key, "_ACH_"))
    so_log("[trophy] the game saved %s = %d%s", key, value, state == READY ? "" : " (trophies not ready)");
  if (state == READY)
    unlock_achievement(key, value);
}
