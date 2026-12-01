/* The 3DS overlay, its shipping placement and input functions against
 * stand-ins for the GPU cache, the LCD and the touchscreen, the bottom
 * screen as placement's route has it: an image samples only its own
 * pixels of a padded texture, sub-rectangles included; a quad covers
 * vertex_geom's rectangle of where the overlay goes, the whole bottom
 * screen while the route puts it there (the Presentation on the bottom
 * screen, its overlay layer in it), else the top screen or the game's
 * viewport, and is placed again when that moves; the bottom screen is
 * woken when the route takes it and handed back to the bottom menu when
 * it gives it up; while the frontend says the overlay is on the touch
 * screen the on-screen pointer is the touch across it and the core's
 * pointer is too unless the core's own screen is there, mapped from the
 * touch's pixel; off it, neither answers. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <boolean.h>
#include <libretro.h>
#include <retro_atomic.h>
#include <gfx/video_defines.h>

typedef uint32_t u32;
typedef int16_t  s16;
typedef uint16_t u16;

#define CTR_TOP_FRAMEBUFFER_WIDTH     400
#define CTR_TOP_FRAMEBUFFER_HEIGHT    240
#define CTR_BOTTOM_FRAMEBUFFER_WIDTH  320
#define CTR_BOTTOM_FRAMEBUFFER_HEIGHT 240
#define KEY_TOUCH (1u << 20)


static void GSPGPU_FlushDataCache(const void *p, u32 size) { (void)p; (void)size; }

/* The LCD: how often the bottom screen was woken */
static unsigned wakes;
static void ctr_set_bottom_screen_enable(bool enabled, bool idle)
{
   if (enabled && idle)
      wakes++;
}

/* The touchscreen */
typedef struct { u16 px, py; } touchPosition;
static u32 held;
static touchPosition touch_at;
static u32  hidKeysHeld(void) { return held; }
static void hidTouchRead(touchPosition *t) { *t = touch_at; }

/* Window 1's published layout: the core's screen on the bottom one maps
 * a touch's pixel to (views_x, views_y) */
static bool views_bottom;
static int16_t views_x, views_y;
static int touch_px, touch_py;
static bool ctr_views_touch(int x, int y, int16_t *res_x, int16_t *res_y)
{
   touch_px = x;
   touch_py = y;
   if (!views_bottom)
      return false;
   *res_x = views_x;
   *res_y = views_y;
   return true;
}

typedef struct { int unused; } input_device_driver_t;
typedef struct { int unused; } rarch_joypad_info_t;
typedef struct { int unused; } retro_keybind_set;

#include "overlay_types.inc"

/* What the driver reads of placement's frame */
typedef struct
{
   unsigned display;
   unsigned window_screens[RETRO_VIDEO_VIEWS_MAX];
   video_window_ui_target_t ui[VIDEO_WINDOW_UI_LAYERS];
} video_windows_frame_t;
typedef struct
{
   const video_windows_frame_t *windows;
} video_frame_info_t;

/* The frontend's half of the touch screen: what the driver says, what
 * the input driver reads */
static struct
{
   retro_atomic_int_t overlay_touch_screen;
} video_driver_st;

typedef struct
{
   struct ctr_overlay_data *overlay;
   unsigned overlays;
   video_views_rect_t overlay_rect;
   unsigned overlay_fb_dims;
   struct
   {
      unsigned pos;
      unsigned dims;
   } vp;
   struct
   {
      bool active;
      bool bottom;
   } views;
   unsigned bottom_ui;
   bool bottom_live;
   bool overlay_enabled;
   bool overlay_full_screen;
   bool overlay_bottom;
   bool bottom_is_idle;
   bool bottom_check_idle;
   bool refresh_bottom_menu;
} ctr_video_t;

static void video_driver_set_overlay_on_touch_screen(bool on);
#include "overlay.inc"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %u: %s\n", \
   (unsigned)__LINE__, #x); return 1; } } while (0)

#define QUAD(q, a, b, c, d) \
   ((q)->x0 == (a) && (q)->y0 == (b) && (q)->x1 == (c) && (q)->y1 == (d))
#define UV(q, a, b, c, d) \
   ((q)->u0 == (a) && (q)->v0 == (b) && (q)->u1 == (c) && (q)->v1 == (d))

/* A frame's two steps: which screen, then where on it. @touch_screen:
 * placement put the Presentation on the bottom screen with the overlay
 * layer in it, its touches the overlay's once shown, as the frontend
 * says (video_driver_windows_ui()); @screens: the screens it shows
 * there; @views: the frame draws its views */
static void frame_route(ctr_video_t *ctr, bool touch_screen,
      unsigned screens, bool views)
{
   video_windows_frame_t f;
   video_frame_info_t info;
   memset(&f, 0, sizeof(f));
   if (touch_screen || screens)
      f.display = CTR_DISPLAY_BOTTOM;
   f.window_screens[VIDEO_WINDOWS_PRESENTATION] = screens;
   if (touch_screen)
      f.ui[VIDEO_WINDOW_UI_OVERLAY].window = VIDEO_WINDOWS_PRESENTATION;
   info.windows = &f;
   video_driver_set_overlay_on_touch_screen(touch_screen);
   ctr_bottom_setup(ctr, &info, views);
   ctr_overlay_place(ctr);
}

static void frame(ctr_video_t *ctr, bool touch_screen)
{
   frame_route(ctr, touch_screen && ctr->overlay_enabled && ctr->overlays,
         0, false);
}

static int16_t state(unsigned device, unsigned id)
{
   return ctr_input_state(NULL, NULL, NULL, NULL, 0, device, 0, id);
}

int main(void)
{
   ctr_vertex_t coords[2];
   struct ctr_overlay_data images[2];
   ctr_video_t ctr;

   memset(&ctr, 0, sizeof(ctr));
   memset(images, 0, sizeof(images));
   images[0].frame_coords = &coords[0];
   images[1].frame_coords = &coords[1];
   /* A 400x240 image in a 512x256 texture, and a 100x50 one in 128x64 */
   images[0].texture.width  = 512; images[0].texture.height = 256;
   images[0].texture.active_width  = 400;
   images[0].texture.active_height = 240;
   images[1].texture.width  = 128; images[1].texture.height = 64;
   images[1].texture.active_width  = 100;
   images[1].texture.active_height = 50;
   ctr.overlay  = images;
   ctr.overlays = 2;
   /* The game's viewport on the top screen: 300x200 at (50,20) */
   ctr.vp.pos   = VIDEO_POS_PACK(50, 20);
   ctr.vp.dims  = VIDEO_SCALE_PACK(300, 200);

   /* An image samples its own pixels, not the texture's padding */
   ctr_overlay_tex_geom(&ctr, 0, 0, 0, 1, 1);
   CHECK(UV(&coords[0], 0, 0, 400, 240));
   ctr_overlay_tex_geom(&ctr, 0, 0.5f, 0.25f, 0.5f, 0.5f);
   CHECK(UV(&coords[0], 200, 60, 400, 180));
   ctr_overlay_tex_geom(&ctr, 1, 0, 0, 1, 1);
   CHECK(UV(&coords[1], 0, 0, 100, 50));
   ctr_overlay_tex_geom(&ctr, 2, 0, 0, 1, 1);  /* off the page: ignored */

   ctr_overlay_vertex_geom(&ctr, 0, 0, 0, 1, 1);
   ctr_overlay_vertex_geom(&ctr, 1, 0.25f, 0.5f, 0.5f, 0.5f);

   /* Shown, the bottom screen on: the whole bottom screen, woken, its
    * touches the overlay's */
   ctr.overlay_enabled = true;
   ctr.bottom_is_idle  = true;
   frame(&ctr, true);
   CHECK(ctr.overlay_bottom && video_driver_overlay_on_touch_screen());
   CHECK(wakes == 1 && !ctr.bottom_is_idle && ctr.refresh_bottom_menu);
   CHECK(QUAD(&coords[0], 0, 0, 320, 240));
   CHECK(QUAD(&coords[1], 80, 120, 240, 240));
   CHECK(images[0].scale_vector.x == -2.0f / 320
      && images[0].scale_vector.y == -2.0f / 240
      && images[0].scale_vector.u ==  1.0f / 512
      && images[0].scale_vector.v == -1.0f / 256);
   /* vertex_geom places on where the overlay is now */
   ctr_overlay_vertex_geom(&ctr, 1, 0, 0, 0.5f, 1);
   CHECK(QUAD(&coords[1], 0, 0, 160, 240));
   ctr_overlay_vertex_geom(&ctr, 1, 0.25f, 0.5f, 0.5f, 0.5f);

   /* Nothing moved: placed as it was, nothing woken again */
   coords[0].x1 = 1;
   ctr.refresh_bottom_menu = false;
   frame(&ctr, true);
   CHECK(coords[0].x1 == 1 && wakes == 1 && !ctr.refresh_bottom_menu);
   coords[0].x1 = 320;

   /* The touch across the bottom screen: the on-screen pointer, and the
    * core's pointer while its own screen is not there */
   held = KEY_TOUCH;
   touch_at.px = 0; touch_at.py = 239;
   CHECK(state(RARCH_DEVICE_POINTER_SCREEN, RETRO_DEVICE_ID_POINTER_PRESSED) == 1);
   CHECK(state(RARCH_DEVICE_POINTER_SCREEN, RETRO_DEVICE_ID_POINTER_X) == -0x7fff);
   CHECK(state(RARCH_DEVICE_POINTER_SCREEN, RETRO_DEVICE_ID_POINTER_Y) ==  0x7fff);
   CHECK(state(RETRO_DEVICE_POINTER, RETRO_DEVICE_ID_POINTER_X) == -0x7fff);
   touch_at.px = 319; touch_at.py = 0;
   CHECK(state(RARCH_DEVICE_POINTER_SCREEN, RETRO_DEVICE_ID_POINTER_X) ==  0x7fff);
   CHECK(state(RARCH_DEVICE_POINTER_SCREEN, RETRO_DEVICE_ID_POINTER_Y) == -0x7fff);
   CHECK(ctr_input_state(NULL, NULL, NULL, NULL, 0,
         RARCH_DEVICE_POINTER_SCREEN, 1, RETRO_DEVICE_ID_POINTER_PRESSED) == 0);
   CHECK(ctr_input_state(NULL, NULL, NULL, NULL, 1,
         RARCH_DEVICE_POINTER_SCREEN, 0, RETRO_DEVICE_ID_POINTER_PRESSED) == 0);
   /* The core's screen there: the core's pointer is its, the on-screen
    * pointer still the touch across the screen */
   views_bottom = true;
   views_x = 1234; views_y = -77;
   CHECK(state(RETRO_DEVICE_POINTER, RETRO_DEVICE_ID_POINTER_X) == 1234);
   CHECK(touch_px == 319 && touch_py == 0);
   CHECK(state(RETRO_DEVICE_POINTER, RETRO_DEVICE_ID_POINTER_Y) == -77);
   CHECK(state(RARCH_DEVICE_POINTER_SCREEN, RETRO_DEVICE_ID_POINTER_X) == 0x7fff);
   views_bottom = false;
   held = 0;
   CHECK(state(RARCH_DEVICE_POINTER_SCREEN, RETRO_DEVICE_ID_POINTER_PRESSED) == 0);

   /* Hidden: back on the top screen, the bottom screen handed back to
    * be drawn again, its touches not the overlay's */
   ctr.overlay_enabled = false;
   frame(&ctr, true);
   CHECK(!ctr.overlay_bottom && !video_driver_overlay_on_touch_screen() && ctr.refresh_bottom_menu);
   held = KEY_TOUCH;
   CHECK(state(RARCH_DEVICE_POINTER_SCREEN, RETRO_DEVICE_ID_POINTER_PRESSED) == 0);
   CHECK(state(RETRO_DEVICE_POINTER, RETRO_DEVICE_ID_POINTER_PRESSED) == 0);
   views_bottom = true;
   CHECK(state(RETRO_DEVICE_POINTER, RETRO_DEVICE_ID_POINTER_PRESSED) == 1);
   views_bottom = false;
   held = 0;
   /* not full screen, no views: the game's viewport */
   CHECK(QUAD(&coords[0], 50, 20, 350, 220));
   CHECK(QUAD(&coords[1], 125, 120, 275, 220));
   CHECK(images[0].scale_vector.x == -2.0f / 400);
   /* full screen, or views drawing: the whole top screen */
   ctr.overlay_full_screen = true;
   frame(&ctr, true);
   CHECK(QUAD(&coords[0], 0, 0, 400, 240));
   CHECK(QUAD(&coords[1], 100, 120, 300, 240));
   ctr.overlay_full_screen = false;
   ctr.views.active        = true;
   frame(&ctr, true);
   CHECK(QUAD(&coords[0], 0, 0, 400, 240));
   ctr.views.active        = false;
   /* the viewport moving moves it */
   ctr.vp.pos = VIDEO_POS_PACK(0, 0);
   frame(&ctr, true);
   CHECK(QUAD(&coords[0], 0, 0, 300, 200));

   /* Shown with the bottom screen off, or the setting off: the top
    * screen */
   ctr.overlay_enabled = true;
   frame(&ctr, false);
   CHECK(!ctr.overlay_bottom && !video_driver_overlay_on_touch_screen());
   CHECK(QUAD(&coords[0], 0, 0, 300, 200));
   /* and on again: the bottom screen */
   frame(&ctr, true);
   CHECK(ctr.overlay_bottom && QUAD(&coords[0], 0, 0, 320, 240));
   /* No images: not on the bottom screen */
   ctr.overlays = 0;
   frame(&ctr, true);
   CHECK(!ctr.overlay_bottom && !video_driver_overlay_on_touch_screen());

   /* The route puts a screen on the bottom screen: shown there with its
    * views, the overlay layer still on the top screen */
   ctr.overlays        = 2;
   ctr.refresh_bottom_menu = false;
   frame_route(&ctr, false, 1u << 1, true);
   CHECK(ctr.bottom_live && ctr.views.bottom && !ctr.overlay_bottom);
   CHECK(ctr.refresh_bottom_menu && ctr.bottom_ui == 0);
   /* Without views this frame: the Presentation, no screens drawn */
   frame_route(&ctr, false, 1u << 1, false);
   CHECK(ctr.bottom_live && !ctr.views.bottom);
   /* With the overlay too */
   frame_route(&ctr, true, 1u << 1, true);
   CHECK(ctr.views.bottom && ctr.overlay_bottom
      && ctr.bottom_ui == VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_OVERLAY));
   /* A screen route to the top screen's display is not the bottom's */
   {
      video_windows_frame_t f;
      video_frame_info_t info;
      memset(&f, 0, sizeof(f));
      f.display = CTR_DISPLAY_TOP;
      f.window_screens[VIDEO_WINDOWS_PRESENTATION] = 1u << 1;
      f.ui[VIDEO_WINDOW_UI_OVERLAY].window = VIDEO_WINDOWS_PRESENTATION;
      info.windows = &f;
      ctr_bottom_setup(&ctr, &info, true);
      CHECK(!ctr.bottom_live && !ctr.views.bottom && !ctr.overlay_bottom
         && !ctr.bottom_ui);
      /* No frame at all: windows off */
      info.windows = NULL;
      ctr_bottom_setup(&ctr, &info, true);
      CHECK(!ctr.bottom_live && !ctr.views.bottom);
   }

   puts("overlay_ctr: OK");
   return 0;
}
