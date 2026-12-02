/* mods.c -- small changes to the game itself for the Vita, made at runtime
 * through Mono's own API (the game's files are never touched).
 *
 *   - online and paid features (shop, ads, cross-promotion, social log-in) are
 *     hidden: their objects are switched off by name a few times a second
 *     (GameObject.Find + SetActiveRecursively)
 *   - Settings: Reset progress moves to the middle once Log out is gone
 *   - online pop-ups (Running Fred ad, "rate this game") are skipped by
 *     answering the saved settings the game checks before showing them
 *   - character select: a locked character works like a locked difficulty:
 *     the button says "Locked" and tapping it says what to reach
 *   - replay screen: Share becomes Export, which records the replay into the
 *     Video app (export.c)
 *   - the characters sold in-app unlock by Hi-Score (every build, 2 Dec 2026)
 *   - tilt help: its phone pictures become rodi's PS Vita with the left stick
 *     beside it (vita_tutorial/ in the VPK, drawn by private/tools/make_vita_stick.py
 *     and make_vita_tutorial.py) and its words say to tilt the PS Vita or
 *     move the left stick (vita_lines)
 *   - main menu: the More Games corner says "Found a bug?", and its screen
 *     says how to report one (bug_*)
 *   - PS button: a run pauses, a replay stops (mods_app_paused)
 *   - START pauses a run and carries it on, and starts the game from a menu;
 *     Back carries on a paused run (mods_start, mods_back)
 *   - the left stick moves round menus where it isn't steering, L and R
 *     flip through the characters, △ asks to delete a replay
 *   - menus: the D-pad moves a highlight between the buttons, the OK button
 *     taps the one highlighted (menu_*)
 *   - achievements: the game's own, switched off in the Android version, run
 *     again as on iPhone and unlock the trophies (ach_*, trophies.c)
 */

#include <math.h>
#include <psp2/kernel/processmgr.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "export.h"
#include "mods.h"
#include "prefs.h"
#include "so_platform.h"
#include "so_util.h"
#include "stage1.h"
#include "trophies.h"

/* objects to switch off (and everything under them), by name */
static const char *const hidden[] = {
  "Psychoban",           /* More Games screen (now "Found a bug?"): its two game ads */
  "RunningFred",
  "RunningFredPopup",    /* main menu: Running Fred ad */
  "OpenFeint",           /* main menu: online scores */
  "RemoveAds",           /* main menu: "remove ads" purchase */
  "GUIRemoveAds",        /* main menu: "purchase any character" pop-up */
  "RemoveAdsPanel",
  "AdMobAndroidBanner",  /* ad banner (always loaded) */
  "AdMobAndroidManager",
  "Logout",              /* settings: Facebook/Twitter log out */
  "LogoutTxt",
  "ShareButton",         /* replays: the game's own Share (Facebook upload); */
                         /*   Export (below) answers taps on that spot instead */
  "IconsWithSave",       /* replays: the Facebook icon by Share (now Export) */
  "IconsWithoutSave",
  "ShareFacebookButton", /* replays: share on Facebook */
  "FacebookButton",
  "TwitterButton",
};

/* objects moved: on a screen (its number in the build's scene list), one
 * local coordinate (0 x, 1 y), by name or path */
static const struct { int level; const char *name; int axis; float v; } moved[] = {
  { 4, "ResetProgress", 0, 0.0f }, /* settings: centred now that Log out is gone */
  { 4, "ResetProgressTxt", 0, 0.0f },
  /* the replay's save window is laid out for a 4:3 screen and drawn to the
   * Vita's width, so its title and Close went past the top and bottom: each
   * moved in by about 23 pixels, the title above the replays and Close below
   * them (Close takes its tap area with it: the game finds it by its spot) */
  { 2, "GUISave/SaveScreen/SaveTitle", 1, 297.9f },
  { 2, "GUISave/SaveScreen/Close", 1, -257.2f },
  /* character select: the seven faces placed by hand (gaps of 130 to 135),
   * spaced evenly over the same width, the middle one in the middle; each
   * face's button and its picture behind it (the game finds a tap by the
   * button's spot, so its tap area moves with it) */
  { 11, "GUI/Options/Options/ButtonFred", 0, -397.15f },
  { 11, "GUI/Options/PortraitFred", 0, -397.15f },
  { 11, "GUI/Options/Options/ButtonDummy", 0, -264.77f },
  { 11, "GUI/Options/PortraitDummy", 0, -264.77f },
  { 11, "GUI/Options/Options/ButtonGadafi", 0, -132.38f },
  { 11, "GUI/Options/PortraitGadafi", 0, -132.38f },
  { 11, "GUI/Options/Options/ButtonOsama", 0, 0.0f },
  { 11, "GUI/Options/PortraitOsama", 0, 0.0f },
  { 11, "GUI/Options/Options/ButtonLadyGaga", 0, 132.38f },
  { 11, "GUI/Options/PortraitLadyGaga", 0, 132.38f },
  { 11, "GUI/Options/Options/ButtonMetal", 0, 264.77f },
  { 11, "GUI/Options/PortraitMetal", 0, 264.77f },
  { 11, "GUI/Options/Options/ButtonJustin", 0, 397.15f },
  { 11, "GUI/Options/PortraitJustin", 0, 397.15f },
};

/* the characters that were sold in-app, by the name the shop uses */
static const struct { const char *name; int score; const char *id; } paid[] = {
  { "Gadafi", 300, "com.dedalord.fallingfred.mgandalfi" },        /* level 3 */
  { "Osama", 600, "com.dedalord.fallingfred.ogama" },             /* Deep Plunger I */
  { "LadyGaga_Android", 900, "com.dedalord.fallingfred.blondielala" }, /* level 9 */
  { "LadyGaga", 900, "com.dedalord.fallingfred.emotikadiva" },
  { "Metal", 1200, "com.dedalord.fallingfred.outrageousb" },      /* Deep Plunger II */
  { "Justin", 1500, "com.dedalord.fallingfred.martincastor" },    /* below Deep Plunger III (1800) */
};

/* saved settings answered for the game */
int mods_pref_int(const char *key, int *v) {
  if (key && (!strcmp(key, "DontShowRF") /* Running Fred ad: "don't show again" */
              || !strcmp(key, "Rated"))) { /* "Please rate this game": already rated */
    *v = 1;
    return 1;
  }
  return 0;
}

/* ---- Mono ---- */
static void *(*m_domain_get)(void);
static void *(*m_image_loaded)(const char *name);
static void *(*m_class_from_name)(void *image, const char *ns, const char *name);
static void *(*m_method)(void *klass, const char *name, int nargs);
static void *(*m_string_new)(void *domain, const char *s);
static void *(*m_invoke)(void *method, void *obj, void **args, void **exc);
static void *(*m_field)(void *klass, const char *name);
static void (*m_get)(void *obj, void *field, void *out);
static void (*m_set)(void *obj, void *field, void *value);
static void *(*m_type_obj)(void *domain, void *type);
static void *(*m_class_type)(void *klass);
static void *(*m_obj_class)(void *obj);
static void *(*m_unbox)(void *obj);
static char *(*m_to_utf8)(void *str);
static void (*g_free_)(void *p);
static void *(*m_array_new)(void *domain, void *klass, uintptr_t n);
static void *(*m_byte_class)(void);

static void *find_m, *set_active_m, *get_transform_m, *get_lpos_m, *set_lpos_m, *find_type_m, *level_m;
/* the game's scene parameters and their lock (mods_scene_changing) */
static void *spm_type, *f_spm_locked;
static uint32_t spm_h;
static void *shop_type, *f_selection, *f_play, *f_buy, *f_buy_error, *f_error_text, *f_text;
static int ready = -1, shop_ok;

/* replay screen: "Share" becomes "Export" (export.c records the video) */
static void *t_logic, *t_text, *t_manager, *t_playpause, *t_replay;
static void *m_comp_gcic, *m_go_gcic; /* GetComponentInChildren(Type): one component, without looking round the screen */
static void *f_bar_save, *f_bar_nosave, *f_panel_events, *f_gui_camera, *f_pp_text, *f_image_mat, *f_playing;
static void *m_set_play, *m_comp_transform, *m_comp_renderer, *m_tr_pos, *m_tr_set_pos, *m_tr_scale, *m_tr_find, *m_obj_name, *m_w2s,
    *m_set_enabled, *m_shared_mat, *m_set_mat, *find_all_m;
static int replay_ok;

/* PS button (mods_app_paused) */
static void *t_pause, *m_pause, *t_game, *f_playing_replay;
/* START and Back in a run (mods_start, mods_back) */
static void *t_resume, *m_resume, *f_resume_screen, *f_pause_btn_panel;
static uint32_t st_game, st_resume; /* GC handles: this screen's GameLogic and ResumeGameButton */

/* main menu: "Found a bug?" (bug_*) */
static void *f_box_width, *m_tr_parent, *m_set_lscale, *m_instantiate, *m_set_parent, *m_refresh, *m_get_material,
    *m_set_color, *m_set_name;
static int bug_ok;

/* tilt help (see vita_tutorial) */
static void *vt_two, *vt_o3d, *vt_text, *vf_second, *vf_o3d_mat, *vm_all, *vm_name, *vm_set_name, *vm_main_tex,
    *vm_load_image, *vm_tut_instance, *vm_tut_on;
static int vita_ok;

/* the left stick's middle (see mods_tilt_center) */
static void *am_type, *am_center;
static uint32_t am_h; /* GC handle: this run's AvatarMovement */
static float tilt_center[3];
static int tilt_center_ok;

/* the D-pad and the OK button in menus (see menu_scan) */
typedef struct {
  void *obj;
  float r[4]; /* on screen: left, top, right, bottom (pixels, y down) */
  float x, y; /* its middle, where the tap goes */
  int kind;   /* 0 a button, 1 a slider, 2 the port's Export */
  int checked; /* a box ticked (the character picked) */
  void *cam;  /* its camera (for the scan's own use) */
  char cls[28], name[28];
} menu_item;
#define MENU_MAX 48
static menu_item items[MENU_MAX];
static int n_items;
static void *mn_slider, *mf_mgr_events, *mf_mgr_panels, *mf_panel_controls, *mf_io_events, *mf_sl_events, *mf_segments,
    *mm_o3d_pos, *mm_o3d_size, *mm_bar_pos, *mm_bar_size, *mm_progress, *mm_gameobject, *mm_go_active, *mm_beh_enabled,
    *lf_items, *lf_size, *mn_checkbox, *mf_checked, *mm_mat_color, *mm_tr_lscale, *mn_slot, *mf_slot_on, *mf_bar_tris, *mm_tr_count, *mm_tr_child;
static const char *(*m_class_name)(void *klass);
static void *(*m_isinst)(void *obj, void *klass);
static uint32_t (*m_gc_new)(void *obj, int pinned);
static void (*m_gc_free)(uint32_t handle);
static void *(*m_gc_get)(uint32_t handle);
static int menu_ok, pad_mode = 1, menu_next; /* menu_next: the frame of menu_frame's next scan */
extern int mods_in_game; /* below: the InGame scene is on */
static void *ex_label; /* the replay's Export word (replay_ui) */
static float touch_at[2]; /* where a finger last touched, while touch_new (mods_menu_touched) */
static int touch_new;
/* the highlighted control, and the ones it came from that a pop-up covered
 * (back to them when it goes). Only compared with what a scan finds, never
 * used themselves: they can be gone. */
static void *focus, *hist[4];
static int n_hist;

static void *mono(const char *name) { return (void *)so_symbol(&game_mods[MOD_MONO], name); }
const void *unity_fn(const char *name); /* posix.c: one of Unity's own functions, by its C# name */

static void *call0(void *m, void *obj);
static void *call1(void *m, void *obj, void *arg);
static void *find_type(void *type);
static void *m_load_level_s;
static void *load_level_by_name(void *app);
static void **all_of(void *type, uint32_t *n);

/* ---- achievements: the game's own, switched back on, as trophies ----
 * The Android version has its achievements switched off: BeLordInitializer
 * turns BeLord off at start, and AchievementsManager only listens to the
 * run's injuries (its Start) and checks distance and time (its FixedUpdate)
 * when a social network (Game Center, OpenFeint) is there. Here, as on iPhone:
 *   - its TestOffline goes on before its Start (or its Start runs again), so
 *     it listens to the fractures, amputations and spikes itself;
 *   - its FixedUpdate's checks run here every frame (Deep Plunger: 600, 1200,
 *     1800 m; Injury Procrastinator: 60, 120, 180 s unhurt; by difficulty).
 *     The game's code skips Injury Procrastinator II on Normal and Hard (its
 *     names are there, its call isn't); here they are given like the rest, so
 *     the Platinum can be had;
 *   - each one the game gives unlocks its trophy (trophies.c), and the Vita's
 *     trophy notice is the only one: the game's own pop-up (AchievementPopup)
 *     is switched off, as Vita games show none of their own. Injury ones
 *     unlocked already go in the manager's `achieved` list when the run
 *     starts, so the game doesn't give them again.
 * Only with trophies (the own-Vita build with NoTrpDrm): without them the
 * game stays as the Android version is. */
static const char *const ach_injury[] = {
  "AccordionLegs", "AirHead", "Armpit", "AthleteFoot", "ExtremeWeightLoss", "PegLeg", "ShoeDiscount",
  "SilentApplause", "WanderingSpine", "Spleenectomy", "SkullFracture", "GrannyHips", "OneSided",
  "ChildPerspective", "FullMonty", "PulverizedKnee", "Elbow", "ScatteredPersonality", "PianoLessons",
  "Handoff", "NoHands", "ExposedBowel", "ShishKebab", "Piercing",
};
#define ACH_INJ ((int)(sizeof(ach_injury) / sizeof(*ach_injury)))
static void *ac_type, *ac_test, *ac_list, *ac_avatar, *ac_logic, *ac_replay, *ac_tutorial, *ac_start, *ac_popup,
    *ac_meters, *ac_hit, *ac_level, *ac_tut_m, *ac_l_count, *ac_l_item, *ac_l_add;
static void *ac_inj_name[ACH_INJ], *ac_inj_id[ACH_INJ];
static void *ac_tier[2][3][3][4]; /* [distance, unhurt][I, II, III][Easy, Normal, Hard][Name, Desc, Icon, Id] */
static void *ac_flag[2][3];       /* deepPlunger1..3, injuryProc1..3: given this run */
static int ach_ok, ach_started, ach_seen;
static uint32_t ach_h; /* GC handle: this run's AchievementsManager */

static int ach_setup(void *cs, void *logic) {
  void *c = m_class_from_name(cs, "", "AchievementsManager");
  void *av = m_class_from_name(cs, "", "AvatarMovement");
  void *tm = m_class_from_name(cs, "", "TutorialManager");
  void *pop = m_class_from_name(cs, "", "AchievementPopup");
  if (!c || !av || !tm || !pop || !logic)
    return 0;
  ac_popup = m_type_obj(m_domain_get(), m_class_type(pop));
  ac_type = m_type_obj(m_domain_get(), m_class_type(c));
  ac_test = m_field(c, "TestOffline");
  ac_list = m_field(c, "achieved");
  ac_avatar = m_field(c, "avatar");
  ac_logic = m_field(c, "logic");
  ac_replay = m_field(c, "replayManager");
  ac_tutorial = m_field(c, "tutorial");
  ac_start = m_method(c, "Start", 0);
  ac_meters = m_field(av, "Meters");
  ac_hit = m_field(av, "LastTimeHit");
  ac_level = m_field(logic, "level");
  ac_tut_m = m_method(tm, "get_Tutorial", 0);
  int ok = ac_type && ac_test && ac_list && ac_avatar && ac_logic && ac_replay && ac_tutorial && ac_start && ac_popup &&
           ac_meters && ac_hit && ac_level && ac_tut_m && f_playing && m_set_enabled && find_all_m;
  char n[64];
  for (int i = 0; i < ACH_INJ; i++) {
    snprintf(n, sizeof(n), "%sName", ach_injury[i]);
    ac_inj_name[i] = m_field(c, n);
    snprintf(n, sizeof(n), "%sId", ach_injury[i]);
    ac_inj_id[i] = m_field(c, n);
    ok = ok && ac_inj_name[i] && ac_inj_id[i];
  }
  static const char *const kind[2] = { "DeepPlunger", "InjuryProc" }, *const lvl[3] = { "", "Normal", "Hard" },
                           *const part[4] = { "Name", "Desc", "Icon", "Id" };
  for (int k = 0; k < 2; k++)
    for (int t = 0; t < 3; t++) {
      snprintf(n, sizeof(n), "%s%d", k ? "injuryProc" : "deepPlunger", t + 1);
      ac_flag[k][t] = m_field(c, n);
      ok = ok && ac_flag[k][t];
      for (int l = 0; l < 3; l++)
        for (int p = 0; p < 4; p++) {
          snprintf(n, sizeof(n), "%s%d%s%s", kind[k], t + 1, lvl[l], part[p]);
          ac_tier[k][t][l][p] = m_field(c, n);
          ok = ok && ac_tier[k][t][l][p];
        }
    }
  return ok;
}

static char *ach_text(void *obj, void *field) { /* a string field, as UTF-8 (g_free_ it) */
  void *s = NULL;
  m_get(obj, field, &s);
  return s ? m_to_utf8(s) : NULL;
}

static int ach_count(void *list) {
  void *r = call0(ac_l_count, list);
  return r ? *(int32_t *)m_unbox(r) : 0;
}

/* a new run's manager: names of the injury ones unlocked already go in its list */
static void ach_prefill(void *am, void *list) {
  void *cls = m_obj_class(list);
  ac_l_count = m_method(cls, "get_Count", 0);
  ac_l_item = m_method(cls, "get_Item", 1);
  ac_l_add = m_method(cls, "Add", 1);
  if (!ac_l_count || !ac_l_item || !ac_l_add)
    return;
  int n = 0;
  for (int i = 0; i < ACH_INJ; i++) {
    char *id = ach_text(am, ac_inj_id[i]);
    if (id && trophies_has(id)) {
      void *name = NULL;
      m_get(am, ac_inj_name[i], &name);
      if (name) {
        call1(ac_l_add, list, name);
        n++;
      }
    }
    g_free_(id);
  }
  ach_seen = ach_count(list);
  so_log("[trophy] a run starts: %d injury trophies unlocked already", n);
}

/* what the manager gave itself (the injuries): its list grew */
static void ach_poll(void *am, void *list) {
  int c = ach_count(list);
  for (int32_t i = ach_seen; i < c; i++) {
    int32_t at = i;
    void *s = call1(ac_l_item, list, &at);
    char *name = s ? m_to_utf8(s) : NULL;
    for (int j = 0; name && j < ACH_INJ; j++) {
      char *nm = ach_text(am, ac_inj_name[j]);
      if (nm && !strcmp(nm, name)) {
        char *id = ach_text(am, ac_inj_id[j]);
        so_log("[trophy] the game gave %s (%s)", name, id ? id : "?");
        if (id)
          trophies_give(id);
        g_free_(id);
        g_free_(nm);
        break;
      }
      g_free_(nm);
    }
    g_free_(name);
  }
  ach_seen = c;
}

static void ach_give(void *am, int k, int t, int l) {
  char *id = ach_text(am, ac_tier[k][t][l][3]);
  if (!id)
    return;
  so_log("[trophy] the game gave %s", id);
  trophies_give(id);
  g_free_(id);
}

/* the game's own achievement pop-up: off (it would queue, never show) */
static void ach_popup_off(void) {
  uint32_t n = 0;
  void **pops = all_of(ac_popup, &n);
  for (uint32_t i = 0; pops && i < n; i++) {
    uint8_t off = 0;
    call1(m_set_enabled, pops[i], &off);
  }
}

/* AchievementsManager.FixedUpdate's checks, as the game makes them on iPhone */
static void ach_checks(void *am) {
  void *rm = NULL, *tut = NULL, *av = NULL, *lg = NULL;
  uint8_t playing = 0;
  m_get(am, ac_replay, &rm);
  if (rm)
    m_get(rm, f_playing, &playing);
  if (playing)
    return;
  m_get(am, ac_tutorial, &tut);
  void *b = tut ? call0(ac_tut_m, tut) : NULL;
  if (b && *(uint8_t *)m_unbox(b))
    return;
  m_get(am, ac_avatar, &av);
  m_get(am, ac_logic, &lg);
  if (!av || !lg)
    return;
  char *level = ach_text(lg, ac_level);
  int l = !level ? -1 : !strcmp(level, "Easy") ? 0 : !strcmp(level, "Medium") ? 1 : !strcmp(level, "Hard") ? 2 : -1;
  g_free_(level);
  float v[2] = { 0, 0 };
  m_get(av, ac_meters, &v[0]);
  m_get(av, ac_hit, &v[1]);
  static const float need[2][3] = { { 600, 1200, 1800 }, { 60, 120, 180 } };
  for (int k = 0; k < 2; k++)
    for (int t = 0; t < 3; t++) { /* the first of the three not given yet whose mark is reached */
      uint8_t given = 0;
      m_get(am, ac_flag[k][t], &given);
      if (given || v[k] < need[k][t])
        continue;
      if (l >= 0) {
        ach_give(am, k, t, l);
        given = 1;
        m_set(am, ac_flag[k][t], &given);
      }
      break;
    }
}

/* this run's manager, new: TestOffline on, the unlocked ones in its list */
static void ach_new(void *am) {
  if (ach_h)
    m_gc_free(ach_h);
  ach_h = m_gc_new(am, 0);
  uint8_t on = 1;
  m_set(am, ac_test, &on);
  ach_started = 0;
  ach_seen = 0;
  void *list = NULL;
  m_get(am, ac_list, &list);
  if (list)
    ach_prefill(am, list);
}

static int ach_retry;
static void ach_frame(int frame, int new_screen) {
  if (!trophies_on())
    return;
  /* the manager is looked for on a new screen; then once a second it's only
   * asked whether it's still there (Reset Game loads the screen again under
   * the same number). FindObjectOfType costs a few milliseconds in a run. */
  void *am = ach_h ? m_gc_get(ach_h) : NULL;
  if (new_screen || (!am && frame >= ach_retry) || (am && frame % 60 == 0 && !call0(m_comp_transform, am))) {
    ach_retry = frame + 60;
    void *found = find_type(ac_type);
    if (!found)
      return;
    ach_popup_off();
    if (found != am) {
      ach_new(found);
      am = found; /* on: its Start goes in this frame, the screen's first (long) one, not the first one shown */
    }
  }
  if (!am)
    return;
  void *list = NULL;
  m_get(am, ac_list, &list);
  if (!list || !ac_l_count)
    return;
  /* a replay gives nothing (its injuries and distance are the old run's) */
  void *g = st_game ? m_gc_get(st_game) : NULL;
  if (!g)
    return; /* this screen's GameLogic isn't known yet (stick_frame): a replay can't be told from a run */
  uint8_t replay = 0;
  if (f_playing_replay)
    m_get(g, f_playing_replay, &replay);
  if (replay) {
    ach_seen = ach_count(list);
    return;
  }
  if (!ach_started) { /* its Start ran before TestOffline went on: run it again */
    void *lg = NULL;
    m_get(am, ac_logic, &lg);
    if (!lg) {
      call0(ac_start, am);
      so_log("[trophy] the run's achievements listen now (Start again)");
    } else {
      so_log("[trophy] the run's achievements listen now");
    }
    ach_started = 1;
  }
  ach_poll(am, list);
  ach_checks(am);
}


/* ---- a run's level pieces: more walls, made while the run loads ----
 * The game keeps its level pieces in pools (GameObjectPool), filled while a
 * run loads; when one runs out mid-run it makes another right then
 * ("Creating GameObjects in runtime!"). The walls' did, two or three times a
 * run, adding 15 ms to a frame that already took 30, and the floor's seven
 * times in a row at a level's end. Six more of each wall and eight more
 * floors are made with the run's loading instead, the way the game makes
 * them (GameObjectPool.Instanciate), so the pools don't run out. */
static void *lf_type, *lf_pools, *lf_types, *gp_inst, *gp_objects;

/* ---- a run's level pieces parked, not switched off ----
 * The game keeps its level pieces in pools (GameObjectPool): a piece going back
 * into its pool is switched off (SetActiveRecursively(false)), and switched on
 * again when it's used. Switching one on costs 9 to 43 ms on the Vita (a wall
 * 14.5, a floor 9, an obstacle 15 to 43: nearly all of it their colliders),
 * while moving a piece that stays on costs 0.03 ms. So a pooled piece stays on
 * and is parked far below the shaft instead, out of the camera's view and out
 * of Fred's way, with its scripts and sounds (every Behaviour that was on)
 * switched off while it waits, so nothing of it runs or plays. When the game
 * switches it on again, those are switched back on, which calls their OnEnable
 * as switching the piece on does (the obstacles reset themselves there), and
 * the game's own switch-on still runs for any part the game had switched off
 * (cheap: the parts already on are skipped). The game moves it into place right
 * after (LevelFactory sets every new piece's position), as it does now. The pool
 * only keeps a list; it never asks whether a piece is on. A piece with a
 * Rigidbody (one that moves by physics) is switched off as the game does. */
#define PARK_MAX 512
#define PARK_BEH 24
#define PARK_BODIES 8
static struct park {
  void *go;                 /* the piece (compared only, never read) */
  uint32_t goh;             /* ...held by a GC handle, so its address isn't reused while listed */
  int n;                    /* Behaviours switched off here */
  uint32_t beh[PARK_BEH];   /* ...held by GC handles */
  int nb;                   /* physics bodies held still here (made kinematic while it waits) */
  uint32_t body[PARK_BODIES];
} parked[PARK_MAX];
static void *t_behaviour, *t_body, *m_go_gcics, *m_beh_on, *m_obj_exists, *m_body_kin, *t_transform, *m_body_set_kin,
    *m_body_vel, *m_body_spin, *t_joint_p, *t_stake;
static int park_ok, park_n;

/* whether the game moves a physics body itself (kinematic): 1, 0, or -1 when
 * it can't be told. Rigidbody.isKinematic's C# getter is stripped from this
 * game's UnityEngine.dll (calling it crashed Mono, 1 Dec 2026), so Unity's own
 * function is called */
static int (*u_rb_get_kin)(void *);
static int body_kin(void *b) {
  return b && u_rb_get_kin ? (u_rb_get_kin(b) & 0xff) != 0 : -1;
}

static int park_find(void *go) {
  for (int i = 0; i < park_n; i++)
    if (parked[i].go == go)
      return i;
  return -1;
}

static void park_drop(int i, int restart) { /* restart: switch its Behaviours on again */
  for (int k = 0; k < parked[i].nb; k++) { /* its physics free again, still (as switched on afresh) */
    void *b = m_gc_get(parked[i].body[k]);
    if (b) {
      uint8_t off = 0;
      float zero[3] = { 0, 0, 0 };
      call1(m_body_set_kin, b, &off);
      call1(m_body_vel, b, zero);
      call1(m_body_spin, b, zero);
    }
    m_gc_free(parked[i].body[k]);
  }
  for (int k = 0; k < parked[i].n; k++) {
    void *b = m_gc_get(parked[i].beh[k]);
    if (b && restart) {
      uint8_t on = 1;
      call1(m_set_enabled, b, &on);
    }
    m_gc_free(parked[i].beh[k]);
  }
  m_gc_free(parked[i].goh);
  parked[i] = parked[--park_n];
}

static int loaded_level(void);
static void mods_park_purge(void);

/* pieces the game has destroyed (a new run loads its scene again) leave the lists */
/* the game's OnGUI scripts (CameraFade, GameLogic, ReplayButton, ReplayInit,
 * FrameCounter, MainMenuManager) draw with GUI.DrawTexture, Box, Button and
 * Label only (read from the game's code), never GUILayout: so Unity's layout
 * pass for them is skipped (MonoBehaviour.useGUILayout off). It ran every frame
 * and made garbage (GUILayoutUtility.Begin, in the slow frames' samples),
 * which brought the 20-29 ms collections every few seconds (1 Dec 2026).
 * What they draw is the same */
static void (*u_use_layout)(void *, uint32_t);
static const char *const gui_classes[] = { "CameraFade", "GameLogic", "ReplayButton", "ReplayInit", "FrameCounter",
                                           "MainMenuManager" };
#define N_GUI (sizeof(gui_classes) / sizeof(gui_classes[0]))
static void *t_gui[N_GUI];
static void gui_no_layout(void) {
  if (!u_use_layout)
    return;
  int n_off = 0;
  for (unsigned t = 0; t < N_GUI; t++) {
    uint32_t n = 0;
    void **all = t_gui[t] ? all_of(t_gui[t], &n) : NULL;
    for (uint32_t i = 0; all && i < n; i++)
      if (all[i]) {
        u_use_layout(all[i], 0);
        n_off++;
      }
  }
}

/* Each run's share buttons (InGame.unity: one Twitter, three Facebook) put
 * callbacks on BeLordSocial's static Facebook and Twitter events in Start
 * and never take them off, so every finished run stayed in memory through
 * them: a button holds its run's ReplayManager, which holds the LevelFactory
 * and its pieces (about 1.7 MB a run; a collection in a run took 20 ms in the
 * first run and 32 ms by the fourth, 2 Dec 2026). Only Facebook and Twitter
 * raise those events, and the port leaves them out, so on each screen that
 * isn't a run they are emptied (the game checks for none before raising one) */
static void *soc_vt, *soc_f[24];
static int soc_n;
static void social_setup(void *cs) {
  void *k = cs ? m_class_from_name(cs, "", "BeLordSocial") : NULL;
  void *(*fields)(void *, void **) = mono("mono_class_get_fields");
  const char *(*fname)(void *) = mono("mono_field_get_name");
  uint32_t (*fflags)(void *) = mono("mono_field_get_flags");
  void *(*vtable)(void *, void *) = mono("mono_class_vtable");
  void *it = NULL, *f;
  while (k && fields && fname && fflags && soc_n < 24 && (f = fields(k, &it))) {
    const char *n = fname(f);
    if ((fflags(f) & 0x10) && n && (!strncmp(n, "facebook", 8) || !strncmp(n, "twitter", 7))) /* static */
      soc_f[soc_n++] = f;
  }
  soc_vt = k && vtable ? vtable(m_domain_get(), k) : NULL;
  so_log("[mods] share callbacks emptied after each run: %s (%d events)", soc_vt && soc_n ? "yes" : "NO", soc_n);
}
static void social_empty(void) {
  void (*sget)(void *, void *, void *) = mono("mono_field_static_get_value");
  void (*sset)(void *, void *, void *) = mono("mono_field_static_set_value");
  if (!soc_vt || !sget || !sset)
    return;
  int n = 0;
  for (int i = 0; i < soc_n; i++) {
    void *d = NULL;
    sget(soc_vt, soc_f[i], &d);
    if (d) /* a reference field takes the object itself (here none), not its address: the address made
            * the field point at the stack, and the next run's buttons crashed adding to it (2 Dec 2026) */
      sset(soc_vt, soc_f[i], NULL), n++;
  }
  if (n)
    so_log("[mem] share callbacks emptied: %d events held finished runs' buttons", n);
}

static void mods_park_purge(void) {
  for (int i = park_n - 1; i >= 0; i--) {
    void *g = m_gc_get(parked[i].goh);
    void *r = g ? call1(m_obj_exists, NULL, g) : NULL;
    if (!r || !*(uint8_t *)m_unbox(r))
      park_drop(i, 0);
  }
}

static int park_piece(const char *c) {
  return !strncmp(c, "wall-", 5) || !strncmp(c, "Grid(", 5) || !strncmp(c, "Floor(", 6) || !strncmp(c, "obstacle-", 9);
}

/* a letter goes: the game takes away the oldest letter as soon as it is
 * above Fred's middle (his hips: LevelFactory.FixedUpdate), before that
 * step's touches are counted, so one he reached with his head, a raised hand
 * or a limb just getting there vanished without counting (rodi, 29 Nov 2026,
 * the log showed it: none was within the game's 1 s rule). So when one goes,
 * if any part of Fred touches it or is in its way as it passes him (his
 * parts above it, across from it), it is counted through the game's own
 * AvatarMovement.OnLetterCollected: its pop-up, its sound and its 1 s rule,
 * which also keeps a letter he really picked up from counting twice */
/* the game's pool takes a letter back each time a part of Fred touches it
 * (GameObjectPool.Recycle adds it to its list with no check), several times
 * in one step when several parts touch it (the log: up to 7), so the list
 * held one letter many times and handed it out again while it was still
 * falling towards Fred: it jumped to its new place, and the letter he was
 * going for was gone (rodi, 29 Nov 2026). After the frame, the extra copies
 * come off the list: one is kept, or none if it's already back in play */
#define TWICE_MAX 16
static uint32_t twice_h[TWICE_MAX];
static int n_twice;
static void *m_go_active;

static void letter_twice(void *go) {
  for (int i = 0; i < n_twice; i++)
    if (m_gc_get(twice_h[i]) == go)
      return;
  if (n_twice < TWICE_MAX)
    twice_h[n_twice++] = m_gc_new(go, 0);
}

static void letters_shelf(void) {
  static void *t_item, *f_manager, *f_type, *f_pools, *f_objects;
  if (!t_item) {
    void *cs = m_image_loaded("Assembly-CSharp");
    void *fi = cs ? m_class_from_name(cs, "", "FredItem") : NULL, *im = cs ? m_class_from_name(cs, "", "ItemManager") : NULL;
    void *gp = cs ? m_class_from_name(cs, "", "GameObjectPool") : NULL;
    t_item = fi ? m_type_obj(m_domain_get(), m_class_type(fi)) : NULL;
    f_manager = fi ? m_field(fi, "Manager") : NULL;
    f_type = fi ? m_field(fi, "Type") : NULL;
    f_pools = im ? m_field(im, "pools") : NULL;
    f_objects = gp ? m_field(gp, "objects") : NULL;
  }
  for (int t = 0; t < n_twice; t++) {
    void *go = m_gc_get(twice_h[t]);
    void *item = go && t_item && m_go_gcic ? call1(m_go_gcic, go, t_item) : NULL;
    void *mgr = NULL, *type = NULL, *pools = NULL, *pool = NULL, *list = NULL;
    if (item && f_manager && f_type && f_pools && f_objects) {
      m_get(item, f_manager, &mgr);
      m_get(item, f_type, &type);
    }
    if (mgr && type)
      m_get(mgr, f_pools, &pools);
    void *m_dget = pools ? m_method(m_obj_class(pools), "get_Item", 1) : NULL;
    pool = m_dget ? call1(m_dget, pools, type) : NULL;
    if (pool)
      m_get(pool, f_objects, &list);
    void *lc = list ? m_obj_class(list) : NULL;
    void *m_count = lc ? m_method(lc, "get_Count", 0) : NULL, *m_at = lc ? m_method(lc, "get_Item", 1) : NULL;
    void *m_del = lc ? m_method(lc, "RemoveAt", 1) : NULL;
    if (m_count && m_at && m_del) {
      void *cb = call0(m_count, list), *act = call0(m_go_active, go);
      int32_t n = cb ? *(int32_t *)m_unbox(cb) : 0, copies = 0, removed = 0;
      for (int32_t i = 0; i < n; i++)
        copies += call1(m_at, list, &i) == go;
      int keep = act && *(uint8_t *)m_unbox(act) ? 0 : 1; /* back in play: none on the shelf */
      for (int32_t i = n - 1; i >= 0 && copies - removed > keep; i--)
        if (call1(m_at, list, &i) == go) {
          call1(m_del, list, &i);
          removed++;
        }
    }
    m_gc_free(twice_h[t]);
  }
  n_twice = 0;
}

#define LIMBS_MAX 24
static uint32_t limb_h[LIMBS_MAX];
static int n_limbs;
static void *limbs_for; /* the AvatarMovement they belong to (compared only) */

static int bounds_of(void *m_col, void *m_bnd, void *obj, float b[6]) { /* centre xyz, extents xyz */
  void *col = obj ? call0(m_col, obj) : NULL, *bx = col ? call0(m_bnd, col) : NULL;
  if (!bx)
    return 0;
  memcpy(b, m_unbox(bx), 6 * sizeof(float));
  return 1;
}

static void letter_gone(void *go, void *name, char l) {
  static void *f_got, *f_when, *m_time, *m_collected, *m_go_col, *m_comp_col, *m_bounds, *t_member;
  void *am = m_gc_get(am_h), *cs = m_image_loaded("Assembly-CSharp");
  if (!f_got && cs) {
    void *amc = m_class_from_name(cs, "", "AvatarMovement"), *mbc = m_class_from_name(cs, "", "MemberBehaviour");
    void *ue = m_image_loaded("UnityEngine");
    void *tc = ue ? m_class_from_name(ue, "UnityEngine", "Time") : NULL;
    void *goc = ue ? m_class_from_name(ue, "UnityEngine", "GameObject") : NULL;
    void *cc = ue ? m_class_from_name(ue, "UnityEngine", "Component") : NULL;
    void *colc = ue ? m_class_from_name(ue, "UnityEngine", "Collider") : NULL;
    f_got = amc ? m_field(amc, "lettersCollected") : NULL;
    f_when = amc ? m_field(amc, "lastLetterCollectedTime") : NULL;
    m_collected = amc ? m_method(amc, "OnLetterCollected", 1) : NULL;
    m_time = tc ? m_method(tc, "get_time", 0) : NULL;
    m_go_col = goc ? m_method(goc, "get_collider", 0) : NULL;
    m_comp_col = cc ? m_method(cc, "get_collider", 0) : NULL;
    m_bounds = colc ? m_method(colc, "get_bounds", 0) : NULL;
    t_member = mbc ? m_type_obj(m_domain_get(), m_class_type(mbc)) : NULL;
    so_log("[letter] counted when Fred is on it: %s", f_got && f_when && m_collected && m_go_col && m_comp_col &&
           m_bounds && t_member ? "yes" : "NO");
  }
  if (!am || !f_got || !f_when || !m_collected || !m_go_col || !m_comp_col || !m_bounds || !t_member)
    return;
  if (limbs_for != am) { /* this run's parts of Fred */
    for (int i = 0; i < n_limbs; i++)
      m_gc_free(limb_h[i]);
    n_limbs = 0;
    uint32_t n = 0;
    void **arr = all_of(t_member, &n);
    for (uint32_t i = 0; arr && i < n && n_limbs < LIMBS_MAX; i++)
      limb_h[n_limbs++] = m_gc_new(arr[i], 0);
    limbs_for = am;
  }
  int32_t got = 0;
  float when = 0, lb[6], mb[6];
  m_get(am, f_got, &got);
  m_get(am, f_when, &when);
  void *tb = m_time ? call0(m_time, NULL) : NULL;
  float now = tb ? *(float *)m_unbox(tb) : -1;
  int on_it = 0;
  lb[0] = lb[1] = lb[2] = 0;
  if (bounds_of(m_go_col, m_bounds, go, lb)) {
    float r = lb[3] > lb[5] ? lb[3] : lb[5], lo = 1e30f, hi = -1e30f;
    for (int i = 0; i < n_limbs; i++) { /* how far Fred reaches, top to bottom */
      void *limb = m_gc_get(limb_h[i]);
      if (limb && bounds_of(m_comp_col, m_bounds, limb, mb)) {
        lo = mb[1] - mb[4] < lo ? mb[1] - mb[4] : lo;
        hi = mb[1] + mb[4] > hi ? mb[1] + mb[4] : hi;
      }
    }
    /* only a letter level with him: the end of a run takes away every letter
     * left, and those below him (not reached yet) don't count */
    for (int i = 0; i < n_limbs && !on_it && lb[1] + r >= lo && lb[1] - r <= hi; i++) {
      void *limb = m_gc_get(limb_h[i]);
      if (!limb || !bounds_of(m_comp_col, m_bounds, limb, mb))
        continue;
      float dx = lb[0] - mb[0], dz = lb[2] - mb[2];
      dx = dx < 0 ? -dx : dx;
      dz = dz < 0 ? -dz : dz;
      /* across from it (sideways and in depth), and reaching up to it or above */
      on_it = dx <= mb[3] + r && dz <= mb[5] + r && mb[1] + mb[4] >= lb[1] - r;
    }
  }
  if (on_it && now - when >= 1.0f) /* else the game took it (or would ignore it: its 1 s rule) */
    call1(m_collected, am, name);
}

int mods_set_active(void *go, uint32_t on, void (*real)(void *, uint32_t)) {
  if (!park_ok || !go)
    return 0;
  int i = park_find(go);
  if (on & 0xff) {
    if (i < 0)
      return 0;
    /* the game's own switch-on only when a part of it is off: on a piece that
     * is all on it still took 29 to 90 ms, as long as switching it on from off
     * (the log, 1 Dec 2026), so parking saved nothing when a piece came back */
    int all_on = 1;
    if (t_transform) {
      uint8_t yes = 1, no = 0;
      void *exc = NULL, *a1[2] = { t_transform, &yes }, *a2[2] = { t_transform, &no };
      void *every = m_invoke(m_go_gcics, go, a1, &exc), *on_ = exc ? NULL : m_invoke(m_go_gcics, go, a2, &exc);
      all_on = every && on_ && !exc && ((uint32_t *)every)[3] == ((uint32_t *)on_)[3];
    }
    if (!all_on)
      real(go, 1); /* the parts the game had switched off */
    park_drop(i, 1); /* its scripts and sounds on again: their OnEnable, as the game's switch-on */
    return 1;
  }
  if (i >= 0)
    return 1; /* already parked: it stays so (held by its handle, so it is the same piece) */
  if (park_n >= PARK_MAX)
    mods_park_purge();
  void *s = call0(m_obj_name, go);
  char *c = s ? m_to_utf8(s) : NULL;
  int piece = c && park_piece(c);
  if (c && c[0] && !c[1] && strchr("FRED", c[0])) {
    void *act = m_go_active ? call0(m_go_active, go) : NULL;
    if (act && !*(uint8_t *)m_unbox(act))
      letter_twice(go); /* already put back: the pool's extra copy is taken off after the frame */
    else if (am_h)
      letter_gone(go, s, c[0]); /* a letter goes: counted if Fred is on it */
  }
  g_free_(c);
  /* only the run's scene (InGame): menus are left exactly as the game does
   * them. Asked of the scene itself, not mods_in_game (set a frame later), so
   * the pieces the run's pools make while it loads are parked too */
  if (!piece || loaded_level() != 2 || park_n >= PARK_MAX)
    return 0;
  /* pieces with physics bodies (10 obstacles, 1 to 6 bodies each, no joints:
   * the log, 1 Dec 2026) are parked too: each body the game doesn't move
   * itself is held still (kinematic) while the piece waits, and freed again,
   * with no speed or spin, when it comes back, as when switched on afresh.
   * One with joints is switched off as the game does (bodies joined to each
   * other could be pulled about by the move) */
  if (t_stake && call1(m_go_gcic, go, t_stake)) /* Fred can be joined to a stake (MemberBehaviour adds the */
    return 0;                                      /* joint on his part, Stake.OnDisable doesn't free it) */
  uint8_t no_ = 0;
  void *ea = NULL, *aj[2] = { t_joint_p, &no_ }, *ab[2] = { t_body, &no_ };
  void *joints = t_joint_p ? m_invoke(m_go_gcics, go, aj, &ea) : NULL;
  if (ea || (joints && ((uint32_t *)joints)[3]))
    return 0;
  ea = NULL;
  void *bodies = m_invoke(m_go_gcics, go, ab, &ea);
  uint32_t nbodies = bodies && !ea ? ((uint32_t *)bodies)[3] : 0;
  if (ea || nbodies > PARK_BODIES || (nbodies && !(m_body_set_kin && m_body_vel && m_body_spin && u_rb_get_kin)))
    return 0;
  void *tr = call0(get_transform_m, go);
  uint8_t no = 0;
  void *exc = NULL, *args[2] = { t_behaviour, &no };
  void *arr = tr ? m_invoke(m_go_gcics, go, args, &exc) : NULL;
  uint32_t n = arr && !exc ? ((uint32_t *)arr)[3] : 0; /* MonoArray: vtable, sync, bounds, length, items */
  if (!arr || exc || n > PARK_BEH)
    return 0;
  struct park *p = &parked[park_n];
  p->go = go;
  p->goh = m_gc_new(go, 0);
  p->n = 0;
  p->nb = 0;
  for (uint32_t k = 0; k < nbodies; k++) {
    void *b = ((void **)bodies)[4 + k];
    if (body_kin(b) == 0) {
      uint8_t yes = 1;
      call1(m_body_set_kin, b, &yes);
      p->body[p->nb++] = m_gc_new(b, 0);
    }
  }
  for (uint32_t k = 0; k < n; k++) {
    void *b = ((void **)arr)[4 + k];
    void *r = b ? call0(m_beh_on, b) : NULL;
    if (r && *(uint8_t *)m_unbox(r)) {
      call1(m_set_enabled, b, &no);
      p->beh[p->n++] = m_gc_new(b, 0);
    }
  }
  /* each piece waits in a spot of its own, 1000 apart: all at one spot, every
   * parked piece's colliders overlapped every other's, and the physics went
   * through those overlaps each step (taking the colliders out made each
   * step 2.3 ms quicker, but switching them back on cost 2 to 21 ms a piece,
   * the log, 1 Dec 2026) */
  static unsigned park_spot;
  float far[3] = { (float)((int)(park_spot++ % 512u) - 256) * 1000.0f, -100000.0f, 0.0f };
  call1(m_tr_set_pos, tr, far);
  park_n++;
  return 1;
}

/* code compiled before it's needed: Mono compiles each method the first time
 * it runs, so the first hit of a run cost 76 ms (33 ms later) and the first
 * character switch 89 ms. The menus' code is compiled while the game starts,
 * the run's while the first run loads (compiling it all at start held the
 * main menu still for 1.4 s, 29 Nov 2026) */
static const char *const warm_run[] = {
    "MemberBehaviour", "AvatarMovement", "GlobalDispatcher", "DecalsFactory", "GameObjectPool", "ItemManager",
    "LevelFactory", "SplatBehaviour", "BloodBehaviour", "FredItem", "GameLogic", "Star", "Blades", "Saw",
    "Grinder", "FireTubes", "Stake", "Helix", "Beam", "BlinkingLight", "MaterialAnim", "RandomRotation",
    "SmoothRotate", "Billboard", "Follow", "ScoreGUI", "KOGUI", "MemberGUI", "HealthRestoredGUI", "SpeedUpGUI",
    "LettersGUI", "NormalModeGUI", "HardModeGUI", "AchievementsManager", "AchievementPopup", "Stats",
    "ReplayManager", "SMAudioSource", "SoundManager", "Detonator", "DetonatorComponent", "DetonatorBurstEmitter",
    "DetonatorCloudRing", "DetonatorFireball", "DetonatorForce", "DetonatorGlow", "DetonatorHeatwave",
    "DetonatorLight", "DetonatorShockwave", "DetonatorSmoke", "DetonatorSound", "DetonatorSparks",
    "DetonatorSpray", "UnityEngine.Collision", "UnityEngine.ContactPoint", NULL,
};
static const char *const warm_menu[] = {
    "AvatarOptions", "AvatarCheckbox", "BuyAvatarButton", "GUI3DOption", "GUI3DCheckbox", "GUI3DManager",
    "GUI3DPanel", "GUI3DText", "GUI3DObject", "GUI3DInteractiveObject", "GUI3DButton", "GUI3DSlider",
    "GUI3DProgressBar", "MainMenuManager", "PopupManager", "SettingsManager", "LevelUnlocker", "BeLordInApp",
    /* what a press that changes screen runs (fading the sound and picture out,
     * loading the next one): compiled on the first such press, 27-35 ms in
     * GUI3DManager.Update, which the sampler found inside Mono's compiler under
     * SoundManager.FadeOutAll, SceneLoader.LoadScene and CameraFade.FadeOut
     * (2 Dec 2026) */
    "SceneLoader", "CameraFade", "SoundManager", "NewGameButton", "SceneParamsManager", "SoundList",
    "FadeAudioSource", NULL,
};

/* the game's purchase check (BeLordInApp.Encrypt, an MD5 of the item and the
 * device's id) run once while a screen loads: the first time it ran was when a
 * paid character was picked, 87 ms (its code and the cryptography it uses
 * compiled then, 1 Dec 2026). It only works out a string: nothing is bought,
 * saved or sent */
static void warm_purchase_check(void) {
  void *cs = m_image_loaded("Assembly-CSharp"), *k = cs ? m_class_from_name(cs, "", "BeLordInApp") : NULL;
  void *inst_m = k ? m_method(k, "get_Instance", 0) : NULL, *enc = k ? m_method(k, "Encrypt", 1) : NULL;
  void *inst = inst_m ? call0(inst_m, NULL) : NULL;
  uint64_t t0 = sceKernelGetProcessTimeWide();
  void *r = inst && enc ? call1(enc, inst, m_string_new(m_domain_get(), "warm")) : NULL;
  so_log("[mods] purchase check run once: %s, %d ms", r ? "yes" : "NO", (int)((sceKernelGetProcessTimeWide() - t0) / 1000));
}

static void warm(const char *const *cls, const char *what) {
  void *cs = m_image_loaded("Assembly-CSharp"), *ue = m_image_loaded("UnityEngine");
  void *(*get_methods)(void *, void **) = mono("mono_class_get_methods");
  void *(*compile)(void *) = mono("mono_compile_method");
  uint32_t (*get_flags)(void *, uint32_t *) = mono("mono_method_get_flags");
  if (!get_methods || !compile || !get_flags) {
    so_log("[mods] %s code compiled: NO", what);
    return;
  }
  uint64_t t0 = sceKernelGetProcessTimeWide();
  int n = 0, k = 0;
  for (unsigned c = 0; cls[c]; c++) {
    int u = !strncmp(cls[c], "UnityEngine.", 12);
    void *kl = m_class_from_name(u ? ue : cs, u ? "UnityEngine" : "", u ? cls[c] + 12 : cls[c]);
    if (!kl)
      continue;
    k++;
    void *it = NULL, *m;
    while ((m = get_methods(kl, &it))) {
      uint32_t impl = 0, f = get_flags(m, &impl);
      if ((f & 0x2400) || (impl & 0x1003)) /* abstract, P/Invoke; internal call, native or runtime */
        continue;
      if (compile(m))
        n++;
    }
  }
  so_log("[mods] %s code compiled: %d methods of %d classes, %d ms", what, n, k,
         (int)((sceKernelGetProcessTimeWide() - t0) / 1000));
}

static void prewarm(void *cs, void *ue) {
  (void)cs;
  (void)ue;
  /* the menus' code and the purchase check while the start-up screen shows
   * (setup runs then): compiled on the main menu a bit at a time, one big
   * method alone held it 30 to 44 ms; on the first load after it, that load
   * was 0.3 s longer (1 Dec 2026) */
  warm(warm_menu, "menu");
  warm_purchase_check();
  void *(*get_methods)(void *, void **) = mono("mono_class_get_methods");
  void *(*compile)(void *) = mono("mono_compile_method");
  uint32_t (*get_flags)(void *, uint32_t *) = mono("mono_method_get_flags");
  if (!get_methods || !compile || !get_flags)
    return;
  /* Flurry Analytics (online tracking; its Android part isn't on the Vita):
   * every call returns at once. A menu tap sent it an event through Unity's
   * Java bridge, which looked for Android's FlurryAgent and failed, 73 ms a
   * tap (29 Nov 2026). Its calls are all static and return nothing, so each
   * one's compiled code starts with a return */
  void *fp = m_image_loaded("Assembly-CSharp-firstpass");
  void *fl = fp ? m_class_from_name(fp, "", "FlurryAndroid") : NULL;
  const char *(*get_name)(void *) = mono("mono_method_get_name");
  int off = 0;
  void *it = NULL, *m;
  while (fl && get_name && (m = get_methods(fl, &it))) {
    uint32_t impl = 0, f = get_flags(m, &impl);
    const char *nm = get_name(m);
    if (!(f & 0x10) || (f & 0x2400) || (impl & 0x1003) || !nm || nm[0] == '.')
      continue; /* static ones only, not its constructors */
    uintptr_t code = (uintptr_t)compile(m);
    if (!code)
      continue;
    if (code & 1) {
      static const uint16_t ret_t = 0x4770; /* bx lr (Thumb) */
      so_plat_write((void *)(code - 1), &ret_t, 2);
      so_plat_flush(code - 1, 2);
    } else {
      static const uint32_t ret_a = 0xE12FFF1E; /* bx lr (ARM) */
      so_plat_write((void *)code, &ret_a, 4);
      so_plat_flush(code, 4);
    }
    off++;
  }
  so_log("[mods] Flurry analytics calls off: %d", off);
}

static void pools_warm(void) {
  if (!lf_type || !lf_pools || !lf_types || !gp_inst || !gp_objects || !m_obj_name)
    return;
  void *lf = find_type(lf_type), *pools = NULL, *types = NULL;
  if (!lf)
    return;
  m_get(lf, lf_pools, &pools);
  m_get(lf, lf_types, &types);
  void *get_item = pools ? m_method(m_obj_class(pools), "get_Item", 1) : NULL;
  if (!get_item || !types)
    return;
  uint32_t n = ((uint32_t *)types)[3]; /* MonoArray: vtable, sync, bounds, length, items */
  void **items = (void **)((uint8_t *)types + 16);
  int made = 0;
  for (uint32_t i = 0; i < n; i++) {
    void *s = items[i] ? call0(m_obj_name, items[i]) : NULL;
    char *c = s ? m_to_utf8(s) : NULL;
    /* the walls ran out two or three times a run (once more with three
     * extra), the floor (at a level's end) seven times in a row */
    int more = !c ? 0 : !strncmp(c, "wall", 4) ? 6 : !strcmp(c, "Floor") ? 8 : 0;
    g_free_(c);
    void *pool = more ? call1(get_item, pools, items[i]) : NULL, *list = NULL;
    if (pool)
      m_get(pool, gp_objects, &list);
    void *add = list ? m_method(m_obj_class(list), "Add", 1) : NULL;
    for (int k = 0; add && k < more; k++) {
      void *obj = call0(gp_inst, pool);
      if (obj) {
        call1(add, list, obj);
        made++;
      }
    }
  }
  so_log("[mods] run's level pieces: %d more walls and floors made with the loading", made);
}

static int setup(void) {
#define M(var, name) if (!(*(void **)&var = mono(name))) return 0
  M(m_domain_get, "mono_domain_get");
  M(m_image_loaded, "mono_image_loaded");
  M(m_class_from_name, "mono_class_from_name");
  M(m_method, "mono_class_get_method_from_name");
  M(m_string_new, "mono_string_new");
  M(m_invoke, "mono_runtime_invoke");
  M(m_field, "mono_class_get_field_from_name");
  M(m_get, "mono_field_get_value");
  M(m_set, "mono_field_set_value");
  M(m_type_obj, "mono_type_get_object");
  M(m_class_type, "mono_class_get_type");
  M(m_obj_class, "mono_object_get_class");
  M(m_unbox, "mono_object_unbox");
  M(m_to_utf8, "mono_string_to_utf8");
  M(g_free_, "g_free");
#undef M
  void *ue = m_image_loaded("UnityEngine"), *cs = m_image_loaded("Assembly-CSharp");
  void *go = ue ? m_class_from_name(ue, "UnityEngine", "GameObject") : NULL;
  void *tr = ue ? m_class_from_name(ue, "UnityEngine", "Transform") : NULL;
  void *uo = ue ? m_class_from_name(ue, "UnityEngine", "Object") : NULL;
  void *app = ue ? m_class_from_name(ue, "UnityEngine", "Application") : NULL;
  void *shop = cs ? m_class_from_name(cs, "", "AvatarOptions") : NULL;
  void *text = cs ? m_class_from_name(cs, "", "GUI3DText") : NULL;
  void *buy = cs ? m_class_from_name(cs, "", "BuyAvatarButton") : NULL;
  if (!go || !tr || !uo || !app || !shop || !text || !buy)
    return -1; /* not loaded yet: try again later */
  find_m = m_method(go, "Find", 1);
  set_active_m = m_method(go, "SetActiveRecursively", 1);
  get_transform_m = m_method(go, "get_transform", 0);
  get_lpos_m = m_method(tr, "get_localPosition", 0);
  set_lpos_m = m_method(tr, "set_localPosition", 1);
  find_type_m = m_method(uo, "FindObjectOfType", 1);
  level_m = m_method(app, "get_loadedLevel", 0);
  m_load_level_s = load_level_by_name(app);
  so_log("[mods] Back in a replay goes to the main menu: %s", m_load_level_s ? "yes" : "NO");
  shop_type = m_type_obj(m_domain_get(), m_class_type(shop));
  f_selection = m_field(shop, "CurrentSelection");
  f_play = m_field(shop, "Play");
  f_buy = m_field(shop, "BuyButton");
  f_buy_error = m_field(buy, "BuyError");
  f_error_text = m_field(buy, "errorText");
  f_text = m_field(text, "Text");
  /* the scene parameters' lock (mods_scene_changing) */
  void *spm = m_class_from_name(cs, "", "SceneParamsManager");
  if (spm) {
    spm_type = m_type_obj(m_domain_get(), m_class_type(spm));
    f_spm_locked = m_field(spm, "locked");
  }
  so_log("[mods] buttons wait while the screen changes: %s", spm_type && f_spm_locked ? "yes" : "NO");
  void *ppc = m_class_from_name(cs, "", "PlayPauseButton"), *rmc = m_class_from_name(cs, "", "ReplayManager");
  void *panel = m_class_from_name(cs, "", "GUI3DPanel"), *mgr = m_class_from_name(cs, "", "GUI3DManager");
  void *logic = m_class_from_name(cs, "", "GameLogic");
  void *comp = m_class_from_name(ue, "UnityEngine", "Component"), *cam = m_class_from_name(ue, "UnityEngine", "Camera");
  void *beh = m_class_from_name(ue, "UnityEngine", "Behaviour"), *rend = m_class_from_name(ue, "UnityEngine", "Renderer");
  replay_ok = 1;
#define NEED(var, expr, what)                       \
  if (replay_ok && !(var = (expr))) {               \
    so_log("[mods] replay Export: no %s", what);    \
    replay_ok = 0;                                  \
  }
  void *classes;
  NEED(classes, ppc && rmc && panel && mgr && logic && comp && cam && beh && rend ? ppc : NULL, "classes")
  NEED(t_logic, m_type_obj(m_domain_get(), m_class_type(logic)), "GameLogic type")
  NEED(f_bar_save, m_field(logic, "ReplayPanel"), "GameLogic.ReplayPanel")
  NEED(f_bar_nosave, m_field(logic, "ReplayPanelWithoutSave"), "GameLogic.ReplayPanelWithoutSave")
  NEED(f_panel_events, m_field(panel, "CheckEvents"), "GUI3DPanel.CheckEvents")
  NEED(t_text, m_type_obj(m_domain_get(), m_class_type(text)), "GUI3DText type")
  NEED(t_manager, m_type_obj(m_domain_get(), m_class_type(mgr)), "GUI3DManager type")
  NEED(t_playpause, m_type_obj(m_domain_get(), m_class_type(ppc)), "PlayPauseButton type")
  NEED(t_replay, m_type_obj(m_domain_get(), m_class_type(rmc)), "ReplayManager type")
  NEED(f_gui_camera, m_field(mgr, "GUICamera"), "GUI3DManager.GUICamera")
  NEED(f_pp_text, m_field(ppc, "PlayPauseButtonText"), "PlayPauseButton.PlayPauseButtonText")
  NEED(f_image_mat, m_field(text, "ImageMaterial"), "GUI3DText.ImageMaterial")
  NEED(f_playing, m_field(rmc, "Playing"), "ReplayManager.Playing")
  NEED(m_set_play, m_method(ppc, "SetPlayState", 1), "PlayPauseButton.SetPlayState")
  NEED(m_comp_transform, m_method(comp, "get_transform", 0), "Component.transform")
  NEED(m_comp_renderer, m_method(comp, "get_renderer", 0), "Component.renderer")
  NEED(m_tr_pos, m_method(tr, "get_position", 0), "Transform.position")
  NEED(m_tr_scale, m_method(tr, "get_lossyScale", 0), "Transform.lossyScale")
  NEED(m_tr_find, m_method(tr, "Find", 1), "Transform.Find")
  NEED(m_obj_name, m_method(uo, "get_name", 0), "Object.name")
  NEED(m_w2s, m_method(cam, "WorldToScreenPoint", 1), "Camera.WorldToScreenPoint")
  NEED(m_set_enabled, m_method(beh, "set_enabled", 1), "Behaviour.enabled")
  NEED(m_shared_mat, m_method(rend, "get_sharedMaterial", 0), "Renderer.sharedMaterial")
  NEED(m_set_mat, m_method(rend, "set_material", 1), "Renderer.material")
  NEED(find_all_m, m_method(uo, "FindObjectsOfType", 1), "Object.FindObjectsOfType")
#undef NEED
  m_comp_gcic = m_method(comp, "GetComponentInChildren", 1);
  m_go_gcic = m_method(go, "GetComponentInChildren", 1);
  { /* a run's level pieces parked, not switched off (mods_set_active) */
    void *rbc = m_class_from_name(ue, "UnityEngine", "Rigidbody");
    t_behaviour = m_type_obj(m_domain_get(), m_class_type(beh));
    t_body = rbc ? m_type_obj(m_domain_get(), m_class_type(rbc)) : NULL;
    m_body_kin = rbc ? m_method(rbc, "get_isKinematic", 0) : NULL;
    m_body_set_kin = rbc ? m_method(rbc, "set_isKinematic", 1) : NULL;
    *(const void **)&u_rb_get_kin = unity_fn("UnityEngine.Rigidbody::get_isKinematic");
    {
      int found = 0;
      for (unsigned t = 0; t < N_GUI; t++) {
        void *k = m_class_from_name(cs, "", gui_classes[t]);
        t_gui[t] = k ? m_type_obj(m_domain_get(), m_class_type(k)) : NULL;
        found += t_gui[t] != NULL;
      }
      *(const void **)&u_use_layout = unity_fn("UnityEngine.MonoBehaviour::set_useGUILayout");
      so_log("[mods] GUI layout pass can be skipped: %s (%d of %u scripts found)", u_use_layout ? "yes" : "NO", found,
             (unsigned)N_GUI);
    }
    so_log("[park] physics bodies can be held still: %s", m_body_set_kin && u_rb_get_kin ? "yes" : "NO");
    m_body_vel = rbc ? m_method(rbc, "set_velocity", 1) : NULL;
    m_body_spin = rbc ? m_method(rbc, "set_angularVelocity", 1) : NULL;
    {
      void *jc = m_class_from_name(ue, "UnityEngine", "Joint");
      t_joint_p = jc ? m_type_obj(m_domain_get(), m_class_type(jc)) : NULL;
      void *sc = m_class_from_name(cs, "", "Stake");
      t_stake = sc ? m_type_obj(m_domain_get(), m_class_type(sc)) : NULL;
    }
    m_go_active = m_method(go, "get_active", 0);
    t_transform = m_type_obj(m_domain_get(), m_class_type(tr));
    m_go_gcics = m_method(go, "GetComponentsInChildren", 2); /* (Type, includeInactive) */
    m_beh_on = m_method(beh, "get_enabled", 0);
    m_obj_exists = m_method(uo, "op_Implicit", 1);
    m_tr_set_pos = m_method(tr, "set_position", 1);
    *(void **)&m_gc_new = mono("mono_gchandle_new");
    *(void **)&m_gc_free = mono("mono_gchandle_free");
    *(void **)&m_gc_get = mono("mono_gchandle_get_target");
    park_ok = t_behaviour && t_body && m_go_gcic && m_go_gcics && m_beh_on && m_set_enabled && m_tr_set_pos &&
              get_transform_m && m_obj_name && m_gc_new && m_gc_free && m_gc_get && m_obj_exists;
    so_log("[mods] level pieces parked, not switched off: %s", park_ok ? "yes" : "NO");
    prewarm(cs, ue);
  }
  social_setup(cs);
  void *lfc = m_class_from_name(cs, "", "LevelFactory"), *gpc = m_class_from_name(cs, "", "GameObjectPool");
  if (lfc && gpc) {
    lf_type = m_type_obj(m_domain_get(), m_class_type(lfc));
    lf_pools = m_field(lfc, "pools");
    lf_types = m_field(lfc, "Types");
    gp_inst = m_method(gpc, "Instanciate", 0);
    gp_objects = m_field(gpc, "objects");
  }
  so_log("[mods] replay Export: %s", replay_ok ? "yes" : "NO");
  /* PS button: the run's own pause button (see mods_app_paused) */
  void *pbc = m_class_from_name(cs, "", "PauseButton");
  t_pause = pbc ? m_type_obj(m_domain_get(), m_class_type(pbc)) : NULL;
  m_pause = pbc ? m_method(pbc, "Pause", 0) : NULL;
  t_game = logic ? m_type_obj(m_domain_get(), m_class_type(logic)) : NULL;
  f_playing_replay = logic ? m_field(logic, "playingReplay") : NULL;
  so_log("[mods] pause on the PS button: %s", t_pause && m_pause && t_game && f_playing_replay ? "yes" : "NO");
  void *rgb = m_class_from_name(cs, "", "ResumeGameButton");
  t_resume = rgb ? m_type_obj(m_domain_get(), m_class_type(rgb)) : NULL;
  m_resume = rgb ? m_method(rgb, "Resume", 0) : NULL;
  f_resume_screen = rgb ? m_field(rgb, "PauseScreen") : NULL;
  f_pause_btn_panel = logic ? m_field(logic, "PauseButtonPanel") : NULL;
  so_log("[mods] START pauses a run: %s", t_resume && m_resume && f_resume_screen ? "yes" : "NO");
  /* main menu: "Found a bug?" (see bug_screen) */
  void *matc = m_class_from_name(ue, "UnityEngine", "Material");
  f_box_width = text ? m_field(text, "TextBoxWidth") : NULL;
  m_refresh = text ? m_method(text, "RefreshMesh", 0) : NULL;
  m_tr_parent = m_method(tr, "get_parent", 0);
  m_set_parent = m_method(tr, "set_parent", 1);
  m_set_lscale = m_method(tr, "set_localScale", 1);
  m_instantiate = m_method(uo, "Instantiate", 1);
  m_set_name = m_method(uo, "set_name", 1);
  m_get_material = rend ? m_method(rend, "get_material", 0) : NULL;
  m_set_color = matc ? m_method(matc, "set_color", 1) : NULL;
  bug_ok = f_box_width && m_refresh && m_tr_parent && m_set_parent && m_set_lscale && m_instantiate && m_set_name &&
           m_get_material && m_set_color && t_text && f_text && m_comp_transform && m_comp_renderer && m_tr_find &&
           find_all_m && set_lpos_m && get_transform_m;
  so_log("[mods] Found a bug?: %s", bug_ok ? "yes" : "NO");
  /* tilt help: its phone pictures and words (see vita_tutorial below) */
  void *two = m_class_from_name(cs, "", "TwoFramesAnimation"), *o3d = m_class_from_name(cs, "", "GUI3DObject");
  void *mat = m_class_from_name(ue, "UnityEngine", "Material"), *t2d = m_class_from_name(ue, "UnityEngine", "Texture2D");
  m_array_new = mono("mono_array_new");
  m_byte_class = mono("mono_get_byte_class");
  if (two && o3d && mat && t2d && m_array_new && m_byte_class) {
    vt_two = m_type_obj(m_domain_get(), m_class_type(two));
    vt_o3d = m_type_obj(m_domain_get(), m_class_type(o3d));
    vt_text = m_type_obj(m_domain_get(), m_class_type(text));
    vf_second = m_field(two, "SecondFrame");
    vf_o3d_mat = m_field(o3d, "ImageMaterial");
    vm_all = m_method(uo, "FindObjectsOfType", 1);
    vm_name = m_method(uo, "get_name", 0);
    vm_set_name = m_method(uo, "set_name", 1);
    vm_main_tex = m_method(mat, "get_mainTexture", 0);
    vm_load_image = m_method(t2d, "LoadImage", 1);
    vita_ok = vt_two && vt_o3d && vt_text && vf_second && vf_o3d_mat && vm_all && vm_name && vm_set_name &&
              vm_main_tex && vm_load_image && f_text;
  }
  so_log("[mods] tilt help as PS Vita: %s", vita_ok ? "yes" : "NO");
  void *tmc = m_class_from_name(cs, "", "TutorialManager");
  vm_tut_instance = tmc ? m_method(tmc, "get_Instance", 0) : NULL;
  vm_tut_on = tmc ? m_method(tmc, "get_Tutorial", 0) : NULL;
  /* the left stick steers from the tilt the run started with */
  void *am = m_class_from_name(cs, "", "AvatarMovement");
  am_type = am ? m_type_obj(m_domain_get(), m_class_type(am)) : NULL;
  am_center = am ? m_field(am, "accelCorrection") : NULL;
  so_log("[mods] left stick steers from the run's middle: %s", am_type && am_center ? "yes" : "NO");
  /* menus: the D-pad and the OK button (see menu_scan) */
  void *iobj = m_class_from_name(cs, "", "GUI3DInteractiveObject"), *sl = m_class_from_name(cs, "", "GUI3DSlider");
  void *pbar = m_class_from_name(cs, "", "GUI3DProgressBar"), *cbox = m_class_from_name(cs, "", "GUI3DCheckbox");
  *(void **)&m_class_name = mono("mono_class_get_name");
  *(void **)&m_isinst = mono("mono_object_isinst");
  *(void **)&m_gc_new = mono("mono_gchandle_new");
  *(void **)&m_gc_free = mono("mono_gchandle_free");
  *(void **)&m_gc_get = mono("mono_gchandle_get_target");
  mn_checkbox = cbox;
  mn_slot = m_class_from_name(cs, "", "LoadSlotButton");
  mf_slot_on = mn_slot ? m_field(mn_slot, "buttonActive") : NULL;
  mf_checked = cbox ? m_field(cbox, "Checked") : NULL;
  mm_mat_color = matc ? m_method(matc, "get_color", 0) : NULL;
  mm_tr_lscale = m_method(tr, "get_localScale", 0);
  mm_tr_count = m_method(tr, "get_childCount", 0);
  mm_tr_child = m_method(tr, "GetChild", 1);
  if (iobj && sl && pbar && o3d && panel && mgr && comp && beh && go) {
    mn_slider = sl;
    mf_mgr_events = m_field(mgr, "CheckEvents");
    mf_mgr_panels = m_field(mgr, "panels");
    mf_panel_controls = m_field(panel, "controls");
    mf_io_events = m_field(iobj, "CheckEvents");
    mf_sl_events = m_field(sl, "CheckEvents");
    mf_segments = m_field(pbar, "SegmentsCount");
  mf_bar_tris = m_field(pbar, "triangles");
    mm_o3d_pos = m_method(o3d, "Position", 0);
    mm_o3d_size = m_method(o3d, "Size", 0);
    mm_bar_pos = m_method(pbar, "Position", 0);
    mm_bar_size = m_method(pbar, "Size", 0);
    mm_progress = m_method(pbar, "get_Progress", 0);
    mm_gameobject = m_method(comp, "get_gameObject", 0);
    mm_go_active = m_method(go, "get_active", 0);
    mm_beh_enabled = m_method(beh, "get_enabled", 0);
  }
  const struct { void *p; const char *what; } need[] = {
    { (void *)m_class_name, "mono_class_get_name" }, { (void *)m_isinst, "mono_object_isinst" },
    { mn_slider, "GUI3DSlider" }, { mf_mgr_events, "GUI3DManager.CheckEvents" }, { mf_mgr_panels, "GUI3DManager.panels" },
    { mf_panel_controls, "GUI3DPanel.controls" }, { mf_io_events, "GUI3DInteractiveObject.CheckEvents" },
    { mf_sl_events, "GUI3DSlider.CheckEvents" }, { mf_segments, "GUI3DProgressBar.SegmentsCount" },
    { mm_o3d_pos, "GUI3DObject.Position" }, { mm_o3d_size, "GUI3DObject.Size" },
    { mm_bar_pos, "GUI3DProgressBar.Position" }, { mm_bar_size, "GUI3DProgressBar.Size" },
    { mm_progress, "GUI3DProgressBar.Progress" }, { mm_gameobject, "Component.gameObject" },
    { mm_go_active, "GameObject.active" }, { mm_beh_enabled, "Behaviour.enabled" },
    { (void *)m_gc_new, "mono_gchandle_new" }, { (void *)m_gc_free, "mono_gchandle_free" },
    { (void *)m_gc_get, "mono_gchandle_get_target" }, { mn_checkbox, "GUI3DCheckbox" },
    { mf_checked, "GUI3DCheckbox.Checked" }, { mm_mat_color, "Material.color" }, { mm_tr_lscale, "Transform.localScale" },
    { m_get_material, "Renderer.material" }, { m_set_color, "Material.color (set)" },
    { m_set_lscale, "Transform.localScale (set)" }, { m_tr_parent, "Transform.parent" },
    { get_lpos_m, "Transform.localPosition" }, { t_text, "GUI3DText" }, { mn_slot, "LoadSlotButton" },
    { mf_slot_on, "LoadSlotButton.buttonActive" }, { mf_bar_tris, "GUI3DProgressBar.triangles" },
    { mm_tr_count, "Transform.childCount" }, { mm_tr_child, "Transform.GetChild" },
  };
  menu_ok = replay_ok;
  for (unsigned i = 0; i < sizeof(need) / sizeof(need[0]); i++)
    if (!need[i].p) {
      so_log("[mods] D-pad in menus: no %s", need[i].what);
      menu_ok = 0;
    }
  so_log("[mods] D-pad in menus: %s", menu_ok ? "yes" : "NO");
  ach_ok = ach_setup(cs, logic);
  so_log("[mods] achievements as trophies: %s", ach_ok ? "yes" : "NO");
  int ok = find_m && set_active_m && get_transform_m && get_lpos_m && set_lpos_m && find_type_m && level_m;
  shop_ok = shop_type && f_selection && f_play && f_buy && f_buy_error && f_error_text && f_text;
  so_log("[mods] ready: %s, character shop: %s", ok ? "yes" : "NO", shop_ok ? "yes" : "NO");
  return ok;
}

static void *find(const char *name) {
  void *exc = NULL;
  void *args[1] = { m_string_new(m_domain_get(), name) };
  void *obj = m_invoke(find_m, NULL, args, &exc);
  return exc ? NULL : obj;
}

/* sets a GUI3DText's Text, only when it differs (the game redraws on change) */
static void set_text(void *gui_text, const char *s) {
  if (!gui_text)
    return;
  void *cur = NULL;
  m_get(gui_text, f_text, &cur);
  char *c = cur ? m_to_utf8(cur) : NULL;
  int same = c && !strcmp(c, s);
  g_free_(c);
  if (!same)
    m_set(gui_text, f_text, m_string_new(m_domain_get(), s));
}

static int unlocked(const char *name) {
  for (unsigned i = 0; i < sizeof(paid) / sizeof(paid[0]); i++)
    if (!strcmp(paid[i].name, name))
      return -(int)i - 1; /* paid: caller checks the purchase record */
  return 1;               /* free character */
}

/* character select: the game's shop writes "Buy" on a locked character's
 * button, and tapping it (offline) opens its pop-up with "Error: ...". Make it
 * work like a locked difficulty instead: the button says "Locked" and the
 * same kind of pop-up says what to reach, in the difficulty screen's wording.
 * Returns 0 when the shop is not on screen. */
static int shop_labels(void) {
  if (!shop_ok)
    return 0;
  void *exc = NULL;
  void *args[1] = { shop_type };
  void *shop = m_invoke(find_type_m, NULL, args, &exc);
  if (!shop || exc)
    return 0;
  void *sel = NULL;
  m_get(shop, f_selection, &sel);
  char *name = sel ? m_to_utf8(sel) : NULL;
  int u = name ? unlocked(name) : 1;
  g_free_(name);
  if (u > 0)
    return 1;
  unsigned i = (unsigned)(-u - 1);
  if (prefs_has(paid[i].id))
    return 1; /* bought or earned: the game shows it as playable */
  char msg[64];
  snprintf(msg, sizeof(msg), "You must reach at least %d mts.", paid[i].score);
  void *play = NULL, *buy = NULL, *err_text = NULL;
  m_get(shop, f_play, &play);
  m_get(shop, f_buy, &buy);
  set_text(play, "Locked");
  if (buy) {
    m_set(buy, f_buy_error, m_string_new(m_domain_get(), msg));
    m_get(buy, f_error_text, &err_text);
    set_text(err_text, msg); /* the game writes "Error: " + it on a tap */
  }
  return 1;
}

static void hide_one(unsigned i, int frame) {
  for (int tries = 0; tries < 8; tries++) { /* several objects can share a name */
    void *obj = find(hidden[i]);
    if (!obj)
      break;
    void *exc = NULL;
    uint8_t off = 0;
    void *args[1] = { &off };
    m_invoke(set_active_m, obj, args, &exc);
    static uint32_t logged;
    if (!(logged & (1u << i))) {
      logged |= 1u << i;
      so_log("[mods] hid \"%s\" (frame %d)", hidden[i], frame);
    }
    if (exc)
      break;
  }
}

static void move_one(unsigned i, int level) {
  if (moved[i].level != level)
    return;
  void *obj = find(moved[i].name), *exc = NULL;
  void *tr = obj ? m_invoke(get_transform_m, obj, NULL, &exc) : NULL;
  void *boxed = tr && !exc ? m_invoke(get_lpos_m, tr, NULL, &exc) : NULL;
  if (!boxed || exc)
    return;
  float p[3];
  memcpy(p, m_unbox(boxed), sizeof(p));
  if (p[moved[i].axis] == moved[i].v)
    return;
  p[moved[i].axis] = moved[i].v;
  void *args[1] = { p };
  m_invoke(set_lpos_m, tr, args, &exc);
}

/* all of them on a new screen (all: 1); after that two a frame, round and
 * round: each GameObject.Find costs about 0.25 ms in a run, and all of them
 * together every few frames made a run stutter */
static void hide_and_move(int frame, int level, int all) {
  const unsigned nh = sizeof(hidden) / sizeof(hidden[0]), nm = sizeof(moved) / sizeof(moved[0]);
  static unsigned next;
  for (unsigned k = 0; k < (all ? nh + nm : 2u); k++) {
    unsigned i = all ? k : next++ % (nh + nm);
    if (i < nh)
      hide_one(i, frame);
    else
      move_one(i - nh, level);
  }
}

/* the characters that were sold in-app are earned instead by Hi-Score (best in
 * any mode), one every 300 on the game's own distance steps: whole levels
 * (100 each) and the Deep Plunger awards (600, 1200), leaving the top award
 * (1800) as the game's own final goal. An unlock is saved exactly as the game
 * saves a purchase: the product id holding the game's own
 * BeLordInApp.Encrypt(id + device id). */
static char *purchase_record(const char *id) {
  void *cs = m_image_loaded("Assembly-CSharp");
  void *ue = m_image_loaded("UnityEngine");
  void *shop = cs ? m_class_from_name(cs, "", "BeLordInApp") : NULL;
  void *ips = ue ? m_class_from_name(ue, "UnityEngine", "iPhoneSettings") : NULL;
  if (!shop || !ips)
    return NULL;
  void *get_inst = m_method(shop, "get_Instance", 0), *encrypt = m_method(shop, "Encrypt", 1);
  void *get_uid = m_method(ips, "get_uniqueIdentifier", 0);
  if (!get_inst || !encrypt || !get_uid)
    return NULL;
  void *exc = NULL;
  void *inst = m_invoke(get_inst, NULL, NULL, &exc);
  void *uid_s = exc ? NULL : m_invoke(get_uid, NULL, NULL, &exc);
  if (!inst || !uid_s || exc)
    return NULL;
  char *uid = m_to_utf8(uid_s), buf[256];
  snprintf(buf, sizeof(buf), "%s%s", id, uid ? uid : "");
  g_free_(uid);
  void *args[1] = { m_string_new(m_domain_get(), buf) };
  void *rec = m_invoke(encrypt, inst, args, &exc);
  if (!rec || exc)
    return NULL;
  char *r = m_to_utf8(rec), *out = r ? strdup(r) : NULL;
  g_free_(r);
  return out;
}

static void unlocks_check(void) {
  static const char *const modes[] = { "EasyScore", "MediumScore", "HardScore" };
  int best = 0;
  for (unsigned k = 0; k < 3; k++) {
    int v = prefs_get_int(modes[k], 0);
    if (v > best)
      best = v;
  }
  for (unsigned i = 0; i < sizeof(paid) / sizeof(paid[0]); i++) {
    if (best < paid[i].score || prefs_has(paid[i].id))
      continue;
    char *rec = purchase_record(paid[i].id);
    if (!rec) {
      so_log("[mods] could not unlock %s", paid[i].name);
      return;
    }
    prefs_set_string(paid[i].id, rec);
    so_log("[mods] Hi-Score %d: unlocked %s", best, paid[i].name);
    free(rec);
  }
}

/* ---- replay screen: Export ---- */
static void *call0(void *m, void *obj) {
  void *exc = NULL;
  void *r = m_invoke(m, obj, NULL, &exc);
  return exc ? NULL : r;
}
static void *call1(void *m, void *obj, void *arg) { /* arg: the object, or a pointer to a value */
  void *exc = NULL;
  void *args[1] = { arg };
  void *r = m_invoke(m, obj, args, &exc);
  return exc ? NULL : r;
}
static void *find_type(void *type) { return call1(find_type_m, NULL, type); }

static float ex_rect[4]; /* Export button on screen: left, top, right, bottom (pixels, y down) */
static int ex_rect_ok, ex_state, ex_wait;
static volatile int ex_tap;

/* every object of a type (FindObjectsOfType): count and items */
static void **all_of(void *type, uint32_t *n) {
  void *arr = call1(find_all_m, NULL, type);
  *n = arr ? ((uint32_t *)arr)[3] : 0; /* MonoArray: vtable, sync, bounds, length, items */
  return arr ? (void **)((uint8_t *)arr + 16) : NULL;
}

static int name_is(void *obj, const char *want) {
  void *s = call0(m_obj_name, obj);
  char *c = s ? m_to_utf8(s) : NULL;
  int same = c && !strcmp(c, want);
  g_free_(c);
  return same;
}

/* the replay screen's button bar on show: the game (GameLogic) shows one of
 * its two layouts (with Save, without) in replay mode and switches its taps on;
 * in normal play neither is on */
static void *replay_bar(void) {
  void *logic = st_game ? m_gc_get(st_game) : NULL; /* this screen's, held by stick_frame */
  if (!logic)
    return NULL;
  void *bars[2] = { NULL, NULL };
  m_get(logic, f_bar_save, &bars[0]);
  m_get(logic, f_bar_nosave, &bars[1]);
  for (int i = 0; i < 2; i++) {
    uint8_t on = 0;
    if (bars[i])
      m_get(bars[i], f_panel_events, &on);
    if (on)
      return bars[i];
  }
  return NULL;
}

static void *replay_camera(void) { /* GUIReplay's own GUI camera */
  /* by name (a fraction of a millisecond); looking through every manager in
   * a run took 10 ms or more */
  void *go = find_m && m_go_gcic ? call1(find_m, NULL, m_string_new(m_domain_get(), "GUIReplay")) : NULL;
  void *mgr = go ? call1(m_go_gcic, go, t_manager) : NULL;
  if (mgr && name_is(mgr, "GUIReplay")) {
    void *cam = NULL;
    m_get(mgr, f_gui_camera, &cam);
    if (cam)
      return cam;
  }
  uint32_t n;
  void **m = all_of(t_manager, &n);
  for (uint32_t i = 0; i < n; i++)
    if (name_is(m[i], "GUIReplay")) {
      void *cam = NULL;
      m_get(m[i], f_gui_camera, &cam);
      return cam;
    }
  return NULL;
}

/* the word in the middle of the button: the game's Share had its icon (film
 * reel and Facebook) left of the word; with it gone, the word goes in the
 * middle of the button, where both sat */
static void replay_label_middle(void *label_tr, void *button_tr) {
  if (!label_tr || !button_tr || !get_lpos_m || !set_lpos_m)
    return;
  void *exc = NULL;
  void *lb = m_invoke(get_lpos_m, label_tr, NULL, &exc);
  void *bb = lb && !exc ? m_invoke(get_lpos_m, button_tr, NULL, &exc) : NULL;
  if (bb && !exc) {
    float lp[3], mid[3];
    memcpy(lp, m_unbox(lb), sizeof(lp));
    memcpy(mid, m_unbox(bb), sizeof(mid));
    if (lp[0] != mid[0]) {
      lp[0] = mid[0];
      void *args[1] = { lp };
      m_invoke(set_lpos_m, label_tr, args, &exc);
    }
  }
}

/* the Export button's spot on the screen, for taps */
static int replay_rect(void *cam, void *button_tr) {
  void *bp = call0(m_tr_pos, button_tr), *bs = bp ? call0(m_tr_scale, button_tr) : NULL;
  if (!bp || !bs)
    return 0;
  float p[3], sz[3];
  memcpy(p, m_unbox(bp), sizeof(p));
  memcpy(sz, m_unbox(bs), sizeof(sz));
  float c0[3] = { p[0] - sz[0] / 2, p[1] - sz[1] / 2, p[2] }, c1[3] = { p[0] + sz[0] / 2, p[1] + sz[1] / 2, p[2] };
  void *a = call1(m_w2s, cam, c0), *b = call1(m_w2s, cam, c1);
  if (!a || !b)
    return 0;
  float s0[3], s1[3];
  memcpy(s0, m_unbox(a), sizeof(s0));
  memcpy(s1, m_unbox(b), sizeof(s1));
  /* Unity counts screen y up from the bottom */
  ex_rect[0] = s0[0] < s1[0] ? s0[0] : s1[0];
  ex_rect[2] = s0[0] < s1[0] ? s1[0] : s0[0];
  ex_rect[1] = 544.0f - (s0[1] > s1[1] ? s0[1] : s1[1]);
  ex_rect[3] = 544.0f - (s0[1] > s1[1] ? s1[1] : s0[1]);
  return 1;
}

/* what replay_ui found, held for the refresh once a second (GC handles) */
static uint32_t rp_label_h, rp_label_tr_h, rp_button_h, rp_cam_h;
static void rp_hold(uint32_t *h, void *obj) {
  if (*h)
    m_gc_free(*h);
  *h = obj ? m_gc_new(obj, 0) : 0;
}
static void rp_drop(void) {
  rp_hold(&rp_label_h, NULL);
  rp_hold(&rp_label_tr_h, NULL);
  rp_hold(&rp_button_h, NULL);
  rp_hold(&rp_cam_h, NULL);
}

/* the bar's "Share" label becomes an active-looking "Export", and the spot of
 * the game's Share button (switched off above) is kept for taps */
static void replay_ui(void) {
  ex_rect_ok = 0;
  ex_label = NULL;
  rp_drop();
  void *bar = replay_bar();
  void *bar_tr = bar ? call0(m_comp_transform, bar) : NULL;
  if (!bar_tr)
    return;
  void *label_tr = call1(m_tr_find, bar_tr, m_string_new(m_domain_get(), "ShareText"));
  void *button_tr = call1(m_tr_find, bar_tr, m_string_new(m_domain_get(), "ShareButton"));
  if (!button_tr) /* same spot and size */
    button_tr = call1(m_tr_find, bar_tr, m_string_new(m_domain_get(), "ShareFacebookButton"));
  static int found_logged;
  if (!found_logged++)
    so_log("[mods] Export: bar found, label %p, button %p", label_tr, button_tr);
  if (label_tr) {
    /* the label's own text: asked of the label (looking through every text
     * on the screen took 10 ms or more) */
    uint32_t n = 0;
    void *own = m_comp_gcic ? call1(m_comp_gcic, label_tr, t_text) : NULL, **t = &own;
    if (own && call0(m_comp_transform, own) == label_tr)
      n = 1;
    else
      t = all_of(t_text, &n);
    int matched = 0;
    for (uint32_t i = 0; i < n; i++) {
      if (call0(m_comp_transform, t[i]) != label_tr)
        continue;
      matched = 1;
      ex_label = t[i];
      set_text(t[i], "Export");
      void *pp = find_type(t_playpause), *pp_text = NULL;
      if (pp)
        m_get(pp, f_pp_text, &pp_text);
      void *mat = NULL, *cur = NULL;
      if (pp_text)
        m_get(pp_text, f_image_mat, &mat);
      m_get(t[i], f_image_mat, &cur);
      if (mat && cur != mat) { /* the Start/Stop label's look */
        m_set(t[i], f_image_mat, mat);
        void *r1 = call0(m_comp_renderer, t[i]), *r2 = call0(m_comp_renderer, pp_text);
        void *shared = r2 ? call0(m_shared_mat, r2) : NULL;
        if (r1 && shared)
          call1(m_set_mat, r1, shared);
      }
      break;
    }
    static int label_logged;
    if (!label_logged++)
      so_log("[mods] Export: label text %s (%s)", matched ? "found" : "NOT found", n == 1 && t == &own ? "asked of the label" : "looked through the texts");
  }
  replay_label_middle(label_tr, button_tr);
  void *cam = replay_camera();
  if (!cam || !button_tr || !replay_rect(cam, button_tr)) {
    static int logged;
    if (!logged++)
      so_log("[mods] Export: camera %p, button %p", cam, button_tr);
    return;
  }
  static int logged;
  if (!logged++)
    so_log("[mods] Export button at %.0f,%.0f - %.0f,%.0f", (double)ex_rect[0], (double)ex_rect[1], (double)ex_rect[2],
           (double)ex_rect[3]);
  ex_rect_ok = 1;
  rp_hold(&rp_label_h, ex_label);
  rp_hold(&rp_label_tr_h, label_tr);
  rp_hold(&rp_button_h, button_tr);
  rp_hold(&rp_cam_h, cam);
}

/* once a second while the bar is up: the word, its place and the button's
 * spot again, from what replay_ui found (a fraction of a millisecond; looking
 * it all up again took 6 to 16 ms). 0: something's gone, look again. */
static int replay_refresh(void) {
  void *label = rp_label_h ? m_gc_get(rp_label_h) : NULL, *label_tr = rp_label_tr_h ? m_gc_get(rp_label_tr_h) : NULL;
  void *button_tr = rp_button_h ? m_gc_get(rp_button_h) : NULL, *cam = rp_cam_h ? m_gc_get(rp_cam_h) : NULL;
  if (!label || !label_tr || !button_tr || !cam || !call0(m_comp_transform, label))
    return 0;
  set_text(label, "Export");
  ex_label = label;
  replay_label_middle(label_tr, button_tr);
  ex_rect_ok = replay_rect(cam, button_tr);
  return ex_rect_ok;
}

/* the replay bar: looked at every frame (fields of this screen's GameLogic,
 * cheap); its Export set up when it shows, and checked once a second while
 * it's up */
static void *rp_bar; /* compared only */
static int rp_next;
static void replay_frame(int frame, int new_screen) {
  void *bar = replay_bar();
  if (!bar) {
    if (rp_bar || ex_label)
      rp_drop();
    ex_rect_ok = 0;
    ex_label = NULL;
    rp_bar = NULL;
    return;
  }
  if (bar != rp_bar || new_screen) {
    replay_ui();
    rp_bar = bar;
    rp_next = frame + 60;
  } else if (frame >= rp_next) {
    if (!replay_refresh())
      replay_ui();
    rp_next = frame + 60;
  }
}

/* ---- main menu: "Found a bug?" ----
 * The More Games corner stays (the game's ribbon and orange words) but says
 * "Found a bug?", and opens the game's More Games screen as before; there the
 * header says "Found a bug?" and, where the two game ads were, the port's
 * words go, in the style of the game's Credits screen (red titles, grey lines,
 * the same size on screen): how to report a bug, and the port's credit and
 * version. Its Back to Menu is the game's own.
 * The words are copies of the screen's own "Back to Menu" text
 * (Object.Instantiate), so they are drawn by the game in its font. */
static const struct { const char *text; float y, scale; float colour[4]; } bug_lines[] = {
  /* y on the screen's 1024 x 768 layout; the Credits screen's sizes and gaps,
   * scaled for this screen's camera (384 high, the Credits' 315). The block is
   * centred by its ink in the room between the "Found a bug?" title and the
   * bottom bar (rodi, 28 Nov 2026): measured on the Vita it sat 19.5 px low,
   * so every line is 27.5 up (0.708 px each, as measured between the lines) */
  { "Report it here!", 162.5f, 1.22f, { 1, 0, 0, 1 } },
  { "Instagram: @rodingley", 91.5f, 0.853f, { 0.65f, 0.65f, 0.65f, 1 } },
  { "Discord: rodingley", 46.5f, 0.853f, { 0.65f, 0.65f, 0.65f, 1 } },
  { "Just send me a DM", 1.5f, 0.853f, { 0.65f, 0.65f, 0.65f, 1 } },
  { "PS Vita port by rodi \xc2\xb7 v" PORT_VERSION, -78.5f, 0.853f, { 0.65f, 0.65f, 0.65f, 1 } },
};

static void set_vec(void *method, void *tr, float x, float y, float z) {
  float v[3] = { x, y, z };
  if (tr)
    call1(method, tr, v);
}

static int text_is(void *gui_text, const char *want) {
  void *cur = NULL;
  m_get(gui_text, f_text, &cur);
  char *c = cur ? m_to_utf8(cur) : NULL;
  int same = c && !strcmp(c, want);
  g_free_(c);
  return same;
}

/* the main menu's corner: "More" "Games" become "Found" "a bug?" */
static void bug_corner(void *more) {
  void *mtr = call0(get_transform_m, more);
  uint32_t n;
  void **t = mtr ? all_of(t_text, &n) : NULL;
  for (uint32_t i = 0; t && i < n; i++) {
    if (call0(m_tr_parent, call0(m_comp_transform, t[i])) != mtr)
      continue;
    if (text_is(t[i], "More"))
      set_text(t[i], "Found");
    else if (text_is(t[i], "Games"))
      set_text(t[i], "a bug?");
  }
}

/* the More Games screen: its header, and our words where the ads were (the
 * ads themselves are switched off by name: "Psychoban", "RunningFred") */
static void bug_screen(void *games) {
  uint32_t n;
  void **t = all_of(t_text, &n), *back = NULL, *header = NULL;
  for (uint32_t i = 0; t && i < n; i++) {
    if (text_is(t[i], "More games") || text_is(t[i], "Found a bug?"))
      header = t[i];
    else if (!back && text_is(t[i], "Back to Menu"))
      back = t[i];
  }
  if (!header)
    return; /* not the More Games screen */
  set_text(header, "Found a bug?");
  if (find("BugLine0") || !back)
    return; /* made already */
  void *gtr = call0(get_transform_m, games);
  for (unsigned i = 0; gtr && i < sizeof(bug_lines) / sizeof(bug_lines[0]); i++) {
    void *c = call1(m_instantiate, NULL, back); /* a copy of the screen's "Back to Menu" words */
    void *ctr = c ? call0(m_comp_transform, c) : NULL;
    if (!ctr) {
      so_log("[mods] Found a bug? screen: line %u couldn't be made", i);
      return;
    }
    char name[16];
    snprintf(name, sizeof(name), "BugLine%u", i);
    call1(m_set_name, c, m_string_new(m_domain_get(), name));
    float box = 1000; /* wider than any line: no wrapping */
    m_set(c, f_box_width, &box);
    set_text(c, bug_lines[i].text);
    call0(m_refresh, c); /* its picture is our words before it moves */
    void *r = call0(m_comp_renderer, c), *mat = r ? call0(m_get_material, r) : NULL;
    if (mat)
      call1(m_set_color, mat, (void *)bug_lines[i].colour);
    call1(m_set_parent, ctr, gtr);
    set_vec(set_lpos_m, ctr, 0, bug_lines[i].y - 10, -10); /* the panel sits at y 10 */
    set_vec(m_set_lscale, ctr, bug_lines[i].scale, bug_lines[i].scale, 1);
  }
  so_log("[mods] Found a bug? screen made");
}

static void bug_frame(int frame, int new_screen) {
  if (!new_screen && frame % 10)
    return;
  void *more = find("MoreGames"), *games = more ? NULL : find("Games");
  if (more)
    bug_corner(more);
  else if (games)
    bug_screen(games);
}

/* 1: a touch on the Export button; 2: any touch while Export records (the
 * replay plays untouched: the game's buttons are hidden but still take taps,
 * and its Share would start the game's own upload and cut the clip short);
 * 0: the game's */
int mods_claims(float x, float y) {
  if (ex_state)
    return 2;
  return ex_rect_ok && x >= ex_rect[0] && x <= ex_rect[2] && y >= ex_rect[1] && y <= ex_rect[3];
}

void mods_tap(float x, float y) {
  if (mods_claims(x, y) == 1)
    ex_tap = 1;
}

static int replay_playing(void) {
  void *rm = find_type(t_replay);
  uint8_t on = 0;
  if (!rm)
    return -1; /* left the replay screen */
  m_get(rm, f_playing, &on);
  return on;
}
static void set_play(int on) {
  void *pp = find_type(t_playpause);
  uint8_t b = (uint8_t)on;
  if (pp)
    call1(m_set_play, pp, &b);
}
static void set_bar(int on) { /* the replay's buttons: kept out of the video */
  void *cam = replay_camera();
  uint8_t b = (uint8_t)on;
  if (cam)
    call1(m_set_enabled, cam, &b);
}

/* Export: back to the start, buttons away, record while the replay plays
 * once, then save it to the Video app and bring the buttons back */
static void export_frame(int frame) {
  if (ex_tap) {
    ex_tap = 0;
    if (!ex_state) {
      set_play(0);
      set_bar(0);
      if (export_start() == 0) {
        set_play(1);
        ex_state = 1;
        ex_wait = 0;
        so_log("[mods] export started (frame %d)", frame);
      } else {
        set_bar(1);
      }
    }
  }
  if (!ex_state)
    return;
  int on = replay_playing();
  if (ex_state == 1) { /* waiting for the replay to start */
    if (on == 1) {
      ex_state = 2;
      return;
    }
    if (on == 0 && ++ex_wait < 120)
      return;
  } else if (on == 1) {
    return; /* still playing */
  }
  export_stop();
  set_play(0);
  set_bar(1);
  ex_state = 0;
  so_log("[mods] export done (frame %d)", frame);
}

/* ---- tilt help: the phone becomes the PS Vita ----
 * The help screen shows a phone tilting (two pictures each way, swapped by
 * TwoFramesAnimation) and says "Tilt the device ...". The four pictures, all
 * 128x64, are the game's textures iPhoneVertical1/2 (tipping up and down) and
 * iPhoneHorizontal1/2 (tilting to the sides). Each is loaded over with
 * rodi's PS Vita and the left stick, drawn in the phone's style and doing the
 * same move, from vita_tutorial/<name>.png in
 * the VPK (same name, same size), the first time it shows on a screen; it is
 * then renamed "<name> (PS Vita)" so it is done once. A screen loaded again
 * brings the game's own pictures back with it, so each screen is checked. */
static const char *const vita_pics[] = { "iPhoneVertical1", "iPhoneVertical2", "iPhoneHorizontal1",
                                         "iPhoneHorizontal2" };

static void **vita_all(void *type, uint32_t *n) {
  void *arr = call1(vm_all, NULL, type);
  *n = arr ? ((uint32_t *)arr)[3] : 0; /* MonoArray: vtable, sync, bounds, length, items */
  return arr ? (void **)((uint8_t *)arr + 16) : NULL;
}

/* a picture's PNG from the VPK, read once */
static const uint8_t *vita_png(unsigned i, uint32_t *len) {
  static uint8_t *data[4];
  static uint32_t size[4];
  static int tried[4];
  if (!tried[i]) {
    tried[i] = 1;
    char path[64];
    snprintf(path, sizeof(path), "app0:vita_tutorial/%s.png", vita_pics[i]);
    FILE *f = fopen(path, "rb");
    if (f) {
      fseek(f, 0, SEEK_END);
      long n = ftell(f);
      fseek(f, 0, SEEK_SET);
      data[i] = n > 0 ? malloc(n) : NULL;
      if (data[i] && fread(data[i], 1, n, f) == (size_t)n) {
        size[i] = (uint32_t)n;
      } else {
        free(data[i]);
        data[i] = NULL;
      }
      fclose(f);
    }
    if (!data[i])
      so_log("[mods] tilt help: no %s", path);
  }
  *len = size[i];
  return data[i];
}

/* a material showing one of the phone pictures: the PS Vita goes into it */
static int vita_picture(void *mat) {
  void *tex = mat ? call0(vm_main_tex, mat) : NULL;
  void *s = tex ? call0(vm_name, tex) : NULL;
  char *c = s ? m_to_utf8(s) : NULL;
  int done = 0;
  for (unsigned i = 0; c && i < sizeof(vita_pics) / sizeof(vita_pics[0]); i++) {
    if (strcmp(c, vita_pics[i]))
      continue;
    uint32_t len;
    const uint8_t *png = vita_png(i, &len);
    void *arr = png ? m_array_new(m_domain_get(), m_byte_class(), len) : NULL;
    if (!arr)
      break;
    memcpy((uint8_t *)arr + 16, png, len); /* MonoArray items start after its 16-byte head */
    void *ok = call1(vm_load_image, tex, arr);
    char name[48];
    snprintf(name, sizeof(name), "%s (PS Vita)", c);
    call1(vm_set_name, tex, m_string_new(m_domain_get(), name));
    so_log("[mods] tilt help: %s is the PS Vita now (%s)", c, ok && *(uint8_t *)m_unbox(ok) ? "ok" : "FAILED");
    done = 1;
  }
  g_free_(c);
  return done;
}

/* the help's words: tilt the PS Vita or move the left stick (it steers as
 * tilting does), each in the game's own sentence. GUI3DText wraps its words at
 * TextBoxWidth (in its font's units) and adds lines downwards from its top.
 * Measured with the game's font: How to play's two (1100 wide) stay two lines;
 * in the run's tutorial (700 wide) forward and back stays four lines, and the
 * sides step goes from two to three, so it moves up from y 40.837 to 65, where
 * the game puts its own three-line step (Step5), to stay in the middle of its
 * bubble. "forward and back": the game's "forward and backwards" would make
 * each a line longer. Any other words saying "device" say "PS Vita". */
static const struct {
  const char *from, *to;
  float y_from, y_to; /* its local y, moved when it gets a line more (0: stays) */
} vita_lines[] = {
  { "Tilt the device to the sides to control Fred horizontally",
    "Tilt the PS Vita or move the left stick to the sides to control Fred horizontally", 0, 0 },
  { "Tilt the device forward and backwards to control Fred vertically",
    "Tilt the PS Vita or move the left stick forward and back to control Fred vertically", 0, 0 },
  { "Tilt your device to the sides to control Fred horizontally",
    "Tilt your PS Vita or move the left stick to the sides to control Fred horizontally", 40.837f, 65.0f },
  { "Now, tilt your device forward and backwards to control Fred's movement on the vertical axis",
    "Now, tilt your PS Vita or move the left stick forward and back to control Fred's movement on the vertical "
    "axis",
    0, 0 },
};

/* a GUI3DText moved from y "from" to "to": only from where the game put it */
static void vita_line_y(void *gui_text, float from, float to) {
  void *tr = m_comp_transform ? call0(m_comp_transform, gui_text) : NULL;
  void *b = tr && get_lpos_m && set_lpos_m ? call0(get_lpos_m, tr) : NULL;
  if (!b)
    return;
  float p[3];
  memcpy(p, m_unbox(b), sizeof(p));
  if (fabsf(p[1] - from) > 0.5f)
    return;
  p[1] = to;
  call1(set_lpos_m, tr, p);
  so_log("[mods] tilt help: up from y %.3f to %.3f", from, to);
}

/* one text it swapped on this screen, held to see the screen loaded again
 * under the same number (Reset Game), which brings the game's words back */
static uint32_t tilt_held;

/* returns how many texts it swapped */
static int vita_words(void) {
  int done = 0;
  uint32_t n;
  void **items = vita_all(vt_text, &n);
  for (uint32_t i = 0; i < n; i++) {
    void *cur = NULL;
    m_get(items[i], f_text, &cur);
    char *c = cur ? m_to_utf8(cur) : NULL;
    const char *to = NULL;
    for (unsigned k = 0; c && !to && k < sizeof(vita_lines) / sizeof(vita_lines[0]); k++) {
      if (strcmp(c, vita_lines[k].from))
        continue;
      to = vita_lines[k].to;
      if (vita_lines[k].y_to)
        vita_line_y(items[i], vita_lines[k].y_from, vita_lines[k].y_to);
      set_text(items[i], to);
      so_log("[mods] tilt help: \"%s\"", to);
    }
    if (c && !to && strstr(c, "device")) {
      size_t len = strlen(c);
      char *out = malloc(len * 2 + 1), *o = out;
      for (const char *p = c; out && *p;) {
        if (!strncmp(p, "device", 6)) {
          memcpy(o, "PS Vita", 7);
          o += 7;
          p += 6;
        } else {
          *o++ = *p++;
        }
      }
      if (out) {
        *o = 0;
        set_text(items[i], out);
        so_log("[mods] tilt help: \"%s\"", out);
        free(out);
        to = "";
      }
    }
    if (to) {
      done++;
      if (!tilt_held && m_gc_new)
        tilt_held = m_gc_new(items[i], 0);
    }
    g_free_(c);
  }
  return done;
}

/* the game's tutorial is on (TutorialManager.Instance.Tutorial); 1 if unknown */
static int tutorial_on(void) {
  void *t = vm_tut_instance ? call0(vm_tut_instance, NULL) : NULL;
  void *b = t && vm_tut_on ? call0(vm_tut_on, t) : NULL;
  return vm_tut_instance && vm_tut_on && t ? (b && *(uint8_t *)m_unbox(b)) : 1;
}

/* returns how many pictures and texts it swapped */
static int vita_tutorial(void) {
  int done = 0;
  uint32_t n;
  void **items = vita_all(vt_o3d, &n); /* each picture's first frame */
  for (uint32_t i = 0; i < n; i++) {
    void *mat = NULL;
    m_get(items[i], vf_o3d_mat, &mat);
    done += vita_picture(mat);
  }
  items = vita_all(vt_two, &n); /* and its second */
  for (uint32_t i = 0; i < n; i++) {
    void *mat = NULL;
    m_get(items[i], vf_second, &mat);
    done += vita_picture(mat);
  }
  return done + vita_words();
}

/* The Vita's home screen (PS button) or sleep: a run in progress gets the
 * game's own pause screen, as if its pause button was tapped (PauseButton.Pause
 * does nothing when the run is paused already or a screen is fading in or
 * out), and a replay stops playing, so coming back never drops the player into
 * the middle of either. Called from the game's thread. */
void mods_app_paused(void) {
  if (ready <= 0 || ex_state || !t_pause || !m_pause || !t_game || !f_playing_replay)
    return;
  void *game = find_type(t_game);
  uint8_t replay = 0;
  if (game)
    m_get(game, f_playing_replay, &replay);
  if (replay) {
    if (replay_ok && replay_playing() == 1) {
      set_play(0);
      so_log("[mods] PS button: the replay stops");
    }
    return;
  }
  void *button = find_type(t_pause);
  if (button) {
    call0(m_pause, button);
    so_log("[mods] PS button: the run is paused");
  }
}

/* ---- menus: the D-pad and the OK button ----
 * The game's menus are its own GUI3D system: a GUI3DManager has a camera and
 * panels, a GUI3DPanel its controls. A tap goes to the panel under the finger
 * whose CheckEvents is on, and on to the control whose rectangle (Position()
 * and Size(), from the panel's middle) holds the finger: the game acts on the
 * press (OnClick), and on the release for a few (OnRelease; the replay list
 * asks to delete after a second held). The D-pad moves a highlight between
 * the controls a tap would reach right now (as for a tap, whether a control
 * is drawn doesn't count: the game turns a hidden panel's taps off itself),
 * and the OK button taps the one highlighted as a finger would: down while
 * it is held, up when it is let go. A slider (Settings' volumes) moves a step with left and right: a tap a
 * step along it, where the game's own tap sets it. Touching the screen hides
 * the highlight until a button is used again. */
static int menu_bool(void *m, void *obj) {
  void *b = obj ? call0(m, obj) : NULL;
  return b && *(uint8_t *)m_unbox(b);
}
static int menu_active(void *comp) { return menu_bool(mm_go_active, call0(mm_gameobject, comp)); }

static int menu_to_screen(void *cam, float w[3], float s[2]) {
  void *b = call1(m_w2s, cam, w);
  if (!b)
    return 0;
  float v[3];
  memcpy(v, m_unbox(b), sizeof(v));
  s[0] = v[0];
  s[1] = (float)SCREEN_H - v[1]; /* Unity counts screen y up from the bottom */
  return 1;
}

static void menu_add(void *ctrl, void *cam, const float pp[3]) {
  if (!ctrl || n_items >= MENU_MAX)
    return;
  const char *cls = m_class_name(m_obj_class(ctrl));
  /* the plain GUI3DButton and GUI3DInteractiveObject do nothing (the menus'
   * backgrounds, the banner behind a run's "PAUSE"), and a run's pause
   * button is START's, the Back button's and the PS button's */
  if (!cls || !strcmp(cls, "GUI3DButton") || !strcmp(cls, "GUI3DInteractiveObject") || !strcmp(cls, "PauseButton"))
    return;
  int slider = m_isinst(ctrl, mn_slider) != NULL;
  uint8_t on = 0;
  m_get(ctrl, slider ? mf_sl_events : mf_io_events, &on);
  if (!on || !menu_active(ctrl))
    return;
  if (m_isinst(ctrl, mn_slot)) { /* the replay list: an empty space does nothing (buttonActive) */
    uint8_t used = 0;
    m_get(ctrl, mf_slot_on, &used);
    if (!used)
      return;
  }
  void *bp = call0(slider ? mm_bar_pos : mm_o3d_pos, ctrl);
  void *bs = bp ? call0(slider ? mm_bar_size : mm_o3d_size, ctrl) : NULL;
  if (!bs)
    return;
  float p[3], s[3];
  memcpy(p, m_unbox(bp), sizeof(p));
  memcpy(s, m_unbox(bs), sizeof(s));
  float w0[3] = { pp[0] + p[0] - s[0] / 2, pp[1] + p[1] - s[1] / 2, pp[2] };
  float w1[3] = { pp[0] + p[0] + s[0] / 2, pp[1] + p[1] + s[1] / 2, pp[2] };
  float a[2], b[2];
  if (!menu_to_screen(cam, w0, a) || !menu_to_screen(cam, w1, b))
    return;
  menu_item *it = &items[n_items];
  it->r[0] = a[0] < b[0] ? a[0] : b[0];
  it->r[2] = a[0] < b[0] ? b[0] : a[0];
  it->r[1] = a[1] < b[1] ? a[1] : b[1];
  it->r[3] = a[1] < b[1] ? b[1] : a[1];
  it->x = (it->r[0] + it->r[2]) / 2;
  it->y = (it->r[1] + it->r[3]) / 2;
  if (it->x < 0 || it->x > SCREEN_W || it->y < 0 || it->y > SCREEN_H)
    return; /* off the screen: a panel eased away */
  it->obj = ctrl;
  it->kind = slider;
  it->cam = cam;
  uint8_t ticked = 0;
  if (m_isinst(ctrl, mn_checkbox))
    m_get(ctrl, mf_checked, &ticked);
  it->checked = ticked;
  snprintf(it->cls, sizeof(it->cls), "%s", cls);
  void *nm = call0(m_obj_name, ctrl);
  char *c = nm ? m_to_utf8(nm) : NULL;
  snprintf(it->name, sizeof(it->name), "%s", c ? c : "");
  g_free_(c);
  n_items++;
}

static void menu_vec(void *m, void *obj, float v[3]);

/* every control a tap would reach now: the managers taking taps, their
 * panels taking taps, and their controls taking taps, switched on and shown */
static void menu_scan(void) {
  uint64_t t0 = sceKernelGetProcessTimeWide();
  n_items = 0;
  uint32_t nm;
  void **mgrs = all_of(t_manager, &nm);
  for (uint32_t i = 0; mgrs && i < nm; i++) {
    void *cam = NULL, *panels = NULL;
    uint8_t on = 0;
    m_get(mgrs[i], mf_mgr_events, &on);
    if (!on || !menu_bool(mm_beh_enabled, mgrs[i]))
      continue;
    m_get(mgrs[i], f_gui_camera, &cam);
    m_get(mgrs[i], mf_mgr_panels, &panels);
    if (!cam || !panels || !menu_bool(mm_beh_enabled, cam))
      continue;
    uint32_t np = ((uint32_t *)panels)[3]; /* MonoArray: vtable, sync, bounds, length, items */
    void **pa = (void **)((uint8_t *)panels + 16);
    for (uint32_t j = 0; j < np; j++) {
      void *panel = pa[j], *list = NULL;
      on = 0;
      if (panel)
        m_get(panel, f_panel_events, &on);
      if (!on || !menu_active(panel))
        continue;
      void *ptr = call0(m_comp_transform, panel), *pp = ptr ? call0(m_tr_pos, ptr) : NULL;
      m_get(panel, mf_panel_controls, &list);
      if (!pp || !list)
        continue;
      float ppos[3];
      memcpy(ppos, m_unbox(pp), sizeof(ppos));
      if (!lf_items) { /* List<IGUI3DInteractiveObject> */
        void *lk = m_obj_class(list);
        lf_items = m_field(lk, "_items");
        lf_size = m_field(lk, "_size");
        if (!lf_items || !lf_size) {
          so_log("[menu] the panels' control lists can't be read: no D-pad in menus");
          menu_ok = 0;
          n_items = 0;
          return;
        }
      }
      void *arr = NULL;
      int32_t cnt = 0;
      m_get(list, lf_items, &arr);
      m_get(list, lf_size, &cnt);
      uint32_t cap = arr ? ((uint32_t *)arr)[3] : 0;
      void **c = arr ? (void **)((uint8_t *)arr + 16) : NULL;
      for (int32_t k = 0; c && k < cnt && (uint32_t)k < cap; k++)
        menu_add(c[k], cam, ppos);
    }
  }
  if (ex_rect_ok && n_items < MENU_MAX) { /* the replay's Export: the port's own button */
    menu_item *it = &items[n_items++];
    it->obj = (void *)ex_rect;
    memcpy(it->r, ex_rect, sizeof(it->r));
    it->x = (ex_rect[0] + ex_rect[2]) / 2;
    it->y = (ex_rect[1] + ex_rect[3]) / 2;
    it->kind = 2;
    it->checked = 0;
    it->cam = NULL;
    snprintf(it->cls, sizeof(it->cls), "Export");
    snprintf(it->name, sizeof(it->name), "Export");
  }
  /* test: what the D-pad can reach, each time that changes */
  static uint32_t last_sum = 1;
  uint32_t sum = (uint32_t)n_items;
  for (int i = 0; i < n_items; i++)
    sum = sum * 31u + (uint32_t)(uintptr_t)items[i].obj;
  if (sum != last_sum) {
    last_sum = sum;
    so_log("[menu] %d controls (scan %d us):", n_items, (int)(sceKernelGetProcessTimeWide() - t0));
    for (int i = 0; i < n_items; i++) {
      /* and where the control itself is (its transform) */
      float w[3], d[2] = { -1, -1 };
      menu_vec(m_tr_pos, items[i].kind == 2 ? NULL : call0(m_comp_transform, items[i].obj), w);
      if (items[i].cam)
        menu_to_screen(items[i].cam, w, d);
      so_log("[menu]   %s \"%s\" %.0f,%.0f - %.0f,%.0f (itself at %.0f,%.0f)%s%s", items[i].cls, items[i].name,
             (double)items[i].r[0], (double)items[i].r[1], (double)items[i].r[2], (double)items[i].r[3], (double)d[0],
             (double)d[1], items[i].kind == 1 ? " slider" : "", items[i].checked ? " ticked" : "");
    }
  }
}

/* a character on character select: L and R pick these, the D-pad never goes to them */
static int menu_char(int i) { return !strcmp(items[i].cls, "AvatarCheckbox"); }

static int menu_find(void *obj) {
  for (int i = 0; obj && i < n_items; i++)
    if (items[i].obj == obj)
      return i;
  return -1;
}

/* where the highlight starts on a screen: back where it was before a pop-up
 * covered it; on a pop-up the answer that changes nothing; else the screen's
 * main button (on character select its Play: the D-pad doesn't go to the
 * characters, L and R pick them, rodi 29 Nov 2026); else the top-left one */
static int menu_default(void) {
  for (int h = n_hist - 1; h >= 0; h--) {
    int i = menu_find(hist[h]);
    if (i >= 0) {
      n_hist = h;
      return i;
    }
  }
  static const char *const first[] = {
    "No", "Not now, thanks!", "Close",                         /* pop-ups */
    "ResumeGameButton", "PlayAgainButton", "PlayPauseButton", /* pause, game over, a replay */
    "PlayButton", "EasyButton", "Slot1",                       /* menu, characters, how to play; levels; replays */
  };
  for (unsigned n = 0; n < sizeof(first) / sizeof(first[0]); n++)
    for (int i = 0; i < n_items; i++)
      if (!strcmp(items[i].name, first[n]))
        return i;
  for (int i = 0; i < n_items; i++)
    if (items[i].checked && !menu_char(i))
      return i;
  int best = -1;
  for (int i = 0; i < n_items; i++)
    if (menu_char(i))
      continue;
    else if (best < 0 || items[i].y < items[best].y - 12 ||
        (items[i].y <= items[best].y + 12 && items[i].x < items[best].x))
      best = i;
  return best;
}

/* the next control the way pressed (1 up, 2 down, 3 left, 4 right), as on a
 * grid: left and right stay in the row; up and down go to the nearest row
 * that way, to the box chosen in it if it has one (the characters), else to
 * the control most in line */
static int menu_step(int from, int dir) {
  const float ROW = 24.0f; /* pixels: middles this close are in one row */
  float fx = items[from].x, fy = items[from].y;
  int best = -1;
  float bd = 0;
  if (dir >= 3) {
    for (int i = 0; i < n_items; i++) {
      float dy = items[i].y - fy, d = dir == 4 ? items[i].x - fx : fx - items[i].x;
      if (i == from || dy > ROW || dy < -ROW || d <= 1.0f || menu_char(i))
        continue;
      if (best < 0 || d < bd) {
        best = i;
        bd = d;
      }
    }
    return best;
  }
  float row = -1;
  for (int i = 0; i < n_items; i++) {
    float d = dir == 2 ? items[i].y - fy : fy - items[i].y;
    if (d > ROW && !menu_char(i) && (row < 0 || d < row))
      row = d;
  }
  if (row < 0)
    return -1;
  for (int i = 0; i < n_items; i++) {
    float d = dir == 2 ? items[i].y - fy : fy - items[i].y, dx = items[i].x - fx;
    if (d < row - 0.5f || d > row + ROW || menu_char(i))
      continue; /* not in that row, or a character */
    if (items[i].checked)
      return i;
    dx = dx < 0 ? -dx : dx;
    if (best < 0 || dx < bd) {
      best = i;
      bd = dx;
    }
  }
  return best;
}

/* ---- the highlight itself ----
 * The highlighted control's own words (its GUI3DText: a child of it, or the
 * nearest one level with or above it under the same parent, as the Settings'
 * labels are) turn the yellow of the game's frame round the character picked;
 * a control with no words (a face, a replay) grows a little. The game draws
 * both, so its fades and pop-ups cover them as they cover the rest. */
static const float HL_YELLOW[3] = { 0.97f, 0.69f, 0.06f };
#define HL_GROW 1.12f
typedef struct {
  uint32_t text, inst; /* GC handles: the word (GUI3DText), its material copy */
  float colour[4];     /* its own colour */
} lit_text;
static lit_text lit[4];
static int n_lit;
static uint32_t grown[3];       /* GC handles: the transforms grown (the control, and */
static float grown_scale[3][3]; /* what is drawn behind it), and their own scales */
static int n_grown;
static void *lit_for;        /* the control lit (compared only) */

/* the word yellow; again if the game has set its material since */
static int text_lit(lit_text *t) {
  void *text = m_gc_get(t->text), *r = text ? call0(m_comp_renderer, text) : NULL;
  void *cur = r ? call0(m_shared_mat, r) : NULL;
  if (!cur)
    return 0;
  if (t->inst && m_gc_get(t->inst) == cur) {
    /* still our copy: check it is still yellow (the game can colour it again) */
    void *cc = call0(mm_mat_color, cur);
    float *now = cc ? (float *)m_unbox(cc) : NULL;
    if (now && (now[0] != HL_YELLOW[0] || now[1] != HL_YELLOW[1] || now[2] != HL_YELLOW[2])) {
      float y[4] = { HL_YELLOW[0], HL_YELLOW[1], HL_YELLOW[2], now[3] };
      call1(m_set_color, cur, y);
    }
    return 1;
  }
  if (t->inst)
    m_gc_free(t->inst);
  t->inst = 0;
  void *inst = call0(m_get_material, r); /* the word's own copy of its material */
  void *c = inst ? call0(mm_mat_color, inst) : NULL;
  if (!c)
    return 0;
  memcpy(t->colour, m_unbox(c), sizeof(t->colour));
  t->inst = m_gc_new(inst, 0);
  float y[4] = { HL_YELLOW[0], HL_YELLOW[1], HL_YELLOW[2], t->colour[3] };
  call1(m_set_color, inst, y);
  return 1;
}

static void menu_unlight(void) {
  for (int i = 0; i < n_lit; i++) {
    void *text = m_gc_get(lit[i].text), *r = text ? call0(m_comp_renderer, text) : NULL;
    void *inst = lit[i].inst ? m_gc_get(lit[i].inst) : NULL;
    if (r && inst && call0(m_shared_mat, r) == inst)
      call1(m_set_color, inst, lit[i].colour); /* its own colour back */
    if (lit[i].inst)
      m_gc_free(lit[i].inst);
    m_gc_free(lit[i].text);
  }
  n_lit = 0;
  for (int i = 0; i < n_grown; i++) {
    void *tr = m_gc_get(grown[i]);
    if (tr)
      call1(m_set_lscale, tr, grown_scale[i]);
    m_gc_free(grown[i]);
  }
  n_grown = 0;
  lit_for = NULL;
}

static void menu_vec(void *m, void *obj, float v[3]) {
  void *b = obj ? call0(m, obj) : NULL;
  if (b)
    memcpy(v, m_unbox(b), sizeof(float) * 3);
  else
    v[0] = v[1] = v[2] = 0;
}

/* a control's words: its own (children), else its label beside it under the
 * same parent: the nearest one over it or to its right (the layouts' 1024 x
 * 768 units), with any about as near (the "Found a bug?" corner's two lines) */
static int menu_labels(void *ctrl, void *out[4]) {
  void *tr = call0(m_comp_transform, ctrl), *parent = tr ? call0(m_tr_parent, tr) : NULL;
  uint32_t n;
  void **t = tr ? all_of(t_text, &n) : NULL;
  if (!t)
    return 0;
  int k = 0;
  void *sib[16];
  float dist[16];
  int ns = 0;
  float cp[3], cs[3];
  menu_vec(get_lpos_m, tr, cp);
  menu_vec(mm_tr_lscale, tr, cs);
  for (uint32_t i = 0; i < n; i++) {
    void *ttr = call0(m_comp_transform, t[i]), *tp = ttr ? call0(m_tr_parent, ttr) : NULL;
    if (!tp || (tp != tr && tp != parent) || !menu_active(t[i]))
      continue;
    if (tp == tr) {
      if (k < 4)
        out[k++] = t[i];
      continue;
    }
    float p[3];
    menu_vec(get_lpos_m, ttr, p);
    float dx = p[0] - cp[0], dy = p[1] - cp[1], d = sqrtf(dx * dx + dy * dy);
    /* over it (within its width, up to twice its height or 120 above: not a
     * screen's title), or to its right on its line (the tutorial's box) */
    float cap = 2 * cs[1] < 120.0f ? 2 * cs[1] : 120.0f;
    int over = fabsf(dx) <= cs[0] / 2 && dy >= -cs[1] / 4 && dy <= cap;
    int right = dx > 0 && dx <= 260.0f && fabsf(dy) <= cs[1] / 2;
    if ((over || right) && ns < 16) {
      sib[ns] = t[i];
      dist[ns++] = d;
    }
  }
  if (k)
    return k;
  float d0 = 1e9f;
  for (int i = 0; i < ns; i++)
    d0 = dist[i] < d0 ? dist[i] : d0;
  for (int i = 0; i < ns && k < 4; i++)
    if (dist[i] <= d0 + 40.0f)
      out[k++] = sib[i];
  return k;
}

/* lights items[i] (after a scan), or keeps it lit */
static void menu_light(int i) {
  if (i >= 0 && items[i].obj == lit_for) {
    for (int k = 0; k < n_lit; k++)
      text_lit(&lit[k]);
    return;
  }
  menu_unlight();
  if (i < 0)
    return;
  lit_for = items[i].obj;
  void *texts[4];
  int n = 0;
  if (items[i].kind == 2) {
    if (ex_label)
      texts[n++] = ex_label;
  } else {
    n = menu_labels(items[i].obj, texts);
  }
  for (int k = 0; k < n; k++) {
    lit[n_lit].text = m_gc_new(texts[k], 0);
    lit[n_lit].inst = 0;
    if (text_lit(&lit[n_lit]))
      n_lit++;
    else
      m_gc_free(lit[n_lit].text);
  }
  if (!n_lit && items[i].kind != 2) {
    /* no words: it grows, with what is drawn at its spot under the same parent
     * (the save window's empty replays are the frames behind them) */
    void *tr = call0(m_comp_transform, items[i].obj), *parent = tr ? call0(m_tr_parent, tr) : NULL;
    void *grow[3] = { tr, NULL, NULL };
    int ng = tr ? 1 : 0;
    void *nb = parent ? call0(mm_tr_count, parent) : NULL;
    int count = nb ? *(int32_t *)m_unbox(nb) : 0;
    float cp[3];
    menu_vec(get_lpos_m, tr, cp);
    for (int32_t c = 0; c < count && ng < 3; c++) {
      void *ch = call1(mm_tr_child, parent, &c);
      float p[3];
      if (!ch || ch == tr)
        continue;
      menu_vec(get_lpos_m, ch, p);
      if (fabsf(p[0] - cp[0]) <= 2.0f && fabsf(p[1] - cp[1]) <= 2.0f && menu_active(ch))
        grow[ng++] = ch;
    }
    for (int g = 0; g < ng; g++) {
      void *b = call0(mm_tr_lscale, grow[g]);
      if (!b)
        continue;
      memcpy(grown_scale[n_grown], m_unbox(b), sizeof(grown_scale[0]));
      float s[3] = { grown_scale[n_grown][0] * HL_GROW, grown_scale[n_grown][1] * HL_GROW, grown_scale[n_grown][2] };
      call1(m_set_lscale, grow[g], s);
      grown[n_grown++] = m_gc_new(grow[g], 0);
    }
  }
  /* test: where the words are on screen */
  for (int k = 0; k < n_lit; k++) {
    void *text = m_gc_get(lit[k].text), *ttr = text ? call0(m_comp_transform, text) : NULL;
    float w[3], s[2] = { -1, -1 };
    menu_vec(m_tr_pos, ttr, w);
    if (items[i].cam)
      menu_to_screen(items[i].cam, w, s);
    so_log("[menu]   lit: word at %.0f,%.0f", (double)s[0], (double)s[1]);
  }
  if (n_grown)
    so_log("[menu]   lit: grown, %d thing(s) (no words)", n_grown);
}

static float focus_at[2]; /* the middle of the control highlighted, on screen */

static void menu_set(int i, const char *why) {
  void *was = focus;
  focus = i >= 0 ? items[i].obj : NULL;
  if (i >= 0) {
    focus_at[0] = items[i].x;
    focus_at[1] = items[i].y;
  }
  if (focus && focus != was)
    so_log("[menu] highlight (%s): %s \"%s\"", why, items[i].cls, items[i].name);
  menu_light(i);
}

static int menu_ready(void) { return ready > 0 && menu_ok && !ex_state; }

/* a button pressed while no highlight showed: it shows, on what a finger
 * last touched (a character picked by hand), else where it was (if it can
 * still be reached), else where a screen starts. Returns 1 when that is all
 * the press does: a move (D-pad) from what was touched goes on from it, as L
 * and R do; any other press only shows it */
static int menu_wake(int moving) {
  if (pad_mode && lit_for && menu_find(focus) >= 0)
    return 0;
  pad_mode = 1;
  int i = -1;
  for (int k = 0; touch_new && k < n_items; k++)
    if (touch_at[0] >= items[k].r[0] && touch_at[0] <= items[k].r[2] && touch_at[1] >= items[k].r[1] &&
        touch_at[1] <= items[k].r[3])
      i = k;
  touch_new = 0;
  if (i >= 0 && menu_char(i))
    i = -1; /* a character: picked by hand, the highlight stays on the buttons */
  int touched = i >= 0;
  if (i < 0)
    i = menu_find(focus);
  if (i >= 0 && menu_char(i))
    i = -1;
  menu_set(i >= 0 ? i : menu_default(), touched ? "touched" : "shown");
  return !(moving && touched);
}

/* Settings' volume bars: a press is one of the steps a finger gives, 21
 * from empty to full: the bar empty, its two ends alone, then one to
 * SegmentsCount (20) pieces between them. It shows
 * (int)(Progress / 100 * SegmentsCount) pieces (RefreshMesh: a float rounded
 * down, so a Progress right on a piece's start can show one fewer), the ends
 * from Progress 1, and a tap sets Progress to the nearest half piece
 * (GUI3DSlider.OnPress). So from what it shows now (its mesh: 6 triangle
 * corners a piece and the 2 ends), tap the middle of the next piece, well
 * inside it, or its very end at full and empty. Returns the half piece from
 * the left to tap, -1 for nothing. */
static int menu_slider_step(menu_item *it, int right) {
  void *tris = NULL, *pb = call0(mm_progress, it->obj);
  int32_t seg = 0;
  m_get(it->obj, mf_segments, &seg);
  m_get(it->obj, mf_bar_tris, &tris);
  if (seg <= 0 || !tris || !pb)
    return -1;
  int prog = *(int32_t *)m_unbox(pb);
  int shown = (int)((uint32_t *)tris)[3] / 6 - 2;
  int step = prog == 0 ? 0 : shown + 1; /* 0 empty, 1 the ends alone, n + 1 with n pieces */
  int to = step + (right ? 1 : -1);
  to = to < 0 ? 0 : to > seg + 1 ? seg + 1 : to;
  so_log("[menu] %s: step %d of %d -> %d", it->name, step, (int)seg + 1, to);
  if (to == 0)
    return 0;                                 /* Progress 0 */
  int n = to - 1;                             /* pieces */
  return n == seg ? 2 * seg : 2 * n + 1;      /* full, or the middle of piece n + 1 (n = 0: Progress 2) */
}

int mods_menu_move(int dir, float *x, float *y) {
  if (!menu_ready())
    return 0;
  menu_scan();
  if (menu_wake(1))
    return 0;
  int i = menu_find(focus);
  if (items[i].kind == 1 && dir >= 3) {
    int k = menu_slider_step(&items[i], dir == 4);
    if (k < 0)
      return 0;
    int32_t seg = 0;
    m_get(items[i].obj, mf_segments, &seg);
    float x0 = items[i].r[0] + 0.5f, x1 = items[i].r[2] - 0.5f;
    float tx = items[i].r[0] + (items[i].r[2] - items[i].r[0]) * (float)k / (float)(2 * seg);
    *x = tx < x0 ? x0 : tx > x1 ? x1 : tx;
    *y = items[i].y;
    return 1;
  }
  int j = menu_step(i, dir);
  if (j >= 0)
    menu_set(j, "D-pad");
  return 0;
}

int mods_menu_ok(float *x, float *y) {
  if (!menu_ready())
    return 0;
  menu_scan();
  if (menu_wake(0))
    return 0;
  menu_item *it = &items[menu_find(focus)];
  if (it->kind == 1)
    return 0; /* a slider moves with left and right */
  so_log("[menu] OK on %s \"%s\" at %.0f,%.0f", it->cls, it->name, (double)it->x, (double)it->y);
  if (it->kind == 2) {
    ex_tap = 1; /* the port's own button */
    return 0;
  }
  *x = it->x;
  *y = it->y;
  return 1;
}

/* a finger on a menu: the highlight moves to what it touched (a character
 * picked by hand leaves it where it is). It never hides: it shows from the
 * moment a screen opens, so the first button press already acts (rodi, 29 Nov
 * 2026; it used to hide on a touch and come back on the next press) */
void mods_menu_touched(float x, float y) {
  touch_at[0] = x;
  touch_at[1] = y;
  touch_new = 0;
  if (!menu_ready() || (mods_in_game && !mods_menu_stick()))
    return; /* not in a run being played: a scan there costs time */
  menu_scan();
  for (int k = 0; k < n_items; k++)
    if (!menu_char(k) && x >= items[k].r[0] && x <= items[k].r[2] && y >= items[k].r[1] && y <= items[k].r[3]) {
      menu_set(k, "touched");
      return;
    }
}

/* after each frame while the buttons are in use: keep the highlight lit
 * (the game can set a word's material again), and find a new control when
 * the one highlighted goes */
static void menu_frame(int frame, int new_screen) {
  if (!menu_ok)
    return;
  static int screen_frame0;
  if (new_screen) /* the screen's buttons are looked for every 2 frames while they appear (they slide in) */
    screen_frame0 = frame;
  if (new_screen) { /* the last screen's objects are gone */
    menu_unlight();
    focus = NULL;
    n_hist = 0;
    menu_next = 0;
  }
  /* in a played run, a scan every 30 frames (it takes longer there); the
   * moment a pause, replay or end screen shows, a scan straight away */
  int playing = mods_in_game && !mods_menu_stick();
  static int was_playing;
  if (was_playing && !playing)
    menu_next = 0;
  was_playing = playing;
  if (!pad_mode || frame < menu_next)
    return;
  if (ex_state) { /* the replay records: the bar is away */
    menu_unlight();
    return;
  }
  menu_scan();
  /* in a run: less often, the scan takes longer there; while a screen's
   * buttons slide in (its first 2 s), every 2 frames, so the highlight shows
   * as soon as they can be pressed (15 frames late before, 1 Dec 2026) */
  menu_next = frame + (n_items ? 3 : playing ? 30 : frame - screen_frame0 < 120 ? 2 : mods_in_game ? 30 : 15);
  int i = menu_find(focus);
  if (i < 0 && focus) {
    /* swapped for another control in the same place (character select's
     * Play becomes its Buy, our "Locked", for a locked character): the
     * highlight stays there */
    for (int k = 0; k < n_items; k++)
      if (!menu_char(k) && focus_at[0] >= items[k].r[0] && focus_at[0] <= items[k].r[2] &&
          focus_at[1] >= items[k].r[1] && focus_at[1] <= items[k].r[3]) {
        menu_set(k, "same place");
        return;
      }
  }
  if (i < 0) {
    if (focus) { /* covered by a pop-up, or gone: remembered for when it's back */
      if (n_hist == 4)
        memmove(hist, hist + 1, sizeof(hist[0]) * 3), n_hist = 3;
      hist[n_hist++] = focus;
    }
    menu_set(menu_default(), "new screen");
    return;
  }
  menu_set(i, "follow");
}

/* ---- START and Back in a run ----
 * START pauses a run with the game's own pause (PauseButton.Pause), as the
 * Vita's own games do, and carries it on (ResumeGameButton.Resume). Back
 * (the game's Escape) pauses a run too, but on the pause screen the game's
 * pause button answers it as well and pauses again in the same frame, so
 * there Back carries on through Resume instead. */

/* the pause screen on show: its Resume button */
static void *paused_resume(void) {
  void *r = find_type(t_resume), *screen = NULL;
  uint8_t on = 0;
  if (r)
    m_get(r, f_resume_screen, &screen);
  if (screen)
    m_get(screen, f_panel_events, &on);
  return on ? r : NULL;
}

static int run_ok(void) { /* a run on (not a replay), the pieces found */
  if (ready <= 0 || ex_state || !mods_in_game || !t_resume || !m_resume || !f_resume_screen || !t_pause || !m_pause ||
      !t_game || !f_playing_replay || !replay_ok)
    return 0;
  void *game = find_type(t_game);
  uint8_t replay = 0;
  if (game)
    m_get(game, f_playing_replay, &replay);
  return game && !replay;
}

/* a control a tap would reach now: its panel and manager take taps (as in
 * menu_scan) */
static int menu_reachable(void *ctrl) {
  uint8_t on = 0;
  m_get(ctrl, mf_io_events, &on);
  if (!on || !menu_active(ctrl) || !lf_items)
    return 0;
  uint32_t nm;
  void **mgrs = all_of(t_manager, &nm);
  for (uint32_t i = 0; mgrs && i < nm; i++) {
    void *panels = NULL;
    on = 0;
    m_get(mgrs[i], mf_mgr_events, &on);
    if (!on || !menu_bool(mm_beh_enabled, mgrs[i]))
      continue;
    m_get(mgrs[i], mf_mgr_panels, &panels);
    uint32_t np = panels ? ((uint32_t *)panels)[3] : 0;
    void **pa = panels ? (void **)((uint8_t *)panels + 16) : NULL;
    for (uint32_t j = 0; j < np; j++) {
      void *list = NULL, *arr = NULL;
      int32_t cnt = 0;
      on = 0;
      if (pa[j])
        m_get(pa[j], f_panel_events, &on);
      if (!on || !menu_active(pa[j]))
        continue;
      m_get(pa[j], mf_panel_controls, &list);
      if (list) {
        m_get(list, lf_items, &arr);
        m_get(list, lf_size, &cnt);
      }
      void **c = arr ? (void **)((uint8_t *)arr + 16) : NULL;
      for (int32_t k = 0; c && k < cnt && (uint32_t)k < ((uint32_t *)arr)[3]; k++)
        if (c[k] == ctrl)
          return 1;
    }
  }
  return 0;
}

int mods_start(float *x, float *y) {
  if (!run_ok()) { /* on a menu: its Play (main menu, characters, how to play) */
    if (mods_in_game || !menu_ready())
      return 0;
    menu_scan();
    for (int i = 0; i < n_items; i++)
      if (items[i].kind == 0 && !strcmp(items[i].name, "PlayButton")) {
        *x = items[i].x;
        *y = items[i].y;
        so_log("[menu] START on %s \"%s\"", items[i].cls, items[i].name);
        return 2;
      }
    return 0;
  }
  void *r = paused_resume();
  if (r) {
    call0(m_resume, r);
    so_log("[mods] START: the run carries on");
    return 1;
  }
  void *button = find_type(t_pause);
  if (!button || !menu_reachable(button)) /* not between runs (game over) */
    return 0;
  call0(m_pause, button);
  so_log("[mods] START: the run is paused");
  pad_mode = 1; /* the buttons are in use: Resume Game lit, right away */
  menu_next = 0;
  return 1;
}

/* Application.LoadLevel(string): of its two overloads, the one taking a name */
static void *load_level_by_name(void *app) {
  void *(*get_methods)(void *, void **) = mono("mono_class_get_methods");
  void *(*sig_of)(void *) = mono("mono_method_signature");
  void *(*params)(void *, void **) = mono("mono_signature_get_params");
  uint32_t (*count)(void *) = mono("mono_signature_get_param_count");
  int (*type_of)(void *) = mono("mono_type_get_type");
  const char *(*name_of_m)(void *) = mono("mono_method_get_name");
  if (!app || !get_methods || !sig_of || !params || !count || !type_of || !name_of_m)
    return NULL;
  void *iter = NULL, *m;
  while ((m = get_methods(app, &iter))) {
    void *s = strcmp(name_of_m(m), "LoadLevel") ? NULL : sig_of(m), *pi = NULL;
    void *t = s && count(s) == 1 ? params(s, &pi) : NULL;
    if (t && type_of(t) == 0x0e) /* MONO_TYPE_STRING */
      return m;
  }
  return NULL;
}

/* Back in a replay: the game's PauseButton loads a scene named "MainMenu",
 * the iPhone build's name; this build's main menu is "MainMenu_Android" and
 * it has no "MainMenu" (its scene list), so the game closed (1 Dec 2026).
 * Back goes to the main menu, as the game means; while a replay is being
 * exported it does nothing, so the video isn't cut off */
static int replay_back(void) {
  if (ready <= 0 || !mods_in_game || !t_game || !f_playing_replay)
    return 0;
  void *game = find_type(t_game);
  uint8_t replay = 0;
  if (game)
    m_get(game, f_playing_replay, &replay);
  if (!replay)
    return 0;
  if (ex_state) {
    so_log("[mods] Back in a replay: ignored while it exports");
    return 1;
  }
  if (!m_load_level_s)
    return 0;
  void *exc = NULL, *args[1] = { m_string_new(m_domain_get(), "MainMenu_Android") };
  m_invoke(m_load_level_s, NULL, args, &exc);
  so_log("[mods] Back in a replay: main menu%s", exc ? " (failed)" : "");
  return 1;
}

int mods_back(void) {
  if (replay_back())
    return 1;
  void *r = run_ok() ? paused_resume() : NULL;
  if (!r)
    return 0;
  call0(m_resume, r);
  so_log("[mods] Back: the run carries on");
  return 1;
}

/* the left stick moves round menus too, as in Sony's games, but not while it
 * steers: in a run being played (the pause button's panel takes taps, the
 * pause screen isn't up, not a replay). Each frame: only reads fields of
 * this screen's GameLogic and ResumeGameButton (found by mods_frame). */
int mods_menu_stick(void) {
  if (ready <= 0 || !menu_ok)
    return 0;
  if (!mods_in_game)
    return 1;
  void *game = st_game ? m_gc_get(st_game) : NULL, *res = st_resume ? m_gc_get(st_resume) : NULL;
  if (!game || !f_pause_btn_panel)
    return 0;
  uint8_t replay = 0, paused = 0, on = 0;
  void *screen = NULL, *panel = NULL;
  m_get(game, f_playing_replay, &replay);
  if (res)
    m_get(res, f_resume_screen, &screen);
  if (screen)
    m_get(screen, f_panel_events, &paused);
  m_get(game, f_pause_btn_panel, &panel);
  if (panel)
    m_get(panel, f_panel_events, &on);
  return replay || paused || !on;
}

static void stick_frame(int frame, int new_screen) {
  if (new_screen || !mods_in_game) {
    if (st_game)
      m_gc_free(st_game);
    if (st_resume)
      m_gc_free(st_resume);
    st_game = st_resume = 0;
  }
  if (!mods_in_game || !m_gc_new || (st_game && frame % 60))
    return;
  /* once a second: still there? (Reset Game loads the screen again under
   * the same number). Finding them again costs more than asking. */
  if (st_game && call0(m_comp_transform, m_gc_get(st_game)))
    return;
  if (st_game)
    m_gc_free(st_game);
  if (st_resume)
    m_gc_free(st_resume);
  void *g = t_game ? find_type(t_game) : NULL, *r = t_resume ? find_type(t_resume) : NULL;
  st_game = g ? m_gc_new(g, 0) : 0;
  st_resume = r ? m_gc_new(r, 0) : 0;
}

/* L and R: pick the previous or next character, as a finger tapping it does
 * (the game ticks it yellow: picked), from the one picked, in reading order
 * (row by row, left to right); at the ends it stops. The highlight stays on
 * the screen's buttons (rodi, 29 Nov 2026). Returns 2 when it picked it, 1
 * with where to tap when it couldn't, 0 for nothing to do. */
int mods_menu_shoulder(int dir, float *x, float *y) {
  static void *last_pick; /* the character L or R picked last (compared only) */
  static uint64_t last_at;
  if (!menu_ready())
    return 0;
  menu_scan();
  const float ROW = 24.0f;
  /* from the one L or R picked last, if under a second ago: the game may not
   * have ticked it yet, and a quick second press goes on from it */
  int from = sceKernelGetProcessTimeWide() - last_at < 1000000 ? menu_find(last_pick) : -1;
  if (from >= 0 && !menu_char(from))
    from = -1;
  for (int i = 0; from < 0 && i < n_items; i++)
    if (menu_char(i) && items[i].checked)
      from = i;
  if (from < 0)
    return 0; /* no characters here */
#define BEFORE(a, b) (items[a].y < items[b].y - ROW || (items[a].y <= items[b].y + ROW && items[a].x < items[b].x))
  int j = -1;
  for (int i = 0; i < n_items; i++) {
    if (i == from || !menu_char(i))
      continue;
    if (dir == 4 ? !BEFORE(from, i) : !BEFORE(i, from))
      continue; /* not that way */
    if (j < 0 || (dir == 4 ? BEFORE(i, j) : BEFORE(j, i)))
      j = i; /* the nearest that way */
  }
#undef BEFORE
  if (j < 0)
    return 0; /* at the end: stays */
  so_log("[menu] %s: pick %s \"%s\"", dir == 3 ? "L" : "R", items[j].cls, items[j].name);
  last_pick = items[j].obj;
  last_at = sceKernelGetProcessTimeWide();
  /* picked here, between frames, as the game's own tap does it (the box's
   * OnClick ticks it; the group then unticks the last one and tells the shop,
   * GUI3DOption.FixedUpdate), and the shop's words put right straight away:
   * picked by a tap, the shop writes "Buy" in the same step the words are
   * drawn, so it showed for a frame before "Locked" (rodi, 29 Nov 2026) */
  static void *m_click, *m_state, *m_changed, *f_active, *ao_type;
  if (!m_click) {
    void *cs = m_image_loaded("Assembly-CSharp");
    void *opt = cs ? m_class_from_name(cs, "", "GUI3DOption") : NULL, *ao = cs ? m_class_from_name(cs, "", "AvatarOptions") : NULL;
    m_click = mn_checkbox ? m_method(mn_checkbox, "OnClick", 0) : NULL;
    m_state = mn_checkbox ? m_method(mn_checkbox, "UpdateState", 0) : NULL;
    m_changed = ao ? m_method(ao, "OnOptionChanged", 1) : NULL;
    f_active = opt ? m_field(opt, "activeCheckbox") : NULL;
    ao_type = ao ? m_type_obj(m_domain_get(), m_class_type(ao)) : NULL;
  }
  void *shop = shop_type ? find_type(shop_type) : NULL, *was = NULL; /* the same lookup as the "Locked" words */
  (void)ao_type;
  if (!shop || !m_state || !m_changed || !f_active || !mf_checked) {
    *x = items[j].x; /* else as a finger: a tap on it */
    *y = items[j].y;
    return 1;
  }
  m_get(shop, f_active, &was);
  uint8_t on = 1; /* what the box's own OnClick does: ticked, then drawn ticked (OnClick itself isn't
                   * in the game's stripped code to call: looked up, it came back empty, 29 Nov 2026) */
  m_set(items[j].obj, mf_checked, &on);
  call0(m_state, items[j].obj);
  if (was && was != items[j].obj) {
    uint8_t off = 0;
    m_set(was, mf_checked, &off);
    call0(m_state, was);
  }
  m_set(shop, f_active, items[j].obj);
  call1(m_changed, shop, items[j].obj);
  shop_labels();
  return 2;
}

/* △ on a replay: asks to delete it, as a finger held on it does (the game
 * asks after a second held: LoadSlotButton.OnPress) */
int mods_menu_triangle(float *x, float *y) {
  if (!menu_ready())
    return 0;
  menu_scan();
  if (menu_wake(0))
    return 0;
  menu_item *it = &items[menu_find(focus)];
  if (strcmp(it->cls, "LoadSlotButton"))
    return 0;
  so_log("[menu] triangle on %s \"%s\": delete?", it->cls, it->name);
  *x = it->x;
  *y = it->y;
  return 1;
}

static int loaded_level(void) {
  void *exc = NULL;
  void *boxed = m_invoke(level_m, NULL, NULL, &exc);
  return boxed && !exc ? *(int *)m_unbox(boxed) : -1;
}

int mods_in_game; /* the InGame scene (a run or a replay) is on: gl_real.c's fog */

int mods_tilt_center(float c[3]) {
  if (!tilt_center_ok)
    return 0;
  c[0] = tilt_center[0];
  c[1] = tilt_center[1];
  c[2] = tilt_center[2];
  return 1;
}

/* the run's middle tilt: the game takes it when a run starts (all zero until then) */
static void tilt_center_frame(int frame, int new_screen) {
  if (!mods_in_game || !am_type || !am_center || !m_gc_new) {
    if (am_h)
      m_gc_free(am_h);
    am_h = 0;
    tilt_center_ok = 0;
    return;
  }
  /* looked for on a new screen (and twice a second until there); then once
   * a second only asked whether it's still there: FindObjectOfType cost 7 ms
   * in a run, twice a second */
  void *obj = am_h ? m_gc_get(am_h) : NULL;
  if (new_screen || (!obj && frame % 30 == 0) || (obj && frame % 60 == 0 && !call0(m_comp_transform, obj))) {
    if (am_h)
      m_gc_free(am_h);
    obj = find_type(am_type);
    am_h = obj ? m_gc_new(obj, 0) : 0;
  }
  float v[3] = { 0, 0, 0 };
  if (obj)
    m_get(obj, am_center, v);
  int was = tilt_center_ok;
  tilt_center_ok = obj && (v[0] != 0.0f || v[1] != 0.0f || v[2] != 0.0f);
  if (tilt_center_ok && (!was || v[0] != tilt_center[0] || v[1] != tilt_center[1]))
    so_log("[mods] run's middle tilt: %.2f %.2f %.2f (frame %d)", (double)v[0], (double)v[1], (double)v[2], frame);
  if (tilt_center_ok) {
    tilt_center[0] = v[0];
    tilt_center[1] = v[1];
    tilt_center[2] = v[2];
  }
}

static int screen_now = -1;
int mods_screen(void) { return screen_now; }

/* ---- a screen change under way (2 Dec 2026) ----
 * The game hands the next screen its choices (difficulty, character) through
 * SceneParamsManager, locked while SceneLoader fades to the next screen. A
 * second press of Play during that fade ran Play's code again: the lock
 * turned its own choices away, but it still took the first press's choices
 * out (taking out isn't locked), so the run started with no character (test
 * logs, 2 Dec 2026: two presses on Play each time it happened, one when it
 * worked). So the buttons' taps wait until the fade is over (unity.c). */
static void scene_params_find(void) {
  if (spm_h)
    m_gc_free(spm_h);
  void *o = spm_type ? find_type(spm_type) : NULL;
  spm_h = o ? m_gc_new(o, 0) : 0;
}

int mods_scene_changing(void) {
  void *pm = ready > 0 && spm_h ? m_gc_get(spm_h) : NULL;
  uint8_t locked = 0;
  if (pm && f_spm_locked)
    m_get(pm, f_spm_locked, &locked);
  return locked != 0;
}

void mods_frame(int frame) {
  if (frame < 2)
    return;
  if (ready < 0) /* every frame until the game's code is there: set up during the start-up screen, */
    ready = setup(); /* not on the main menu's first frame (81 ms there, 1 Dec 2026) */
  if (ready <= 0)
    return;
  /* a new screen is drawn first on the next frame: hide and move things
   * right away, every frame for the first half second, then a few times a
   * second for anything that shows up later */
  static int last_level = -2, burst;
  int level = loaded_level();
  screen_now = level;
  mods_in_game = level == 2; /* InGame.unity in the build's scene list */
  tilt_center_frame(frame, level != last_level);
  int new_level = level != last_level;
  if (new_level) {
    so_log("[mods] screen %d (frame %d)", level, frame);
    if (level != 2)
      social_empty();
    last_level = level;
    if (park_ok)
      mods_park_purge();
    burst = 30;
    scene_params_find();
  }
  /* each part only on the screens it's for, and the ones that look round
   * the whole screen on different frames, so no frame pays for them all (they
   * made a run stutter six times a second) */
  if (bug_ok && !mods_in_game) /* main menu and More Games */
    bug_frame(frame, burst > 0);
  if (burst > 0) {
    /* in a run, all of them on its first frame only: each search there goes
     * through the whole run's objects (12 ms a frame for its first second,
     * the stutter at every run's start, 1 Dec 2026); two a frame after that */
    hide_and_move(frame, level, !mods_in_game || burst == 30);
    burst--;
  } else if (!(mods_in_game && menu_ok && !mods_menu_stick())) {
    /* not while a run is being played: nothing it hides shows then (each
     * search goes through the whole run); on its pause, end and replay
     * screens, as before */
    hide_and_move(frame, level, 0);
  }
  if (new_level)
    gui_no_layout();
  static int shop_open;
  if (level == 11 && (shop_open || burst > 0 || frame % 10 == 3)) /* character select */
    shop_open = shop_labels();
  /* tilt help: right away on a new screen, then a few times a second for
   * anything shown later (in a run, only while the game's tutorial is on:
   * looking every frame cost the first frames of each run 15 ms), until it
   * has swapped what the screen shows: after three looks in a row that find
   * nothing more, not again on this screen (each look round a run's screen
   * costs 15 ms, which made six frames a second late all through the
   * tutorial). Once a second it asks whether a text it swapped is still
   * there: Reset Game loads the screen again under the same number. */
  static int tilt_found, tilt_quiet;
  int tilt_gone = tilt_held && frame % 60 == 6 &&
                  (!m_comp_transform || !call0(m_comp_transform, m_gc_get(tilt_held)));
  if (new_level || tilt_gone) {
    if (tilt_held)
      m_gc_free(tilt_held);
    tilt_held = 0;
    tilt_found = tilt_quiet = 0;
  }
  if (vita_ok && !(tilt_found && tilt_quiet >= 3) && (burst > 0 || frame % 10 == 6) &&
      (!mods_in_game || tutorial_on())) {
    int swapped = 0;
    swapped = vita_tutorial();
    if (swapped)
      tilt_found = 1, tilt_quiet = 0;
    else if (tilt_found && ++tilt_quiet == 3)
      so_log("[mods] tilt help: all swapped, not looking again on this screen");
  }
  if (replay_ok) {
    export_frame(frame);
    if (!ex_state) {
      if (mods_in_game)
        replay_frame(frame, new_level);
      else
        ex_rect_ok = 0, ex_label = NULL, rp_drop();
    }
  }
  menu_frame(frame, new_level);
  stick_frame(frame, new_level);
  if (n_twice) /* a letter's extra copies off the pool's list, before the next frame hands one out */
    letters_shelf();
  if (ach_ok && level == 2) /* InGame */
    ach_frame(frame, new_level);
  if (new_level && level == 2) { /* a run's (or replay's) screen, in its first (long) frame */
    pools_warm();
    static int run_warm;
    if (!run_warm++ && park_ok)
      warm(warm_run, "run"); /* once, while the first run loads */
  }
  if (frame % 60 == 0)
    unlocks_check();
}
