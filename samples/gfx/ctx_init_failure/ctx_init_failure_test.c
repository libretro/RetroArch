/* The GL context drivers of the platforms no other harness builds, each
 * from its shipping source: a context whose init fails at any stage gives
 * back what it took and nothing else. What init is handed is the video
 * driver's own, which goes on to offer it to the next context driver, so
 * it must come out as it went in. A context that did come up gives
 * everything back when it is destroyed.
 *
 * The EGL and platform calls below are stand-ins; the stage to fail at is
 * counted over them. Freeing the video driver's memory, using it after
 * that or keeping the context's own is what ASan and LSan see. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/types.h>
#include <sys/ioctl.h>
#include <linux/fb.h>

#include <boolean.h>
#include <EGL/egl.h>
#include <emscripten/html5.h>
#include <piglet.h>
#include <qnx_ctx_stand_in.h>
#include <EGL/eglext_brcm.h>
#include <rthreads/retro_eventcount.h>

#include "../../../configuration.h"
#include "../../../runloop.h"
#include "../../../frontend/frontend_driver.h"
#include "../../../gfx/common/egl_common.h"
#include "../../../gfx/video_driver.h"

#define MAX_STAGES  32
#define VIDEO_BYTES 4096

extern const gfx_ctx_driver_t gfx_ctx_emscripten_webgl;
extern const gfx_ctx_driver_t gfx_ctx_emscripten;
extern const gfx_ctx_driver_t orbis_ctx;
extern const gfx_ctx_driver_t switch_ctx;
extern const gfx_ctx_driver_t vita_ctx;
extern const gfx_ctx_driver_t gfx_ctx_qnx;
extern const gfx_ctx_driver_t gfx_ctx_videocore;
extern const gfx_ctx_driver_t gfx_ctx_mali_fbdev;

bool g_egl_inited;

static unsigned failures;
static int fail_at;
static int stage;
static const void *video;
static int dispmanx_displays;
static int dispmanx_elements;
static bool shutting_down;
static settings_t *settings;

#define CHECK(cond, name, msg) \
   do { \
      if (!(cond)) \
      { \
         printf("FAIL %s, stage %d: %s\n", (name), fail_at, (msg)); \
         failures++; \
      } \
   } while (0)

/* Whether this step works: all but the one to fail at do. */
static bool step(void) { return ++stage != fail_at; }

/* ---- EGL, as gfx/common/egl_common.c offers it ---------------------- */

bool egl_init_context(egl_ctx_data_t *egl, EGLenum platform,
      void *display_data, EGLint *major, EGLint *minor, EGLint *n,
      const EGLint *attrib_ptr, egl_accept_config_cb_t cb)
{
   return step();
}
bool egl_create_context(egl_ctx_data_t *egl, const EGLint *attribs) { return step(); }
bool egl_create_surface(egl_ctx_data_t *egl, void *native_window) { return step(); }
void egl_get_video_size(egl_ctx_data_t *egl, unsigned *dims) { *dims = 0; }
void egl_report_error(void) { }
bool egl_bind_api(EGLenum api) { return true; }
EGLint eglGetError(void) { return 0; }
void egl_destroy_gl_dll(void) { }
bool egl_destroy(egl_ctx_data_t *egl)
{
   CHECK((const void*)egl != video, "egl_destroy",
         "handed the video driver's memory");
   memset(egl, 0, sizeof(*egl));
   g_egl_inited = false;
   return false;
}

/* ---- the platforms --------------------------------------------------- */

void emscripten_webgl_init_context_attributes(EmscriptenWebGLContextAttributes *a) { }
EMSCRIPTEN_WEBGL_CONTEXT_HANDLE emscripten_webgl_create_context(const char *t,
      const EmscriptenWebGLContextAttributes *a) { return step() ? 1 : 0; }
int emscripten_webgl_destroy_context(EMSCRIPTEN_WEBGL_CONTEXT_HANDLE ctx)
{
   /* The browser's throws on a context there is not */
   CHECK(ctx == 1, "webgl", "a context that was never made is destroyed");
   return 0;
}
int emscripten_webgl_make_context_current(EMSCRIPTEN_WEBGL_CONTEXT_HANDLE ctx) { return 0; }
int emscripten_webgl_get_drawing_buffer_size(EMSCRIPTEN_WEBGL_CONTEXT_HANDLE ctx,
      int *width, int *height) { *width = *height = 64; return 0; }

bool scePigletSetConfigurationVSH(const ScePglConfig *config) { return step(); }

void *nwindowGetDefault(void) { return NULL; }
uint32_t nwindowSetDimensions(void *nw, uint32_t w, uint32_t h) { return 0; }

int screen_create_context(screen_context_t *ctx, int flags) { return 0; }
int screen_request_events(screen_context_t ctx) { return step() ? BPS_SUCCESS : -1; }
int screen_stop_events(screen_context_t ctx) { return 0; }
int navigator_request_events(int flags) { return step() ? BPS_SUCCESS : -1; }
int navigator_rotation_lock(bool locked) { return step() ? BPS_SUCCESS : -1; }
int screen_create_window(screen_window_t *win, screen_context_t ctx) { return !step(); }
int screen_create_window_buffers(screen_window_t win, int count) { return !step(); }
int screen_set_window_property_iv(screen_window_t win, int name, const int *v) { return !step(); }
int screen_get_window_property_iv(screen_window_t win, int name, int *v) { return !step(); }
int screen_get_window_property_pv(screen_window_t win, int name, void **v) { return !step(); }
int screen_get_display_property_iv(screen_display_t d, int name, int *v) { return !step(); }
int screen_get_display_property_pv(screen_display_t d, int name, void **v) { return !step(); }

void bcm_host_init(void) { }
int32_t graphics_get_display_size(const uint16_t display_number,
      uint32_t *width, uint32_t *height)
{
   *width = *height = 64;
   return step() ? 0 : -1;
}
DISPMANX_DISPLAY_HANDLE_T vc_dispmanx_display_open(uint32_t device) { dispmanx_displays++; return 1; }
int vc_dispmanx_display_close(DISPMANX_DISPLAY_HANDLE_T display) { dispmanx_displays--; return 0; }
int vc_dispmanx_element_remove(DISPMANX_UPDATE_HANDLE_T update,
      DISPMANX_ELEMENT_HANDLE_T element) { dispmanx_elements--; return 0; }
DISPMANX_UPDATE_HANDLE_T vc_dispmanx_update_start(int32_t priority) { return 1; }
int vc_dispmanx_display_get_info(DISPMANX_DISPLAY_HANDLE_T display,
      DISPMANX_MODEINFO_T *info) { return 0; }
int vc_dispmanx_update_submit_sync(DISPMANX_UPDATE_HANDLE_T update) { return 0; }
DISPMANX_ELEMENT_HANDLE_T vc_dispmanx_element_add(
      DISPMANX_UPDATE_HANDLE_T update, DISPMANX_DISPLAY_HANDLE_T display,
      int32_t layer, const VC_RECT_T *dest_rect, DISPMANX_RESOURCE_HANDLE_T src,
      const VC_RECT_T *src_rect, DISPMANX_PROTECTION_T protection,
      VC_DISPMANX_ALPHA_T *alpha, DISPMANX_CLAMP_T *clamp,
      DISPMANX_TRANSFORM_T transform) { dispmanx_elements++; return 1; }
int vc_dispmanx_vsync_callback(DISPMANX_DISPLAY_HANDLE_T display,
      DISPMANX_CALLBACK_FUNC_T cb, void *arg) { return 0; }

/* The Mali driver's framebuffer */
int test_open(const char *path, int flags, ...) { return step() ? 3 : -1; }
int test_close(int fd) { return 0; }
int test_ioctl(int fd, unsigned long request, void *arg)
{
   struct fb_var_screeninfo *vinfo = (struct fb_var_screeninfo*)arg;
   if (fd < 0)
      return -1;
   if (request == FBIOGET_VSCREENINFO)
   {
      memset(vinfo, 0, sizeof(*vinfo));
      vinfo->xres = vinfo->yres = 64;
      vinfo->bits_per_pixel     = 32;
      vinfo->pixclock           = 1;
   }
   return 0;
}
ssize_t test_write(int fd, const void *buf, size_t len) { return (ssize_t)len; }
int test_system(const char *command) { return 1; }

/* ---- the frontend ---------------------------------------------------- */

settings_t *config_get_ptr(void) { return settings; }
uint32_t runloop_get_flags(void) { return shutting_down ? RUNLOOP_FLAG_SHUTDOWN_INITIATED : 0; }
/* Threaded video on: a context driver asks for it as it was left */
bool *video_driver_get_threaded(void) { static bool threaded = true; return &threaded; }
void frontend_driver_install_signal_handler(void) { }
bool frontend_driver_set_fork(enum frontend_fork fork_mode)
{
   CHECK(false, "frontend", "RetroArch is asked to restart");
   return true;
}
void video_driver_display_type_set(enum rarch_display_type type) { }
void RARCH_LOG(const char *fmt, ...) { }
void RARCH_WARN(const char *fmt, ...) { }
void RARCH_ERR(const char *fmt, ...) { }

static void test_driver(const gfx_ctx_driver_t *ctx)
{
   unsigned i;
   unsigned char *mem;
   void *data;
   int stages = 0;

   for (fail_at = 1; fail_at <= MAX_STAGES; fail_at++)
   {
      if (!(mem = (unsigned char*)malloc(VIDEO_BYTES)))
         exit(1);
      memset(mem, 0, VIDEO_BYTES);
      video        = mem;
      stage        = 0;
      shutting_down = false;
      g_egl_inited = false;
      ctx->bind_api(mem, GFX_CTX_OPENGL_ES_API, 2, 0);
      data         = ctx->init(mem);
      if (stage >= fail_at)
      {
         stages++;
         CHECK(!data, ctx->ident, "a failed init gave a context");
      }
      else
         CHECK(data != NULL, ctx->ident, "init failed with nothing failing");
      for (i = 0; i < VIDEO_BYTES; i++)
         if (mem[i])
            break;
      CHECK(i == VIDEO_BYTES, ctx->ident, "the video driver's memory was written");
      shutting_down = true;
      if (data)
         ctx->destroy(data);
      CHECK(!dispmanx_elements && !dispmanx_displays, ctx->ident,
            "a dispmanx element or display is left behind");
      free(mem);
      if (stage < fail_at)
         break;
   }
   CHECK(stages > 0 && fail_at <= MAX_STAGES, ctx->ident, "no stage failed, or all did");
   printf("   %-18s %d failing stages, then up and down\n", ctx->ident, stages);
}

/* EGL already up for another context: this one has none to give. */
static void test_second_init(const gfx_ctx_driver_t *ctx)
{
   fail_at      = 0;
   g_egl_inited = true;
   CHECK(!ctx->init(NULL), ctx->ident, "a second init gave a context");
   g_egl_inited = false;
}

int main(void)
{
   static const gfx_ctx_driver_t * const drivers[] = {
      &gfx_ctx_emscripten_webgl, &gfx_ctx_emscripten, &orbis_ctx,
      &switch_ctx, &vita_ctx, &gfx_ctx_qnx, &gfx_ctx_videocore,
      &gfx_ctx_mali_fbdev
   };
   unsigned i;

   setvbuf(stdout, NULL, _IONBF, 0);
   if (!(settings = (settings_t*)calloc(1, sizeof(*settings))))
      return 1;
   for (i = 0; i < sizeof(drivers) / sizeof(drivers[0]); i++)
      test_driver(drivers[i]);
   test_second_init(&gfx_ctx_emscripten);
   test_second_init(&gfx_ctx_videocore);
   free(settings);

   if (failures)
   {
      printf("[fail] ctx_init_failure_test: %u check(s) failed\n", failures);
      return 1;
   }
   printf("[pass] ctx_init_failure_test\n");
   return 0;
}
