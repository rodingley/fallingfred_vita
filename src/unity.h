#ifndef UNITY_H
#define UNITY_H

/* what the game last asked for with setOrientation (Android's
 * ActivityInfo.SCREEN_ORIENTATION_*: 0 landscape, 1 portrait, ...) */
extern volatile int unity_requested_orientation;
extern volatile int unity_wake_lock; /* the game asked to keep the screen on */

/* the Vita's system language, as Java's Locale would give it */
extern char unity_lang[8], unity_country[8];

/* the game thread: starts Unity the way com.unity3d.player.UnityPlayer
 * does on Android, then draws frames until the game quits */
void unity_run(void);

#endif
