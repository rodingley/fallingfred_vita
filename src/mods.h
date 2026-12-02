#ifndef MODS_H
#define MODS_H

/* called on the game thread after each frame: hides online features */
void mods_frame(int frame);
/* a pooled level piece the game switches on or off: 1 if handled here (parked) */
int mods_set_active(void *go, uint32_t on, void (*real)(void *, uint32_t));

/* the screen on (its number in the build's scene list), -1 before the first */
int mods_screen(void);

/* a finger lifted at x, y (screen pixels, y down): the replay's Export button */
void mods_tap(float x, float y);

/* a finger put down at x, y: 1 if it is on the replay's Export button, so the
 * game doesn't get it (its own Share, hidden there, would still answer it and
 * start uploading) */
int mods_claims(float x, float y);

/* the Vita's home screen or sleep: pauses a run, stops a replay */
void mods_app_paused(void);

/* in a run: the tilt the game counts as the middle (AvatarMovement.accelCorrection,
 * taken when the run starts), so the left stick can steer from it; 1 if known */
int mods_tilt_center(float c[3]);

/* menus (D-pad and the OK button), from the input on the game's thread:
 * the D-pad moves the highlight (dir 1 up, 2 down, 3 left, 4 right); returns 1
 * with x, y (screen pixels, y down) when the game should get a short tap
 * there instead: a slider's step */
int mods_menu_move(int dir, float *x, float *y);
/* the OK button: returns 1 with x, y to touch for as long as it is held (the
 * highlighted control); 0 when it only showed the highlight, or pressed the
 * port's own Export */
int mods_menu_ok(float *x, float *y);
/* 1 while the game fades to another screen: the buttons' taps wait (a second
 * Play during the fade lost the run's character) */
int mods_scene_changing(void);
/* a finger touched the screen at x, y: the highlight goes until a button is
 * used, and comes back on what was touched */
void mods_menu_touched(float x, float y);

/* START: in a run pauses it, or carries it on when paused (1); on a menu
 * returns 2 with x, y to tap: its Play; 0 nothing to do */
int mods_start(float *x, float *y);
/* the left stick may move round menus now (it isn't steering a run) */
int mods_menu_stick(void);
/* L (dir 3) and R (4): the highlight to the previous or next character; 1 if it moved */
int mods_menu_shoulder(int dir, float *x, float *y);
/* △: 1 with x, y to hold a finger on for a second: the replay highlighted */
int mods_menu_triangle(float *x, float *y);
/* the Back button: 1 if it carried on a paused run (the game mustn't get it) */
int mods_back(void);

/* saved settings answered for the game: returns 1 and sets *v when overridden */
int mods_pref_int(const char *key, int *v);

#endif
