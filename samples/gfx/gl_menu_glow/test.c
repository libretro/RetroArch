/* The menu's glow and backdrop blur, cut from gfx/common/gl_common.c: told
 * which framebuffer the menu is drawn into they ask GL for nothing, draw
 * what they draw when they have to ask, and leave that one bound. */
#define GL_GLEXT_PROTOTYPES 1
#include <GL/gl.h>
#include <GL/glext.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <boolean.h>
#include <gfx/gl_capabilities.h>
#include "video_defines.h"

#define CHECK(x) do { if (!(x)) { printf("FAIL %d: %s\n", __LINE__, #x); fails++; } } while (0)
#define W 160
#define H 120

bool gl_query_extension(const char *ext) { (void)ext; return true; }
bool gl_check_capability(enum gl_capability_enum cap) { (void)cap; return true; }

static int fails;
static unsigned asks;
static void ask_integer(GLenum name, GLint *value)
{ asks++; glGetIntegerv(name, value); }
static GLboolean ask_enabled(GLenum name)
{ asks++; return glIsEnabled(name); }

typedef struct gl_menu_bloom gl_menu_bloom_t;
#define HAVE_GL_MENU_BLOOM
#define HAVE_GL_MENU_BLUR
#define glGetIntegerv ask_integer
#define glIsEnabled   ask_enabled
#include "glow.inc"
#undef glGetIntegerv
#undef glIsEnabled

static GLuint fbo, tex;

/* Bars to glow and to blur */
static void scene(void)
{
   unsigned i;
   glBindFramebuffer(GL_FRAMEBUFFER, fbo);
   glEnable(GL_SCISSOR_TEST);
   for (i = 0; i < 8; i++)
   {
      glScissor(i * W / 8, 0, W / 8, H);
      glClearColor((i & 1) ? 0.9f : 0.1f, (i & 2) ? 0.7f : 0.2f,
            (i & 4) ? 0.8f : 0.0f, 1.0f);
      glClear(GL_COLOR_BUFFER_BIT);
   }
   glDisable(GL_SCISSOR_TEST);
}

/* The glow of a bright patch and the blur of a rect, into @out */
static void effects(gl_menu_bloom_t **b, bool core, int target, uint8_t *out)
{
   unsigned dims  = VIDEO_SCALE_PACK(W, H);
   unsigned small;
   GLint bound;
   scene();
   small = gl_menu_bloom_begin(b, dims, target, core, false, false);
   CHECK(small != 0);
   glEnable(GL_SCISSOR_TEST);
   glScissor(4, 4, 6, 6);
   glClearColor(1.0f, 0.5f, 0.25f, 1.0f);
   glClear(GL_COLOR_BUFFER_BIT);
   glDisable(GL_SCISSOR_TEST);
   gl_menu_bloom_end(*b, dims, false);
   glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &bound);
   CHECK((GLuint)bound == fbo);
   glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &bound);
   CHECK((GLuint)bound == fbo);
   CHECK(gl_menu_blur(b, dims, target, 20, 10, VIDEO_SCALE_PACK(100, 80),
            0.75f, 0.25f, core, false));
   glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &bound);
   CHECK((GLuint)bound == fbo);
   glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &bound);
   CHECK((GLuint)bound == fbo);
   glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, out);
   CHECK(glGetError() == GL_NO_ERROR);
}

static void run(bool core)
{
   static uint8_t plain[W * H * 4], asked[W * H * 4], told[W * H * 4];
   gl_menu_bloom_t *b = NULL;
   GLuint vao = 0;
   GLint bound;
   if (core)
   {
      glGenVertexArrays(1, &vao);
      glBindVertexArray(vao);
   }
   glGenTextures(1, &tex);
   glBindTexture(GL_TEXTURE_2D, tex);
   glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, H, 0, GL_RGBA,
         GL_UNSIGNED_BYTE, NULL);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
   glGenFramebuffers(1, &fbo);
   glBindFramebuffer(GL_FRAMEBUFFER, fbo);
   glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
         GL_TEXTURE_2D, tex, 0);
   scene();
   glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, plain);
   asks = 0;
   effects(&b, core, -1, asked);
   CHECK(asks == 2);
   asks = 0;
   effects(&b, core, (int)fbo, told);
   CHECK(asks == 0);
   CHECK(!memcmp(asked, told, sizeof(told)));
   CHECK(memcmp(plain, told, sizeof(told)));
   /* Ahead of the frame: nothing asked, back on the default framebuffer */
   if (gl_menu_bloom_begin(&b, VIDEO_SCALE_PACK(W, H), (int)fbo, core,
            false, true))
      gl_menu_bloom_end(b, VIDEO_SCALE_PACK(W, H), true);
   CHECK(asks == 0);
   glGetIntegerv(GL_FRAMEBUFFER_BINDING, &bound);
   CHECK(!bound);
   scene();
   gl_menu_bloom_composite(b, VIDEO_SCALE_PACK(W, H));
   CHECK(asks == 0 && glGetError() == GL_NO_ERROR);
   gl_menu_bloom_free(&b);
   glDeleteFramebuffers(1, &fbo);
   glDeleteTextures(1, &tex);
   if (vao)
      glDeleteVertexArrays(1, &vao);
}

int main(void)
{
   static const EGLint config_attr[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
      EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
      EGL_NONE };
   static const EGLint core_attr[]   = { EGL_CONTEXT_MAJOR_VERSION, 3,
      EGL_CONTEXT_MINOR_VERSION, 3, EGL_CONTEXT_OPENGL_PROFILE_MASK,
      EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE };
   static const EGLint old_attr[]    = { EGL_CONTEXT_MAJOR_VERSION, 3,
      EGL_CONTEXT_MINOR_VERSION, 0, EGL_NONE };
   EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
   EGLConfig config;
   EGLint count = 0;
   int i;
   (void)ask_enabled; /* counted should the code ever ask */
   if (     !eglInitialize(dpy, NULL, NULL) || !eglBindAPI(EGL_OPENGL_API)
         || !eglChooseConfig(dpy, config_attr, &config, 1, &count) || !count)
   {
      printf("FAIL no EGL\n");
      return 1;
   }
   for (i = 0; i < 2; i++)
   {
      EGLContext ctx = eglCreateContext(dpy, config, EGL_NO_CONTEXT,
            i ? core_attr : old_attr);
      if (!ctx || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx))
      {
         printf("FAIL no context\n");
         return 1;
      }
      run(i != 0);
      eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
      eglDestroyContext(dpy, ctx);
   }
   eglTerminate(dpy);
   if (!fails)
      printf("PASS menu glow and blur\n");
   return fails != 0;
}
