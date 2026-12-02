/* overlay.c -- the port's own drawing over the game's picture.
 *
 * The game's start-up screen: while Unity starts, the phone version shows the
 * game's splash (Dedalord's logo, assets/bin/Data/splash.png in the APK; its
 * player draws it, scaled down to fit, on black). The port shows that same
 * picture, read from the APK, until the game draws its first screen, and adds
 * no screens of its own.
 *
 * The port's credit goes on it, along the bottom: "PS Vita port by rodi ·
 * v<version>" in the game's font and the gold of Dedalord's name on that
 * screen (app0:credit.png, made by private/tools/make_credit.py), as in Zombie Tsunami.
 *
 * It is drawn with vitaGL's simple drawing after the game's frame. Everything
 * it changes is remembered first and put back afterwards: the game remembers
 * what it last set and does not set it again (Unity's fixed-function drawing:
 * lights, fog and the texture matrix too).
 */

#include <stdlib.h>
#include <string.h>
#include <vitaGL.h>

#include "apk.h"
#include "config.h"
#include "overlay.h"
#include "so_platform.h"

/* A picture is kept as pixels, and drawn from a texture made just for that
 * drawing: the game (Unity) gives its own textures names of its choosing, so a
 * texture kept between frames gets taken over by one of the game's (the
 * credit came out as a flat blue bar: the game's blank "bump" texture). */
typedef struct {
  unsigned char *px;
  int w, h;
  GLint filter;
} picture;
static picture credit, splash;

static void load_picture(picture *p, const char *path, GLint filter) {
  p->px = png_load_rgba(path, &p->w, &p->h);
  p->filter = filter;
  if (!p->px)
    so_log("[credit] could not read %s", path);
}

void credit_preload(void) {
  load_picture(&credit, "app0:credit.png", GL_NEAREST); /* drawn 1:1, on whole pixels */
  if (apk_extract(APK_PATH, "assets/bin/Data/splash.png", DATA_PATH "/cache/splash.png") >= 0)
    load_picture(&splash, DATA_PATH "/cache/splash.png", GL_LINEAR);
  else
    so_log("[credit] no splash.png in the APK");
}

typedef struct {
  GLint fbo, program, active, tex0, mode, vp[4], bs_rgb, bd_rgb, bs_a, bd_a, env_mode;
  GLfloat color[4];
  GLboolean blend, depth, scissor, cull, stencil, alpha_test, lighting, fog, tex2d, tex2d_1;
} gl_saved;

static void overlay_begin(gl_saved *g) {
  memset(g, 0, sizeof(*g));
  g->active = GL_TEXTURE0;
  g->mode = GL_MODELVIEW;
  g->vp[2] = SCREEN_W;
  g->vp[3] = SCREEN_H;
  g->bs_rgb = g->bs_a = GL_ONE;
  g->bd_rgb = g->bd_a = GL_ZERO;
  g->env_mode = GL_MODULATE;
  g->color[0] = g->color[1] = g->color[2] = g->color[3] = 1.0f;
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &g->fbo);
  glGetIntegerv(GL_CURRENT_PROGRAM, &g->program);
  glGetIntegerv(GL_ACTIVE_TEXTURE, &g->active);
  glGetIntegerv(GL_MATRIX_MODE, &g->mode);
  glGetIntegerv(GL_VIEWPORT, g->vp);
  glGetIntegerv(GL_BLEND_SRC_RGB, &g->bs_rgb);
  glGetIntegerv(GL_BLEND_DST_RGB, &g->bd_rgb);
  glGetIntegerv(GL_BLEND_SRC_ALPHA, &g->bs_a);
  glGetIntegerv(GL_BLEND_DST_ALPHA, &g->bd_a);
  glGetFloatv(GL_CURRENT_COLOR, g->color);
  g->blend = glIsEnabled(GL_BLEND);
  g->depth = glIsEnabled(GL_DEPTH_TEST);
  g->scissor = glIsEnabled(GL_SCISSOR_TEST);
  g->cull = glIsEnabled(GL_CULL_FACE);
  g->stencil = glIsEnabled(GL_STENCIL_TEST);
  g->alpha_test = glIsEnabled(GL_ALPHA_TEST);
  g->lighting = glIsEnabled(GL_LIGHTING);
  g->fog = glIsEnabled(GL_FOG);

  if (g->fbo)
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glUseProgram(0);
  /* a second texture unit left on would make the simple drawing multitexture */
  glActiveTexture(GL_TEXTURE1);
  g->tex2d_1 = glIsEnabled(GL_TEXTURE_2D);
  if (g->tex2d_1)
    glDisable(GL_TEXTURE_2D);
  glActiveTexture(GL_TEXTURE0);
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &g->tex0);
  g->tex2d = glIsEnabled(GL_TEXTURE_2D);
  glGetTexEnviv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, &g->env_mode);
  glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE); /* colour x texture, for the fade */
  glViewport(0, 0, SCREEN_W, SCREEN_H);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_CULL_FACE);
  glDisable(GL_STENCIL_TEST);
  glDisable(GL_ALPHA_TEST);
  glDisable(GL_LIGHTING);
  glDisable(GL_FOG);
  glEnable(GL_BLEND);
  glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  glEnable(GL_TEXTURE_2D);
  glMatrixMode(GL_TEXTURE);
  glPushMatrix();
  glLoadIdentity();
  glMatrixMode(GL_PROJECTION);
  glPushMatrix();
  glLoadIdentity();
  glOrthof(0.0f, SCREEN_W, SCREEN_H, 0.0f, -1.0f, 1.0f);
  glMatrixMode(GL_MODELVIEW);
  glPushMatrix();
  glLoadIdentity();
}

static void overlay_end(const gl_saved *g) {
  glMatrixMode(GL_MODELVIEW);
  glPopMatrix();
  glMatrixMode(GL_PROJECTION);
  glPopMatrix();
  glMatrixMode(GL_TEXTURE);
  glPopMatrix();
  glMatrixMode((GLenum)g->mode);
  glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, g->env_mode);
  if (!g->tex2d)
    glDisable(GL_TEXTURE_2D);
  glColor4f(g->color[0], g->color[1], g->color[2], g->color[3]);
  glBindTexture(GL_TEXTURE_2D, (GLuint)g->tex0); /* unit 0 is still the active one here */
  if (g->tex2d_1) {
    glActiveTexture(GL_TEXTURE1);
    glEnable(GL_TEXTURE_2D);
  }
  glActiveTexture((GLenum)g->active);
  glBlendFuncSeparate((GLenum)g->bs_rgb, (GLenum)g->bd_rgb, (GLenum)g->bs_a, (GLenum)g->bd_a);
  if (!g->blend) glDisable(GL_BLEND);
  if (g->depth) glEnable(GL_DEPTH_TEST);
  if (g->scissor) glEnable(GL_SCISSOR_TEST);
  if (g->cull) glEnable(GL_CULL_FACE);
  if (g->stencil) glEnable(GL_STENCIL_TEST);
  if (g->alpha_test) glEnable(GL_ALPHA_TEST);
  if (g->lighting) glEnable(GL_LIGHTING);
  if (g->fog) glEnable(GL_FOG);
  glUseProgram((GLuint)g->program);
  if (g->fbo)
    glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)g->fbo);
  glViewport(g->vp[0], g->vp[1], g->vp[2], g->vp[3]);
}

static void draw_scaled(const picture *p, int x, int y, int w, int h) {
  if (!p->px)
    return;
  GLuint tex;
  glGenTextures(1, &tex);
  glBindTexture(GL_TEXTURE_2D, tex);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, p->filter);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, p->filter);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, p->w, p->h, 0, GL_RGBA, GL_UNSIGNED_BYTE, p->px);
  glBegin(GL_TRIANGLE_STRIP);
  glTexCoord2f(0.0f, 0.0f);
  glVertex2f((float)x, (float)y);
  glTexCoord2f(1.0f, 0.0f);
  glVertex2f((float)(x + w), (float)y);
  glTexCoord2f(0.0f, 1.0f);
  glVertex2f((float)x, (float)(y + h));
  glTexCoord2f(1.0f, 1.0f);
  glVertex2f((float)(x + w), (float)(y + h));
  glEnd();
  glDeleteTextures(1, &tex); /* vitaGL keeps it until the frame is drawn */
}

static void draw_picture(const picture *p, int x, int y) { draw_scaled(p, x, y, p->w, p->h); }

void splash_draw(void) {
  if (!splash.px)
    return;
  gl_saved g;
  GLfloat clear[4]; /* the game's, put back after */
  overlay_begin(&g);
  glGetFloatv(GL_COLOR_CLEAR_VALUE, clear);
  glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
  glClear(GL_COLOR_BUFFER_BIT);
  glClearColor(clear[0], clear[1], clear[2], clear[3]);
  glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
  /* scaled down to fit the screen, kept in proportion, in the middle */
  int w = splash.w, h = splash.h;
  if (w * SCREEN_H > h * SCREEN_W) {
    h = h * SCREEN_W / w;
    w = SCREEN_W;
  } else if (h > SCREEN_H) {
    w = w * SCREEN_H / h;
    h = SCREEN_H;
  }
  draw_scaled(&splash, (SCREEN_W - w) / 2, (SCREEN_H - h) / 2, w, h);
  /* the credit: bottom centre, on whole pixels so it stays sharp */
  draw_picture(&credit, (SCREEN_W - credit.w) / 2, SCREEN_H - credit.h - 6);
  overlay_end(&g);
}

void splash_free(void) {
  free(splash.px);
  splash.px = NULL;
}
