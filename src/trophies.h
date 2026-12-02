#ifndef TROPHIES_H
#define TROPHIES_H

/* the game's achievements as PS Vita trophies (trophies.c) */
void trophies_start(void);                         /* after vitaGL starts */
int trophies_dialog(void);                         /* every frame: 1 while the setup dialog is up */
void trophies_pref(const char *key, int value);    /* every PlayerPrefs int the game saves */
int trophies_on(void);                             /* 1 once the trophies are ready */
int trophies_busy(void);                           /* 1 while the setup pop-up is up or closing */
int trophies_has(const char *id);                  /* 1 if the game's achievement id's trophy is unlocked */
void trophies_give(const char *id);                /* unlock the game's achievement id's trophy */

#endif
