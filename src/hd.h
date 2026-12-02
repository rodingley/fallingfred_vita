#ifndef HD_H
#define HD_H

#include <stddef.h>
#include <stdint.h>
#include <vitaGL.h>

/* opens app0:hd.pak (made by private/tools/make_hd.py), if the build has one */
void hd_init(void);

/* call for every glTexImage2D / glCompressedTexImage2D the game makes, before
 * passing it on: returns 1 when it has dealt with the upload (the HD texture
 * went to the GPU instead, or this is one of the game's mipmaps of a texture
 * that is HD now), 0 to pass the game's own upload on */
int hd_upload(GLenum target, GLint level, const void *data, size_t n, GLsizei w, GLsizei h);

/* call before the game changes the bound texture (glTexSubImage2D,
 * glGenerateMipmap): 1 when it is an HD texture, which is then left as it is */
int hd_keep(const char *what, GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h);

/* the CRC-32 of all the bytes, then of the byte count, width and height;
 * the same as fingerprint() in private/tools/make_hd.py */
uint64_t hd_fingerprint(const void *data, size_t n, int w, int h);

#endif
