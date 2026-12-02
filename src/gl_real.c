/* gl_real.c -- OpenGL through vitaGL.
 *
 * Almost every gl* function Unity calls goes straight to vitaGL
 * (tools/gen_direct.sh links them). This file has:
 *   - the OpenGL ES 1 "OES" names Unity uses, mapped to vitaGL's own names
 *   - the few calls vitaGL does not have
 *   - logging wrappers that show the GPU's strings and failed shaders in log.txt
 *   - the texture uploads, where hd.c swaps in the HD textures
 */

#include <malloc.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/gxm.h>
#include <vitaGL.h>

#include "hd.h"
#include "so_platform.h"
#include "so_util.h"

#ifndef GL_SPOT_EXPONENT
#define GL_SPOT_EXPONENT 0x1205
#endif
#ifndef GL_SPOT_CUTOFF
#define GL_SPOT_CUTOFF 0x1206
#endif
#ifndef GL_CONSTANT_ATTENUATION
#define GL_CONSTANT_ATTENUATION 0x1207
#endif

extern int unity_frame;

static int shader_count, shader_fail, program_count, program_fail;

static void ff_compile_shader(GLuint sh) {
  glCompileShader(sh);
  GLint ok = 0;
  glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
  shader_count++;
  if (!ok) {
    char buf[600];
    GLsizei n = 0;
    buf[0] = 0;
    glGetShaderInfoLog(sh, sizeof(buf) - 1, &n, buf);
    buf[n >= 0 && n < (GLsizei)sizeof(buf) ? n : 0] = 0;
    if (shader_fail++ < 12)
      so_log("[gl] shader %u FAILED to compile: %s", (unsigned)sh, buf);
  } else if (shader_count <= 3) {
    so_log("[gl] shader %u compiled ok", (unsigned)sh);
  }
}

static void ff_link_program(GLuint pr) {
  glLinkProgram(pr);
  GLint ok = 0;
  glGetProgramiv(pr, GL_LINK_STATUS, &ok);
  program_count++;
  if (!ok) {
    if (program_fail++ < 12)
      so_log("[gl] program %u FAILED to link", (unsigned)pr);
  } else if (program_count <= 3) {
    so_log("[gl] program %u linked ok", (unsigned)pr);
  }
}

static const GLubyte *ff_get_string(GLenum name) {
  const GLubyte *s = glGetString(name);
  static int logged;
  if (logged++ < 8 && s) {
    const char *t = (const char *)s;
    size_t len = strlen(t);
    for (size_t off = 0; off < len; off += 300)
      so_log("[gl] glGetString(0x%x)%s %.300s", (unsigned)name, off ? " ..." : " =", t + off);
  }
  return s;
}

static size_t tex_bytes(GLsizei w, GLsizei h, GLenum format, GLenum type) {
  if (type == GL_UNSIGNED_SHORT_4_4_4_4 || type == GL_UNSIGNED_SHORT_5_5_5_1 || type == GL_UNSIGNED_SHORT_5_6_5)
    return (size_t)w * h * 2;
  int c = format == GL_RGBA ? 4 : format == GL_RGB ? 3 : format == GL_LUMINANCE_ALPHA ? 2 : 1;
  return (size_t)w * h * c;
}

static void ff_tex_image(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height, GLint border,
                         GLenum format, GLenum type, const void *data) {
  size_t n = tex_bytes(width, height, format, type);
  if (hd_upload(target, level, data, n, width, height))
    return;
  glTexImage2D(target, level, internalformat, width, height, border, format, type, data);
}

static void ff_compressed_tex_image(GLenum target, GLint level, GLenum internalformat, GLsizei width, GLsizei height,
                                    GLint border, GLsizei size, const void *data) {
  if (hd_upload(target, level, data, (size_t)size, width, height))
    return;
  /* the GPU copies a DXT level later, straight from the game's data: it must
   * be on a 64-byte boundary (see hd.c), and stay until the copy is done
   * (the game frees it next, and the next level moves the texture) */
  void *copy = NULL;
  if (data && size > 0 && ((uintptr_t)data & 63)) {
    copy = memalign(64, (size_t)size);
    if (copy) {
      memcpy(copy, data, (size_t)size);
      data = copy;
    }
  }
  glCompressedTexImage2D(target, level, internalformat, width, height, border, size, data);
  sceGxmTransferFinish();
  free(copy);
}

static void ff_tex_sub_image(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format,
                             GLenum type, const void *data) {
  GLint id = 0;
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &id);
  if (hd_keep("glTexSubImage2D", target, level, x, y, w, h))
    return;
  glTexSubImage2D(target, level, x, y, w, h, format, type, data);
}

static void ff_generate_mipmap(GLenum target) {
  GLint id = 0;
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &id);
  if (hd_keep("glGenerateMipmap", target, 0, 0, 0, 0, 0))
    return;
  glGenerateMipmap(target);
}

/* calls vitaGL does not have */
static void ff_light_model_f(GLenum pname, GLfloat v) { glLightModelfv(pname, &v); }
static void ff_light_f(GLenum light, GLenum pname, GLfloat v) {
  glLightfv(light, pname, &v);
}
static void ff_get_renderbuffer_param(GLenum target, GLenum pname, GLint *v) {
  (void)target;
  (void)pname;
  if (v)
    *v = 0;
}
static void ff_get_uniform(GLuint p, GLint loc, void *v) {
  (void)p;
  (void)loc;
  if (v)
    memset(v, 0, 16 * sizeof(float));
}

/* ---- smooth, even light down the shaft ----
 * The game lights the shaft with one sun 45 degrees off to the side and no
 * shadows: two walls lit, the two facing them dark, the lit ones looking lit
 * through the shaft's own walls. Super Falling Fred instead lights every wall
 * the same and lets the shaft get darker with depth.
 *
 * The game works light out at the corners of its meshes and blends between
 * them, so any light that changes with distance (a lamp at the camera) jumps
 * on the walls as their corners rush past. So the light here does not depend
 * on distance at all: the game's sun shines from the camera straight down the
 * shaft (the same on every wall, and on everything facing the camera), part of
 * its strength comes as even light on all sides, and the darkening with depth
 * fog in runs, which the GPU works out for every pixel. Same colour as the game's
 * sun; the pickup and explosion lights stay as they are. */
#define SUN_EVEN 0.58f    /* share of the sun given evenly to every side */
#define SUN_FRONT 0.30f   /* share shining from the camera onto what faces it */
#define FOG_START 15.0f   /* the shaft starts getting darker this far down */
#define FOG_END 110.0f    /* and is fully dark this far down */
static const GLfloat fog_colour[4] = { 0.07f, 0.07f, 0.09f, 1.0f };
static uint8_t sun_slots;  /* lights whose last position was a direction (w = 0) */
static GLfloat sun_colour[8][4];
extern float lights_positions[8][4] __attribute__((weak));
extern float lights_attenuations[8][3] __attribute__((weak));
static int fog_on; /* fog is on in vitaGL (the game itself never uses it) */
static const GLfloat *sun_filter(GLenum l, GLenum p, const GLfloat *v, GLfloat *out) {
  unsigned i = l - GL_LIGHT0;
  if (i > 7)
    return v;
  if (p == GL_POSITION) {
    if (v[3] == 0.0f)
      sun_slots |= 1u << i;
    else
      sun_slots &= ~(1u << i);
    return v;
  }
  if (!(sun_slots & (1u << i)))
    return v;
  if (p == GL_DIFFUSE) {
    memcpy(sun_colour[i], v, sizeof(sun_colour[i]));
    for (int c = 0; c < 3; c++)
      out[c] = v[c] * SUN_FRONT;
    out[3] = v[3];
    return out;
  }
  if (p == GL_AMBIENT) { /* the game sends none: the even share goes here */
    for (int c = 0; c < 3; c++)
      out[c] = sun_colour[i][c] * SUN_EVEN;
    out[3] = 1.0f;
    return out;
  }
  if (p == GL_SPECULAR) {
    out[0] = out[1] = out[2] = 0.0f;
    out[3] = 1.0f;
    return out;
  }
  return v;
}
extern int mods_in_game;
static void sun_from_top(void) { /* before a lit draw */
  if (!mods_in_game) { /* menus: no fog on their characters */
    if (fog_on) {
      glDisable(GL_FOG);
      fog_on = 0;
    }
  } else if (!fog_on) {
    static int set;
    if (!set) {
      glFogi(GL_FOG_MODE, GL_LINEAR);
      glFogf(GL_FOG_START, FOG_START);
      glFogf(GL_FOG_END, FOG_END);
      glFogfv(GL_FOG_COLOR, fog_colour);
      set = 1;
    }
    glEnable(GL_FOG);
    fog_on = 1;
  }
  if (!sun_slots || !&lights_positions || !&lights_attenuations)
    return;
  for (unsigned i = 0; i < 8; i++) {
    if (!(sun_slots & (1u << i)))
      continue;
    /* towards the light, in camera space: straight back up the shaft */
    lights_positions[i][0] = lights_positions[i][1] = 0.0f;
    lights_positions[i][2] = 1.0f;
    lights_positions[i][3] = 0.0f;
    lights_attenuations[i][0] = 1.0f;
    lights_attenuations[i][1] = lights_attenuations[i][2] = 0.0f;
  }
}
static void ff_lightfv(GLenum l, GLenum p, const GLfloat *v) {
  GLfloat out[4];
  glLightfv(l, p, sun_filter(l, p, v, out));
}
/* ---- lit draws and the colour array ----
 * vitaGL feeds a lit mesh's ambient material through the vertex colour slot,
 * and if the last glColorPointer was set while a VBO was bound, it reads that
 * "material" from the old VBO's bytes (even with the colour array off). That
 * lit every 3D wall with junk (the red tint). Real GL ignores vertex colours
 * on lit draws without GL_COLOR_MATERIAL, so before such a draw we take the
 * colour array away from vitaGL, and give it back before an unlit one. */
static int lit, colmat, colarr, hidden;
static GLuint abuf; /* GL_ARRAY_BUFFER the game has bound */
static struct { GLint n; GLenum t; GLsizei s; const void *p; GLuint buf; } cp;

static void color_fix(void) {
  if (lit && !colmat) {
    if (hidden)
      return;
    glDisableClientState(GL_COLOR_ARRAY);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glColorPointer(4, GL_UNSIGNED_BYTE, 0, NULL);
    glBindBuffer(GL_ARRAY_BUFFER, abuf);
    hidden = 1;
    static int once;
    if (!once++)
      so_log("[gl] lit draw: colour array kept away from vitaGL (frame %d)", unity_frame);
  } else if (hidden) {
    if (cp.n) {
      glBindBuffer(GL_ARRAY_BUFFER, cp.buf);
      glColorPointer(cp.n, cp.t, cp.s, cp.p);
      glBindBuffer(GL_ARRAY_BUFFER, abuf);
    }
    if (colarr)
      glEnableClientState(GL_COLOR_ARRAY);
    hidden = 0;
  }
}
/* ---- lit draws and the normal matrix ----
 * vitaGL only sends its fixed-function shader a new normal matrix when the
 * shader itself changes, so lit objects drawn one after another with the same
 * shader all used the first one's rotation: walls were lit as if they faced
 * the wrong way, some wall pieces bright and their neighbours dark, the light
 * seeming to come through the walls. Before each lit draw we have vitaGL
 * work the matrices out again and send all its vertex uniforms. */
extern GLboolean mvp_modified __attribute__((weak));
extern uint16_t dirty_vert_unifs __attribute__((weak));
static void normals_fix(void) {
  static int once;
  if (!lit)
    return;
  if (!&mvp_modified || !&dirty_vert_unifs) {
    if (!once++)
      so_log("[gl] lit draws: this vitaGL has no mvp_modified/dirty_vert_unifs, normals not fixed");
    return;
  }
  if (!once++)
    so_log("[gl] lit draws: normal matrix sent again each time (frame %d)", unity_frame);
  sun_from_top();
  mvp_modified = GL_TRUE;
  dirty_vert_unifs = 0xFFFF;
}
static void ff_draw_arrays(GLenum m, GLint first, GLsizei n) {
  color_fix();
  normals_fix();
  glDrawArrays(m, first, n);
}
static void ff_draw_elements(GLenum m, GLsizei n, GLenum t, const void *idx) {
  color_fix();
  normals_fix();
  glDrawElements(m, n, t, idx);
}
static void ff_bind_buffer(GLenum target, GLuint b) {
  if (target == GL_ARRAY_BUFFER)
    abuf = b;
  glBindBuffer(target, b);
}
static void ff_delete_buffers(GLsizei n, const GLuint *b) {
  for (GLsizei i = 0; i < n; i++) {
    if (b[i] && b[i] == cp.buf)
      cp.n = 0; /* forget a pointer into a buffer that is gone */
    if (b[i] && b[i] == abuf)
      abuf = 0;
  }
  glDeleteBuffers(n, b);
}
static void ff_disable_client(GLenum c) {
  if (c == GL_COLOR_ARRAY)
    colarr = 0;
  glDisableClientState(c);
}

static void ff_enable(GLenum c) {
  if (c == GL_LIGHTING)
    lit = 1;
  else if (c == GL_COLOR_MATERIAL)
    colmat = 1;
  glEnable(c);
}
static void ff_disable(GLenum c) {
  if (c == GL_FOG)
    fog_on = 0;
  if (c == GL_LIGHTING)
    lit = 0;
  else if (c == GL_COLOR_MATERIAL)
    colmat = 0;
  glDisable(c);
}
static void ff_enable_client(GLenum c) {
  if (c == GL_COLOR_ARRAY) {
    colarr = 1;
    if (hidden)
      return; /* given back before the next unlit draw */
  }
  glEnableClientState(c);
}
static void ff_color_pointer(GLint size, GLenum type, GLsizei stride, const void *p) {
  cp.n = size, cp.t = type, cp.s = stride, cp.p = p, cp.buf = abuf;
  glColorPointer(size, type, stride, p);
  if (hidden) {
    hidden = 0;
    if (colarr)
      glEnableClientState(GL_COLOR_ARRAY);
  }
}


#define S(name, fn) { name, (uintptr_t)(fn) }

const so_default_dynlib gl_dynlib[] = {
  S("glCompileShader", ff_compile_shader),
  S("glLinkProgram", ff_link_program),
  S("glGetString", ff_get_string),
  S("glTexImage2D", ff_tex_image),
  S("glCompressedTexImage2D", ff_compressed_tex_image),
  S("glFogf", glFogf),
  S("glFogx", glFogx),
  S("glFogfv", glFogfv),
  S("glLightfv", ff_lightfv),
  S("glLightModelfv", glLightModelfv),
  S("glMaterialfv", glMaterialfv),
  S("glTexEnvi", glTexEnvi),
  S("glTexEnvf", glTexEnvf),
  S("glTexEnvfv", glTexEnvfv),
  S("glColor4f", glColor4f),
  S("glEnable", ff_enable),
  S("glDisable", ff_disable),
  S("glBlendFunc", glBlendFunc),
  S("glAlphaFunc", glAlphaFunc),
  S("glEnableClientState", ff_enable_client),
  S("glColorPointer", ff_color_pointer),
  S("glClearColor", glClearColor),
  S("glDisableClientState", ff_disable_client),
  S("glDrawArrays", ff_draw_arrays),
  S("glDrawElements", ff_draw_elements),
  S("glBindBuffer", ff_bind_buffer),
  S("glDeleteBuffers", ff_delete_buffers),
  S("glBufferData", glBufferData),
  S("glBufferSubData", glBufferSubData),
  S("glDeleteTextures", glDeleteTextures),
  S("glFinish", glFinish),
  /* OpenGL ES 1 extension names */
  S("glBindFramebufferOES", glBindFramebuffer),
  S("glBindRenderbufferOES", glBindRenderbuffer),
  S("glCheckFramebufferStatusOES", glCheckFramebufferStatus),
  S("glDeleteFramebuffersOES", glDeleteFramebuffers),
  S("glDeleteRenderbuffersOES", glDeleteRenderbuffers),
  S("glFramebufferRenderbufferOES", glFramebufferRenderbuffer),
  S("glFramebufferTexture2DOES", glFramebufferTexture2D),
  S("glGenFramebuffersOES", glGenFramebuffers),
  S("glGenRenderbuffersOES", glGenRenderbuffers),
  S("glGenerateMipmapOES", ff_generate_mipmap),
  S("glGenerateMipmap", ff_generate_mipmap),
  S("glTexSubImage2D", ff_tex_sub_image),
  S("glGetFramebufferAttachmentParameterivOES", glGetFramebufferAttachmentParameteriv),
  S("glRenderbufferStorageOES", glRenderbufferStorage),
  S("glMapBufferOES", glMapBuffer),
  S("glUnmapBufferOES", glUnmapBuffer),
  /* not in vitaGL */
  S("glLightModelf", ff_light_model_f),
  S("glLightf", ff_light_f),
  S("glGetRenderbufferParameteriv", ff_get_renderbuffer_param),
  S("glGetRenderbufferParameterivOES", ff_get_renderbuffer_param),
  S("glGetUniformfv", ff_get_uniform),
  S("glGetUniformiv", ff_get_uniform),
};

const int gl_dynlib_count = sizeof(gl_dynlib) / sizeof(gl_dynlib[0]);
