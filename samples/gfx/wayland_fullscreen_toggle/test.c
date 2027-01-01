/* The first set_video_mode() makes the window's surface. Those after it
 * ask the compositor alone, wait for nothing and make nothing. */
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <boolean.h>
#include <retro_common_api.h>
#include <retro_miscellaneous.h>

#define VIDEO_SCALE_PACK(w, h) (((unsigned)(h) << 16) | (unsigned)(w))
#define VIDEO_SCALE_W(d) ((d) & 0xffff)
#define VIDEO_SCALE_H(d) ((d) >> 16)
#define WL_SURFACE_SET_BUFFER_SCALE_SINCE_VERSION 3
#define WL_COLOR_FP16 1

static int thing; /* what every handle points at */
static unsigned made, waited, asked, asked_fullscreen, failures;
static bool refuse;
#define CHECK(x) do { if (!(x)) { failures++; \
   fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); } } while (0)

typedef struct
{
   void *surface, *compositor, *fractional_scale;
   unsigned buffer_dims, floating_dims, buffer_scale;
   int swap_interval;
   bool ignore_configuration;
#ifdef TEST_EGL
   void *win;
   struct { void *surf; int interval; } egl;
   struct { unsigned flags; } color;
#else
   struct { void *dpy; } input;
   struct { void *vk_surface; } vk;
#endif
} gfx_ctx_wayland_data_t;

static unsigned wl_compositor_get_version(void *c) { (void)c; return 4; }
static void wl_surface_set_buffer_scale(void *s, unsigned scale)
{ (void)s; (void)scale; }
static bool gfx_ctx_wl_set_video_mode_common_size(gfx_ctx_wayland_data_t *wl,
      unsigned width, unsigned height, bool fullscreen)
{
   (void)fullscreen;
   waited++;
   wl->buffer_dims = VIDEO_SCALE_PACK(width, height);
   return true;
}
static bool gfx_ctx_wl_set_video_mode_common_fullscreen(
      gfx_ctx_wayland_data_t *wl, bool fullscreen)
{ (void)wl; (void)fullscreen; waited++; return true; }
static bool gfx_ctx_wl_request_fullscreen(gfx_ctx_wayland_data_t *wl,
      bool fullscreen)
{
   /* a configure on its way must be heeded */
   CHECK(!wl->ignore_configuration);
   asked++;
   asked_fullscreen = fullscreen;
   return !refuse;
}

#ifdef TEST_EGL
#define HAVE_EGL
#define EGL_NO_SURFACE NULL
typedef int EGLint;
#define VIDEO_FLAG_HDR_SUPPORT    1
#define VIDEO_HDR_DISPLAY_UNKNOWN 0
static EGLint *egl_fill_attribs(gfx_ctx_wayland_data_t *wl, EGLint *a)
{ (void)wl; return a; }
static void wl_egl_window_destroy(void *w) { (void)w; }
static void *wl_egl_window_create(void *s, unsigned w, unsigned h)
{ (void)s; (void)w; (void)h; made++; return &thing; }
static bool egl_create_context(void *egl, EGLint *a)
{ (void)egl; (void)a; made++; return true; }
static bool egl_create_surface(void *egl, void *win)
{
   (void)win; made++;
   ((gfx_ctx_wayland_data_t*)((char*)egl
         - offsetof(gfx_ctx_wayland_data_t, egl)))->egl.surf = &thing;
   return true;
}
static void egl_report_error(void) { }
static void egl_set_surface_opaque(bool on) { (void)on; }
static void egl_set_swap_interval(void *egl, int i) { (void)egl; (void)i; }
static void video_driver_set_hdr_output_mode(unsigned m) { (void)m; }
static unsigned video_driver_hdr_main_mode(void) { return 0; }
static unsigned video_driver_get_disp_flags(void) { return 0; }
static unsigned video_hdr_outcome_why(bool ok, int d) { (void)ok; return d; }
static unsigned video_hdr_outcome_table(unsigned a, unsigned b, unsigned c,
      unsigned d, unsigned e) { return a + b + c + d + e; }
static void video_driver_set_hdr_main_outcome(unsigned o) { (void)o; }
static void gfx_ctx_wl_destroy(void *data) { (void)data; CHECK(0); }
#define NAME "EGL"
#else
#define VK_NULL_HANDLE NULL
#define VULKAN_WSI_WAYLAND 0
struct wl_region { int unused; };
static struct wl_region *wl_compositor_create_region(void *c)
{ (void)c; return NULL; }
static void wl_region_add(struct wl_region *r, int x, int y, int w, int h)
{ (void)r; (void)x; (void)y; (void)w; (void)h; }
static void wl_surface_set_opaque_region(void *s, struct wl_region *r)
{ (void)s; (void)r; }
static void wl_region_destroy(struct wl_region *r) { (void)r; }
static bool vulkan_surface_create(void *vk, int wsi, void *dpy, void *s,
      unsigned dims, int interval)
{
   (void)wsi; (void)dpy; (void)s; (void)dims; (void)interval;
   made++;
   ((gfx_ctx_wayland_data_t*)((char*)vk
         - offsetof(gfx_ctx_wayland_data_t, vk)))->vk.vk_surface = &thing;
   return true;
}
#define NAME "Vulkan"
#endif

#include "shipping.inc"

int main(void)
{
   gfx_ctx_wayland_data_t wl;
   unsigned first, waits;
   memset(&wl, 0, sizeof(wl));

   CHECK(gfx_ctx_wl_set_video_mode(&wl, VIDEO_SCALE_PACK(960, 720), false));
   CHECK(made && waited && !asked);
   first = made;
   waits = waited;

   /* There: the size to go back to stays */
   wl.floating_dims        = VIDEO_SCALE_PACK(960, 720);
   wl.ignore_configuration = true;
   CHECK(gfx_ctx_wl_set_video_mode(&wl, VIDEO_SCALE_PACK(1920, 1080), true));
   CHECK(asked == 1 && asked_fullscreen);
   CHECK(wl.floating_dims == VIDEO_SCALE_PACK(960, 720));

   /* and back, at the size asked for now */
   wl.ignore_configuration = true;
   CHECK(gfx_ctx_wl_set_video_mode(&wl, VIDEO_SCALE_PACK(1280, 960), false));
   CHECK(asked == 2 && !asked_fullscreen);
   CHECK(wl.floating_dims == VIDEO_SCALE_PACK(1280, 960));
   CHECK(gfx_ctx_wl_set_video_mode(&wl, 0, false));
   CHECK(wl.floating_dims == VIDEO_SCALE_PACK(1280, 960));

   refuse = true;
   CHECK(!gfx_ctx_wl_set_video_mode(&wl, 0, true));
   CHECK(made == first && waited == waits && asked == 4);
   if (!failures)
      puts("PASS Wayland fullscreen toggle, " NAME ": the surface stays, and nothing waits");
   return failures ? 1 : 0;
}
