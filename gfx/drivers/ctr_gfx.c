/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2014-2017 - Ali Bouhlel
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <malloc.h>
#include <math.h>

#include <3ds.h>

#include <retro_inline.h>
#include <retro_atomic.h>
#include <encodings/utf.h>
#include <retro_math.h>
#include <compat/strl.h>
#include <formats/image.h>
#include <streams/image_texture_file.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#endif
#ifdef HAVE_GFX_WIDGETS
#include "../gfx_widgets.h"
#include "../gfx_surface.h"
#endif

#include "../font_driver.h"
#include "../video_views.h"
#include "../video_frame_held.h"
#define DEPRECATED
#include "../../os/ctr/gpu_old.h"
#undef DEPRECATED
#include "ctr_gu.h"

#include "../../configuration.h"
#include "../../command.h"
#include "../../driver.h"

#include "../../retroarch.h"
#include "../../runloop.h"
#include "../../verbosity.h"
#include "../../paths.h"
#include "../common/ctr_defines.h"

#ifndef HAVE_THREADS
#include "../../tasks/tasks_internal.h"
#endif

#define COLOR_ABGR(r, g, b, a) (((unsigned)(a) << 24) | ((b) << 16) | ((g) << 8) | ((r) << 0))

#define CTR_TOP_FRAMEBUFFER_WIDTH      400
#define CTR_TOP_FRAMEBUFFER_HEIGHT     240
#define CTR_BOTTOM_FRAMEBUFFER_WIDTH   320
#define CTR_BOTTOM_FRAMEBUFFER_HEIGHT  240
#define CTR_STATE_DATE_SIZE            11

#define CTR_SET_SCALE_VECTOR(vec, vp_width, vp_height, tex_width, tex_height) \
   (vec)->x = -2.0f / (vp_width); \
   (vec)->y = -2.0f / (vp_height); \
   (vec)->u =  1.0f / (tex_width); \
   (vec)->v = -1.0f / (tex_height)

enum
{
   CTR_TEXTURE_BOTTOM_MENU = 0,
   CTR_TEXTURE_STATE_THUMBNAIL,
   CTR_TEXTURE_LAST
};

typedef enum
{
   CTR_BOTTOM_MENU_NOT_AVAILABLE = 0,
   CTR_BOTTOM_MENU_DEFAULT,
   CTR_BOTTOM_MENU_SELECT
} ctr_bottom_menu;

typedef struct
{
   float v;
   float u;
   float y;
   float x;
} ctr_scale_vector_t;

typedef struct
{
   s16 x0, y0, x1, y1;
   s16 u0, v0, u1, v1;
} ctr_vertex_t;

/* What a core's views are drawn into: the top screen's eyes and the
 * bottom screen */
enum
{
   CTR_VIEWS_TOP_LEFT = 0,
   CTR_VIEWS_TOP_RIGHT,
   CTR_VIEWS_BOTTOM,
   CTR_VIEWS_TARGETS
};

#ifdef USE_CTRULIB_2
extern u8* gfxTopLeftFramebuffers[2];
extern u8* gfxTopRightFramebuffers[2];
extern u8* gfxBottomFramebuffers[2];
#endif

#ifdef CONSOLE_LOG
extern PrintConsole* ctrConsole;
#endif

extern const u8 ctr_sprite_shbin[];
extern const u32 ctr_sprite_shbin_size;


#define CTR_SW_LEND_SLOTS 2

typedef struct ctr_video
{
   struct
   {
      struct
      {
         void* left;
         void* right;
      }top;
      void* bottom;
   }drawbuffers;
   void* depthbuffer;
   /* Sampled by a quad drawn with no texture: solid colour */
   struct ctr_texture* white_texture;

   struct
   {
      uint32_t* display_list;
      void* texture_linear;
      void* texture_swizzled;
      ctr_vertex_t* frame_coords;
      int display_list_size;
      int texture_width;
      int texture_height;
      ctr_scale_vector_t scale_vector;
      /* frame_coords[1]'s: the menu on the bottom screen */
      ctr_scale_vector_t scale_vector_bottom;
   }menu;

   uint32_t *display_list;
   void *texture_linear;
   void *texture_swizzled;
   /* The frame the texture holds, for its redraws */
   video_frame_held_t frame_held;
   int display_list_size;
   unsigned int texture_width;
   unsigned int texture_height;

   ctr_scale_vector_t scale_vector;
   ctr_vertex_t* frame_coords;

   DVLB_s*         dvlb;
   shaderProgram_s shader;

   video_viewport_t vp;

   unsigned rotation;
   /* VIDEO_WINDOW_UI_BIT()s: the UI layers placement put on the bottom
    * screen this frame */
   unsigned bottom_ui;

#ifdef HAVE_OVERLAY
   struct ctr_overlay_data *overlay;
   unsigned overlays;
   /* Where the overlay's images were placed, on a framebuffer of
    * overlay_fb_dims */
   video_views_rect_t overlay_rect;
   unsigned overlay_fb_dims;
#endif

   aptHookCookie lcd_aptHook;
   ctr_video_mode_enum video_mode;
   int current_buffer_top;
   int current_buffer_bottom;

   struct
   {
      ctr_vertex_t* buffer;
      ctr_vertex_t* current;
      size_t size;
   }vertex_cache;

   struct
   {
      /* Each target's quads, VIDEO_VIEWS_MAX_SHOWN apiece, in linear
       * memory the GPU reads; made on the first frame with views */
      ctr_vertex_t *coords;
      unsigned count[CTR_VIEWS_TARGETS];
      /* The quads drawn black, a bit each: blank insets */
      unsigned blank[CTR_VIEWS_TARGETS];
      /* The part of the last frame the texture holds */
      unsigned frame_dims;
      /* For get_flags: a map is drawn whole: the last frame's, or with
       * none what one would get */
      retro_atomic_int_t fallback;
      /* The quads' memory could not be had */
      bool failed;
      bool active;
      /* The bottom screen shows the screens placement put there */
      bool bottom;
      bool direct_seen;
   } views;

   int state_slot;
   u64  idle_timestamp;
   ctr_bottom_menu bottom_menu;
   ctr_bottom_menu prev_bottom_menu;
   struct ctr_bottom_texture_data *bottom_textures;
   /* The bottom screen's screens, as published this frame: the slot is
    * the publisher's until its next publish */
   const video_views_layout_t *bottom_layout;

   volatile bool vsync_event_pending;
#ifdef HAVE_OVERLAY
   bool overlay_enabled;
   bool overlay_full_screen;
   /* overlay[].texture are the overlay pack's (load_textures) */
   bool overlay_borrowed;
   /* The overlay is drawn on the bottom screen, its touches its own */
   bool overlay_bottom;
#endif
   /* Placement's Presentation is the bottom screen: drawn and shown every
    * frame, the bottom menu put away */
   bool bottom_live;
   /* Window 1's layout is published for it */
   bool bottom_published;
   /* The bottom screen is on in the display list published */
   bool displays_bottom;
   /* Linear buffers lent to the core, in turn: the GPU copies a frame
    * out of the one it was drawn in after that frame has been pushed,
    * so the next is drawn in the other. */
   struct
   {
      void    *buffer[CTR_SW_LEND_SLOTS];
      unsigned dims;
      unsigned next;
   } sw_lend;

   bool rgb32;
   bool vsync;
   bool smooth;
   bool menu_texture_enable;
   bool menu_texture_frame_enable;
   bool keep_aspect;
   bool should_resize;
   bool msg_rendering_enabled;
   bool supports_wide_display;
   bool enable_3d;
   bool p3d_event_pending;
   bool ppf_event_pending;
   bool init_bottom_menu;
   bool refresh_bottom_menu;
   /* The font and display drivers draw on the bottom screen */
   bool draw_bottom;
   bool render_state_from_png_file;
   bool state_data_exist;
   bool state_capture_pending;
   bool bottom_check_idle;
   bool bottom_is_idle;
   char state_date[CTR_STATE_DATE_SIZE];
} ctr_video_t;

typedef struct ctr_texture
{
   unsigned int width;
   unsigned int height;
   unsigned int active_width;
   unsigned int active_height;

   enum texture_filter_type type;
   void* data;
} ctr_texture_t;

#ifdef HAVE_OVERLAY
struct ctr_overlay_data
{
   ctr_texture_t texture;
   ctr_vertex_t* frame_coords;
   ctr_scale_vector_t scale_vector;
   float alpha_mod;
   /* vertex_geom's rectangle, 0 to 1 across where the overlay goes */
   float x, y, w, h;
};
#endif

struct ctr_bottom_texture_data
{
   uintptr_t texture;
   ctr_vertex_t* frame_coords;
   ctr_scale_vector_t scale_vector;
};

typedef struct
{
   ctr_texture_t texture;
   ctr_scale_vector_t scale_vector_top;
   ctr_scale_vector_t scale_vector_bottom;
   const font_renderer_driver_t* font_driver;
   void* font_data;
   /* Texture memory the atlas outgrew: a frame in flight may still
    * draw from it, so it goes when the font does - the atlas grows at
    * most twice */
   void* retired[2];
   unsigned retired_count;
} ctr_font_t;

/* An annoyance...
 * Have to keep track of bottom screen enable state
 * externally, otherwise cannot detect current state
 * when reinitialising... */
static bool ctr_bottom_screen_enabled  = true;

/* Window 1's, the bottom screen's: from ctr_init, 0 while there is none
 * or the counter ran out. Read by the input driver. */
static unsigned ctr_bottom_generation;

/*
 * FORWARD DECLARATIONS
 */

#ifdef HAVE_OVERLAY
static void ctr_render_overlay(ctr_video_t *ctr);
static void ctr_overlay_place(ctr_video_t *ctr);
#endif
static uintptr_t ctr_load_texture(void *video_data, void *data,
      bool threaded, enum texture_filter_type filter_type);
static void ctr_unload_texture(void *data, bool threaded,
      uintptr_t handle);
static void ctr_set_bottom_screen_enable(bool enabled, bool idle);

/* The menu frame of @dims centred on each screen, scaled down where it
 * is larger: frame_coords[0] on the top one, [1] on the bottom one */
static void ctr_menu_coords(ctr_video_t *ctr, unsigned dims)
{
   unsigned i;
   static const unsigned screens[2] = {
      VIDEO_SCALE_PACK(CTR_TOP_FRAMEBUFFER_WIDTH,
            CTR_TOP_FRAMEBUFFER_HEIGHT),
      VIDEO_SCALE_PACK(CTR_BOTTOM_FRAMEBUFFER_WIDTH,
            CTR_BOTTOM_FRAMEBUFFER_HEIGHT) };
   unsigned w = VIDEO_SCALE_W(dims);
   unsigned h = VIDEO_SCALE_H(dims);

   if (!w || !h)
      return;
   for (i = 0; i < 2; i++)
   {
      ctr_vertex_t *q = &ctr->menu.frame_coords[i];
      unsigned sw     = VIDEO_SCALE_W(screens[i]);
      unsigned sh     = VIDEO_SCALE_H(screens[i]);
      unsigned dw     = w;
      unsigned dh     = h;
      if (dw > sw)
      {
         dh = dh * sw / dw;
         dw = sw;
      }
      if (dh > sh)
      {
         dw = dw * sh / dh;
         dh = sh;
      }
      q->x0 = (s16)((sw - dw) / 2);
      q->y0 = (s16)((sh - dh) / 2);
      q->x1 = (s16)(q->x0 + dw);
      q->y1 = (s16)(q->y0 + dh);
      q->u0 = 0;
      q->v0 = 0;
      q->u1 = (s16)w;
      q->v1 = (s16)h;
   }
   GSPGPU_FlushDataCache(ctr->menu.frame_coords, 2 * sizeof(ctr_vertex_t));
}

/*
 * DISPLAY DRIVER
 */

static void gfx_display_ctr_draw(gfx_display_ctx_draw_t *draw,
      void *data, unsigned video_dims)
{
   ctr_scale_vector_t scale_vector;
   int colorR, colorG, colorB, colorA;
   ctr_scale_vector_t *vec          = NULL;
   ctr_vertex_t *v                  = NULL;
   struct ctr_texture *texture      = NULL;
   const float *color               = NULL;
   ctr_video_t             *ctr     = (ctr_video_t*)data;

   if (!ctr || !draw)
      return;

   texture            = draw->texture
      ? (struct ctr_texture*)draw->texture : ctr->white_texture;
   color              = draw->coords->color;

   if (!texture)
      return;

   vec                = &scale_vector;
   CTR_SET_SCALE_VECTOR(
         vec,
         ctr->draw_bottom
         ? CTR_BOTTOM_FRAMEBUFFER_WIDTH : CTR_TOP_FRAMEBUFFER_WIDTH,
         CTR_TOP_FRAMEBUFFER_HEIGHT,
         texture->width,
         texture->height);
   GPUCMD_AddWrite(GPUREG_GSH_BOOLUNIFORM, 0);
   ctrGuSetVertexShaderFloatUniform(0, (float*)&scale_vector, 1);

   if ((ctr->vertex_cache.size - (ctr->vertex_cache.current
               - ctr->vertex_cache.buffer)) < 1)
      ctr->vertex_cache.current = ctr->vertex_cache.buffer;

   v     = ctr->vertex_cache.current++;

   v->x0 = VIDEO_POS_X(draw->pos);
   v->y0 = VIDEO_POS_FLIP_Y(240, draw->pos, draw->dims);
   v->x1 = v->x0 + VIDEO_SCALE_W(draw->dims);
   v->y1 = v->y0 + VIDEO_SCALE_H(draw->dims);
   v->u0 = 0;
   v->v0 = 0;
   v->u1 = texture->active_width;
   v->v1 = texture->active_height;

   ctrGuSetAttributeBuffers(2,
         VIRT_TO_PHYS(v),
         CTRGU_ATTRIBFMT(GPU_SHORT, 4) << 0 |
         CTRGU_ATTRIBFMT(GPU_SHORT, 4) << 4,
         sizeof(ctr_vertex_t));

   color  = draw->coords->color;
   colorR = (int)((*color++)*255.f);
   colorG = (int)((*color++)*255.f);
   colorB = (int)((*color++)*255.f);
   colorA = (int)((*color++)*255.f);

   GPU_SetTexEnv(0,
         GPU_TEVSOURCES(GPU_TEXTURE0, GPU_CONSTANT, 0),
         GPU_TEVSOURCES(GPU_TEXTURE0, GPU_CONSTANT, 0),
         0,
         0,
         GPU_MODULATE, GPU_MODULATE,
         COLOR_ABGR(colorR,colorG,colorB,colorA)
         );

#if 0
   GPU_SetTexEnv(0,
         GPU_TEVSOURCES(GPU_CONSTANT, GPU_CONSTANT, 0),
         GPU_TEVSOURCES(GPU_CONSTANT, GPU_CONSTANT, 0),
         0,
         GPU_TEVOPERANDS(GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_COLOR, 0),
         GPU_REPLACE, GPU_REPLACE,
         0x3FFFFFFF);
#endif

   ctrGuSetTexture(GPU_TEXUNIT0,
         VIRT_TO_PHYS(texture->data),
         texture->width,
         texture->height,
           GPU_TEXTURE_MAG_FILTER(GPU_LINEAR)
         | GPU_TEXTURE_MIN_FILTER(GPU_LINEAR)
         | GPU_TEXTURE_WRAP_S(GPU_CLAMP_TO_EDGE)
         | GPU_TEXTURE_WRAP_T(GPU_CLAMP_TO_EDGE),
         GPU_RGBA8);

   if (ctr->draw_bottom)
      GPU_SetViewport(NULL,
            VIRT_TO_PHYS(ctr->drawbuffers.bottom),
            0, 0, CTR_BOTTOM_FRAMEBUFFER_HEIGHT,
            CTR_BOTTOM_FRAMEBUFFER_WIDTH);
   else
      GPU_SetViewport(NULL,
            VIRT_TO_PHYS(ctr->drawbuffers.top.left),
            0, 0, CTR_TOP_FRAMEBUFFER_HEIGHT,
            ctr->video_mode == CTR_VIDEO_MODE_2D_800X240
            ? CTR_TOP_FRAMEBUFFER_WIDTH * 2
            : CTR_TOP_FRAMEBUFFER_WIDTH);

   GPU_DrawArray(GPU_GEOMETRY_PRIM, 0, 1);

   if (!ctr->draw_bottom && ctr->video_mode == CTR_VIDEO_MODE_3D)
   {
      GPU_SetViewport(NULL,
            VIRT_TO_PHYS(ctr->drawbuffers.top.right),
            0, 0, CTR_TOP_FRAMEBUFFER_HEIGHT,
            CTR_TOP_FRAMEBUFFER_WIDTH);
      GPU_DrawArray(GPU_GEOMETRY_PRIM, 0, 1);
   }

   GPU_SetTexEnv(0, GPU_TEXTURE0, GPU_TEXTURE0, 0, 0, GPU_REPLACE, GPU_REPLACE, 0);
}

/*
 * FONT DRIVER
 */

/* Swizzles the atlas's rectangle into the font texture, in place in
 * the linear memory the GPU samples, and flushes it out of the cache */
static void ctr_font_upload(ctr_font_t *font,
      const struct font_atlas *atlas, unsigned xy0, unsigned xy1)
{
   unsigned i, j;
   unsigned x0        = VIDEO_SCALE_W(xy0);
   unsigned y0        = VIDEO_SCALE_H(xy0);
   unsigned x1        = VIDEO_SCALE_W(xy1);
   unsigned y1        = VIDEO_SCALE_H(xy1);
   uint8_t       *tex = (uint8_t*)font->texture.data;
   const uint8_t *src = atlas->buffer;

   if (x1 > atlas->width)
      x1 = atlas->width;
   if (y1 > atlas->height)
      y1 = atlas->height;
   if (x1 > font->texture.width)
      x1 = font->texture.width;
   if (y1 > font->texture.height)
      y1 = font->texture.height;
   for (j = y0; j < y1; j++)
      for (i = x0; i < x1; i++)
         tex[ctrgu_swizzle_coords(i, j, font->texture.width)] =
            src[i + j * atlas->width];
}

/* Texture memory holding all of @atlas, sized up to powers of two,
 * with the scale vectors set for it; NULL if none can be had */
static void *ctr_font_make_texture(ctr_font_t *font,
      const struct font_atlas *atlas)
{
   unsigned width  = next_pow2(atlas->width);
   unsigned height = next_pow2(atlas->height);
   void    *data   = linearAlloc(width * height);

   if (!data)
      return NULL;
   if (width != atlas->width || height != atlas->height)
      memset(data, 0, width * height);

   font->texture.width  = width;
   font->texture.height = height;
   font->texture.data   = data;
   ctr_font_upload(font, atlas, 0,
         VIDEO_SCALE_PACK(atlas->width, atlas->height));
   GSPGPU_FlushDataCache(font->texture.data,
         font->texture.width * font->texture.height);

   CTR_SET_SCALE_VECTOR(
         &font->scale_vector_top,
         CTR_TOP_FRAMEBUFFER_WIDTH,
         CTR_TOP_FRAMEBUFFER_HEIGHT,
         width, height);
   CTR_SET_SCALE_VECTOR(
         &font->scale_vector_bottom,
         CTR_BOTTOM_FRAMEBUFFER_WIDTH,
         CTR_BOTTOM_FRAMEBUFFER_HEIGHT,
         width, height);
   return data;
}

/* Include glyphs rasterized while laying out this line. Keep the old
 * texture alive while earlier commands may still reference it. */
static bool ctr_font_prepare_texture(ctr_font_t *font, struct font_atlas *atlas)
{
   void *old_data = font->texture.data;
   if (!old_data || (font->retired_count < 2
            && (   next_pow2(atlas->width)  != font->texture.width
                || next_pow2(atlas->height) != font->texture.height)))
   {
      if (ctr_font_make_texture(font, atlas))
      {
         if (old_data)
            font->retired[font->retired_count++] = old_data;
         atlas->dirty = false;
         return true;
      }
      if (!old_data)
         return false;
   }
   if (atlas->dirty)
   {
      unsigned r, xy0, xy1;
      for (r = 0; r < font_atlas_dirty_rects(atlas); r++)
      {
         font_atlas_dirty_rect(atlas, r, &xy0, &xy1);
         ctr_font_upload(font, atlas, xy0, xy1);
      }
      GSPGPU_FlushDataCache(font->texture.data,
            font->texture.width * font->texture.height);
      atlas->dirty = false;
   }
   return true;
}

static void* ctr_font_init(void* data, const char* font_path,
      float font_size, bool is_threaded)
{
   struct font_atlas* atlas       = NULL;
   ctr_font_t* font               = (ctr_font_t*)calloc(1, sizeof(*font));

   if (!font)
      return NULL;

   font_size                      = 10;
   if (!font_renderer_create_with_preload(
            &font->font_driver,
            &font->font_data, font_path, font_size,
            FONT_ATLAS_FORMAT_A8, false))
   {
      free(font);
      return NULL;
   }

   atlas                = font->font_driver->get_atlas(font->font_data);
   /* The atlas may grow, to the 3DS GPU's largest texture */
   atlas->max_dims = VIDEO_SCALE_PACK(1024, 1024);

   return font;
}

static void ctr_font_free(void* data, bool is_threaded)
{
   ctr_font_t* font = (ctr_font_t*)data;

   if (!font)
      return;

   if (font->font_driver && font->font_data)
      font->font_driver->free(font->font_data);

   if (font->texture.data)
      linearFree(font->texture.data);
   {
      unsigned i;
      for (i = 0; i < font->retired_count; i++)
         linearFree(font->retired[i]);
   }
   free(font);
}

static int ctr_font_get_message_width(void *data, const char *msg,
      size_t msg_len, float scale)
{
   ctr_font_t *font = (ctr_font_t*)data;
   if (!font)
      return 0;
   return font_renderer_get_message_width(font->font_driver,
         font->font_data, msg, msg_len, scale);
}

/* Draws the glyph vertices from vertex_cache.current up to @v, one
 * line's worth, and moves the cache past them. */
static void ctr_font_draw_line(ctr_video_t *ctr, ctr_font_t *font,
      ctr_vertex_t *v, const unsigned int color)
{
   GPUCMD_AddWrite(GPUREG_GSH_BOOLUNIFORM, 0);
   if (!ctr->draw_bottom)
      ctrGuSetVertexShaderFloatUniform(0, (float*)&font->scale_vector_top, 1);
   else
      ctrGuSetVertexShaderFloatUniform(0, (float*)&font->scale_vector_bottom, 1);

   GSPGPU_FlushDataCache(ctr->vertex_cache.current,
         (v - ctr->vertex_cache.current) * sizeof(ctr_vertex_t));
   ctrGuSetAttributeBuffers(2,
                            VIRT_TO_PHYS(ctr->vertex_cache.current),
                            CTRGU_ATTRIBFMT(GPU_SHORT, 4) << 0 |
                            CTRGU_ATTRIBFMT(GPU_SHORT, 4) << 4,
                            sizeof(ctr_vertex_t));

   GPU_SetTexEnv(0,
                 GPU_TEVSOURCES(GPU_TEXTURE0, GPU_CONSTANT, 0),
                 GPU_TEVSOURCES(GPU_TEXTURE0, GPU_CONSTANT, 0),
                 0,
                 GPU_TEVOPERANDS(GPU_TEVOP_RGB_SRC_ALPHA, 0, 0),
                 GPU_MODULATE, GPU_MODULATE,
                 color);

   ctrGuSetTexture(GPU_TEXUNIT0, VIRT_TO_PHYS(font->texture.data),
         font->texture.width, font->texture.height,
         GPU_TEXTURE_MAG_FILTER(GPU_NEAREST)  | GPU_TEXTURE_MIN_FILTER(GPU_NEAREST) |
         GPU_TEXTURE_WRAP_S(GPU_CLAMP_TO_EDGE) | GPU_TEXTURE_WRAP_T(GPU_CLAMP_TO_EDGE),
         GPU_L8);

   if (!ctr->draw_bottom)
   {
      GPU_SetViewport(NULL,
            VIRT_TO_PHYS(ctr->drawbuffers.top.left),
            0, 0, CTR_TOP_FRAMEBUFFER_HEIGHT,
            ctr->video_mode == CTR_VIDEO_MODE_2D_800X240
            ? CTR_TOP_FRAMEBUFFER_WIDTH * 2 : CTR_TOP_FRAMEBUFFER_WIDTH);

      GPU_DrawArray(GPU_GEOMETRY_PRIM, 0, v - ctr->vertex_cache.current);

      if (ctr->video_mode == CTR_VIDEO_MODE_3D)
      {
         GPU_SetViewport(NULL,
               VIRT_TO_PHYS(ctr->drawbuffers.top.right),
               0, 0, CTR_TOP_FRAMEBUFFER_HEIGHT,
               CTR_TOP_FRAMEBUFFER_WIDTH);
         GPU_DrawArray(GPU_GEOMETRY_PRIM, 0, v - ctr->vertex_cache.current);
      }
   }
   else
   {
      GPU_SetViewport(NULL,
            VIRT_TO_PHYS(ctr->drawbuffers.bottom),
            0, 0, CTR_BOTTOM_FRAMEBUFFER_HEIGHT,
            CTR_BOTTOM_FRAMEBUFFER_WIDTH);
      GPU_DrawArray(GPU_GEOMETRY_PRIM, 0, v - ctr->vertex_cache.current);
   }

   GPU_SetTexEnv(0, GPU_TEXTURE0, GPU_TEXTURE0, 0, 0, GPU_REPLACE, GPU_REPLACE, 0);

   ctr->vertex_cache.current = v;
}

static void ctr_font_render_message(
      ctr_video_t *ctr, struct font_atlas *atlas,
      ctr_font_t* font, const char* msg, size_t msg_len, float scale,
      const unsigned int color, float pos_x, float pos_y,
      unsigned width, unsigned height, unsigned text_align)
{
   float line_height;
   struct font_line_metrics *line_metrics = NULL;
   ctr_vertex_t* v                        = NULL;
   int x                                  = 0;
   int y                                  = 0;
   const struct font_glyph* (*get_glyph)(void*, uint32_t)
                                          = font->font_driver->get_glyph;
   void *font_data                        = font->font_data;
   const struct font_glyph* glyph_q       = get_glyph(font_data, '?');
   bool aligned                           = (text_align == TEXT_ALIGN_RIGHT
                                         || text_align == TEXT_ALIGN_CENTER);

   font->font_driver->get_line_metrics(font_data, &line_metrics);
   line_height = (float)line_metrics->height * scale / (float)height;

#define FONT_LAYOUT_ALIGNED aligned
#define FONT_LAYOUT_LINE(line, line_width, count, bytes) \
   do \
   { \
      (void)(count); \
      x = roundf(pos_x * width); \
      y = roundf((1.0f - (pos_y - (float)(line) * line_height)) * height); \
      if (text_align == TEXT_ALIGN_RIGHT) \
         x -= (int)((line_width) * scale); \
      else if (text_align == TEXT_ALIGN_CENTER) \
         x -= (int)((line_width) * scale) / 2; \
      if ((ctr->vertex_cache.size - (ctr->vertex_cache.current \
                  - ctr->vertex_cache.buffer)) < (bytes)) \
         ctr->vertex_cache.current = ctr->vertex_cache.buffer; \
      v = ctr->vertex_cache.current; \
   } while (0)
#define FONT_LAYOUT_GLYPH(glyph, pen_x, pen_y) \
   do \
   { \
      int off_x  = (glyph)->draw_offset_x; \
      int off_y  = (glyph)->draw_offset_y; \
      int tex_x  = VIDEO_SCALE_W((glyph)->atlas_pos); \
      int tex_y  = VIDEO_SCALE_H((glyph)->atlas_pos); \
      int g_w    = VIDEO_SCALE_W((glyph)->dims); \
      int g_h    = VIDEO_SCALE_H((glyph)->dims); \
      v->x0      = x + (off_x + (pen_x)) * scale; \
      v->y0      = y + (off_y + (pen_y)) * scale; \
      v->u0      = tex_x; \
      v->v0      = tex_y; \
      v->x1      = v->x0 + g_w * scale; \
      v->y1      = v->y0 + g_h * scale; \
      v->u1      = v->u0 + g_w; \
      v->v1      = v->v0 + g_h; \
      v++; \
   } while (0)
#define FONT_LAYOUT_LINE_END() \
   do \
   { \
      if (v != ctr->vertex_cache.current \
            && ctr_font_prepare_texture(font, atlas)) \
         ctr_font_draw_line(ctr, font, v, color); \
   } while (0)
#include "../font_layout.h"
}

static void ctr_font_render_msg(
      void *userdata,
      void* data, const char* msg, size_t msg_len,
      const struct font_params *params)
{
   struct font_atlas *atlas;
   font_params_resolved_t rp;
   int drop_x, drop_y;
   unsigned color, r, g, b, alpha;
   enum text_alignment text_align;
   float x, y, scale, drop_mod, drop_alpha;
   ctr_font_t *font           = (ctr_font_t*)data;
   ctr_video_t *ctr           = (ctr_video_t*)userdata;
   unsigned width             = ctr->draw_bottom ?
      CTR_BOTTOM_FRAMEBUFFER_WIDTH : CTR_TOP_FRAMEBUFFER_WIDTH;
   unsigned height            = ctr->draw_bottom ?
      CTR_BOTTOM_FRAMEBUFFER_HEIGHT : CTR_TOP_FRAMEBUFFER_HEIGHT;

   if (!font || !msg || !*msg)
      return;

   /* Apply pending growth before layout, then upload after glyph lookup. */
   atlas = font->font_driver->get_atlas(font->font_data);

   font_driver_resolve_params(params, &rp);
   x          = rp.x;
   y          = rp.y;
   scale      = rp.scale;
   text_align = rp.text_align;
   drop_x     = rp.drop_x;
   drop_y     = rp.drop_y;
   drop_mod   = rp.drop_mod;
   drop_alpha = rp.drop_alpha;
   r          = rp.rgba[0];
   g          = rp.rgba[1];
   b          = rp.rgba[2];
   alpha           = rp.rgba[3];
   color      = COLOR_ABGR(r, g, b, alpha);
   /* This driver's own shadow for the on-screen message */
   if (!params)
   {
      drop_x     = 1;
      drop_y     = -1;
      drop_mod   = 0.0f;
      drop_alpha = 0.75f;
   }


   if (drop_x || drop_y)
   {
      unsigned r_dark         = r * drop_mod;
      unsigned g_dark         = g * drop_mod;
      unsigned b_dark         = b * drop_mod;
      unsigned alpha_dark     = alpha * drop_alpha;
      unsigned color_dark     = COLOR_ABGR(r_dark, g_dark,
            b_dark, alpha_dark);
      ctr_font_render_message(ctr, atlas, font, msg, msg_len, scale, color_dark,
                              x + scale * drop_x / width, y +
                              scale * drop_y / height,
                              width, height, text_align);
   }

   ctr_font_render_message(ctr, atlas, font, msg, msg_len, scale,
                           color, x, y,
                           width, height, text_align);
}

static const struct font_glyph* ctr_font_get_glyph(
   void* data, uint32_t code)
{
   ctr_font_t* font = (ctr_font_t*)data;
   if (font && font->font_driver)
      return font->font_driver->get_glyph((void*)font->font_data, code);
   return NULL;
}

static bool ctr_font_get_line_metrics(void* data, struct font_line_metrics **metrics)
{
   ctr_font_t* font = (ctr_font_t*)data;
   if (font && font->font_driver && font->font_data)
   {
      font->font_driver->get_line_metrics(font->font_data, metrics);
      return true;
   }
   return false;
}

/*
 * VIDEO DRIVER
 */

static INLINE void ctr_check_3D_slider(ctr_video_t* ctr, ctr_video_mode_enum video_mode)
{
   float slider_val             = *(float*)0x1FF81080;

   if (slider_val == 0.0f)
   {
      ctr->video_mode = CTR_VIDEO_MODE_2D;
      ctr->enable_3d = false;
      return;
   }

   switch (video_mode)
   {
      case CTR_VIDEO_MODE_3D:
         {
            s16 offset = slider_val * 10.0f;

            ctr->video_mode = CTR_VIDEO_MODE_3D;

            ctr->frame_coords[1] = ctr->frame_coords[0];
            ctr->frame_coords[2] = ctr->frame_coords[0];

            ctr->frame_coords[1].x0 -= offset;
            ctr->frame_coords[1].x1 -= offset;
            ctr->frame_coords[2].x0 += offset;
            ctr->frame_coords[2].x1 += offset;

            GSPGPU_FlushDataCache(ctr->frame_coords, 3 * sizeof(ctr_vertex_t));

            ctr->enable_3d = true;
         }
         break;
      case CTR_VIDEO_MODE_2D_400X240:
      case CTR_VIDEO_MODE_2D_800X240:
         if (ctr->supports_wide_display)
         {
            ctr->video_mode = video_mode;
            ctr->enable_3d = false;
         }
         else
         {
            ctr->video_mode = CTR_VIDEO_MODE_2D;
            ctr->enable_3d = false;
         }
         break;
      case CTR_VIDEO_MODE_2D:
      default:
         ctr->video_mode = CTR_VIDEO_MODE_2D;
         ctr->enable_3d = false;
         break;
   }
}

static INLINE void ctr_set_screen_coords(ctr_video_t * ctr)
{
   if (ctr->rotation == 0)
   {
      ctr->frame_coords->x0 = VIDEO_POS_X(ctr->vp.pos);
      ctr->frame_coords->y0 = VIDEO_POS_Y(ctr->vp.pos);
      ctr->frame_coords->x1 = VIDEO_POS_X(ctr->vp.pos) + VIDEO_SCALE_W(ctr->vp.dims);
      ctr->frame_coords->y1 = VIDEO_POS_Y(ctr->vp.pos) + VIDEO_SCALE_H(ctr->vp.dims);
   }
   else if (ctr->rotation == 1) /* 90° */
   {
      ctr->frame_coords->x1 = VIDEO_POS_X(ctr->vp.pos);
      ctr->frame_coords->y1 = VIDEO_POS_Y(ctr->vp.pos);
      ctr->frame_coords->x0 = VIDEO_POS_X(ctr->vp.pos) + VIDEO_SCALE_W(ctr->vp.dims);
      ctr->frame_coords->y0 = VIDEO_POS_Y(ctr->vp.pos) + VIDEO_SCALE_H(ctr->vp.dims);
   }
   else if (ctr->rotation == 2) /* 180° */
   {
      ctr->frame_coords->x1 = VIDEO_POS_X(ctr->vp.pos);
      ctr->frame_coords->y1 = VIDEO_POS_Y(ctr->vp.pos);
      ctr->frame_coords->x0 = VIDEO_POS_X(ctr->vp.pos) + VIDEO_SCALE_W(ctr->vp.dims);
      ctr->frame_coords->y0 = VIDEO_POS_Y(ctr->vp.pos) + VIDEO_SCALE_H(ctr->vp.dims);
   }
   else /* 270° */
   {
      ctr->frame_coords->x0 = VIDEO_POS_X(ctr->vp.pos);
      ctr->frame_coords->y0 = VIDEO_POS_Y(ctr->vp.pos);
      ctr->frame_coords->x1 = VIDEO_POS_X(ctr->vp.pos) + VIDEO_SCALE_W(ctr->vp.dims);
      ctr->frame_coords->y1 = VIDEO_POS_Y(ctr->vp.pos) + VIDEO_SCALE_H(ctr->vp.dims);
   }
}

#ifdef HAVE_OVERLAY
static void ctr_free_overlay(ctr_video_t *ctr)
{
   unsigned int i;

   for (i = 0; i < ctr->overlays; i++)
   {
      linearFree(ctr->overlay[i].frame_coords);
      if (!ctr->overlay_borrowed)
         linearFree(ctr->overlay[i].texture.data);
   }

   free(ctr->overlay);
   ctr->overlay          = NULL;
   ctr->overlays         = 0;
   ctr->overlay_borrowed = false;
}
#endif

static void ctr_update_viewport(ctr_video_t* ctr)
{
   video_driver_update_viewport(&ctr->vp, ctr->views.active,
         ctr->keep_aspect, true);

   ctr_set_screen_coords(ctr);

   ctr->should_resize = false;
}

/* The png at @name under @dir, decoded here and uploaded through the
 * driver's own load. False when there is no such file. */
static bool ctr_load_png_texture(ctr_video_t *ctr, const char *name,
      const char *dir, uintptr_t *tex)
{
   char path[PATH_MAX_LENGTH];
   struct texture_image ti;

   if (!name || !*name)
      return false;
   fill_pathname_join_special(path, dir, name, sizeof(path));
   memset(&ti, 0, sizeof(ti));
   ti.supports_rgba = gfx_surface_wants_rgba();
   if (!image_texture_load(&ti, path))
      return false;
   *tex = ctr_load_texture(ctr, &ti, false, TEXTURE_FILTER_MIPMAP_LINEAR);
   image_texture_free(&ti);
   return *tex != 0;
}

static const char *ctr_texture_path(unsigned id)
{
   switch (id)
   {
      case CTR_TEXTURE_BOTTOM_MENU:
         return "bottom_menu.png";
      case CTR_TEXTURE_STATE_THUMBNAIL:
         {
            size_t _len;
            static char texture_path[PATH_MAX_LENGTH];
            char state_path[PATH_MAX_LENGTH];

            if (!runloop_get_current_savestate_path(state_path,
                     sizeof(state_path)))
               return NULL;

            _len = strlcpy(texture_path,
                  state_path, sizeof(texture_path));
            strlcpy_lit(texture_path       + _len,
                  ".png",
                  sizeof(texture_path) - _len);
            return path_basename_nocompression(texture_path);
         }
      default:
         break;
   }

   return NULL;
}

static void ctr_update_state_date(void *data)
{
   ctr_video_t *ctr = (ctr_video_t*)data;
   time_t now       = time(NULL);
   struct tm *t     = localtime(&now);
   snprintf(ctr->state_date, sizeof(ctr->state_date), "%02u/%02u/%u",
      ((unsigned)t->tm_mon + 1) % 100,
      (unsigned)t->tm_mday % 100,
      ((unsigned)t->tm_year + 1900) % 10000);
}

static bool ctr_update_state_date_from_file(void *data)
{
   char state_path[PATH_MAX_LENGTH];
   u64 mtime;
   time_t ft;
   struct tm *t     = NULL;
   ctr_video_t *ctr = (ctr_video_t*)data;

   if (!runloop_get_current_savestate_path(
            state_path, sizeof(state_path)))
      return false;

#ifdef USE_CTRULIB_2
   if (archive_getmtime(state_path + 5, &mtime) != 0)
	   goto error;
#else
   if (sdmc_getmtime(   state_path + 5, &mtime) != 0)
	   goto error;
#endif

   ctr->state_data_exist = true;

   ft    = mtime;
   t     = localtime(&ft);
   snprintf(ctr->state_date, sizeof(ctr->state_date), "%02u/%02u/%u",
      ((unsigned)t->tm_mon + 1) % 100,
      (unsigned)t->tm_mday % 100,
      ((unsigned)t->tm_year + 1900) % 10000);
   return true;

error:
  ctr->state_data_exist = false;
  strlcpy_lit(ctr->state_date, "00/00/0000", sizeof(ctr->state_date));
  return false;
}

static void ctr_state_thumbnail_geom(void *data)
{
   float scale;
   int x_offset, y_offset;
   ctr_scale_vector_t *vec           = NULL;
   ctr_texture_t *texture            = NULL;
   ctr_video_t *ctr                  = (ctr_video_t *)data;
   struct ctr_bottom_texture_data *o = NULL;
   const int target_width            = 120;
   const int target_height           = 90;

   if (ctr)
      o = &ctr->bottom_textures[CTR_TEXTURE_STATE_THUMBNAIL];

   if (!o)
      return;

   if (!(texture = (ctr_texture_t *) o->texture))
      return;

   scale = (float)target_width / texture->active_width;
   if (target_width > texture->active_width * scale)
      scale = (float)(target_width + 1) / texture->active_width;

   o->frame_coords->u0 = 0;
   o->frame_coords->v0 = 0;
   o->frame_coords->u1 = texture->active_width;
   o->frame_coords->v1 = texture->active_height;

   x_offset            = 184;
   y_offset            = 46 +
      (target_height - texture->active_height * scale) / 2;

   o->frame_coords->x0 = x_offset;
   o->frame_coords->y0 = y_offset;
   o->frame_coords->x1 =   o->frame_coords->x0
                         + texture->active_width * scale;
   o->frame_coords->y1 =   o->frame_coords->y0
                         + texture->active_height * scale;
   vec                 = &o->scale_vector;

   CTR_SET_SCALE_VECTOR(
         vec,
         CTR_BOTTOM_FRAMEBUFFER_WIDTH,
         CTR_BOTTOM_FRAMEBUFFER_HEIGHT,
         texture->width,
         texture->height);
}

/* The state thumbnail's capture: the frame's texture, copied by the
 * transfer engine queued behind the frame's own upload so it holds
 * this frame. The bottom screen's draw and the next frame's upload are
 * queued after it, and the next frame's wait on P3D sees it finished. */
static void ctr_state_thumbnail_copy(ctr_video_t *ctr)
{
   unsigned rows;
   ctr_texture_t *texture = (ctr_texture_t *)
      ctr->bottom_textures[CTR_TEXTURE_STATE_THUMBNAIL].texture;

   ctr->state_capture_pending = false;
   if (     !texture
         || !texture->data
         || ctr->render_state_from_png_file)
      return;

   rows = (texture->active_height + 7) & ~7U;
   if (rows > texture->height)
      rows = texture->height;
   if (!rows)
      return;

   /* No line the CPU holds may land on what the GPU writes */
   GSPGPU_InvalidateDataCache(texture->data,
         texture->width * rows * (ctr->rgb32 ? 4 : 2));
   ctrGuCopyImage(true,
         ctr->texture_swizzled, texture->width, rows,
         ctr->rgb32 ? CTRGU_RGBA8 : CTRGU_RGB565, true,
         texture->data, texture->width,
         ctr->rgb32 ? CTRGU_RGBA8 : CTRGU_RGB565, true);
}

static bool ctr_load_bottom_texture(void *data)
{
   unsigned i;
   const char *dir_assets = NULL;
   ctr_video_t *ctr       = (ctr_video_t *)data;
   settings_t *settings   = config_get_ptr();

   for (i = 0; i < CTR_TEXTURE_LAST; i++)
   {
      if (i == CTR_TEXTURE_STATE_THUMBNAIL)
         dir_assets = dir_get_ptr(RARCH_DIR_SAVESTATE);
      else
         dir_assets = settings->paths.directory_bottom_assets;

      if (!ctr->bottom_textures[i].frame_coords)
         ctr->bottom_textures[i].frame_coords =
            linearAlloc(sizeof(ctr_vertex_t));
      if (     ctr->bottom_textures[i].frame_coords
            && ctr_load_png_texture(ctr, ctr_texture_path(i), dir_assets,
            &ctr->bottom_textures[i].texture))
      {
         struct ctr_bottom_texture_data *o = &ctr->bottom_textures[i];

         if (i == CTR_TEXTURE_STATE_THUMBNAIL)
         {
            ctr_state_thumbnail_geom(ctr);
            ctr->render_state_from_png_file = true;
         }
         else
         {
            ctr_scale_vector_t *vec = NULL;
            ctr_texture_t *texture  = (ctr_texture_t *)o->texture;

            o->frame_coords->u0 = 0;
            o->frame_coords->v0 = 0;
            o->frame_coords->u1 = texture->width;
            o->frame_coords->v1 = texture->height;

            o->frame_coords->x0 = 0;
            o->frame_coords->y0 = 0;
            o->frame_coords->x1 = o->frame_coords->x0 + texture->width;
            o->frame_coords->y1 = o->frame_coords->y0 + texture->height;

            vec                 = &o->scale_vector;

            CTR_SET_SCALE_VECTOR(vec,
                  CTR_BOTTOM_FRAMEBUFFER_WIDTH,
                  CTR_BOTTOM_FRAMEBUFFER_HEIGHT,
                  texture->width,
                  texture->height);
         }
      }
      else if (i == CTR_TEXTURE_BOTTOM_MENU)
         return false;
   }

   return true;
}

static void save_state_to_file(void *data)
{
   char state_path[PATH_MAX_LENGTH];
   runloop_get_current_savestate_path(state_path, sizeof(state_path));

   command_event(CMD_EVENT_RAM_STATE_TO_FILE, state_path);
}

static void ctr_bottom_menu_control(void* data,
      bool lcd_bottom, uint32_t flags)
{
   touchPosition state_tmp_touch;
   uint32_t state_tmp   = 0;
   ctr_video_t *ctr     = (ctr_video_t*)data;
   settings_t *settings = config_get_ptr();
   int config_slot      = settings->ints.state_slot;

   if (!ctr->init_bottom_menu)
   {
      if (ctr_load_bottom_texture(ctr))
      {
         ctr_update_state_date_from_file(ctr);
         ctr->bottom_menu = CTR_BOTTOM_MENU_DEFAULT;
      }

      ctr->init_bottom_menu = true;
   }

   input_driver_set_platform_menu_button(false);

   if (!(flags & RUNLOOP_FLAG_CORE_RUNNING))
   {
      if (!ctr->bottom_is_idle)
      {
         ctr->bottom_is_idle = true;
         ctr_set_bottom_screen_enable(false, ctr->bottom_is_idle);
      }
      return;
   }

   state_tmp = hidKeysDown();
   hidTouchRead(&state_tmp_touch);
   if (!state_tmp)
   {
      if (     !ctr->bottom_check_idle
            && !ctr->bottom_is_idle)
      {
         ctr->idle_timestamp    = svcGetSystemTick();
         ctr->bottom_check_idle = true;
      }
   }
   if (state_tmp & KEY_TOUCH)
   {
#ifdef CONSOLE_LOG
      input_driver_set_platform_menu_button(true);
      return;
#endif

      if (!lcd_bottom)
      {
         input_driver_set_platform_menu_button(true);
         return;
      }

      if (ctr->bottom_is_idle)
      {
         ctr->bottom_is_idle    = false;
         ctr_set_bottom_screen_enable(true,true);
      }
      else if (ctr->bottom_check_idle)
      {
         ctr->bottom_check_idle = false;
      }

      if (ctr->bottom_menu == CTR_BOTTOM_MENU_NOT_AVAILABLE)
      {
         input_driver_set_platform_menu_button(true);
         ctr->refresh_bottom_menu = true;
         return;
      }

      switch (ctr->bottom_menu)
      {
         case CTR_BOTTOM_MENU_NOT_AVAILABLE:
            return;
         case CTR_BOTTOM_MENU_DEFAULT:
            input_driver_set_platform_menu_button(true);
            break;
         case CTR_BOTTOM_MENU_SELECT:
            if (     (state_tmp_touch.px > 8)
                  && (state_tmp_touch.px < 164)
                  && (state_tmp_touch.py > 9)
                  && (state_tmp_touch.py < 86))
            {
               input_driver_set_platform_menu_button(true);
            }
            else if ((state_tmp_touch.px > 8)
                  && (state_tmp_touch.px < 164)
                  && (state_tmp_touch.py > 99)
                  && (state_tmp_touch.py < 230))
            {

               struct ctr_bottom_texture_data *o =
                  &ctr->bottom_textures[CTR_TEXTURE_STATE_THUMBNAIL];
               ctr_texture_t            *texture =
                  (ctr_texture_t *) o->texture;

               /* The frame's texture is copied by the GPU, in
                * ctr_frame behind the frame's own transfer; a buffer
                * of the same size from the last capture is kept */
               if (!texture)
                  o->texture = (uintptr_t)(texture = (ctr_texture_t *)
                     calloc(1, sizeof(ctr_texture_t)));
               if (!o->frame_coords)
                  o->frame_coords = linearAlloc(sizeof(ctr_vertex_t));
               if (texture && (   !texture->data
                     || ctr->render_state_from_png_file
                     || texture->width  != ctr->texture_width
                     || texture->height != ctr->texture_height))
               {
                  linearFree(texture->data);
                  texture->data = linearAlloc(
                        ctr->texture_width * ctr->texture_height *
                        (ctr->rgb32? 4:2));
               }

               if (texture && texture->data && o->frame_coords)
               {
                  texture->width         = ctr->texture_width;
                  texture->height        = ctr->texture_height;
                  texture->active_width  = ctr->frame_coords->u1;
                  texture->active_height = ctr->frame_coords->v1;
                  ctr_state_thumbnail_geom(ctr);
                  ctr->state_capture_pending = true;
               }
               else if (texture)
               {
                  ctr_unload_texture(ctr, false, o->texture);
                  o->texture = 0;
               }

               ctr->state_data_exist           = true;
               ctr->render_state_from_png_file = false;

               ctr_update_state_date(ctr);

               command_event(CMD_EVENT_SAVE_STATE_TO_RAM, NULL);

               if (settings->bools.savestate_thumbnail_enable)
               {
                  char screenshot_full_path[PATH_MAX_LENGTH];
                  fill_pathname_join_special(screenshot_full_path,
                     dir_get_ptr(RARCH_DIR_SAVESTATE),
                     ctr_texture_path(CTR_TEXTURE_STATE_THUMBNAIL),
                     sizeof(screenshot_full_path));

                  take_screenshot(NULL,
                        screenshot_full_path,
                        true,
                        video_driver_cached_frame_is_hw_render(),
                        true,
                        true);
               }

               input_driver_set_platform_menu_button(true);
            }
            else if (
                     (state_tmp_touch.px > 176)
                  && (state_tmp_touch.px < 311)
                  && (state_tmp_touch.py > 9)
                  && (state_tmp_touch.py < 230)
                  && ctr->state_data_exist)
            {
               if (!command_event(CMD_EVENT_LOAD_STATE_FROM_RAM, NULL))
                  command_event(CMD_EVENT_LOAD_STATE, NULL);
               input_driver_set_platform_menu_button(true);
            }
            break;
      }
      ctr->bottom_check_idle   = false;
      ctr->refresh_bottom_menu = true;
   }

   if (!(flags & RUNLOOP_FLAG_CORE_RUNNING))
      return;


   if (ctr->state_slot != config_slot)
   {
      ctr_texture_t            *texture = NULL;
      struct ctr_bottom_texture_data *o = NULL;

      save_state_to_file(ctr);

      ctr->state_slot        = config_slot;
      o                      =
         &ctr->bottom_textures[CTR_TEXTURE_STATE_THUMBNAIL];
      texture                = (ctr_texture_t *)o->texture;

      if (texture)
      {
         ctr_unload_texture(ctr, false, o->texture);
         o->texture = 0;
      }
      ctr->state_capture_pending = false;

      if (ctr_update_state_date_from_file(ctr))
      {
         if (!o->frame_coords)
            o->frame_coords = linearAlloc(sizeof(ctr_vertex_t));
         if (     o->frame_coords
               && ctr_load_png_texture(ctr,
                  ctr_texture_path(CTR_TEXTURE_STATE_THUMBNAIL),
                  dir_get_ptr(RARCH_DIR_SAVESTATE), &o->texture))
         {
            ctr_state_thumbnail_geom(ctr);
            ctr->render_state_from_png_file = true;
         }
      }

      ctr->refresh_bottom_menu = true;
   }

#ifdef HAVE_MENU
   if (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE)
      ctr->bottom_menu = CTR_BOTTOM_MENU_SELECT;
   else
#endif
      ctr->bottom_menu = CTR_BOTTOM_MENU_DEFAULT;

   if (ctr->prev_bottom_menu != ctr->bottom_menu)
   {
      ctr->prev_bottom_menu    = ctr->bottom_menu;
      ctr->refresh_bottom_menu = true;
   }
}

static void font_driver_render_msg_bottom(ctr_video_t *ctr,
      const char *msg, const void *_params)
{
   if (!msg)
      return;
   ctr->draw_bottom = true;
   font_driver_render_msg(ctr, msg, strlen(msg), _params, NULL);
   ctr->draw_bottom = false;
}

static void ctr_render_bottom_screen(void *data)
{
   struct font_params params  = { 0, };
   ctr_video_t *ctr           = (ctr_video_t*)data;

   settings_t *settings       = config_get_ptr();
   bool font_enable           = settings->bools.bottom_font_enable;
   int font_color_red         = settings->ints.bottom_font_color_red;
   int font_color_green       = settings->ints.bottom_font_color_green;
   int font_color_blue        = settings->ints.bottom_font_color_blue;
   int font_color_opacity     = settings->ints.bottom_font_color_opacity;
   float font_scale           = settings->floats.bottom_font_scale;

   if (!ctr || !ctr->refresh_bottom_menu)
      return;

   params.text_align = TEXT_ALIGN_CENTER;
   params.color      = COLOR_ABGR(font_color_opacity,
                                  font_color_blue,
                                  font_color_green,
                                  font_color_red);

   switch (ctr->bottom_menu)
   {
      case CTR_BOTTOM_MENU_NOT_AVAILABLE:
         {
            size_t _len;
            char str_path[PATH_MAX_LENGTH];
            const char *dir_assets = settings->paths.directory_bottom_assets;

            params.color = COLOR_ABGR(255, 255, 255, 255);
            params.scale = 1.6f;
            params.x     = 0.5f;
            params.y     = 0.5f;

            font_driver_render_msg_bottom(ctr,
                  msg_hash_to_str(MSG_3DS_BOTTOM_MENU_ASSET_NOT_FOUND),
                  &params);

            _len = strlcpy(str_path, dir_assets, sizeof(str_path));
            strlcpy_lit(str_path       + _len,
                  "\n/bottom_menu.png",
                  sizeof(str_path) - _len);

            params.scale = 1.10f;
            params.y    -= 0.10f;
            font_driver_render_msg_bottom(ctr, str_path,
               &params);
            }
         break;
      case CTR_BOTTOM_MENU_DEFAULT:
         params.color = COLOR_ABGR(255, 255, 255, 255);
         params.scale = 1.6f;
         params.x     = 0.5f;
         params.y     = 0.5f;

         font_driver_render_msg_bottom(ctr,
               msg_hash_to_str(MSG_3DS_BOTTOM_MENU_DEFAULT),
               &params);
         break;
      case CTR_BOTTOM_MENU_SELECT:
         {
            struct ctr_bottom_texture_data *o = NULL;
            ctr_texture_t *texture            = NULL;

            params.scale = font_scale;

            /* draw state thumbnail */
            if (ctr->state_data_exist)
            {
               o       = (struct ctr_bottom_texture_data*)
                  &ctr->bottom_textures[CTR_TEXTURE_STATE_THUMBNAIL];
               texture = (ctr_texture_t *) o->texture;

               if (texture)
               {
                  GPU_TEXCOLOR colorType = GPU_RGBA8;
                  if (!ctr->render_state_from_png_file && !ctr->rgb32)
                     colorType = GPU_RGB565;

                  ctrGuSetTexture(GPU_TEXUNIT0,
                        VIRT_TO_PHYS(texture->data),
                        texture->width,
                        texture->height,
                          GPU_TEXTURE_MAG_FILTER(GPU_LINEAR)
                        | GPU_TEXTURE_MIN_FILTER(GPU_LINEAR)
                        | GPU_TEXTURE_WRAP_S(GPU_CLAMP_TO_EDGE)
                        | GPU_TEXTURE_WRAP_T(GPU_CLAMP_TO_EDGE),
                        colorType);

                  GPUCMD_AddWrite(GPUREG_GSH_BOOLUNIFORM, 0);
                  ctrGuSetVertexShaderFloatUniform(0,
                        (float*)&o->scale_vector, 1);
                  ctrGuSetAttributeBuffersAddress(
                        VIRT_TO_PHYS(o->frame_coords));

                  GPU_SetViewport(NULL,
                        VIRT_TO_PHYS(ctr->drawbuffers.bottom),
                        0,
                        0,
                        CTR_BOTTOM_FRAMEBUFFER_HEIGHT,
                        CTR_BOTTOM_FRAMEBUFFER_WIDTH);
                  GPU_DrawArray(GPU_GEOMETRY_PRIM, 0, 1);
               }
               else
               {
                  params.x = 0.766f;
                  params.y = 0.64f;
                  font_driver_render_msg_bottom(ctr,
                     msg_hash_to_str(
                        MSG_3DS_BOTTOM_MENU_NO_STATE_THUMBNAIL),
                     &params);
               }
            }
            else
            {
               params.x = 0.766f;
               params.y = 0.64f;
               font_driver_render_msg_bottom(ctr,
                  msg_hash_to_str(
                     MSG_3DS_BOTTOM_MENU_NO_STATE_DATA),
                  &params);
            }

            /* draw bottom menu */
            o                      =
               &ctr->bottom_textures[CTR_TEXTURE_BOTTOM_MENU];
            texture                = (ctr_texture_t *)o->texture;

            ctrGuSetTexture(GPU_TEXUNIT0,
                  VIRT_TO_PHYS(texture->data),
                  texture->width,
                  texture->height,
                    GPU_TEXTURE_MAG_FILTER(GPU_LINEAR)
                  | GPU_TEXTURE_MIN_FILTER(GPU_LINEAR)
                  | GPU_TEXTURE_WRAP_S(GPU_CLAMP_TO_EDGE)
                  | GPU_TEXTURE_WRAP_T(GPU_CLAMP_TO_EDGE),
                  GPU_RGBA8);

            GPUCMD_AddWrite(GPUREG_GSH_BOOLUNIFORM, 0);
            ctrGuSetVertexShaderFloatUniform(0,
                  (float*)&o->scale_vector, 1);
            ctrGuSetAttributeBuffersAddress(
                  VIRT_TO_PHYS(o->frame_coords));

            GPU_SetViewport(NULL,
                  VIRT_TO_PHYS(ctr->drawbuffers.bottom),
                  0,
                  0,
                  CTR_BOTTOM_FRAMEBUFFER_HEIGHT,
                  CTR_BOTTOM_FRAMEBUFFER_WIDTH);
            GPU_DrawArray(GPU_GEOMETRY_PRIM, 0, 1);

            if (font_enable)
            {
               /* draw resume game */
               params.x = 0.322f;
               params.y = 0.78f;

               font_driver_render_msg_bottom(ctr,
                  msg_hash_to_str(MSG_3DS_BOTTOM_MENU_RESUME),
                  &params);

               /* draw create restore point */
               params.x = 0.322f;
               params.y = 0.33f;

               font_driver_render_msg_bottom(ctr,
                  msg_hash_to_str(MSG_3DS_BOTTOM_MENU_SAVE_STATE),
                  &params);

               if (ctr->state_data_exist)
               {
                  /* draw load restore point */
                  params.x = 0.766f;
                  params.y = 0.24f;

                  font_driver_render_msg_bottom(ctr,
                     msg_hash_to_str(MSG_3DS_BOTTOM_MENU_LOAD_STATE),
                     &params);
               }
            }
            if (ctr->state_data_exist)
            {
               /* draw date */
               params.x = 0.766f;
               params.y = 0.87f;
               font_driver_render_msg_bottom(ctr,
                  ctr->state_date,
                  &params);
            }
         }
         break;
   }
}

static void ctr_set_bottom_screen_idle(ctr_video_t * ctr)
{
   u64 elapsed_tick;
   if (ctr->bottom_menu == CTR_BOTTOM_MENU_SELECT)
      return;

   elapsed_tick = svcGetSystemTick() - ctr->idle_timestamp;

   if ( elapsed_tick > 2000000000 )
   {
      ctr->bottom_is_idle    = true;
      ctr->bottom_check_idle = false;
      ctr_set_bottom_screen_enable(false,true);
      return;
   }
}

static void ctr_set_bottom_screen_enable(bool enabled, bool idle)
{
#ifndef CONSOLE_LOG
   Handle lcd_handle;
   u8 not_2DS;

   CFGU_GetModelNintendo2DS(&not_2DS);
   if (not_2DS && srvGetServiceHandle(&lcd_handle, "gsp::Lcd") >= 0)
   {
      u32 *cmdbuf = getThreadCommandBuffer();
      cmdbuf[0]   = enabled? 0x00110040:  0x00120040;
      cmdbuf[1]   = 2;
      svcSendSyncRequest(lcd_handle);
      svcCloseHandle(lcd_handle);
   }
#endif
   if (!idle)
      ctr_bottom_screen_enabled = enabled;
}

static void ctr_lcd_aptHook(APT_HookType hook, void* param)
{
   ctr_video_t *ctr  = (ctr_video_t*)param;

   if (!ctr)
      return;

   if (hook == APTHOOK_ONRESTORE)
   {
      GPUCMD_SetBufferOffset(0);
      shaderProgramUse(&ctr->shader);

      GPU_SetViewport(NULL,
                      VIRT_TO_PHYS(ctr->drawbuffers.top.left),
                      0,
                      0,
                      CTR_TOP_FRAMEBUFFER_HEIGHT,
                      CTR_TOP_FRAMEBUFFER_WIDTH);

      GPU_DepthMap(-1.0f, 0.0f);
      GPU_SetFaceCulling(GPU_CULL_NONE);
      GPU_SetStencilTest(false, GPU_ALWAYS, 0x00, 0xFF, 0x00);
      GPU_SetStencilOp(GPU_STENCIL_KEEP,
            GPU_STENCIL_KEEP,
            GPU_STENCIL_KEEP);
      GPU_SetBlendingColor(0, 0, 0, 0);
      GPU_SetDepthTestAndWriteMask(false, GPU_ALWAYS, GPU_WRITE_COLOR);
      GPUCMD_AddMaskedWrite(GPUREG_EARLYDEPTH_TEST1, 0x1, 0);
      GPUCMD_AddWrite(GPUREG_EARLYDEPTH_TEST2, 0);
      GPU_SetAlphaBlending(
            GPU_BLEND_ADD,
            GPU_BLEND_ADD,
            GPU_SRC_ALPHA,
            GPU_ONE_MINUS_SRC_ALPHA,
            GPU_SRC_ALPHA,
            GPU_ONE_MINUS_SRC_ALPHA);
      GPU_SetAlphaTest(false, GPU_ALWAYS, 0x00);
      GPU_SetTextureEnable(GPU_TEXUNIT0);
      GPU_SetTexEnv(0, GPU_TEXTURE0, GPU_TEXTURE0, 0, 0, GPU_REPLACE, GPU_REPLACE, 0);
      GPU_SetTexEnv(1, GPU_PREVIOUS, GPU_PREVIOUS, 0, 0, 0, 0, 0);
      GPU_SetTexEnv(2, GPU_PREVIOUS, GPU_PREVIOUS, 0, 0, 0, 0, 0);
      GPU_SetTexEnv(3, GPU_PREVIOUS, GPU_PREVIOUS, 0, 0, 0, 0, 0);
      GPU_SetTexEnv(4, GPU_PREVIOUS, GPU_PREVIOUS, 0, 0, 0, 0, 0);
      GPU_SetTexEnv(5, GPU_PREVIOUS, GPU_PREVIOUS, 0, 0, 0, 0, 0);
      ctrGuSetAttributeBuffers(2,
            VIRT_TO_PHYS(ctr->menu.frame_coords),
              CTRGU_ATTRIBFMT(GPU_SHORT, 4) << 0
            | CTRGU_ATTRIBFMT(GPU_SHORT, 4) << 4,
            sizeof(ctr_vertex_t));
      GPU_Finalize();
      ctrGuFlushAndRun(true);
      gspWaitForEvent(GSPGPU_EVENT_P3D, false);
      ctr->p3d_event_pending = false;
   }

   switch (hook)
   {
      case APTHOOK_ONSUSPEND:
         if (ctr->video_mode == CTR_VIDEO_MODE_2D_400X240)
         {
            memcpy(gfxTopRightFramebuffers[ctr->current_buffer_top],
               gfxTopLeftFramebuffers[ctr->current_buffer_top],
               400 * 240 * 3);
            GSPGPU_FlushDataCache(
                  gfxTopRightFramebuffers[
                  ctr->current_buffer_top], 400 * 240 * 3);
         }
         ctr_set_bottom_screen_enable(true, ctr->bottom_is_idle);
         save_state_to_file(ctr);
         break;
      case APTHOOK_ONRESTORE:
      case APTHOOK_ONWAKEUP:
         ctr_set_bottom_screen_enable(false, ctr->bottom_is_idle);
         save_state_to_file(ctr);
         break;
      default:
         break;
   }

#ifdef HAVE_MENU
   if (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE)
      return;
#endif

   switch (hook)
   {
      case APTHOOK_ONSUSPEND:
      case APTHOOK_ONSLEEP:
         command_event(CMD_EVENT_AUDIO_STOP, NULL);
         break;
      case APTHOOK_ONRESTORE:
      case APTHOOK_ONWAKEUP:
         command_event(CMD_EVENT_AUDIO_START, NULL);
         break;
      case APTHOOK_ONEXIT:
      case APTHOOK_COUNT:
         break;
   }
}

static void ctr_vsync_hook(ctr_video_t* ctr)
{
   ctr->vsync_event_pending = false;
}

#ifndef HAVE_THREADS
static bool ctr_tasks_finder(retro_task_t *task,void *userdata)
{
   return task;
}

task_finder_data_t ctr_tasks_finder_data = {ctr_tasks_finder, NULL};
#endif


/*
 * VIEWS
 *
 * The top screen is RetroArch's own display, the bottom one the
 * Presentation placement can put screens and UI layers on: the top
 * screen's screens as the frontend laid them out, their left eye into
 * the left framebuffer and their right eye into the right one while the
 * 3D slider is up; the bottom screen's laid out in the window layout
 * slot they are published in. Each view is a quad sampling the frame's
 * texture.
 */

/* The screens' places in the display list the driver publishes */
#define CTR_DISPLAY_TOP    1
#define CTR_DISPLAY_BOTTOM 2

bool ctr_views_touch(int x, int y, int16_t *res_x, int16_t *res_y)
{
#ifdef HAVE_VIDEO_WINDOWS
   uint32_t pos;
   if (     !ctr_bottom_generation
         || !video_driver_translate_window_point(VIDEO_WINDOWS_PRESENTATION,
               ctr_bottom_generation, x, y, true, &pos))
      return false;
   *res_x = (int16_t)VIDEO_POS_X(pos);
   *res_y = (int16_t)VIDEO_POS_Y(pos);
   return true;
#else
   return false;
#endif
}

/* @q over @dst, sampling @v, turned as ctr_set_screen_coords turns the
 * frame */
static void ctr_views_quad(ctr_vertex_t *q, unsigned rotation,
      const video_views_rect_t *dst, const struct retro_video_view *v)
{
   s16 x0 = (s16)VIDEO_POS_X(dst->pos);
   s16 y0 = (s16)VIDEO_POS_Y(dst->pos);
   s16 x1 = (s16)(x0 + (int)VIDEO_SCALE_W(dst->dims));
   s16 y1 = (s16)(y0 + (int)VIDEO_SCALE_H(dst->dims));

   if (rotation == 1 || rotation == 2)
   {
      q->x0 = x1;
      q->y0 = y1;
      q->x1 = x0;
      q->y1 = y0;
   }
   else
   {
      q->x0 = x0;
      q->y0 = y0;
      q->x1 = x1;
      q->y1 = y1;
   }
   q->u0 = (s16)v->x;
   q->v0 = (s16)v->y;
   q->u1 = (s16)(v->x + v->width);
   q->v1 = (s16)(v->y + v->height);
}

/* @layout's placements of @map's views as quads: their left eye's into
 * target @left and, unless it is CTR_VIEWS_TARGETS, their right eye's
 * into @right */
static void ctr_views_quads(ctr_video_t *ctr, const video_views_map_t *map,
      const video_views_layout_t *layout, unsigned left, unsigned right)
{
   unsigned i, e;
   unsigned targets[2];
   static const unsigned eyes[2] = {
      RETRO_VIDEO_VIEW_EYE_LEFT, RETRO_VIDEO_VIEW_EYE_RIGHT };

   targets[0] = left;
   targets[1] = right;
   for (e = 0; e < 2 && targets[e] < CTR_VIEWS_TARGETS; e++)
   {
      ctr_vertex_t *q = ctr->views.coords
         + targets[e] * VIDEO_VIEWS_MAX_SHOWN;
      unsigned *n     = &ctr->views.count[targets[e]];
      for (i = 0; i < layout->num_placements
            && *n < VIDEO_VIEWS_MAX_SHOWN; i++)
      {
         const video_views_placement_t *p = &layout->placements[i];
         int k;
         if (p->view >= map->num_views)
            continue;
         k = video_views_find(map, map->views[p->view].screen, eyes[e]);
         if (k < 0)
            continue;
         if (p->flags & VIDEO_VIEWS_PLACEMENT_BLANK)
         {
            if (!(p->flags & VIDEO_VIEWS_PLACEMENT_INSET))
               continue;
            ctr->views.blank[targets[e]] |= 1u << *n;
         }
         ctr_views_quad(&q[(*n)++], (ctr->rotation + layout->turn) & 3u,
               &p->dst, &map->views[k]);
      }
   }
}

/* Whether this frame draws its views: the map fits the part of the
 * frame the texture holds, and there is memory for the quads. */
static bool ctr_views_setup(ctr_video_t *ctr, const video_views_map_t *map)
{
   bool views  = map->num_views
      && video_views_fit_frame(map, ctr->views.frame_dims);

   if (views && !ctr->views.coords)
   {
      ctr->views.coords = (ctr_vertex_t*)linearAlloc(CTR_VIEWS_TARGETS
            * VIDEO_VIEWS_MAX_SHOWN * sizeof(ctr_vertex_t));
      views             = ctr->views.coords != NULL;
      ctr->views.failed = !views;
   }
   if (views != ctr->views.active)
   {
      ctr->views.active  = views;
      /* The viewport is the whole top screen while views draw. */
      ctr->should_resize = true;
   }
   retro_atomic_store_release_int(&ctr->views.fallback,
         (map->num_views ? !views : ctr->views.failed) ? 1 : 0);
   if (views && !ctr->views.direct_seen)
   {
      ctr->views.direct_seen = true;
      RARCH_LOG("[CTR] Views drawn straight from the frame.\n");
   }
   return views;
}

#ifdef HAVE_VIDEO_WINDOWS
/* The screens for placement, the top one RetroArch's own, written in the
 * slot they are published from. The bottom one, unless it shows the
 * console log, is on while its backlight setting is. */
static void ctr_publish_displays(ctr_video_t *ctr, bool bottom_on)
{
   unsigned count               = 1;
   video_window_display_t *list = video_driver_lend_window_displays();

   memset(list, 0, 2 * sizeof(*list));
   list[0].ordinal    = CTR_DISPLAY_TOP;
   list[0].connection = VIDEO_WINDOW_CONNECTION_BUILT_IN;
   list[0].own        = true;
   list[0].valid      = true;
   list[0].on         = true;
   list[0].physical   = true;
   list[0].is_default = true;
   list[0].type       = VIDEO_WINDOW_TYPE_INTERNAL;
   list[0].dims       = VIDEO_SCALE_PACK(CTR_TOP_FRAMEBUFFER_WIDTH,
         CTR_TOP_FRAMEBUFFER_HEIGHT);
   strlcpy(list[0].name, "Top Screen", sizeof(list[0].name));
#ifndef CONSOLE_LOG
   list[1]            = list[0];
   list[1].ordinal    = CTR_DISPLAY_BOTTOM;
   list[1].own        = false;
   list[1].on         = bottom_on;
   list[1].is_default = false;
   list[1].dims       = VIDEO_SCALE_PACK(CTR_BOTTOM_FRAMEBUFFER_WIDTH,
         CTR_BOTTOM_FRAMEBUFFER_HEIGHT);
   strlcpy(list[1].name, "Bottom Screen", sizeof(list[1].name));
   count              = 2;
#endif
   ctr->displays_bottom = bottom_on;
   video_driver_publish_lent_window_displays(count, false);
}
#endif

/* The bottom screen this frame, as the route has it: whether it is the
 * Presentation, and its screens (views.bottom, with @views) and UI
 * layers. Wakes it when it takes it; the bottom menu is drawn again when
 * it gives it back. */
static void ctr_bottom_setup(ctr_video_t *ctr,
      const video_frame_info_t *video_info, bool views)
{
   bool live   = false;
   unsigned ui = 0;
#ifdef HAVE_VIDEO_WINDOWS
   const video_windows_frame_t *f = video_info->windows;
   if (f && f->display == CTR_DISPLAY_BOTTOM)
   {
      unsigned l;
      live = true;
      /* Always ready: drawn and shown this frame, whatever waits */
      for (l = 0; l < VIDEO_WINDOW_UI_LAYERS; l++)
         if (f->ui[l].window == VIDEO_WINDOWS_PRESENTATION)
            ui |= VIDEO_WINDOW_UI_BIT(l);
      views = views && f->window_screens[VIDEO_WINDOWS_PRESENTATION];
   }
   else
#endif
      views = false;
   ctr->views.bottom = views;
   ctr->bottom_ui    = ui;
#ifdef HAVE_OVERLAY
   ctr->overlay_bottom = (ui & VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_OVERLAY))
      && ctr->overlay_enabled && ctr->overlays;
#endif
   if (live != ctr->bottom_live)
   {
      ctr->bottom_live = live;
      if (live && ctr->bottom_is_idle)
      {
         ctr->bottom_is_idle = false;
         ctr_set_bottom_screen_enable(true, true);
      }
      ctr->bottom_check_idle   = false;
      ctr->refresh_bottom_menu = true;
   }
}

#ifdef HAVE_VIDEO_WINDOWS
/* Window 1's layout, laid out in the slot it is published in: the bottom
 * screen's screens, or none under its UI alone, so the frontend sees the
 * Presentation shown and the bottom screen's touches map through it.
 * Withdrawn once the route gives the bottom screen back. */
static void ctr_bottom_publish(ctr_video_t *ctr,
      const video_windows_frame_t *f,
      const video_views_layout_settings_t *settings)
{
   video_views_layout_t *layout;
   video_views_layout_settings_t flat;
   unsigned dims = VIDEO_SCALE_PACK(CTR_BOTTOM_FRAMEBUFFER_WIDTH,
         CTR_BOTTOM_FRAMEBUFFER_HEIGHT);

   if (!ctr->bottom_live || !ctr_bottom_generation)
   {
      ctr->bottom_layout = NULL;
      if (ctr->bottom_published)
      {
         ctr->bottom_published = false;
         video_driver_publish_window_layout(VIDEO_WINDOWS_PRESENTATION,
               0, 0, NULL, NULL, 0, 0);
      }
      return;
   }
   layout = video_driver_lend_window_layout(VIDEO_WINDOWS_PRESENTATION);
   if (ctr->views.bottom)
   {
      /* Flat, as the top screen's: this driver's own eyes */
      flat             = *settings;
      flat.stereo_mode = VIDEO_STEREO_MODE_2D;
      video_driver_window_layout_screens(f, &flat,
            f->window_screens[VIDEO_WINDOWS_PRESENTATION], dims, layout);
   }
   else
   {
      /* Its touches map off-screen */
      layout->num_placements = 0;
      layout->num_areas      = 0;
      layout->offscreen      = false;
      layout->turn           = 0;
      layout->has_stacks     = false;
      layout->canvas_dims    = dims;
      layout->ui_dims        = dims;
   }
   video_driver_publish_window_layout(VIDEO_WINDOWS_PRESENTATION,
         ctr_bottom_generation, f->display, layout, &f->core,
         f->core_dims, dims);
   ctr->bottom_published = true;
   ctr->bottom_layout    = layout;
}
#endif

/* Draws the frame's views from the bound frame texture, with the frame's
 * shader state set: the bottom screen's, then the top screen's eyes,
 * leaving the top screen's scale and viewport as the frame's draw
 * does. */
static void ctr_views_draw(ctr_video_t *ctr,
      const video_frame_info_t *video_info)
{
   unsigned i, t;
   const video_views_map_t *map = &video_info->views;
   bool stereo                  = ctr->video_mode == CTR_VIDEO_MODE_3D;

   for (t = 0; t < CTR_VIEWS_TARGETS; t++)
   {
      ctr->views.count[t] = 0;
      ctr->views.blank[t] = 0;
   }
   /* The frontend laid the top screen's out: without the screens placed
    * elsewhere, flat as this driver's own eyes ask */
   ctr_views_quads(ctr, map, &video_info->views_layout, CTR_VIEWS_TOP_LEFT,
         stereo ? CTR_VIEWS_TOP_RIGHT : CTR_VIEWS_TARGETS);
   if (ctr->views.bottom && ctr->bottom_layout)
      ctr_views_quads(ctr, map, ctr->bottom_layout, CTR_VIEWS_BOTTOM,
            CTR_VIEWS_TARGETS);
   GSPGPU_FlushDataCache(ctr->views.coords, CTR_VIEWS_TARGETS
         * VIDEO_VIEWS_MAX_SHOWN * sizeof(ctr_vertex_t));

   for (t = CTR_VIEWS_TARGETS; t-- > 0; )
   {
      ctr_vertex_t *q = ctr->views.coords + t * VIDEO_VIEWS_MAX_SHOWN;
      unsigned eff_rot;
      if (!ctr->views.count[t])
         continue;
      eff_rot = (t == CTR_VIEWS_BOTTOM)
         ? ((ctr->rotation + (ctr->bottom_layout
                  ? ctr->bottom_layout->turn : 0)) & 3u)
         : ((ctr->rotation + video_info->views_layout.turn) & 3u);
      GPUCMD_AddWrite(GPUREG_GSH_BOOLUNIFORM, eff_rot & 1u);
      if (t == CTR_VIEWS_BOTTOM)
      {
         ctr_scale_vector_t vec;
         CTR_SET_SCALE_VECTOR(&vec,
               CTR_BOTTOM_FRAMEBUFFER_WIDTH,
               CTR_BOTTOM_FRAMEBUFFER_HEIGHT,
               ctr->texture_width,
               ctr->texture_height);
         ctrGuSetVertexShaderFloatUniform(0, (float*)&vec, 1);
         GPU_SetViewport(NULL,
               VIRT_TO_PHYS(ctr->drawbuffers.bottom),
               0, 0, CTR_BOTTOM_FRAMEBUFFER_HEIGHT,
               CTR_BOTTOM_FRAMEBUFFER_WIDTH);
      }
      else
      {
         ctrGuSetVertexShaderFloatUniform(0,
               (float*)&ctr->scale_vector, 1);
         if (t == CTR_VIEWS_TOP_RIGHT)
            GPU_SetViewport(NULL,
                  VIRT_TO_PHYS(ctr->drawbuffers.top.right),
                  0, 0, CTR_TOP_FRAMEBUFFER_HEIGHT,
                  CTR_TOP_FRAMEBUFFER_WIDTH);
         else
            GPU_SetViewport(NULL,
                  VIRT_TO_PHYS(ctr->drawbuffers.top.left),
                  0, 0, CTR_TOP_FRAMEBUFFER_HEIGHT,
                  ctr->video_mode == CTR_VIDEO_MODE_2D_800X240
                  ? CTR_TOP_FRAMEBUFFER_WIDTH * 2
                  : CTR_TOP_FRAMEBUFFER_WIDTH);
      }
      for (i = 0; i < ctr->views.count[t]; i++)
      {
         bool blank = (ctr->views.blank[t] >> i) & 1;
         /* Black whatever the stages before it made */
         if (blank)
            GPU_SetTexEnv(3, GPU_CONSTANT, GPU_CONSTANT, 0, 0,
                  GPU_REPLACE, GPU_REPLACE, COLOR_ABGR(0, 0, 0, 255));
         ctrGuSetAttributeBuffersAddress(VIRT_TO_PHYS(&q[i]));
         GPU_DrawArray(GPU_GEOMETRY_PRIM, 0, 1);
         if (blank)
            GPU_SetTexEnv(3, GPU_PREVIOUS, GPU_PREVIOUS, 0, 0, 0, 0, 0);
      }
   }
   GPUCMD_AddWrite(GPUREG_GSH_BOOLUNIFORM, ctr->rotation & 1u);
}

static void* ctr_init(const video_info_t* video)
{
   float refresh_rate;
   ctr_scale_vector_t *vec         = NULL;
   ctr_scale_vector_t *menu_vec    = NULL;
   u8 device_model                 = 0xFF;
   settings_t *settings            = config_get_ptr();
   bool lcd_bottom                 = settings->bools.video_3ds_lcd_bottom;
   bool speedup_enable             = settings->bools.new3ds_speedup_enable;
   ctr_video_t* ctr                = (ctr_video_t*)linearAlloc(sizeof(ctr_video_t));

   if (!ctr)
      return NULL;

   memset(ctr, 0, sizeof(ctr_video_t));

   ctr->vp.pos                     = VIDEO_POS_PACK(0, 0);
   ctr->vp.dims                    = VIDEO_SCALE_PACK(CTR_TOP_FRAMEBUFFER_WIDTH,
         CTR_TOP_FRAMEBUFFER_HEIGHT);
   ctr->vp.full_dims               = VIDEO_SCALE_PACK(CTR_TOP_FRAMEBUFFER_WIDTH,
         CTR_TOP_FRAMEBUFFER_HEIGHT);
   video_driver_set_output_dims(ctr->vp.dims);

   ctr->drawbuffers.top.left       = vramAlloc(CTR_TOP_FRAMEBUFFER_WIDTH * CTR_TOP_FRAMEBUFFER_HEIGHT * 2 * sizeof(uint32_t));
   ctr->drawbuffers.top.right      = (void*)((uint32_t*)ctr->drawbuffers.top.left + CTR_TOP_FRAMEBUFFER_WIDTH * CTR_TOP_FRAMEBUFFER_HEIGHT);
   ctr->drawbuffers.bottom         = vramAlloc(CTR_BOTTOM_FRAMEBUFFER_WIDTH * CTR_BOTTOM_FRAMEBUFFER_HEIGHT * 2 * sizeof(uint32_t));

   ctr->display_list_size          = 0x4000;
   ctr->display_list               = linearAlloc(
         ctr->display_list_size * sizeof(uint32_t));
   GPU_Reset(NULL, ctr->display_list, ctr->display_list_size);

   ctr->vertex_cache.size          = 0x1000;
   ctr->vertex_cache.buffer        = linearAlloc(ctr->vertex_cache.size * sizeof(ctr_vertex_t));
   ctr->vertex_cache.current       = ctr->vertex_cache.buffer;

   ctr->bottom_textures            = (struct ctr_bottom_texture_data *)calloc(CTR_TEXTURE_LAST,
      sizeof(*ctr->bottom_textures));

   ctr->init_bottom_menu           = false;
   ctr->state_data_exist           = false;
   ctr->draw_bottom         = false;
   ctr->refresh_bottom_menu        = true;
   ctr->render_state_from_png_file = false;
   ctr->bottom_menu                = CTR_BOTTOM_MENU_NOT_AVAILABLE;
   ctr->prev_bottom_menu           = CTR_BOTTOM_MENU_NOT_AVAILABLE;
   ctr->bottom_check_idle          = false;
   ctr->bottom_is_idle             = false;
   ctr->idle_timestamp             = 0;
   ctr->state_slot                 = settings->ints.state_slot;

   strlcpy_lit(ctr->state_date, "00/00/0000", sizeof(ctr->state_date));

   ctr->rgb32                      = video->rgb32;
   ctr->texture_width              = video->input_scale * RARCH_SCALE_BASE;
   ctr->texture_height             = video->input_scale * RARCH_SCALE_BASE;
   ctr->texture_linear             =
         linearMemAlign(ctr->texture_width * ctr->texture_height * (ctr->rgb32? 4:2), 128);
   ctr->texture_swizzled           =
         linearMemAlign(ctr->texture_width * ctr->texture_height * (ctr->rgb32? 4:2), 128);

   ctr->frame_coords               = linearAlloc(3 * sizeof(ctr_vertex_t));
   ctr->frame_coords->x0           = 0;
   ctr->frame_coords->y0           = 0;
   ctr->frame_coords->x1           = CTR_TOP_FRAMEBUFFER_WIDTH;
   ctr->frame_coords->y1           = CTR_TOP_FRAMEBUFFER_HEIGHT;
   ctr->frame_coords->u0           = 0;
   ctr->frame_coords->v0           = 0;
   ctr->frame_coords->u1           = CTR_TOP_FRAMEBUFFER_WIDTH;
   ctr->frame_coords->v1           = CTR_TOP_FRAMEBUFFER_HEIGHT;
   GSPGPU_FlushDataCache(ctr->frame_coords, sizeof(ctr_vertex_t));

   ctr->menu.texture_width         = 512;
   ctr->menu.texture_height        = 512;
   ctr->menu.texture_linear        =
         linearMemAlign(ctr->menu.texture_width * ctr->menu.texture_height * sizeof(uint16_t), 128);
   ctr->menu.texture_swizzled      =
         linearMemAlign(ctr->menu.texture_width * ctr->menu.texture_height * sizeof(uint16_t), 128);

   /* [0] on the top screen, [1] on the bottom one */
   ctr->menu.frame_coords          = linearAlloc(2 * sizeof(ctr_vertex_t));

   {
      static const uint32_t white = 0xffffffffu;
      struct texture_image image;
      memset(&image, 0, sizeof(image));
      image.pixels       = (uint32_t*)&white;
      image.width        = 1;
      image.height       = 1;
      ctr->white_texture = (struct ctr_texture*)ctr_load_texture(ctr,
            &image, false, TEXTURE_FILTER_NEAREST);
   }

   ctr_menu_coords(ctr, VIDEO_SCALE_PACK(CTR_BOTTOM_FRAMEBUFFER_WIDTH,
            CTR_BOTTOM_FRAMEBUFFER_HEIGHT));
   vec                             = &ctr->scale_vector;
   menu_vec                        = &ctr->menu.scale_vector;

   CTR_SET_SCALE_VECTOR(vec,
                        CTR_TOP_FRAMEBUFFER_WIDTH,
                        CTR_TOP_FRAMEBUFFER_HEIGHT,
                        ctr->texture_width,
                        ctr->texture_height);
   CTR_SET_SCALE_VECTOR(menu_vec,
                        CTR_TOP_FRAMEBUFFER_WIDTH,
                        CTR_TOP_FRAMEBUFFER_HEIGHT,
                        ctr->menu.texture_width,
                        ctr->menu.texture_height);
   CTR_SET_SCALE_VECTOR(&ctr->menu.scale_vector_bottom,
                        CTR_BOTTOM_FRAMEBUFFER_WIDTH,
                        CTR_BOTTOM_FRAMEBUFFER_HEIGHT,
                        ctr->menu.texture_width,
                        ctr->menu.texture_height);

   memset(ctr->texture_linear, 0x00, ctr->texture_width * ctr->texture_height * (ctr->rgb32? 4:2));
#if 0
   memset(ctr->menu.texture_swizzled , 0x00, ctr->menu.texture_width * ctr->menu.texture_height * 2);
#endif

   ctr->dvlb = DVLB_ParseFile((u32*)ctr_sprite_shbin, ctr_sprite_shbin_size);
   ctrGuSetVshGsh(&ctr->shader, ctr->dvlb, 2, 2);
   shaderProgramUse(&ctr->shader);

   GPU_SetViewport(NULL,
                   VIRT_TO_PHYS(ctr->drawbuffers.top.left),
                   0, 0, CTR_TOP_FRAMEBUFFER_HEIGHT, CTR_TOP_FRAMEBUFFER_WIDTH);

   GPU_DepthMap(-1.0f, 0.0f);
   GPU_SetFaceCulling(GPU_CULL_NONE);
   GPU_SetStencilTest(false, GPU_ALWAYS, 0x00, 0xFF, 0x00);
   GPU_SetStencilOp(GPU_STENCIL_KEEP, GPU_STENCIL_KEEP, GPU_STENCIL_KEEP);
   GPU_SetBlendingColor(0, 0, 0, 0);
#if 0
   GPU_SetDepthTestAndWriteMask(true, GPU_GREATER, GPU_WRITE_ALL);
#endif
   GPU_SetDepthTestAndWriteMask(false, GPU_ALWAYS, GPU_WRITE_COLOR);
#if 0
   GPU_SetDepthTestAndWriteMask(true, GPU_ALWAYS, GPU_WRITE_ALL);
#endif

   GPUCMD_AddMaskedWrite(GPUREG_EARLYDEPTH_TEST1, 0x1, 0);
   GPUCMD_AddWrite(GPUREG_EARLYDEPTH_TEST2, 0);

   GPU_SetAlphaBlending(GPU_BLEND_ADD, GPU_BLEND_ADD,
                        GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA,
                        GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
   GPU_SetAlphaTest(false, GPU_ALWAYS, 0x00);

   GPU_SetTextureEnable(GPU_TEXUNIT0);

   GPU_SetTexEnv(0, GPU_TEXTURE0, GPU_TEXTURE0, 0, 0, GPU_REPLACE, GPU_REPLACE, 0);
   GPU_SetTexEnv(1, GPU_PREVIOUS, GPU_PREVIOUS, 0, 0, 0, 0, 0);
   GPU_SetTexEnv(2, GPU_PREVIOUS, GPU_PREVIOUS, 0, 0, 0, 0, 0);
   GPU_SetTexEnv(3, GPU_PREVIOUS, GPU_PREVIOUS, 0, 0, 0, 0, 0);
   GPU_SetTexEnv(4, GPU_PREVIOUS, GPU_PREVIOUS, 0, 0, 0, 0, 0);
   GPU_SetTexEnv(5, GPU_PREVIOUS, GPU_PREVIOUS, 0, 0, 0, 0, 0);

   ctrGuSetAttributeBuffers(2,
                            VIRT_TO_PHYS(ctr->menu.frame_coords),
                            CTRGU_ATTRIBFMT(GPU_SHORT, 4) << 0 |
                            CTRGU_ATTRIBFMT(GPU_SHORT, 4) << 4,
                            sizeof(ctr_vertex_t));
   GPU_Finalize();
   ctrGuFlushAndRun(true);

   ctr->p3d_event_pending = true;
   ctr->ppf_event_pending = false;

   /* no input driver of this driver's own: the frontend starts the
    * platform's */
   input_driver_video_window(INPUT_WINDOW_PLATFORM, NULL);

   ctr->keep_aspect           = true;
   ctr->should_resize         = true;
   ctr->smooth                = video->smooth;
   ctr->vsync                 = video->vsync;
   ctr->current_buffer_top    = 0;
   ctr->current_buffer_bottom = 0;

   /* Only O3DS and O3DSXL support running in 'dual-framebuffer'
    * mode with the parallax barrier disabled
    * (i.e. these are the only platforms that can use
    * CTR_VIDEO_MODE_2D_400X240 and CTR_VIDEO_MODE_2D_800X240) */
   CFGU_GetSystemModel(&device_model); /* (0 = O3DS, 1 = O3DSXL, 2 = N3DS, 3 = 2DS, 4 = N3DSXL, 5 = N2DSXL) */
   ctr->supports_wide_display = device_model != 3;

   refresh_rate = (32730.0 * 8192.0) / 4481134.0;

   driver_ctl(RARCH_DRIVER_CTL_SET_REFRESH_RATE, &refresh_rate);
   aptHook(&ctr->lcd_aptHook, ctr_lcd_aptHook, ctr);


   ctr->msg_rendering_enabled     = true;
   ctr->menu_texture_frame_enable = false;
   ctr->menu_texture_enable       = false;

   /* Set bottom screen enable state, if required */
   if (lcd_bottom != ctr_bottom_screen_enabled)
      ctr_set_bottom_screen_enable(lcd_bottom, false);

#ifdef HAVE_VIDEO_WINDOWS
   /* Placement's two displays, and the bottom one's window */
   ctr_publish_displays(ctr, lcd_bottom);
   ctr_bottom_generation = video_driver_window_generation();
#endif

   gspSetEventCallback(GSPGPU_EVENT_VBlank0,
         (ThreadFunc)ctr_vsync_hook, ctr, false);

   osSetSpeedupEnable(speedup_enable);
   video_driver_views_publish_caps(VIDEO_VIEWS_CAP_ROTATION);

   return ctr;
}

#if 0
#define CTR_INSPECT_MEMORY_USAGE
#endif

/* The lent buffers go; the cached frame may name one, so it goes first */
static void ctr_sw_lend_release(ctr_video_t *ctr)
{
   unsigned i;
   if (ctr->sw_lend.buffer[0])
      video_driver_cached_frame_retire();
   for (i = 0; i < CTR_SW_LEND_SLOTS; i++)
   {
      linearFree(ctr->sw_lend.buffer[i]);
      ctr->sw_lend.buffer[i] = NULL;
   }
   ctr->sw_lend.dims = 0;
}

/* Linear memory at the tight pitch, the GPU's own copy taking it from
 * there (ctr_frame): the frame is never copied by the CPU. Declined
 * for a pitch that path does not take. */
static bool ctr_get_current_software_framebuffer(void *data,
      struct retro_framebuffer *fb)
{
   ctr_video_t *ctr = (ctr_video_t*)data;
   unsigned bpp, dims, i;
   size_t pitch;

   if (!ctr || !fb || !fb->width || !fb->height)
      return false;
   bpp   = ctr->rgb32 ? 4 : 2;
   pitch = (size_t)fb->width * bpp;
   if (     (pitch & 0xF) || pitch <= 0x40
         || fb->width  > ctr->texture_width
         || fb->height > ctr->texture_height)
      return false;
   dims = VIDEO_SCALE_PACK(fb->width, fb->height);
   if (ctr->sw_lend.dims != dims)
   {
      ctr_sw_lend_release(ctr);
      for (i = 0; i < CTR_SW_LEND_SLOTS; i++)
         if (!(ctr->sw_lend.buffer[i] = linearMemAlign(pitch * fb->height, 128)))
         {
            ctr_sw_lend_release(ctr);
            return false;
         }
      ctr->sw_lend.dims = dims;
      ctr->sw_lend.next = 0;
   }
   fb->data         = ctr->sw_lend.buffer[ctr->sw_lend.next];
   fb->pitch        = pitch;
   fb->format       = ctr->rgb32
      ? RETRO_PIXEL_FORMAT_XRGB8888 : RETRO_PIXEL_FORMAT_RGB565;
   fb->memory_flags = RETRO_MEMORY_TYPE_CACHED;
   ctr->sw_lend.next = (ctr->sw_lend.next + 1) % CTR_SW_LEND_SLOTS;
   return true;
}

#ifdef HAVE_MENU
/* The menu's frame on the screen the display driver draws on */
static void ctr_draw_menu_texture(ctr_video_t *ctr)
{
   ctrGuSetTexture(GPU_TEXUNIT0, VIRT_TO_PHYS(ctr->menu.texture_swizzled),
         ctr->menu.texture_width, ctr->menu.texture_height,
           GPU_TEXTURE_MAG_FILTER(GPU_LINEAR)
         | GPU_TEXTURE_MIN_FILTER(GPU_LINEAR)
         | GPU_TEXTURE_WRAP_S(GPU_CLAMP_TO_EDGE)
         | GPU_TEXTURE_WRAP_T(GPU_CLAMP_TO_EDGE),
         GPU_RGBA4);
   GPUCMD_AddWrite(GPUREG_GSH_BOOLUNIFORM, 0);

   if (ctr->draw_bottom)
   {
      ctrGuSetVertexShaderFloatUniform(0,
            (float*)&ctr->menu.scale_vector_bottom, 1);
      ctrGuSetAttributeBuffersAddress(
            VIRT_TO_PHYS(&ctr->menu.frame_coords[1]));
      GPU_SetViewport(NULL,
            VIRT_TO_PHYS(ctr->drawbuffers.bottom),
            0, 0, CTR_BOTTOM_FRAMEBUFFER_HEIGHT,
            CTR_BOTTOM_FRAMEBUFFER_WIDTH);
      GPU_DrawArray(GPU_GEOMETRY_PRIM, 0, 1);
      return;
   }

   ctrGuSetVertexShaderFloatUniform(0, (float*)&ctr->menu.scale_vector, 1);
   ctrGuSetAttributeBuffersAddress(VIRT_TO_PHYS(ctr->menu.frame_coords));
   GPU_SetViewport(NULL,
         VIRT_TO_PHYS(ctr->drawbuffers.top.left),
         0, 0, CTR_TOP_FRAMEBUFFER_HEIGHT,
         ctr->video_mode == CTR_VIDEO_MODE_2D_800X240
         ? CTR_TOP_FRAMEBUFFER_WIDTH * 2 : CTR_TOP_FRAMEBUFFER_WIDTH);
   GPU_DrawArray(GPU_GEOMETRY_PRIM, 0, 1);

   if (ctr->video_mode == CTR_VIDEO_MODE_3D)
   {
      GPU_SetViewport(NULL,
            VIRT_TO_PHYS(ctr->drawbuffers.top.right),
            0, 0, CTR_TOP_FRAMEBUFFER_HEIGHT,
            CTR_TOP_FRAMEBUFFER_WIDTH);
      GPU_DrawArray(GPU_GEOMETRY_PRIM, 0, 1);
   }
}
#endif

/* The UI layers in @layers (VIDEO_WINDOW_UI_BIT()s) on the screen the
 * display and font drivers draw on: the overlay where it is placed,
 * behind the menu or over it */
static void ctr_ui_layers(ctr_video_t *ctr, video_frame_info_t *video_info,
      const char *msg, unsigned layers)
{
#ifdef HAVE_OVERLAY
   bool overlay = (layers & VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_OVERLAY))
      && ctr->overlay_enabled;
   if (overlay && video_info->overlay_behind_menu)
      ctr_render_overlay(ctr);
#endif

#ifdef HAVE_MENU
   if (     (layers & VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU))
         && ctr->menu_texture_enable)
   {
      if (ctr->menu_texture_frame_enable)
         ctr_draw_menu_texture(ctr);
      menu_driver_frame(
            (video_info->menu_st_flags & MENU_ST_FLAG_ALIVE) ? true : false,
            video_info);
   }
   else if ((layers & VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_NOTIFICATIONS))
         && !ctr->menu_texture_enable
         && video_info->statistics_show)
      font_driver_render_msg(ctr, video_info->stat_text,
            video_info->stat_text_len,
            (const struct font_params*)&video_info->osd_stat_params, NULL);
#endif

#ifdef HAVE_OVERLAY
   if (overlay && !video_info->overlay_behind_menu)
      ctr_render_overlay(ctr);
#endif

   if (layers & VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_NOTIFICATIONS))
   {
#ifdef HAVE_GFX_WIDGETS
      if (video_info->widgets_active)
         gfx_widgets_frame(video_info);
#endif
      if (msg)
         font_driver_render_msg(ctr, msg, strlen(msg), NULL, NULL);
   }
}

static bool ctr_frame(void* data, const void* frame,
      unsigned dims,
      uint64_t frame_count,
      unsigned pitch, const char* msg, video_frame_info_t *video_info)
{
   unsigned width = VIDEO_SCALE_W(dims);
   unsigned height = VIDEO_SCALE_H(dims);
#ifdef CONSOLE_LOG
   static uint64_t current_tick, last_tick;
   uint32_t diff;
   static float        fps        = 0.0;
   static int total_frames        = 0;
   static int       frames        = 0;
#endif
#ifndef USE_CTRULIB_2
   extern GSPGPU_FramebufferInfo topFramebufferInfo, bottomFramebufferInfo;
   extern u8* gfxSharedMemory;
   extern u8 gfxThreadID;
#endif
   ctr_video_t       *ctr         = (ctr_video_t*)data;
   settings_t    *settings        = config_get_ptr();
   unsigned disp_mode             = settings->uints.video_3ds_display_mode;
   float video_refresh_rate       = video_info->refresh_rate;
   bool lcd_bottom                = false;
   bool views                     = false;
   uint32_t flags                 = runloop_get_flags();

   if (!width || !height || !settings)
   {
      gspWaitForEvent(GSPGPU_EVENT_VBlank0, true);
      return true;
   }

   lcd_bottom = settings->bools.video_3ds_lcd_bottom;
   if (lcd_bottom != ctr_bottom_screen_enabled)
   {
      if (flags & RUNLOOP_FLAG_CORE_RUNNING)
      {
         ctr_set_bottom_screen_enable(lcd_bottom, false);
         if (lcd_bottom)
            ctr->refresh_bottom_menu = true;
      }
      else
         ctr_bottom_screen_enabled = lcd_bottom;
   }

   if (frame)
      ctr->views.frame_dims = VIDEO_SCALE_PACK(
            width  < ctr->texture_width  ? width  : ctr->texture_width,
            height < ctr->texture_height ? height : ctr->texture_height);
#ifdef HAVE_VIDEO_WINDOWS
   /* Placement hears the bottom screen go on or off */
   if (lcd_bottom != ctr->displays_bottom)
      ctr_publish_displays(ctr, lcd_bottom);
#endif
   views = ctr_views_setup(ctr, &video_info->views);
   ctr_bottom_setup(ctr, video_info, views);
#ifdef HAVE_VIDEO_WINDOWS
   ctr_bottom_publish(ctr, video_info->windows,
         &video_info->views_settings);
#endif
   /* Placement's Presentation takes the bottom screen and its touches:
    * drawn and shown every frame. */
   if (ctr->bottom_live)
   {
      input_driver_set_platform_menu_button(false);
      ctr->refresh_bottom_menu = true;
   }
   else
      ctr_bottom_menu_control(data, lcd_bottom, flags);

   if (ctr->p3d_event_pending)
   {
      gspWaitForEvent(GSPGPU_EVENT_P3D, false);
      ctr->p3d_event_pending = false;
   }
   if (ctr->ppf_event_pending)
   {
      gspWaitForEvent(GSPGPU_EVENT_PPF, false);
      ctr->ppf_event_pending = false;
   }
#ifndef HAVE_THREADS
   if (task_queue_find(&ctr_tasks_finder_data))
   {
#if 0
      ctr->vsync_event_pending = true;
#endif
      while (ctr->vsync_event_pending)
      {
         task_queue_check();
         svcSleepThread(0);
      }
   }
#endif
   if (ctr->vsync)
   {
      /* If we are running at the display refresh rate,
       * then all is well - just wait on the *current* VBlank0
       * event and carry on.
       *
       * If we are running at below the display refresh rate,
       * then we have problems: frame updates will happen
       * entirely out of sync with VBlank0 events. To elaborate,
       * we'll wait for a VBlank0 here, but it will already have
       * happened partway through the previous frame. So it's:
       * 'oh good - let's render the current frame', but the next
       * VBlank0 will occur in less time than it takes to draw the
       * current frame, resulting in 'overlap' and screen tearing.
       *
       * This seems to be a consequence of using the GPU directly.
       * Other 3DS homebrew typically uses the ctrulib function
       * gfxSwapBuffers(), which ensures an immediate buffer
       * swap every time, and no tearing. We can't do this:
       * instead, we use a variant of the ctrulib function
       * gfxSwapBuffersGpu(), which seems to send a notification,
       * and the swap happens when it happens...
       *
       * I don't know how to fix this 'properly' (probably needs
       * some low level rewriting, maybe switching to an implementation
       * based on citro3d), but I can at least implement a hack/workaround
       * that allows 50Hz content to be run without tearing. This involves
       * the following:
       *
       * If content frame rate is more than 10% lower than the 3DS
       * display refresh rate, don't wait on the *current* VBlank0
       * event (because it is 'tainted'), but instead wait on the
       * *next* VBlank0 event (which will ensure we have enough time
       * to write/flush the display buffers).
       *
       * This fixes screen tearing, but it has a significant impact on
       * performance...
       * */
      bool next_event                      = false;
      video_driver_state_t *video_st       = video_state_get_ptr();
      struct retro_system_av_info *av_info = &video_st->av_info;
      if (av_info)
         next_event = av_info->timing.fps < video_refresh_rate * 0.9f;
      gspWaitForEvent(GSPGPU_EVENT_VBlank0, next_event);
   }

   ctr->vsync_event_pending = true;

#ifdef CONSOLE_LOG
   /* Internal counters/statistics
    * > This is only required if the bottom screen is enabled */
   if (ctr_bottom_screen_enabled)
   {
      frames++;
      current_tick = svcGetSystemTick();
      diff         = current_tick - last_tick;
      if (diff > CTR_CPU_TICKS_PER_SECOND)
      {
         fps       = (float)frames * ((float) CTR_CPU_TICKS_PER_SECOND / (float) diff);
         last_tick = current_tick;
         frames    = 0;
      }

#ifdef CTR_INSPECT_MEMORY_USAGE
      uint32_t ctr_get_stack_usage(void);
      void ctr_linear_get_stats(void);
      extern u32 __linear_heap_size;
      extern u32 __heap_size;

      MemInfo mem_info;
      PageInfo page_info;
      u32 query_addr = 0x08000000;
      printf(PRINTFPOS(0,0));
      while (query_addr < 0x40000000)
      {
         svcQueryMemory(&mem_info, &page_info, query_addr);
         printf("0x%08X --> 0x%08X (0x%08X) \n", mem_info.base_addr, mem_info.base_addr + mem_info.size, mem_info.size);
         query_addr = mem_info.base_addr + mem_info.size;
         if (query_addr == 0x1F000000)
            query_addr = 0x30000000;
      }

#if 0
      static u32* dummy_pointer;
      if (total_frames == 500)
         dummy_pointer = malloc(0x2000000);
      if (total_frames == 1000)
         free(dummy_pointer);
#endif

      printf("========================================");
      printf("0x%08X 0x%08X 0x%08X\n", __heap_size, gpuCmdBufOffset, (__linear_heap_size - linearSpaceFree()));
      printf("fps: %8.4f frames: %i (%X)\n", fps, total_frames++, (__linear_heap_size - linearSpaceFree()));
      printf("========================================");
      u32 app_memory = *((u32*)0x1FF80040);
      u64 mem_used;
      svcGetSystemInfo(&mem_used, 0, 1);
      printf("total mem : 0x%08X          \n", app_memory);
      printf("used: 0x%08X free: 0x%08X      \n", (u32)mem_used, app_memory - (u32)mem_used);
      static u32 stack_usage = 0;
      extern u32 __stack_bottom;
      if (!(total_frames & 0x3F))
         stack_usage = ctr_get_stack_usage();
      printf("stack total:0x%08X used: 0x%08X\n", 0x10000000 - __stack_bottom, stack_usage);

      printf("========================================");
      ctr_linear_get_stats();
      printf("========================================");
#else
      printf(PRINTFPOS(29,0)"fps: %8.4f frames: %i\r", fps, total_frames++);
#endif
      fflush(stdout);
   }
#endif

   if (ctr->should_resize)
      ctr_update_viewport(ctr);
#ifdef HAVE_OVERLAY
   ctr_overlay_place(ctr);
#endif

   if (ctr->refresh_bottom_menu)
      ctrGuSetMemoryFill(true,
            (u32*)ctr->drawbuffers.top.left,
            0x00000000,
            (u32*)ctr->drawbuffers.top.left + 2 * CTR_TOP_FRAMEBUFFER_WIDTH * CTR_TOP_FRAMEBUFFER_HEIGHT,
            0x201,
            (u32*)ctr->drawbuffers.bottom,
            0x00000000,
            (u32*)ctr->drawbuffers.bottom + 2 * CTR_BOTTOM_FRAMEBUFFER_WIDTH * CTR_BOTTOM_FRAMEBUFFER_HEIGHT,
            0x201);
   else
      ctrGuSetMemoryFill(true,
            (u32*)ctr->drawbuffers.top.left,
            0x00000000,
            (u32*)ctr->drawbuffers.top.left + 2 * CTR_TOP_FRAMEBUFFER_WIDTH * CTR_TOP_FRAMEBUFFER_HEIGHT,
            0x201,
            NULL,
            0x00000000,
            0,
            0x201);

   GPUCMD_SetBufferOffset(0);

   if (width > ctr->texture_width)
      width = ctr->texture_width;
   if (height > ctr->texture_height)
      height = ctr->texture_height;

   if (frame && !video_frame_held_is(&ctr->frame_held, frame, dims, pitch,
            video_info))
   {
      if ( ((((u32)(frame)) >= 0x14000000 && ((u32)(frame)) < 0x40000000)) /* Frame in linear memory */
         && !((u32)frame & 0x7F)                                           /* 128-byte aligned */
         && !(pitch & 0xF)                                                 /* 16-byte aligned */
         &&  (pitch > 0x40))
      {
         /* Can copy the buffer directly with the GPU */
#if 0
         GSPGPU_FlushDataCache(frame, pitch * height);
#endif
         ctrGuSetCommandList_First(true,(void*)frame, pitch * height, 0, 0, 0, 0);
         ctrGuCopyImage(true, frame, pitch / (ctr->rgb32? 4: 2), height, ctr->rgb32 ? CTRGU_RGBA8 : CTRGU_RGB565, false,
               ctr->texture_swizzled, ctr->texture_width,                ctr->rgb32 ? CTRGU_RGBA8 : CTRGU_RGB565,  true);
      }
      else
      {
         unsigned int i, rows;
         uint8_t       *dst = (uint8_t*)ctr->texture_linear;
         const uint8_t *src = frame;

         for (i = 0; i < height; i++)
         {
            memcpy(dst, src, width    * (ctr->rgb32? 4: 2));
            dst += ctr->texture_width * (ctr->rgb32? 4: 2);
            src += pitch;
         }
         /* Only the rows the frame holds, whole tiles of them */
         rows = (height + 7) & ~7U;
         if (rows > ctr->texture_height)
            rows = ctr->texture_height;
         GSPGPU_FlushDataCache(ctr->texture_linear,
               ctr->texture_width * rows * (ctr->rgb32 ? 4 : 2));
         ctrGuCopyImage(false, ctr->texture_linear, ctr->texture_width,
               rows, ctr->rgb32 ? CTRGU_RGBA8 : CTRGU_RGB565, false,
               ctr->texture_swizzled, ctr->texture_width,
               ctr->rgb32 ? CTRGU_RGBA8 : CTRGU_RGB565, true);

      }

      ctr->frame_coords->u0 = 0;
      ctr->frame_coords->v0 = 0;
      ctr->frame_coords->u1 = width;
      ctr->frame_coords->v1 = height;
      GSPGPU_FlushDataCache(ctr->frame_coords, sizeof(ctr_vertex_t));
      video_frame_held_set(&ctr->frame_held, frame, dims, pitch, video_info);
   }

   if (ctr->state_capture_pending)
      ctr_state_thumbnail_copy(ctr);

   GPUCMD_AddWrite(GPUREG_GSH_BOOLUNIFORM, ctr->rotation & 1);
   ctrGuSetVertexShaderFloatUniform(0, (float*)&ctr->scale_vector, 1);
   ctrGuSetTexture(GPU_TEXUNIT0, VIRT_TO_PHYS(ctr->texture_swizzled), ctr->texture_width, ctr->texture_height,
                  (ctr->smooth? GPU_TEXTURE_MAG_FILTER(GPU_LINEAR)  | GPU_TEXTURE_MIN_FILTER(GPU_LINEAR)
                              : GPU_TEXTURE_MAG_FILTER(GPU_NEAREST) | GPU_TEXTURE_MIN_FILTER(GPU_NEAREST)) |
                  GPU_TEXTURE_WRAP_S(GPU_CLAMP_TO_EDGE) | GPU_TEXTURE_WRAP_T(GPU_CLAMP_TO_EDGE),
                  ctr->rgb32 ? GPU_RGBA8: GPU_RGB565);

   ctr_check_3D_slider(ctr, (ctr_video_mode_enum)disp_mode);

   /* ARGB --> RGBA  */
   if (ctr->rgb32)
   {
      GPU_SetTexEnv(0,
                    GPU_TEVSOURCES(GPU_TEXTURE0, GPU_CONSTANT, 0),
                    GPU_CONSTANT,
                    GPU_TEVOPERANDS(GPU_TEVOP_RGB_SRC_G, 0, 0),
                    0,
                    GPU_MODULATE,
                    GPU_REPLACE,
                    0xFF0000FF);
      GPU_SetTexEnv(1,
                    GPU_TEVSOURCES(GPU_TEXTURE0, GPU_CONSTANT, GPU_PREVIOUS),
                    GPU_PREVIOUS,
                    GPU_TEVOPERANDS(GPU_TEVOP_RGB_SRC_B, 0, 0),
                    0,
                    GPU_MULTIPLY_ADD,
                    GPU_REPLACE,
                    0x00FF00);
      GPU_SetTexEnv(2,
                    GPU_TEVSOURCES(GPU_TEXTURE0, GPU_CONSTANT, GPU_PREVIOUS),
                    GPU_PREVIOUS,
                    GPU_TEVOPERANDS(GPU_TEVOP_RGB_SRC_ALPHA, 0, 0),
                    0,
                    GPU_MULTIPLY_ADD,
                    GPU_REPLACE,
                    0xFF0000);
   }

   if (views)
      ctr_views_draw(ctr, video_info);
   else
   {
      GPU_SetViewport(NULL,
                      VIRT_TO_PHYS(ctr->drawbuffers.top.left),
                      0, 0, CTR_TOP_FRAMEBUFFER_HEIGHT,
                      ctr->video_mode == CTR_VIDEO_MODE_2D_800X240
                      ? CTR_TOP_FRAMEBUFFER_WIDTH * 2
                      : CTR_TOP_FRAMEBUFFER_WIDTH);

      if (ctr->video_mode == CTR_VIDEO_MODE_3D)
      {
         if (ctr->menu_texture_enable)
         {
            ctrGuSetAttributeBuffersAddress(VIRT_TO_PHYS(&ctr->frame_coords[1]));
            GPU_DrawArray(GPU_GEOMETRY_PRIM, 0, 1);
            ctrGuSetAttributeBuffersAddress(VIRT_TO_PHYS(&ctr->frame_coords[2]));
         }
         else
         {
            ctrGuSetAttributeBuffersAddress(VIRT_TO_PHYS(ctr->frame_coords));
            GPU_DrawArray(GPU_GEOMETRY_PRIM, 0, 1);
         }
         GPU_SetViewport(NULL,
                         VIRT_TO_PHYS(ctr->drawbuffers.top.right),
                         0, 0, CTR_TOP_FRAMEBUFFER_HEIGHT,
                         CTR_TOP_FRAMEBUFFER_WIDTH);
      }
      else
         ctrGuSetAttributeBuffersAddress(VIRT_TO_PHYS(ctr->frame_coords));

      GPU_DrawArray(GPU_GEOMETRY_PRIM, 0, 1);
   }

   /* restore */
   if (ctr->rgb32)
   {
      GPU_SetTexEnv(0, GPU_TEXTURE0, GPU_TEXTURE0, 0, 0, GPU_REPLACE, GPU_REPLACE, 0);
      GPU_SetTexEnv(1, GPU_PREVIOUS, GPU_PREVIOUS, 0, 0, 0, 0, 0);
      GPU_SetTexEnv(2, GPU_PREVIOUS, GPU_PREVIOUS, 0, 0, 0, 0, 0);
   }

   /* The UI on the top screen, but for the layers placement put on the
    * bottom one */
   ctr_ui_layers(ctr, video_info, msg,
         ((1u << VIDEO_WINDOW_UI_LAYERS) - 1) & ~ctr->bottom_ui);

#ifndef CONSOLE_LOG
   if (     ctr_bottom_screen_enabled
         && !ctr->bottom_live
         && (flags & RUNLOOP_FLAG_CORE_RUNNING))
   {
      if (!ctr->bottom_is_idle)
      {
         ctr_render_bottom_screen(ctr);
         if (ctr->bottom_check_idle)
            ctr_set_bottom_screen_idle(ctr);
      }
   }
#endif

   if (ctr->bottom_ui)
   {
      /* Laid out at the bottom screen's size, drawn there */
      video_views_ui_dims_t saved;
      unsigned video_dims = video_info->dims;
      ctr->draw_bottom    = true;
      video_views_ui_enter(&saved, &video_info->dims, &video_dims,
            VIDEO_SCALE_PACK(CTR_BOTTOM_FRAMEBUFFER_WIDTH,
               CTR_BOTTOM_FRAMEBUFFER_HEIGHT));
      ctr_ui_layers(ctr, video_info, msg, ctr->bottom_ui);
      video_views_ui_leave(&saved, &video_info->dims, &video_dims);
      ctr->draw_bottom    = false;
   }

   GPU_FinishDrawing();
   GPU_Finalize();
   ctrGuFlushAndRun(true);

   ctrGuDisplayTransfer(true, ctr->drawbuffers.top.left,
                        240,
                        ctr->video_mode == CTR_VIDEO_MODE_2D_800X240 ? 800 : 400,
                        CTRGU_RGBA8,
                        gfxTopLeftFramebuffers[ctr->current_buffer_top], 240, CTRGU_RGB8, CTRGU_MULTISAMPLE_NONE);

   if ((ctr->video_mode == CTR_VIDEO_MODE_2D_400X240) || (ctr->video_mode == CTR_VIDEO_MODE_3D))
      ctrGuDisplayTransfer(
            true,
            ctr->drawbuffers.top.right,
            240,
            400,
            CTRGU_RGBA8,
            gfxTopRightFramebuffers[ctr->current_buffer_top],
            240,
            CTRGU_RGB8,
            CTRGU_MULTISAMPLE_NONE);

#ifndef CONSOLE_LOG
   if (ctr->refresh_bottom_menu)
      ctrGuDisplayTransfer(
            true,
            ctr->drawbuffers.bottom,
            240,
            320,
            CTRGU_RGBA8,
            gfxBottomFramebuffers[ctr->current_buffer_bottom],
            240,
            CTRGU_RGB8,
            CTRGU_MULTISAMPLE_NONE);
#endif
   /* Swap buffers : */

#ifdef USE_CTRULIB_2
   u32 *buf0, *buf1, *bottom;
   u32 stride = 240 * 3;
   u8 bit5, bit6;

   buf0 = (u32*)gfxTopLeftFramebuffers[ctr->current_buffer_top];

   if (ctr->video_mode == CTR_VIDEO_MODE_2D_800X240)
   {
      buf1 = buf0;
      bit5 = false;
      bit6 = false;
   }
   else
   {
      if (ctr->enable_3d)
         buf1 = (u32*)gfxTopRightFramebuffers[ctr->current_buffer_top];
      else
         buf1 = buf0;

      bit5 = (ctr->enable_3d != 0);
      bit6 = 1^bit5;
   }



   gspPresentBuffer(GFX_TOP, ctr->current_buffer_top, buf0, buf1,
                    stride, (1<<8)|((bit6)<<6)|((bit5)<<5)|GSP_BGR8_OES);

#ifndef CONSOLE_LOG
   if (ctr->refresh_bottom_menu)
   {
      bottom = (u32*)gfxBottomFramebuffers[ctr->current_buffer_bottom];
      stride = 240 * 3;
      gspPresentBuffer(GFX_BOTTOM, ctr->current_buffer_bottom, bottom, bottom,
            stride, GSP_BGR8_OES);
   }
#endif
#else
   topFramebufferInfo.
      active_framebuf           = ctr->current_buffer_top;
   topFramebufferInfo.
      framebuf0_vaddr           = (u32*)gfxTopLeftFramebuffers[ctr->current_buffer_top];
   topFramebufferInfo.
      framebuf_widthbytesize = 240 * 3;

   if (ctr->video_mode == CTR_VIDEO_MODE_2D_800X240)
   {
      topFramebufferInfo.
         framebuf1_vaddr        = (u32*)(gfxTopLeftFramebuffers[ctr->current_buffer_top] + 240 * 3);
   }
   else
   {
      if (ctr->enable_3d)
         topFramebufferInfo.
            framebuf1_vaddr     = (u32*)gfxTopRightFramebuffers[ctr->current_buffer_top];
      else
         topFramebufferInfo.
            framebuf1_vaddr     = topFramebufferInfo.framebuf0_vaddr;

   }

   u8 bit5                      = (ctr->enable_3d != 0) & (ctr->video_mode != CTR_VIDEO_MODE_2D_800X240);
   u8 bit6                      = (1^bit5) & (ctr->video_mode != CTR_VIDEO_MODE_2D_800X240);
   topFramebufferInfo.format    = (1<<8)|((1^bit5)<<6)|((bit5)<<5)|GSP_BGR8_OES;
   topFramebufferInfo.
      framebuf_dispselect       = ctr->current_buffer_top;
   topFramebufferInfo.unk       = 0x00000000;

   u8* framebufferInfoHeader    = gfxSharedMemory + 0x200 + gfxThreadID * 0x80;
	GSPGPU_FramebufferInfo*
      framebufferInfo           = (GSPGPU_FramebufferInfo*)&framebufferInfoHeader[0x4];
	framebufferInfoHeader[0x0]  ^= 1;
	framebufferInfo[framebufferInfoHeader[0x0]] = topFramebufferInfo;
	framebufferInfoHeader[0x1]   = 1;

#ifndef CONSOLE_LOG
   if (ctr->refresh_bottom_menu)
   {
      bottomFramebufferInfo.
         active_framebuf           = ctr->current_buffer_bottom;
      bottomFramebufferInfo.
         framebuf0_vaddr           = (u32*)gfxBottomFramebuffers[
         ctr->current_buffer_bottom];

      bottomFramebufferInfo.
         framebuf1_vaddr           = (u32*)(gfxBottomFramebuffers[
               ctr->current_buffer_bottom] + 240 * 3);
      bottomFramebufferInfo.
         framebuf_widthbytesize    = 240 * 3;

      bottomFramebufferInfo.format = GSP_BGR8_OES;
      bottomFramebufferInfo.
         framebuf_dispselect       = ctr->current_buffer_bottom;
      bottomFramebufferInfo.unk    = 0x00000000;

      u8* framebufferInfoHeader2   = gfxSharedMemory + 0x200 + gfxThreadID * 0x80 + 0x40;
      GSPGPU_FramebufferInfo*
         framebufferInfo2          =
         (GSPGPU_FramebufferInfo*)&framebufferInfoHeader2[0x4];
      framebufferInfoHeader2[0x0] ^= 1;
      framebufferInfo2[framebufferInfoHeader2[0x0]] = bottomFramebufferInfo;
      framebufferInfoHeader2[0x1]  = 1;
   }
#endif
#endif
   ctr->current_buffer_top     ^= 1;
   if (ctr->refresh_bottom_menu)
      ctr->current_buffer_bottom  ^= 1;

   ctr->p3d_event_pending       = true;
   ctr->ppf_event_pending       = true;
   ctr->refresh_bottom_menu     = false;

   return true;
}

static void ctr_set_nonblock_state(void* data, bool toggle,
      bool a, unsigned b)
{
   ctr_video_t* ctr = (ctr_video_t*)data;

   if (ctr)
      ctr->vsync = !toggle;
}

static bool ctr_alive(void* data)
{
   (void)data;
   return true;
}

static bool ctr_focus(void* data)
{
   (void)data;
   return true;
}

static bool ctr_suppress_screensaver(void* data, bool enable)
{
   (void)data;
   (void)enable;
   return false;
}

static void ctr_free(void* data)
{
   unsigned i;
   ctr_video_t* ctr = (ctr_video_t*)data;

   if (!ctr)
      return;

   aptUnhook(&ctr->lcd_aptHook);
   gspSetEventCallback(GSPGPU_EVENT_VBlank0, NULL, NULL, true);
   shaderProgramFree(&ctr->shader);
   DVLB_Free(ctr->dvlb);
   vramFree(ctr->drawbuffers.top.left);
   vramFree(ctr->drawbuffers.bottom);
   for (i = 0; i < CTR_TEXTURE_LAST; i++)
   {
      struct ctr_bottom_texture_data *o = &ctr->bottom_textures[i];
      ctr_texture_t *texture = (ctr_texture_t *) o->texture;
      if (texture)
      {
         ctr_unload_texture(ctr, false, o->texture);
         o->texture = 0;
      }
      linearFree(o->frame_coords);
   }
   free(ctr->bottom_textures);
   linearFree(ctr->display_list);
   ctr_sw_lend_release(ctr);
   linearFree(ctr->texture_linear);
   linearFree(ctr->texture_swizzled);
   linearFree(ctr->frame_coords);
   linearFree(ctr->menu.texture_linear);
   linearFree(ctr->menu.texture_swizzled);
   linearFree(ctr->menu.frame_coords);
   linearFree(ctr->vertex_cache.buffer);
   if (ctr->views.coords)
      linearFree(ctr->views.coords);
#ifdef HAVE_VIDEO_WINDOWS
   /* Its touches and the displays go with the driver */
   ctr_bottom_generation = 0;
   if (ctr->bottom_published)
      video_driver_publish_window_layout(VIDEO_WINDOWS_PRESENTATION,
            0, 0, NULL, NULL, 0, 0);
   video_driver_publish_window_displays(NULL, 0);
#endif
   if (ctr->white_texture)
   {
      linearFree(ctr->white_texture->data);
      free(ctr->white_texture);
   }
   linearFree(ctr);
#if 0
   gfxExit();
#endif
}
/* RGUI draws its upscaled frame straight into the menu texture's
 * linear memory, at the texture's pitch; set_texture_frame then only
 * flushes and swizzles it */
static void *ctr_get_menu_framebuffer(void *data, bool rgb32,
      unsigned dims, size_t *pitch)
{
   ctr_video_t *ctr = (ctr_video_t*)data;
   if (     !ctr || !pitch || rgb32
         || !VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims)
         || VIDEO_SCALE_W(dims) > (unsigned)ctr->menu.texture_width
         || VIDEO_SCALE_H(dims) > (unsigned)ctr->menu.texture_height)
      return NULL;
   *pitch = (size_t)ctr->menu.texture_width * sizeof(uint16_t);
   return ctr->menu.texture_linear;
}

static void ctr_set_texture_frame(void* data, const void* frame, bool rgb32,
                                  unsigned dims, float alpha)
{
   unsigned int i, rows;
   uint16_t *dst;
   const uint16_t *src;
   ctr_video_t *ctr = (ctr_video_t*)data;
   int line_width   = VIDEO_SCALE_W(dims);

   if (!ctr || !frame)
      return;

   if (line_width > ctr->menu.texture_width)
      line_width = ctr->menu.texture_width;

   if (VIDEO_SCALE_H(dims) > (unsigned)ctr->menu.texture_height)
      VIDEO_SCALE_PUT_H(dims, (unsigned)ctr->menu.texture_height);

   /* Drawn in place (ctr_get_menu_framebuffer): nothing to copy */
   if (frame != ctr->menu.texture_linear)
   {
      src = (const uint16_t*)frame;
      dst = (uint16_t*)ctr->menu.texture_linear;
      for (i = 0; i < VIDEO_SCALE_H(dims); i++)
      {
         memcpy(dst, src, line_width * sizeof(uint16_t));
         dst += ctr->menu.texture_width;
         src += VIDEO_SCALE_W(dims);
      }
   }

   ctr_menu_coords(ctr, dims);
   ctr->menu_texture_frame_enable = true;

   /* Only the rows the frame holds, whole tiles of them */
   rows = (VIDEO_SCALE_H(dims) + 7) & ~7U;
   if (rows > (unsigned)ctr->menu.texture_height)
      rows = ctr->menu.texture_height;
   GSPGPU_FlushDataCache(ctr->menu.texture_linear,
         ctr->menu.texture_width * rows * sizeof(uint16_t));
   ctrGuCopyImage(false, ctr->menu.texture_linear, ctr->menu.texture_width,
         rows, CTRGU_RGBA4444, false,
         ctr->menu.texture_swizzled, ctr->menu.texture_width,
         CTRGU_RGBA4444, true);
}

static void ctr_set_texture_enable(void* data, bool state, bool full_screen)
{
   ctr_video_t* ctr = (ctr_video_t*)data;
   if (ctr)
      ctr->menu_texture_enable = state;
}

static void ctr_set_rotation(void* data, unsigned rotation)
{
   ctr_video_t* ctr = (ctr_video_t*)data;

   if (!ctr)
      return;

   ctr->rotation      = rotation;
   ctr->should_resize = true;
}
static void ctr_set_filtering(void* data, unsigned index, bool smooth, bool ctx_scaling)
{
   ctr_video_t* ctr = (ctr_video_t*)data;

   if (ctr)
      ctr->smooth = smooth;
}

static void ctr_set_aspect_ratio(void* data, unsigned aspect_ratio_idx)
{
   ctr_video_t *ctr = (ctr_video_t*)data;

   if (!ctr)
      return;

   ctr->keep_aspect   = true;
   ctr->should_resize = true;
}

static void ctr_apply_state_changes(void* data)
{
   ctr_video_t* ctr = (ctr_video_t*)data;

   if (ctr)
      ctr->should_resize = true;
}

static void ctr_viewport_info(void* data, struct video_viewport* vp)
{
   ctr_video_t* ctr = (ctr_video_t*)data;

   if (ctr)
      *vp = ctr->vp;
}

/* Position of each pixel of an 8x8 tile within the tile, row-major */
static const uint8_t ctr_tile_pos[64] = {
    0,  1,  4,  5, 16, 17, 20, 21,
    2,  3,  6,  7, 18, 19, 22, 23,
    8,  9, 12, 13, 24, 25, 28, 29,
   10, 11, 14, 15, 26, 27, 30, 31,
   32, 33, 36, 37, 48, 49, 52, 53,
   34, 35, 38, 39, 50, 51, 54, 55,
   40, 41, 44, 45, 56, 57, 60, 61,
   42, 43, 46, 47, 58, 59, 62, 63
};

/* @src's @w x @h ARGB8888 pixels, packed, written swizzled as RGBA8
 * into a texture @dst_w wide, in one pass and with no staging buffer.
 * Whole tiles go a tile at a time, so the writes are sequential; the
 * pixels of a tile the image's edge cuts go one by one. */
static void ctr_swizzle_image(uint32_t *dst, unsigned dst_w,
      const uint32_t *src, unsigned w, unsigned h)
{
   unsigned tx, ty, i, j;
   unsigned tiles_w = w >> 3;
   unsigned tiles_h = h >> 3;
   unsigned stride  = (dst_w >> 3) << 6;

   for (ty = 0; ty < tiles_h; ty++)
   {
      uint32_t       *tile = dst + ty * stride;
      const uint32_t *row  = src + (ty << 3) * w;
      for (tx = 0; tx < tiles_w; tx++, tile += 64, row += 8)
      {
         const uint8_t  *pos = ctr_tile_pos;
         const uint32_t *s   = row;
         for (j = 0; j < 8; j++, s += w, pos += 8)
            for (i = 0; i < 8; i++)
               tile[pos[i]] = (s[i] << 8) | (s[i] >> 24);
      }
   }

   for (j = 0; j < h; j++)
   {
      const uint32_t *s = src + j * w;
      for (i = (j < (tiles_h << 3)) ? (tiles_w << 3) : 0; i < w; i++)
         dst[ctrgu_swizzle_coords(i, j, dst_w)] = (s[i] << 8) | (s[i] >> 24);
   }
}

static uintptr_t ctr_load_texture(void *video_data, void *data,
      bool threaded, enum texture_filter_type filter_type)
{
   ctr_texture_t *texture      = NULL;
   ctr_video_t            *ctr = (ctr_video_t*)video_data;
   struct texture_image *image = (struct texture_image*)data;
   u32 size;

   if (!ctr || !image || image->width > 2048 || image->height > 2048)
      return 0;

   size = image->width * image->height * sizeof(uint32_t);
   if ((u64)size * 3 > linearSpaceFree())
      return 0;

   if (!(texture = (ctr_texture_t*)calloc(1, sizeof(ctr_texture_t))))
      return 0;

   texture->width              = next_pow2(image->width);
   texture->height             = next_pow2(image->height);
   texture->active_width       = image->width;
   texture->active_height      = image->height;
   texture->data               = linearAlloc(
         texture->width * texture->height * sizeof(uint32_t));
   texture->type               = filter_type;

   if (!texture->data)
   {
      free(texture);
      return 0;
   }

   ctr_swizzle_image((uint32_t*)texture->data, texture->width,
         (const uint32_t*)image->pixels, image->width, image->height);
   GSPGPU_FlushDataCache(texture->data, texture->width
         * texture->height * sizeof(uint32_t));

   return (uintptr_t)texture;
}

/* Swizzled on the CPU straight into the texture, as a load is */
static enum video_texture_update ctr_update_texture(void *video_data,
      uintptr_t id, const struct texture_image *ti, bool threaded)
{
   ctr_video_t     *ctr     = (ctr_video_t*)video_data;
   ctr_texture_t   *texture = (ctr_texture_t*)id;

   if (     !ctr || !texture || !texture->data
         || !ti || !ti->pixels || ti->pix10 || ti->fp16
         || texture->active_width  != ti->width
         || texture->active_height != ti->height)
      return VIDEO_TEXTURE_UPDATE_REFUSED;

   ctr_swizzle_image((uint32_t*)texture->data, texture->width,
         ti->pixels, ti->width, ti->height);
   GSPGPU_FlushDataCache(texture->data, texture->width
         * texture->height * sizeof(uint32_t));

   return VIDEO_TEXTURE_UPDATE_DONE;
}

static void ctr_unload_texture(void *data, bool threaded,
      uintptr_t handle)
{
   struct ctr_texture *texture   = (struct ctr_texture*)handle;

   if (!texture)
      return;

   if (texture->data)
   {
      if (((u32)texture->data & 0xFF000000) == 0x1F000000)
         vramFree(texture->data);
      else
         linearFree(texture->data);
   }
   free(texture);
}

#ifdef HAVE_OVERLAY
static void ctr_overlay_tex_geom(void *data,
            unsigned image, float x, float y, float w, float h)
{
   ctr_video_t           *ctr = (ctr_video_t *)data;
   struct ctr_overlay_data *o = NULL;

   /* Called whenever the frontend likes, not only after a load that
    * worked: no page is a NULL array, and an index off the end of the
    * page is off the end of the allocation. */
   if (!ctr || !ctr->overlay || image >= ctr->overlays)
      return;

   o = (struct ctr_overlay_data *)&ctr->overlay[image];

   /* Across the image, which is the top left of its texture */
   o->frame_coords->u0 = x       * o->texture.active_width;
   o->frame_coords->v0 = y       * o->texture.active_height;
   o->frame_coords->u1 = (x + w) * o->texture.active_width;
   o->frame_coords->v1 = (y + h) * o->texture.active_height;

   GSPGPU_FlushDataCache(o->frame_coords, sizeof(ctr_vertex_t));
}

/* @o's quad over overlay_rect, on a framebuffer of overlay_fb_dims */
static void ctr_overlay_place_image(ctr_video_t *ctr,
      struct ctr_overlay_data *o)
{
   int   rx = VIDEO_POS_X(ctr->overlay_rect.pos);
   int   ry = VIDEO_POS_Y(ctr->overlay_rect.pos);
   float rw = (float)VIDEO_SCALE_W(ctr->overlay_rect.dims);
   float rh = (float)VIDEO_SCALE_H(ctr->overlay_rect.dims);

   o->frame_coords->x0 = rx + (s16)(o->x          * rw);
   o->frame_coords->y0 = ry + (s16)(o->y          * rh);
   o->frame_coords->x1 = rx + (s16)((o->x + o->w) * rw);
   o->frame_coords->y1 = ry + (s16)((o->y + o->h) * rh);
   CTR_SET_SCALE_VECTOR(&o->scale_vector,
         VIDEO_SCALE_W(ctr->overlay_fb_dims),
         VIDEO_SCALE_H(ctr->overlay_fb_dims),
         o->texture.width,
         o->texture.height);

   GSPGPU_FlushDataCache(o->frame_coords, sizeof(ctr_vertex_t));
}

static void ctr_overlay_vertex_geom(void *data,
            unsigned image, float x, float y, float w, float h)
{
   ctr_video_t           *ctr = (ctr_video_t *)data;
   struct ctr_overlay_data *o = NULL;

   /* Called whenever the frontend likes, not only after a load that
    * worked: no page is a NULL array, and an index off the end of the
    * page is off the end of the allocation. */
   if (!ctr || !ctr->overlay || image >= ctr->overlays)
      return;

   o = (struct ctr_overlay_data *)&ctr->overlay[image];

   o->x = x;
   o->y = y;
   o->w = w;
   o->h = h;
   ctr_overlay_place_image(ctr, o);
}

static bool ctr_overlay_load(void *data,
            const void *image_data, unsigned num_images)
{
   unsigned int i;
   ctr_video_t             *ctr = (ctr_video_t *)data;
   struct texture_image *images = (struct texture_image *)image_data;

   if (!ctr)
      return false;

   ctr_free_overlay(ctr);

   if (!num_images)
      return true;
   if (!images)
      return false;
   /* What a failure leaves behind, ctr_free_overlay frees */
   if (!(ctr->overlay = (struct ctr_overlay_data *)calloc(num_images,
         sizeof(*ctr->overlay))))
      return false;
   ctr->overlays = num_images;

   for (i = 0; i < num_images; i++)
   {
      struct ctr_overlay_data *o = &ctr->overlay[i];

      if (images[i].width > 1024 || images[i].height > 1024)
         return false;
      if (!(o->frame_coords = linearAlloc(sizeof(ctr_vertex_t))))
         return false;

      o->texture.width              = next_pow2(images[i].width);
      o->texture.height             = next_pow2(images[i].height);
      o->texture.active_width       = images[i].width;
      o->texture.active_height      = images[i].height;
      if (!(o->texture.data         = linearAlloc(
            o->texture.width * o->texture.height * sizeof(uint32_t))))
         return false;

      ctr_swizzle_image((uint32_t*)o->texture.data, o->texture.width,
            images[i].pixels, images[i].width, images[i].height);
      GSPGPU_FlushDataCache(o->texture.data,
            o->texture.width * o->texture.height * sizeof(uint32_t));

      ctr_overlay_tex_geom(ctr, i, 0, 0, 1, 1);
      ctr_overlay_vertex_geom(ctr, i, 0, 0, 1, 1);

      ctr->overlay[i].alpha_mod = 1.0f;
   }

   return true;
}

/* A page of the pack's textures: ctr_load_texture's, in the layout
 * load()'s own have, uploaded once for every page */
static bool ctr_overlay_load_textures(void *data,
      const uintptr_t *textures, unsigned num_textures)
{
   unsigned int i;
   ctr_video_t *ctr = (ctr_video_t *)data;

   if (!ctr)
      return false;

   ctr_free_overlay(ctr);

   if (!num_textures)
      return true;
   if (!(ctr->overlay = (struct ctr_overlay_data *)calloc(num_textures,
         sizeof(*ctr->overlay))))
      return false;
   ctr->overlays         = num_textures;
   ctr->overlay_borrowed = true;

   for (i = 0; i < num_textures; i++)
   {
      struct ctr_overlay_data *o = &ctr->overlay[i];

      if (!(o->frame_coords = linearAlloc(sizeof(ctr_vertex_t))))
      {
         ctr_free_overlay(ctr);
         return false;
      }
      if (textures[i])
         o->texture = *(const ctr_texture_t*)textures[i];

      ctr_overlay_tex_geom(ctr, i, 0, 0, 1, 1);
      ctr_overlay_vertex_geom(ctr, i, 0, 0, 1, 1);

      o->alpha_mod = 1.0f;
   }

   return true;
}

static void ctr_overlay_enable(void *data, bool state)
{
   ctr_video_t *ctr = (ctr_video_t *)data;

   if (ctr)
      ctr->overlay_enabled = state;
}

static void ctr_overlay_full_screen(void *data, bool enable)
{
   ctr_video_t *ctr = (ctr_video_t *)data;
   ctr->overlay_full_screen = enable;
}

/* TODO/FIXME - implement? */
static void ctr_overlay_set_alpha(void *data, unsigned image, float mod) { }

/* Where on its screen the overlay goes: the whole bottom screen, or the
 * whole top screen or the game's viewport there. Places the images again
 * when that moved. */
static void ctr_overlay_place(ctr_video_t *ctr)
{
   unsigned i;
   video_views_rect_t rect;
   unsigned fb_dims;

   if (ctr->overlay_bottom)
   {
      fb_dims   = VIDEO_SCALE_PACK(CTR_BOTTOM_FRAMEBUFFER_WIDTH,
            CTR_BOTTOM_FRAMEBUFFER_HEIGHT);
      rect.pos  = 0;
      rect.dims = fb_dims;
   }
   else
   {
      fb_dims   = VIDEO_SCALE_PACK(CTR_TOP_FRAMEBUFFER_WIDTH,
            CTR_TOP_FRAMEBUFFER_HEIGHT);
      if (ctr->overlay_full_screen || ctr->views.active)
      {
         rect.pos  = 0;
         rect.dims = fb_dims;
      }
      else
      {
         rect.pos  = ctr->vp.pos;
         rect.dims = ctr->vp.dims;
      }
   }

   if (     rect.pos  == ctr->overlay_rect.pos
         && rect.dims == ctr->overlay_rect.dims
         && fb_dims   == ctr->overlay_fb_dims)
      return;
   ctr->overlay_rect    = rect;
   ctr->overlay_fb_dims = fb_dims;
   for (i = 0; i < ctr->overlays; i++)
      if (ctr->overlay[i].frame_coords)
         ctr_overlay_place_image(ctr, &ctr->overlay[i]);
}

static void ctr_render_overlay(ctr_video_t *ctr)
{
   size_t i;

   for (i = 0; i < ctr->overlays; i++)
   {
      if (!ctr->overlay[i].frame_coords || !ctr->overlay[i].texture.data)
         continue;
      ctrGuSetTexture(GPU_TEXUNIT0, VIRT_TO_PHYS(ctr->overlay[i].texture.data), ctr->overlay[i].texture.width, ctr->overlay[i].texture.height,
                      GPU_TEXTURE_MAG_FILTER(GPU_LINEAR) | GPU_TEXTURE_MIN_FILTER(GPU_LINEAR) |
                      GPU_TEXTURE_WRAP_S(GPU_CLAMP_TO_EDGE) | GPU_TEXTURE_WRAP_T(GPU_CLAMP_TO_EDGE),
                      GPU_RGBA8);

      GPUCMD_AddWrite(GPUREG_GSH_BOOLUNIFORM, 0);
      ctrGuSetVertexShaderFloatUniform(0, (float*)&ctr->overlay[i].scale_vector, 1);
      ctrGuSetAttributeBuffersAddress(VIRT_TO_PHYS(ctr->overlay[i].frame_coords));

      if (ctr->overlay_bottom)
      {
         GPU_SetViewport(NULL,
                         VIRT_TO_PHYS(ctr->drawbuffers.bottom),
                         0, 0, CTR_BOTTOM_FRAMEBUFFER_HEIGHT,
                         CTR_BOTTOM_FRAMEBUFFER_WIDTH);
         GPU_DrawArray(GPU_GEOMETRY_PRIM, 0, 1);
         continue;
      }

      GPU_SetViewport(NULL,
                      VIRT_TO_PHYS(ctr->drawbuffers.top.left),
                      0, 0, CTR_TOP_FRAMEBUFFER_HEIGHT,
                      ctr->video_mode == CTR_VIDEO_MODE_2D_800X240 ? CTR_TOP_FRAMEBUFFER_WIDTH * 2 : CTR_TOP_FRAMEBUFFER_WIDTH);
      GPU_DrawArray(GPU_GEOMETRY_PRIM, 0, 1);

      if (ctr->video_mode == CTR_VIDEO_MODE_3D)
      {
         GPU_SetViewport(NULL,
                         VIRT_TO_PHYS(ctr->drawbuffers.top.right),
                         0, 0, CTR_TOP_FRAMEBUFFER_HEIGHT,
                         CTR_TOP_FRAMEBUFFER_WIDTH);
         GPU_DrawArray(GPU_GEOMETRY_PRIM, 0, 1);
      }
   }
}

static const video_overlay_interface_t ctr_overlay = {
   ctr_overlay_enable,
   ctr_overlay_load,
   ctr_overlay_load_textures,
   ctr_overlay_tex_geom,
   ctr_overlay_vertex_geom,
   ctr_overlay_full_screen,
   ctr_overlay_set_alpha,
};

void ctr_overlay_interface(void *data, const video_overlay_interface_t **iface)
{
   ctr_video_t *ctr = (ctr_video_t *)data;

   if (ctr)
      *iface = &ctr_overlay;
}
#endif

static void ctr_set_osd_msg(void *data, const char *msg, size_t msg_len,
      const struct font_params *params, void *font)
{
   ctr_video_t* ctr = (ctr_video_t*)data;

   if (ctr && ctr->msg_rendering_enabled)
      font_driver_render_msg(data, msg, msg_len, params, font);
}

static uint32_t ctr_get_flags(void *data)
{
   uint32_t             flags   = 0;
   ctr_video_t          *ctr    = (ctr_video_t*)data;
   settings_t       *settings   = config_get_ptr();

   BIT32_SET(flags, GFX_CTX_FLAGS_OVERLAY_BEHIND_MENU_SUPPORTED);
   if (ctr)
   {
      BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS);
      BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS_OWN_EYES);
#ifdef HAVE_VIDEO_WINDOWS
      /* The bottom screen is placement's Presentation */
      BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_WINDOWS);
#endif
      if (retro_atomic_load_acquire_int(&ctr->views.fallback))
         BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK);
      /* Both eyes show in 3D mode with the slider up, as
       * ctr_check_3D_slider decides each frame */
      if (     settings
            && settings->uints.video_3ds_display_mode == CTR_VIDEO_MODE_3D
            && *(volatile float*)0x1FF81080 != 0.0f)
         BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS_STEREO);
   }

   return flags;
}

static const video_poke_interface_t ctr_poke_interface = {
   ctr_get_flags,
   ctr_load_texture,
   ctr_unload_texture,
   NULL, /* set_video_mode */
   NULL, /* get_refresh_rate */
   ctr_set_filtering,
   NULL, /* get_video_output_size */
   NULL, /* get_video_output_prev */
   NULL, /* get_video_output_next */
   NULL, /* get_current_framebuffer */
   NULL, /* get_proc_address */
   ctr_set_aspect_ratio,
   ctr_apply_state_changes,
   ctr_set_texture_frame,
   ctr_set_texture_enable,
   ctr_set_osd_msg,
   NULL, /* show_mouse */
   NULL, /* grab_mouse_toggle */
   NULL, /* get_current_shader */
   ctr_get_current_software_framebuffer,
   NULL, /* get_hw_render_interface */
   NULL, /* set_hdr_menu_nits */
   NULL, /* set_hdr_paper_white_nits */
   NULL, /* set_hdr_expand_gamut */
   NULL, /* set_hdr_scanlines */
   NULL, /* set_hdr_subpixel_layout */
   NULL, /* supports_texture_format */
   NULL, /* load_texture_compressed */
   NULL, /* present_last */
   NULL, /* get_last_present_time */
   NULL, /* hw_ring_install */
   NULL, /* hw_ring_fence_new */
   NULL, /* hw_ring_fence_free */
   NULL, /* hw_ring_fence_signal */
   NULL, /* hw_ring_fence_wait */
   NULL, /* hw_ring_capture */
   NULL, /* hw_ring_present_slot */
   NULL, /* hw_ring_context_new */
   NULL, /* hw_ring_context_free */
   NULL, /* hw_ring_framebuffer */
   ctr_update_texture,
   NULL, /* get_swap_interval_cap */
   NULL, /* texture_lend */
   NULL, /* texture_lend_ready */
   NULL, /* get_last_present_wait */
   NULL, /* set_view_count */
   NULL, /* hw_context_destroying */
   NULL, /* get_headset_refresh */
   NULL, /* set_frame_format */
   NULL, /* frame_mem_alloc */
   NULL, /* frame_mem_ready */
   NULL, /* frame_mem_free */
   NULL, /* get_device */
   NULL, /* import_texture */
   NULL, /* get_last_present_sync */
   NULL, /* record_read */
   NULL, /* import_movie_frame */
   ctr_get_menu_framebuffer
};

static void ctr_get_poke_interface(void* data,
      const video_poke_interface_t** iface)
{
   *iface = &ctr_poke_interface;
}

#ifdef HAVE_GFX_WIDGETS
static bool ctr_widgets_enabled(void *data) { return true; }
#endif
static bool ctr_set_shader(void* data,
      enum rarch_shader_type type, const char* path) { return false; }

static font_renderer_t ctr_font =
{
   ctr_font_init,
   ctr_font_free,
   ctr_font_render_msg,
   "ctr",
   ctr_font_get_glyph,
   NULL,                         /* bind_block */
   NULL,                         /* flush_block */
   ctr_font_get_message_width,
   ctr_font_get_line_metrics
};

video_driver_t video_ctr =
{
   ctr_init,
   ctr_frame,
   ctr_set_nonblock_state,
   ctr_alive,
   ctr_focus,
   ctr_suppress_screensaver,
   NULL, /* has_windowed */
   ctr_set_shader,
   ctr_free,
   "ctr",
   NULL, /* set_viewport */
   ctr_set_rotation,
   ctr_viewport_info,
   NULL, /* read_viewport  */
#ifdef HAVE_OVERLAY
   ctr_overlay_interface,
#endif
   ctr_get_poke_interface,
   NULL, /* wrap_type_to_enum */
   NULL, /* shader_load_begin */
   NULL, /* shader_load_step */
#ifdef HAVE_GFX_WIDGETS
   ctr_widgets_enabled,
#endif
   NULL, /* invalidate_hw_render_cache */
   NULL, /* read_viewport_hdr */
   &ctr_font
};

gfx_display_ctx_driver_t gfx_display_ctx_ctr = {
   gfx_display_ctr_draw,
   NULL,                                     /* draw_pipeline          */
   NULL,                                     /* blend_begin            */
   NULL,                                     /* blend_end              */
   NULL,                                     /* get_default_mvp        */
   NULL,                                     /* get_default_vertices   */
   NULL,                                     /* get_default_tex_coords */
   &ctr_font,
   GFX_VIDEO_DRIVER_CTR,
   "ctr",
   true,
   false,
   NULL,
   NULL,
   NULL /* music_upload_row */,
};
