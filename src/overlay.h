/* overlay.h -- the port's own drawing over the game's picture */
#pragma once

void credit_preload(void);    /* once, after the graphics are set up */
void splash_draw(void); /* the game's start-up screen (its splash.png) and the credit, while Unity starts */
void splash_free(void); /* once the game draws its own screens */
unsigned char *png_load_rgba(const char *path, int *w, int *h); /* png_load.c; free() the result */
