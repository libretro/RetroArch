/* SPDX-License-Identifier: GPL-3.0-or-later
 * Exercise the shipping menu canvas with a software display and fake
 * pointer, geometry model and clock. No platform window is required. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_math.h>
#include <features/features_cpu.h>
#include "../../../menu/menu_driver.h"
#include "../../../gfx/gfx_display.h"
#include "../../../gfx/gfx_surface.h"
#include "../../../tasks/tasks_internal.h"

struct grid_gpu_ctx
{
   font_data_t *font;
   gfx_display_t *disp;
   void *userdata;
};
#include "../../../menu/menu_overlay_canvas.inc"
#include "../../../menu/menu_overlay_blend.h"

static float center_x = 0.5f;
static float center_y = 0.5f;
static float radius = 0.1f;
static unsigned begins, ends, draws;
static bool suspended;

float overlay_editor_aspect(void) { return 600.0f / 367.0f; }
unsigned overlay_editor_count(void) { return 1; }
const char *overlay_editor_art(unsigned i) { return "@shape/ring"; }
unsigned overlay_editor_group_parent(unsigned i) { return i; }

bool overlay_editor_bounds(unsigned i, bool visual, float *x, float *y,
      float *w, float *h)
{
   *x = center_x;
   *y = center_y;
   *w = *h = radius;
   return i == 0;
}

bool overlay_editor_hitbox(unsigned i, float *x, float *y, float *w, float *h)
{
   *x = center_x;
   *y = center_y;
   *w = *h = 0.1f;
   return i == 0;
}

bool overlay_editor_place(unsigned i, float x, float y)
{
   center_x = x;
   center_y = y;
   return true;
}

bool overlay_editor_resize(unsigned i, float w, float h)
{
   radius = w;
   return true;
}

bool overlay_editor_adjust(unsigned i, enum overlay_editor_property prop, int delta)
{
   assert(prop == OVERLAY_EDIT_X);
   center_x += delta * 0.01f;
   return true;
}

void overlay_editor_animation(unsigned i, unsigned *trigger, unsigned *ms,
      float *scale, float *opacity)
{
   *trigger = 1;
   *ms = 100;
   *scale = 1.2f;
   *opacity = 0.5f;
}

void overlay_editor_begin_gesture(void) { begins++; }
void overlay_editor_end_gesture(void) { ends++; }
void input_overlay_editor_suspend(bool suspend) { suspended = suspend; }
bool overlay_editor_image_path(unsigned i, char *p, size_t n) { return false; }
const char *msg_hash_to_str(enum msg_hash_enums msg) { return "Test Press"; }

retro_time_t cpu_features_get_time_usec(void)
{
   static retro_time_t time;
   return time += 50000;
}

bool task_push_image_load(const char *p, bool rgba, unsigned up, unsigned cap,
      retro_task_callback_t cb, void *userdata)
{
   assert(0);
   return false;
}

static unsigned blend_step;

void gfx_display_flush_batch(gfx_display_t *disp) { assert(blend_step++ == 0); }
void gfx_display_blend_begin(gfx_display_ctx_driver_t *disp, void *userdata)
{
   assert(blend_step++ == 1);
}
void gfx_display_draw(gfx_display_ctx_driver_t *disp, gfx_display_ctx_draw_t *draw,
      void *userdata, unsigned dims)
{
   assert(blend_step++ == 2 && draw->texture == 1);
   assert(draw->coords->color[3] == 0.5f);
   assert(draw->coords->tex_coord[0] == 0.5f && draw->coords->tex_coord[2] == 1.0f);
}
void gfx_display_blend_end(gfx_display_ctx_driver_t *disp, void *userdata)
{
   assert(blend_step++ == 3);
}
void gfx_surface_free(gfx_surface_t *surface) { assert(!surface); }
gfx_surface_t *gfx_surface_still(gfx_surface_t **slot, enum texture_filter_type filter)
{
   assert(0);
   return NULL;
}
bool gfx_surface_take_image(gfx_surface_t *s, struct texture_image *img)
{
   assert(0);
   return false;
}
bool gfx_surface_wants_rgba(void) { return false; }
void image_texture_free(struct texture_image *img) { free(img->pixels); }

static void paint(void *p, unsigned dims, int x, int y, unsigned w,
      unsigned h, uint32_t color)
{
   assert(x >= 0 && y >= 0);
   assert(x + w <= VIDEO_SCALE_W(dims) && y + h <= VIDEO_SCALE_H(dims));
   draws++;
}

static void label(void *p, unsigned dims, int x, int y, int h,
      const char *text, uint32_t color) { }
static uint16_t rgba4444(uint32_t color)
{
   return (uint16_t)(((color >> 8) & 0xf000) | ((color >> 4) & 0xf00)
         | (color & 0xf0) | (color >> 28));
}

static uint16_t canvas_pixel;

static void paint_pixel(void *ctx, unsigned dims, int x, int y,
      unsigned w, unsigned h, uint32_t argb)
{
   canvas_pixel = rgba4444(argb);
}

static void blend_pixel(void *ctx, unsigned dims, int x, int y,
      unsigned w, uint32_t argb)
{
   assert(w == 1);
   menu_overlay_blend(&canvas_pixel, w, argb, rgba4444);
}

static void check_clipped_overlap(void)
{
   uint32_t row[2] = {0xff00ff00, 0xff0000ff};
   struct texture_image image = {0};
   struct canvas_control control = {0};
   /* Only the right half falls within the page. Blue must be visible. */
   float crop[] = {0.5f, 0, 1, 1};
   image.width = 2;
   image.height = 1;
   image.pixels = row;
   control.software = &image;
   control.opacity = 1;
   overlay_canvas_sprite(NULL, VIDEO_SCALE_PACK(1,1), paint_pixel, blend_pixel,
         crop, &control, 0, 0, 1, 1);
   assert(canvas_pixel == rgba4444(0xff0000ff));
   /* An overlaid 50% red mixes with blue already in the framebuffer. */
   row[1] = 0x80ff0000;
   overlay_canvas_sprite(NULL, VIDEO_SCALE_PACK(1,1), paint_pixel, blend_pixel,
         crop, &control, 0, 0, 1, 1);
   assert(canvas_pixel == 0x807f);
   {
      gfx_display_ctx_driver_t driver = {0};
      gfx_display_t display = {0};
      struct grid_gpu_ctx gpu = {0};
      gpu.disp = &display;
      display.dispctx = &driver;
      control.texture = 1;
      control.opacity = 0.5f;
      overlay_canvas_sprite(&gpu, VIDEO_SCALE_PACK(1,1), paint_pixel, NULL,
            crop, &control, 0, 0, 1, 1);
      assert(blend_step == 4);
   }
}

static void set_texture(void *data) { }

static void point(struct menu_state *menu, unsigned dims, int x, int y,
      bool down, enum menu_action action)
{
   menu->input_pointer_hw_state.pos = VIDEO_POS_PACK(x, y);
   menu->input_pointer_hw_state.flags = down ? MENU_INP_PTR_FLG_PRESS_SELECT : 0;
   overlay_canvas_input(menu, action, dims);
}

int main(void)
{
   struct menu_state menu = {0};
   menu_ctx_driver_t driver = {0};
   unsigned selected = 0;
   unsigned dims = VIDEO_SCALE_PACK(600, 400);
   const struct canvas_frame *frame;

   struct canvas_view portrait;
   overlay_canvas_view(dims, 0.5f, &portrait);
   assert(portrait.w == 184 && portrait.h == 367 && portrait.x == 208);

   check_clipped_overlap();
   driver.set_texture = set_texture;
   menu.driver_ctx = &driver;
   menu.input_state.pointer.type = MENU_POINTER_MOUSE;
   menu_overlay_canvas_open(&selected);
   assert(suspended);
   point(&menu, dims, 300, 215, false, MENU_ACTION_NOOP);
   assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
   assert(draws > 100); /* Real raster spans plus handles and hitbox. */

   point(&menu, dims, 300, 215, true, MENU_ACTION_NOOP);
   point(&menu, dims, 360, 235, true, MENU_ACTION_NOOP);
   point(&menu, dims, 360, 235, false, MENU_ACTION_NOOP);
   assert(fabs(center_x - 0.6) < 0.002 && begins == 1 && ends == 1);

   menu.input_state.pointer.type = MENU_POINTER_TOUCHSCREEN;
   point(&menu, dims, 420, 272, true, MENU_ACTION_NOOP);
   point(&menu, dims, 450, 280, true, MENU_ACTION_NOOP);
   point(&menu, dims, 450, 280, false, MENU_ACTION_NOOP);
   assert(radius > 0.14f && begins == 2 && ends == 2);

   point(&menu, dims, 360, 235, false, MENU_ACTION_LEFT);
   assert(fabs(center_x - 0.59) < 0.002);
   point(&menu, dims, 360, 235, false, MENU_ACTION_START);
   point(&menu, dims, 360, 235, false, MENU_ACTION_NOOP);
   frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
   assert(frame->controls[0].scale > 1.0f && frame->controls[0].opacity < 1.0f);
   assert(frame->controls[0].bounds[1][2] == 0.1f);

   point(&menu, dims, 0, 0, false, MENU_ACTION_INFO);
   frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
   assert(frame->light);
   point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
   assert(!suspended && !overlay_canvas.selection);
   assert(!overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
   overlay_canvas_free();
   puts("PASS overlay canvas input, preview, animation and teardown");
   return 0;
}
