#ifndef PREFS_H
#define PREFS_H

/* Unity's PlayerPrefs (the game's saves), kept in
 * ux0:data/fallingfred/files/playerprefs.txt */
void prefs_load(void);
void prefs_save(void);           /* writes now, if anything changed */
void prefs_save_if_due(void);    /* call every frame: writes a changed file a few seconds later */

int prefs_get_int(const char *key, int def);
float prefs_get_float(const char *key, float def);
const char *prefs_get_string(const char *key); /* NULL if not there (or not a string) */
int prefs_has(const char *key);
void prefs_set_int(const char *key, int v);
void prefs_set_float(const char *key, float v);
void prefs_set_string(const char *key, const char *v);
void prefs_delete(const char *key);
void prefs_delete_all(void);
void prefs_each_int(void (*fn)(const char *key, int value)); /* every int, with the lock held */

#endif
