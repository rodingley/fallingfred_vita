#ifndef APK_H
#define APK_H

/* Unpacks one file of the APK to out_path (skipped when it is already there,
 * same size). Returns 0 or a negative error. */
int apk_extract(const char *apk, const char *entry, const char *out_path);

#endif
