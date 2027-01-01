/* LD_PRELOAD shim for egl_hw_core_test.py: makes Mesa look like an
 * EGL with less in it, so each way the frontend has of giving the
 * core's context to a thread that does not hold the window surface is
 * taken on a real EGL.  EGL_HW_CORE_SHIM lists what to hide:
 *
 *   surfaceless   EGL_KHR_surfaceless_context is not advertised, so
 *                 the context is bound to a pbuffer
 *   pbuffer       no config says it has pbuffers through
 *                 eglGetConfigAttrib, so the pbuffer's config is one
 *                 searched for (eglChooseConfig still finds them)
 *   noshare       eglCreateContext with a share context fails, so the
 *                 driver has one context and the ring hands it between
 *                 the threads (what the Switch's context declares)
 *   slowswap      eglSwapBuffers takes 150 ms, longer than the push
 *                 waits for the video thread's turn with the one
 *                 context: the core runs ahead and the frame ring
 *                 fills while the push holds the context
 *
 * It also says on stderr when a pbuffer is made, which is how the test
 * knows the pbuffer runs were pbuffer runs, and when a context is
 * destroyed that is still current on another thread.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <EGL/egl.h>
#include <unistd.h>

static int shim_hides(const char *what)
{
   const char *shim = getenv("EGL_HW_CORE_SHIM");
   return shim && strstr(shim, what);
}

const char *eglQueryString(EGLDisplay dpy, EGLint name)
{
   static char filtered[16384];
   const char *(*real)(EGLDisplay, EGLint) =
      (const char *(*)(EGLDisplay, EGLint))dlsym(RTLD_NEXT, "eglQueryString");
   const char *s = real(dpy, name);
   char *hit;

   if (     !s || name != EGL_EXTENSIONS || dpy == EGL_NO_DISPLAY
         || !shim_hides("surfaceless") || strlen(s) >= sizeof(filtered))
      return s;
   strcpy(filtered, s);
   while ((hit = strstr(filtered, "EGL_KHR_surfaceless_context")))
      memcpy(hit, "EGL_XXX", 7);
   return filtered;
}

EGLBoolean eglGetConfigAttrib(EGLDisplay dpy, EGLConfig config,
      EGLint attribute, EGLint *value)
{
   EGLBoolean (*real)(EGLDisplay, EGLConfig, EGLint, EGLint*) =
      (EGLBoolean (*)(EGLDisplay, EGLConfig, EGLint, EGLint*))
      dlsym(RTLD_NEXT, "eglGetConfigAttrib");
   EGLBoolean ret = real(dpy, config, attribute, value);

   if (ret && value && attribute == EGL_SURFACE_TYPE && shim_hides("pbuffer"))
      *value &= ~EGL_PBUFFER_BIT;
   return ret;
}

EGLSurface eglCreatePbufferSurface(EGLDisplay dpy, EGLConfig config,
      const EGLint *attrib_list)
{
   EGLSurface (*real)(EGLDisplay, EGLConfig, const EGLint*) =
      (EGLSurface (*)(EGLDisplay, EGLConfig, const EGLint*))
      dlsym(RTLD_NEXT, "eglCreatePbufferSurface");
   EGLSurface surf = real(dpy, config, attrib_list);

   fprintf(stderr, "[egl_shim] pbuffer %s\n",
         surf != EGL_NO_SURFACE ? "created" : "refused");
   fflush(stderr);
   return surf;
}

#define SHIM_THREADS 64
static pthread_mutex_t shim_lock = PTHREAD_MUTEX_INITIALIZER;
static struct
{
   pthread_t thread;
   EGLContext ctx;
} shim_current[SHIM_THREADS];

EGLBoolean eglMakeCurrent(EGLDisplay dpy, EGLSurface draw, EGLSurface read,
      EGLContext ctx)
{
   EGLBoolean (*real)(EGLDisplay, EGLSurface, EGLSurface, EGLContext) =
      (EGLBoolean (*)(EGLDisplay, EGLSurface, EGLSurface, EGLContext))
      dlsym(RTLD_NEXT, "eglMakeCurrent");
   EGLBoolean ret = real(dpy, draw, read, ctx);
   int i, slot    = -1;

   if (!ret)
      return ret;
   pthread_mutex_lock(&shim_lock);
   for (i = 0; i < SHIM_THREADS; i++)
   {
      if (shim_current[i].ctx == EGL_NO_CONTEXT)
      {
         if (slot < 0)
            slot = i;
      }
      else if (pthread_equal(shim_current[i].thread, pthread_self()))
      {
         slot = i;
         break;
      }
   }
   if (slot >= 0)
   {
      shim_current[slot].thread = pthread_self();
      shim_current[slot].ctx    = ctx;
   }
   pthread_mutex_unlock(&shim_lock);
   return ret;
}

EGLBoolean eglDestroyContext(EGLDisplay dpy, EGLContext ctx)
{
   EGLBoolean (*real)(EGLDisplay, EGLContext) =
      (EGLBoolean (*)(EGLDisplay, EGLContext))
      dlsym(RTLD_NEXT, "eglDestroyContext");
   int i;

   pthread_mutex_lock(&shim_lock);
   for (i = 0; i < SHIM_THREADS; i++)
      if (     ctx != EGL_NO_CONTEXT && shim_current[i].ctx == ctx
            && !pthread_equal(shim_current[i].thread, pthread_self()))
      {
         fprintf(stderr, "[egl_shim] destroyed a context current elsewhere\n");
         fflush(stderr);
      }
   pthread_mutex_unlock(&shim_lock);
   return real(dpy, ctx);
}

EGLContext eglCreateContext(EGLDisplay dpy, EGLConfig config,
      EGLContext share, const EGLint *attrib_list)
{
   EGLContext (*real)(EGLDisplay, EGLConfig, EGLContext, const EGLint*) =
      (EGLContext (*)(EGLDisplay, EGLConfig, EGLContext, const EGLint*))
      dlsym(RTLD_NEXT, "eglCreateContext");

   if (share != EGL_NO_CONTEXT && shim_hides("noshare"))
   {
      fprintf(stderr, "[egl_shim] share context refused\n");
      fflush(stderr);
      return EGL_NO_CONTEXT;
   }
   return real(dpy, config, share, attrib_list);
}

EGLBoolean eglSwapBuffers(EGLDisplay dpy, EGLSurface surface)
{
   EGLBoolean (*real)(EGLDisplay, EGLSurface) =
      (EGLBoolean (*)(EGLDisplay, EGLSurface))dlsym(RTLD_NEXT, "eglSwapBuffers");
   if (shim_hides("slowswap"))
      usleep(150000);
   return real(dpy, surface);
}
