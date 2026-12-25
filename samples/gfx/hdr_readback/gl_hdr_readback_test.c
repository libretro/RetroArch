/* Exercise the desktop GL readback dispatcher on EGL default framebuffers.
 * Run with EGL_PLATFORM=surfaceless on headless Mesa. */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct
{
   __eglMustCastToProperFunctionPointerType (*get_proc_address)(const char *);
} gfx_ctx_driver_t;

static unsigned halves, floats;
static void capture(GLint x, GLint y, GLsizei w, GLsizei h, GLenum fmt,
      GLenum type, void *pixels)
{
   if (type == GL_HALF_FLOAT)
      halves++;
   else
      floats++;
   glReadPixels(x, y, w, h, fmt, type, pixels);
}

#define glReadPixels capture
#include "../../../gfx/common/gl_hdr_readback.h"
#undef glReadPixels

static void check_config(EGLDisplay display, int bits, int type)
{
   enum { W = 1025, H = 515 };
   EGLint attrs[] = {
      EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
      EGL_RED_SIZE, bits, EGL_GREEN_SIZE, bits, EGL_BLUE_SIZE, bits,
      EGL_COLOR_COMPONENT_TYPE_EXT, type, EGL_NONE
   };
   EGLint size[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE };
   EGLConfig config;
   EGLint count;
   EGLSurface surface;
   EGLContext context;
   gfx_ctx_driver_t ctx = { eglGetProcAddress };
   hdr_readback_light_t ref = {0}, actual = {0};
   uint16_t *a, *b;
   int i;

   assert(eglChooseConfig(display, attrs, &config, 1, &count));
   if (!count)
   {
      printf("SKIP: no %d-bit EGL config\n", bits);
      return;
   }
   surface = eglCreatePbufferSurface(display, config, size);
   context = eglCreateContext(display, config, EGL_NO_CONTEXT, NULL);
   assert(eglMakeCurrent(display, surface, surface, context));
   glReadBuffer(GL_BACK);
   glEnable(GL_SCISSOR_TEST);
   for (i = 0; i < H; i += 7)
   {
      glScissor(0, i, W, 7);
      glClearColor(i % 31 / 11.0f, i % 19 / 8.0f, 0.5f, 1.0f);
      glClear(GL_COLOR_BUFFER_BIT);
   }

   a = (uint16_t*)malloc(W * H * 6);
   b = (uint16_t*)malloc(W * H * 6);
   assert(a && b);
   floats = halves = 0;
   gl_hdr_readback(&ctx, 2, a, 0, 0, W, H, &ref);
   assert(!halves && floats);
   floats = 0;
   gl_hdr_readback(&ctx, 3, b, 0, 0, W, H, &actual);
   assert(glGetError() == GL_NO_ERROR);
   assert(floats && !!halves == (bits == 16));
   assert(!memcmp(a, b, W * H * 6));
   assert(ref.sum == actual.sum && ref.max == actual.max);
   printf("PASS: %d-bit framebuffer, %u half and %u float reads\n",
         bits, halves, floats);
   free(a);
   free(b);
   eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
   eglDestroyContext(display, context);
   eglDestroySurface(display, surface);
}

int main(void)
{
   EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
   assert(eglInitialize(display, NULL, NULL));
   assert(eglBindAPI(EGL_OPENGL_API));
   check_config(display, 8, EGL_COLOR_COMPONENT_TYPE_FIXED_EXT);
   check_config(display, 16, EGL_COLOR_COMPONENT_TYPE_FLOAT_EXT);
   eglTerminate(display);
   return 0;
}
