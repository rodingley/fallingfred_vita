#ifndef EXPORT_H
#define EXPORT_H

#include <stdint.h>

/* records the screen and the game's sound into an MP4 for the Video app */
int export_start(void);
int export_stop(void); /* finishes the file and shows a notification */
int export_running(void);

/* from the sound thread: the game's mix, stereo, at its own rate */
void export_audio(const int16_t *pcm, int frames, int rate);

#endif
