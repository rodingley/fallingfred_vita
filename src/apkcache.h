#ifndef APKCACHE_H
#define APKCACHE_H

#include <stdio.h>

/* the game's APK, opened through one shared cache (apkcache.c); NULL: not the APK */
FILE *apk_fopen(const char *vita_path, const char *mode);
/* the file number for one of its FILEs (-1: not one of them) */
int apk_fileno(FILE *f);

#endif
