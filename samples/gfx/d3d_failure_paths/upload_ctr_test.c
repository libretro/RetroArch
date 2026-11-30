/* The 3DS texture uploads and the state-thumbnail copy, their shipping
 * functions against a stand-in linear heap and transfer engine: a load,
 * an in-place update and an overlay page swizzle on the CPU straight
 * into the texture, byte for byte as the per-pixel layout says, queue
 * no transfer and keep no staging buffer; an overlay page that cannot
 * be had leaves only what ctr_free_overlay frees; the thumbnail is one
 * tiled-to-tiled copy of the frame's texture, whole tile rows. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <boolean.h>
#include <formats/image.h>
#include "gfx/video_defines.h"


typedef uint32_t u32;
typedef uint64_t u64;
typedef int16_t  s16;

#define CTRGU_RGBA8  0
#define CTRGU_RGB565 2
#define CTR_TOP_FRAMEBUFFER_WIDTH  400
#define CTR_TOP_FRAMEBUFFER_HEIGHT 240
#define CTR_TEXTURE_STATE_THUMBNAIL 1
#define CTR_TEXTURE_LAST 2

enum video_texture_update
{
   VIDEO_TEXTURE_UPDATE_REFUSED = 0,
   VIDEO_TEXTURE_UPDATE_DONE,
   VIDEO_TEXTURE_UPDATE_DROPPED
};

/* The linear heap: every block is tracked, a free of anything not live
 * fails the run, and the Nth allocation can be made to fail */
#define LIVE_MAX 64
static void    *live[LIVE_MAX];
static unsigned live_count;
static unsigned allocs;
static unsigned fail_at;

static void *linearAlloc(size_t size)
{
   unsigned i;
   void *p;
   if (fail_at && ++allocs == fail_at)
      return NULL;
   if (!(p = malloc(size)))
      return NULL;
   for (i = 0; i < LIVE_MAX; i++)
      if (!live[i])
      {
         live[i] = p;
         live_count++;
         return p;
      }
   abort();
   return NULL;
}

static void linearFree(void *p)
{
   unsigned i;
   if (!p)
      return;
   for (i = 0; i < LIVE_MAX; i++)
      if (live[i] == p)
      {
         live[i] = NULL;
         live_count--;
         free(p);
         return;
      }
   fprintf(stderr, "FAIL: linearFree of a block not live\n");
   exit(1);
}

static void vramFree(void *p) { linearFree(p); }  /* a VRAM texture is freed through it */
static u32 linearSpaceFree(void) { return 64u << 20; }
static void GSPGPU_FlushDataCache(const void *p, u32 size) { (void)p; (void)size; }

static const void *inval_addr;
static u32         inval_size;
static void GSPGPU_InvalidateDataCache(const void *p, u32 size)
{
   inval_addr = p;
   inval_size = size;
}

/* The transfer engine: what was queued */
static unsigned    copies;
static const void *copy_src;
static void       *copy_dst;
static int copy_src_w, copy_src_h, copy_src_fmt, copy_dst_w, copy_dst_fmt;
static bool copy_src_tiled, copy_dst_tiled, copy_after_inval;
static int ctrGuCopyImage(bool queued,
      const void *src, int src_w, int src_h, int src_fmt, bool src_is_tiled,
      void *dst, int dst_w, int dst_fmt, bool dst_is_tiled)
{
   copies++;
   copy_src = src; copy_src_w = src_w; copy_src_h = src_h;
   copy_src_fmt = src_fmt; copy_src_tiled = src_is_tiled;
   copy_dst = dst; copy_dst_w = dst_w; copy_dst_fmt = dst_fmt;
   copy_dst_tiled = dst_is_tiled;
   copy_after_inval = (inval_addr == dst);
   return queued ? 0 : 0;
}

static unsigned next_pow2(unsigned v)
{
   unsigned p = 1;
   while (p < v)
      p <<= 1;
   return p;
}

#include "upload_types.inc"

typedef struct
{
   struct ctr_overlay_data        *overlay;
   struct ctr_bottom_texture_data *bottom_textures;
   void                           *texture_swizzled;
   unsigned overlays;
   video_views_rect_t overlay_rect;
   unsigned overlay_fb_dims;
   bool overlay_borrowed;
   bool ppf_event_pending;
   bool render_state_from_png_file;
   bool state_capture_pending;
   bool rgb32;
} ctr_video_t;

#include "upload.inc"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %u: %s\n", \
   (unsigned)__LINE__, #x); return 1; } } while (0)

static uint32_t seed = 1;
static uint32_t rnd(void) { seed = seed * 1103515245u + 12345u; return seed; }

static void image_make(struct texture_image *ti, unsigned w, unsigned h)
{
   unsigned i;
   memset(ti, 0, sizeof(*ti));
   ti->width  = w;
   ti->height = h;
   ti->pixels = (uint32_t*)malloc(w * h * sizeof(uint32_t));
   for (i = 0; i < w * h; i++)
      ti->pixels[i] = rnd() ^ (rnd() << 16);
}

/* The texture @ti makes, by the per-pixel swizzle and the ARGB to RGBA
 * byte move written out field by field */
static int image_matches(const struct texture_image *ti,
      const uint32_t *tex, unsigned tex_w)
{
   unsigned i, j;
   for (j = 0; j < ti->height; j++)
      for (i = 0; i < ti->width; i++)
      {
         uint32_t s = ti->pixels[j * ti->width + i];
         uint32_t want =
              ((s << 8) & 0xFF000000)
            | ((s << 8) & 0x00FF0000)
            | ((s << 8) & 0x0000FF00)
            | ((s >> 24) & 0x000000FF);
         if (tex[ctrgu_swizzle_coords(i, j, tex_w)] != want)
            return 0;
      }
   return 1;
}

int main(void)
{
   static const unsigned sizes[][2] = {
      {1, 1}, {7, 5}, {8, 8}, {9, 8}, {8, 9}, {31, 33}, {32, 32},
      {33, 31}, {64, 64}, {100, 37}, {320, 240}, {400, 240}, {257, 129}
   };
   unsigned s, i, fail;
   ctr_video_t ctr;
   struct texture_image ti, other;
   struct ctr_bottom_texture_data bottom[CTR_TEXTURE_LAST];

   memset(&ctr, 0, sizeof(ctr));

   /* Loads: swizzled in place, no transfer, nothing kept but the texture */
   for (s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++)
   {
      uintptr_t id;
      ctr_texture_t *tex;
      image_make(&ti, sizes[s][0], sizes[s][1]);
      id  = ctr_load_texture(&ctr, &ti, false, TEXTURE_FILTER_LINEAR);
      tex = (ctr_texture_t*)id;
      CHECK(tex && tex->data);
      CHECK(tex->width == next_pow2(ti.width) && tex->height == next_pow2(ti.height));
      CHECK(tex->active_width == ti.width && tex->active_height == ti.height);
      CHECK(image_matches(&ti, (const uint32_t*)tex->data, tex->width));
      CHECK(copies == 0 && live_count == 1 && !ctr.ppf_event_pending);

      /* An update lands in place, even with a frame's transfer queued */
      free(ti.pixels);
      image_make(&ti, sizes[s][0], sizes[s][1]);
      ctr.ppf_event_pending = true;
      CHECK(ctr_update_texture(&ctr, id, &ti, false) == VIDEO_TEXTURE_UPDATE_DONE);
      CHECK(image_matches(&ti, (const uint32_t*)tex->data, tex->width));
      ctr.ppf_event_pending = false;
      image_make(&other, sizes[s][0] + 1, sizes[s][1]);
      CHECK(ctr_update_texture(&ctr, id, &other, false) == VIDEO_TEXTURE_UPDATE_REFUSED);
      free(other.pixels);
      CHECK(copies == 0 && live_count == 1);

      ctr_unload_texture(&ctr, false, id);
      CHECK(live_count == 0);
      free(ti.pixels);
   }

   /* An overlay page: swizzled in place like a load */
   {
      struct texture_image pages[3];
      for (i = 0; i < 3; i++)
         image_make(&pages[i], sizes[4 + i * 3][0], sizes[4 + i * 3][1]);
      CHECK(ctr_overlay_load(&ctr, pages, 3));
      CHECK(ctr.overlays == 3 && copies == 0 && !ctr.ppf_event_pending);
      for (i = 0; i < 3; i++)
         CHECK(image_matches(&pages[i],
               (const uint32_t*)ctr.overlay[i].texture.data,
               ctr.overlay[i].texture.width));
      CHECK(live_count == 6);
      ctr_free_overlay(&ctr);
      CHECK(live_count == 0 && !ctr.overlay && !ctr.overlays);

      /* Each allocation in turn fails: the load says so, and what it
       * made goes with ctr_free_overlay */
      for (fail = 1; fail <= 6; fail++)
      {
         allocs  = 0;
         fail_at = fail;
         CHECK(!ctr_overlay_load(&ctr, pages, 3));
         fail_at = 0;
         ctr_free_overlay(&ctr);
         CHECK(live_count == 0 && !ctr.overlay && !ctr.overlays);
      }

      CHECK(ctr_overlay_load(&ctr, pages, 0) && !ctr.overlay);
      CHECK(!ctr_overlay_load(&ctr, NULL, 2));
      ctr_free_overlay(&ctr);
      CHECK(live_count == 0 && copies == 0);
      for (i = 0; i < 3; i++)
         free(pages[i].pixels);
   }

   /* The state thumbnail: whole tile rows of the frame's texture, tiled
    * to tiled, the CPU's lines over the destination dropped first */
   {
      ctr_texture_t thumb;
      memset(bottom, 0, sizeof(bottom));
      memset(&thumb, 0, sizeof(thumb));
      thumb.width          = 512;
      thumb.height         = 512;
      thumb.active_width   = 256;
      thumb.active_height  = 225;
      thumb.data           = malloc(512 * 512 * 4);
      bottom[CTR_TEXTURE_STATE_THUMBNAIL].texture = (uintptr_t)&thumb;
      ctr.bottom_textures  = bottom;
      ctr.texture_swizzled = malloc(512 * 512 * 4);

      ctr.rgb32 = false;
      ctr.state_capture_pending = true;
      ctr_state_thumbnail_copy(&ctr);
      CHECK(!ctr.state_capture_pending && copies == 1);
      CHECK(copy_src == ctr.texture_swizzled && copy_dst == thumb.data);
      CHECK(copy_src_w == 512 && copy_src_h == 232 && copy_dst_w == 512);
      CHECK(copy_src_tiled && copy_dst_tiled);
      CHECK(copy_src_fmt == CTRGU_RGB565 && copy_dst_fmt == CTRGU_RGB565);
      CHECK(copy_after_inval && inval_size == 512 * 232 * 2);

      ctr.rgb32 = true;
      thumb.active_height = 512;
      ctr.state_capture_pending = true;
      ctr_state_thumbnail_copy(&ctr);
      CHECK(copies == 2 && copy_src_h == 512 && copy_src_fmt == CTRGU_RGBA8);
      CHECK(inval_size == 512 * 512 * 4);

      /* A thumbnail read from its file is not the frame's */
      ctr.render_state_from_png_file = true;
      ctr.state_capture_pending = true;
      ctr_state_thumbnail_copy(&ctr);
      CHECK(!ctr.state_capture_pending && copies == 2);
      ctr.render_state_from_png_file = false;

      bottom[CTR_TEXTURE_STATE_THUMBNAIL].texture = 0;
      ctr.state_capture_pending = true;
      ctr_state_thumbnail_copy(&ctr);
      CHECK(!ctr.state_capture_pending && copies == 2);

      free(thumb.data);
      free(ctr.texture_swizzled);
   }

   printf("upload_ctr: OK\n");
   return 0;
}
