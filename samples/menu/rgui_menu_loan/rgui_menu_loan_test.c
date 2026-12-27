/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rgui_menu_loan_test.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/* RGUI composing its menu frame in memory the video driver lends.
 *
 * The shipping compose, loan and publish functions of
 * menu/drivers/rgui.c (written out by extract.py, which also checks
 * that rgui_render() takes the loan ahead of the background and
 * publishes it at its one exit) run against a stand-in loan that
 * hands out a buffer full of garbage, different on every loan, at a
 * padded pitch with a canary in the padding. Each frame is composed
 * the way rgui_render() does - loan, background, drawing, publish -
 * and set_texture is called after it as the runloop does.
 *
 * A frame composed in a loan must equal, row for row, the same frame
 * composed in RGUI's own buffer: nothing of the garbage survives (no
 * read of earlier contents), every row lands at the loan's pitch and
 * the padding is never written. RGUI's own buffer does not hold a
 * frame that went out from a loan, so set_texture must not publish it
 * again; it asks for the next render instead. A loan is not taken when
 * the frame would not cover every pixel or is upscaled from RGUI's own
 * buffer, and an unusable pitch falls back to the own buffer. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <limits.h>

#include <boolean.h>
#include <retro_inline.h>
#include <retro_math.h>
#include <gfx/video_defines.h>
#include "gfx/bitmapfont.h"

#define PATH_MAX_LENGTH 64
#define RGUI_UPSCALE_NONE 0
#define RGUI_UPSCALE_AUTO 1
#define GFX_DISP_FLAG_FB_DIRTY (1 << 2)

#define W 40
#define H 24
#define PAD_PIXELS 11
#define CANARY 0x5aa5

typedef struct
{
   unsigned flags;
   unsigned framebuf_dims;
} gfx_display_t;

typedef struct
{
   struct
   {
      unsigned menu_rgui_internal_upscale_level;
   } uints;
} settings_t;

typedef struct
{
   void (*set_texture_frame)(void *data, const void *frame, bool rgb32,
         unsigned dims, float alpha);
} video_poke_interface_t;

typedef struct
{
   void *data;
   const video_poke_interface_t *poke;
} video_driver_state_t;

struct rgui_tag;
typedef struct rgui_tag rgui_t;

static gfx_display_t display;
static settings_t settings;
static video_driver_state_t video_st;

static gfx_display_t *disp_get_ptr(void) { return &display; }
static settings_t *config_get_ptr(void) { return &settings; }
static video_driver_state_t *video_state_get_ptr(void) { return &video_st; }
static int menu_driver_media_startup_token(void) { return 0; }
/* The viewport: four times the menu unless a test sets it */
static unsigned viewport_dims = VIDEO_SCALE_PACK(W * 4, H * 4);
static bool video_driver_get_viewport_info(struct video_viewport *vp)
{
   vp->dims = viewport_dims;
   return true;
}
#define configuration_set_uint(s, field, value) ((field) = (value))

/* The stand-in loan: fresh garbage every time, then a canary in the
 * padding of each row */
static uint16_t *loan_mem;
static size_t loan_pitch;
static unsigned loans, loan_seed;
static bool loan_offer;

static void *video_driver_get_menu_framebuffer(unsigned dims, bool rgb32,
      size_t *pitch)
{
   unsigned x, y;
   size_t stride = loan_pitch / sizeof(uint16_t);
   if (!loan_offer || rgb32 || !pitch
         || dims != VIDEO_SCALE_PACK(W, H))
      return NULL;
   loans++;
   loan_seed = loan_seed * 1103515245u + 12345u;
   for (y = 0; y < H; y++)
      for (x = 0; x < stride; x++)
         loan_mem[y * stride + x] = (x < W)
            ? (uint16_t)((loan_seed >> 8) + x * 31 + y * 17)
            : CANARY;
   *pitch = loan_pitch;
   return loan_mem;
}

/* RGUI's blocks: which was let go of last, and how many were */
static const void *freed;
static unsigned frees;
static void memalign_free(void *ptr)
{
   freed = ptr;
   frees++;
}

/* What the driver was handed */
static const void *published;
static unsigned publishes;
static bool freed_shown;
static uint16_t shown[W * H];

static void mock_set_texture_frame(void *data, const void *frame,
      bool rgb32, unsigned dims, float alpha)
{
   unsigned y;
   size_t stride = (frame == loan_mem)
      ? loan_pitch / sizeof(uint16_t) : W;
   (void)data; (void)alpha;
   /* What it has is there until it is handed the next */
   if (published && published == freed)
      freed_shown = true;
   published = frame;
   publishes++;
   /* An upscaled frame is not looked at */
   if (rgb32 || dims != VIDEO_SCALE_PACK(W, H))
      return;
   for (y = 0; y < H; y++)
      memcpy(shown + y * W, (const uint16_t*)frame + y * stride,
            W * sizeof(uint16_t));
}

#include "rgui_menu_loan_test_types.inc"

struct rgui_tag
{
   uint16_t *upscale_line;
   uint16_t *fb_arena;
   uint16_t *fb_arena_shown;
   frame_buf_t frame_buf;
   frame_buf_t background_buf;
   frame_buf_t upscale_buf;
   thumbnail_t fs_thumbnail;
   thumbnail_t mini_thumbnail;
   thumbnail_t mini_left_thumbnail;
   uint32_t thumbnail_queue_size;
   char media_requested_path[PATH_MAX_LENGTH];
   struct { unsigned status; } media_gpu;
   struct
   {
      bitmapfont_lut_t *regular;
   } fonts;
   struct
   {
      uint16_t shadow_color;
      uint16_t ss_bg_color;
      uint16_t border_dark_color;
      uint16_t border_light_color;
      uint16_t bg_dark_color;
      uint16_t normal_color;
   } colors;
   /* The full-screen thumbnail fills the framebuffer when the media
    * controls hide the status bars: zeroed, they stay shown */
   struct
   {
      struct
      {
         bool statusbars_hidden;
         unsigned image_zoom;
         float pan_x, pan_y;
      } controls;
   } media;
   unsigned upscale_line_width;
   unsigned upscale_map_src_width;
   unsigned upscale_map_width;
   uint32_t flags;
};

#define MSG_NO_THUMBNAIL_AVAILABLE 0
#define MSG_UNABLE_TO_DISPLAY_IMAGE 1
#define GFX_THUMBNAIL_STATUS_MISSING 1
struct menu_state;
static struct menu_state *menu_state_get_ptr(void) { return NULL; }
static bool menu_media_selected_is_image(const struct menu_state *menu)
{
   (void)menu;
   return false;
}
static const char *msg_hash_to_str(int msg) { (void)msg; return ""; }
static void rgui_render_messagebox(rgui_t *rgui, const char *message,
      bool heading, unsigned fb_dims)
{
   (void)rgui; (void)message; (void)heading; (void)fb_dims;
}

#include "rgui_menu_loan_test_functions.inc"

static unsigned failures;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL line %u: %s\n", \
   (unsigned)__LINE__, #x); failures++; } } while (0)

/* One rgui_render() redraw: loan, background, the drawing, publish;
 * then set_texture, as the runloop calls it */
static void compose(rgui_t *rgui, const char *text, bool thumbnail)
{
   uint16_t *own_frame = rgui->frame_buf.data;
   size_t fb_pitch     = (size_t)W * sizeof(uint16_t);
   bool lent           = rgui_frame_loan(rgui, display.framebuf_dims,
         fb_pitch, settings.uints.menu_rgui_internal_upscale_level);

   rgui_render_background(rgui, display.framebuf_dims, fb_pitch);
   if (!(rgui->flags & RGUI_FLAG_SHOW_SCREENSAVER))
   {
      rgui_render_border(rgui, rgui->frame_buf.data,
            rgui->frame_buf.stride, display.framebuf_dims);
      rgui_fill_rect(rgui->frame_buf.data, rgui->frame_buf.stride,
            display.framebuf_dims, 13, 3, 9, 7, 0x1111, 0x2222, true);
      rgui_fill_rect(rgui->frame_buf.data, rgui->frame_buf.stride,
            display.framebuf_dims, 30, 15, 20, 20, 0x3333, 0x4444, false);
      rgui_color_rect(rgui->frame_buf.data, rgui->frame_buf.stride,
            display.framebuf_dims, 2, 20, 50, 2, 0x5555);
      if (thumbnail)
         rgui_render_fs_thumbnail(rgui, display.framebuf_dims);
      rgui_blit_line_regular(rgui, 1, 1, text, 0x6666, 0x7777);
      rgui_blit_line_regular_shadow(rgui, 3, 12, text, 0x8888, 0x9999);
   }
   display.flags |= GFX_DISP_FLAG_FB_DIRTY;

   if (lent)
      rgui_frame_loan_publish(rgui, &display, own_frame);
   else
      rgui->flags &= ~RGUI_FLAG_FB_LENT;

   rgui_set_texture(rgui);
}

static bool canaries_intact(void)
{
   unsigned x, y;
   size_t stride = loan_pitch / sizeof(uint16_t);
   for (y = 0; y < H; y++)
      for (x = W; x < stride; x++)
         if (loan_mem[y * stride + x] != CANARY)
            return false;
   return true;
}

static bool own_restored(const rgui_t *rgui, const uint16_t *own)
{
   return rgui->frame_buf.data == own && rgui->frame_buf.stride == W;
}

int main(void)
{
   static uint16_t own[W * H], background[W * H], thumb[16 * 8];
   static uint16_t ref_a[W * H], ref_b[W * H], ref_ss[W * H];
   static uint16_t rows[RGUI_NUM_FONT_GLYPHS_REGULAR * FONT_HEIGHT];
   bitmapfont_lut_t font;
   video_poke_interface_t poke;
   rgui_t rgui;
   unsigned i, before;

   /* Each glyph its own row masks; pixels everywhere distinct */
   for (i = 0; i < sizeof(rows) / sizeof(rows[0]); i++)
      rows[i] = (uint16_t)((i * 7 + 3) & 0x1f);
   for (i = 0; i < W * H; i++)
      background[i] = (uint16_t)(0x0100 + i);
   for (i = 0; i < 16 * 8; i++)
      thumb[i] = (uint16_t)(0xa000 + i);
   memset(&font, 0, sizeof(font));
   font.rows = rows;

   memset(&rgui, 0, sizeof(rgui));
   rgui.fonts.regular             = &font;
   rgui.frame_buf.data            = own;
   rgui.frame_buf.width           = W;
   rgui.frame_buf.height          = H;
   rgui.frame_buf.stride          = W;
   rgui.background_buf.data       = background;
   rgui.background_buf.width      = W;
   rgui.background_buf.height     = H;
   rgui.background_buf.stride     = W;
   rgui.fs_thumbnail.data         = thumb;
   rgui.fs_thumbnail.dims         = VIDEO_SCALE_PACK(16, 8);
   rgui.fs_thumbnail.is_valid     = true;
   rgui.colors.shadow_color       = 0x0a0a;
   rgui.colors.ss_bg_color        = 0x0b0b;
   rgui.colors.border_dark_color  = 0x0c0c;
   rgui.colors.border_light_color = 0x0d0d;
   rgui.colors.bg_dark_color      = 0x0e0e;
   rgui.colors.normal_color       = 0x0f0f;
   rgui.flags                     = RGUI_FLAG_SHADOW_ENABLE
                                  | RGUI_FLAG_BORDER_THICKNESS;

   poke.set_texture_frame = mock_set_texture_frame;
   video_st.poke          = &poke;
   video_st.data          = &rgui;
   display.framebuf_dims  = VIDEO_SCALE_PACK(W, H);

   loan_pitch = (W + PAD_PIXELS) * sizeof(uint16_t);
   loan_mem   = (uint16_t*)malloc(loan_pitch * H);
   if (!loan_mem)
      return 1;

   /* References, composed in RGUI's own buffer */
   loan_offer = false;
   compose(&rgui, "FrmA", false);
   CHECK(publishes == 1 && published == own);
   memcpy(ref_a, shown, sizeof(ref_a));
   compose(&rgui, "OthB", true);
   CHECK(publishes == 2 && published == own);
   memcpy(ref_b, shown, sizeof(ref_b));
   CHECK(memcmp(ref_a, ref_b, sizeof(ref_a)));
   rgui.flags |= RGUI_FLAG_SHOW_SCREENSAVER;
   compose(&rgui, "", false);
   memcpy(ref_ss, shown, sizeof(ref_ss));
   rgui.flags &= ~RGUI_FLAG_SHOW_SCREENSAVER;
   /* RGUI's own buffer holds the screensaver frame from here on */

   /* Lent at a padded pitch: published in place, once, equal to the
    * reference, padding untouched, own buffer back in frame_buf */
   loan_offer = true;
   before     = publishes;
   compose(&rgui, "OthB", true);
   CHECK(loans == 1);
   CHECK(publishes == before + 1 && published == loan_mem);
   CHECK(!memcmp(shown, ref_b, sizeof(ref_b)));
   CHECK(canaries_intact());
   CHECK(own_restored(&rgui, own));
   CHECK(rgui.flags & RGUI_FLAG_FB_LENT);
   CHECK(!(display.flags & GFX_DISP_FLAG_FB_DIRTY));

   /* The next loan holds other garbage: the frame is the same */
   before = publishes;
   compose(&rgui, "FrmA", false);
   CHECK(loans == 2);
   CHECK(publishes == before + 1 && published == loan_mem);
   CHECK(!memcmp(shown, ref_a, sizeof(ref_a)));
   CHECK(canaries_intact());

   /* Asked to publish again (a new driver, a dirty flag from outside):
    * the own buffer does not hold Frame A, so nothing goes out and the
    * next render composes it */
   before         = publishes;
   rgui.flags    &= ~RGUI_FLAG_FORCE_REDRAW;
   display.flags |= GFX_DISP_FLAG_FB_DIRTY;
   rgui_set_texture(&rgui);
   CHECK(publishes == before);
   CHECK(rgui.flags & RGUI_FLAG_FORCE_REDRAW);
   CHECK(!(display.flags & GFX_DISP_FLAG_FB_DIRTY));
   CHECK(own_restored(&rgui, own));

   /* Screensaver: filled, not copied, at the loan's pitch */
   rgui.flags |= RGUI_FLAG_SHOW_SCREENSAVER;
   compose(&rgui, "", false);
   CHECK(published == loan_mem && !memcmp(shown, ref_ss, sizeof(ref_ss)));
   CHECK(canaries_intact());
   rgui.flags &= ~RGUI_FLAG_SHOW_SCREENSAVER;

   /* A tight loan */
   loan_pitch = W * sizeof(uint16_t);
   compose(&rgui, "OthB", true);
   CHECK(published == loan_mem && !memcmp(shown, ref_b, sizeof(ref_b)));
   CHECK(own_restored(&rgui, own));

   /* A pitch of no whole pixels: the own buffer is composed and
    * published, and it holds the frame again */
   loan_pitch = W * sizeof(uint16_t) + 3;
   before     = loans;
   compose(&rgui, "FrmA", false);
   CHECK(loans == before + 1);
   CHECK(published == own && !memcmp(shown, ref_a, sizeof(ref_a)));
   CHECK(!(rgui.flags & RGUI_FLAG_FB_LENT));
   display.flags |= GFX_DISP_FLAG_FB_DIRTY;
   before         = publishes;
   rgui_set_texture(&rgui);
   CHECK(publishes == before + 1 && published == own);
   CHECK(!memcmp(shown, ref_a, sizeof(ref_a)));
   loan_pitch = (W + PAD_PIXELS) * sizeof(uint16_t);

   /* Upscaled from the own buffer: no loan for the frame itself */
   settings.uints.menu_rgui_internal_upscale_level = 2;
   before = loans;
   compose(&rgui, "OthB", true);
   CHECK(loans == before);
   CHECK(published != own && published != loan_mem);
   CHECK(!memcmp(own, ref_b, sizeof(ref_b)));
   CHECK(!(rgui.flags & RGUI_FLAG_FB_LENT));

   /* Upscaling set, the viewport no bigger than the menu: published at
    * its own size, so composed in the loan */
   viewport_dims = VIDEO_SCALE_PACK(W, H);
   before        = loans;
   compose(&rgui, "OthC", true);
   CHECK(loans == before + 1 && published == loan_mem);
   CHECK(rgui.flags & RGUI_FLAG_FB_LENT);
   /* and one wider than the menu: upscaled from the own buffer again */
   viewport_dims = VIDEO_SCALE_PACK(W + 1, H);
   before        = loans;
   compose(&rgui, "OthB", true);
   CHECK(loans == before);
   CHECK(published != own && published != loan_mem);
   viewport_dims = VIDEO_SCALE_PACK(W * 4, H * 4);
   settings.uints.menu_rgui_internal_upscale_level = RGUI_UPSCALE_NONE;

   /* Nothing to cover the frame with: no loan, whatever is drawn */
   rgui.background_buf.data = NULL;
   before                    = loans;
   CHECK(!rgui_frame_loan(&rgui, display.framebuf_dims,
         W * sizeof(uint16_t), RGUI_UPSCALE_NONE));
   CHECK(loans == before);
   rgui.background_buf.data = background;

   /* A frame of another size than the menu's own: no loan */
   rgui.frame_buf.width = W - 2;
   CHECK(!rgui_frame_loan(&rgui, display.framebuf_dims,
         W * sizeof(uint16_t), RGUI_UPSCALE_NONE));
   CHECK(loans == before);
   rgui.frame_buf.width = W;

   /* Zoom and pan a thumbnail directly into a padded loan. */
   loan_offer = false;
   rgui.media.controls.statusbars_hidden = true;
   rgui.media.controls.image_zoom = 2;
   rgui.media.controls.pan_x = 1.0f;
   rgui.media.controls.pan_y = -1.0f;
   compose(&rgui, "", true);
   CHECK(published == own);
   CHECK(shown[0] == thumb[3 * 16]);
   memcpy(ref_a, shown, sizeof(ref_a));
   loan_offer = true;
   compose(&rgui, "", true);
   CHECK(published == loan_mem && !memcmp(shown, ref_a, sizeof(ref_a)));
   CHECK(canaries_intact());
   CHECK(own_restored(&rgui, own));

   /* RGUI at another size: what was published is let go of only once the
    * next frame is, and a block replaced before that at once */
   loan_offer    = false;
   compose(&rgui, "", true);
   CHECK(published == own && !frees);
   rgui.fb_arena = own;
   rgui_buffers_replace(&rgui);
   CHECK(!frees && !rgui.fb_arena && !rgui.frame_buf.data);
   rgui.fb_arena = ref_b;
   rgui_buffers_replace(&rgui);
   CHECK(frees == 1 && freed == ref_b);
   rgui.fb_arena = ref_ss;
   rgui_set_texture_frame(&rgui, &video_st, ref_ss, false,
         display.framebuf_dims, 1.0f);
   CHECK(published == ref_ss && !freed_shown);
   CHECK(frees == 2 && freed == own && !rgui.fb_arena_shown);

   free(rgui.upscale_buf.data);
   free(rgui.upscale_line);
   free(loan_mem);
   if (failures)
   {
      fprintf(stderr, "rgui_menu_loan: %u failure(s)\n", failures);
      return 1;
   }
   puts("rgui_menu_loan: OK");
   return 0;
}
