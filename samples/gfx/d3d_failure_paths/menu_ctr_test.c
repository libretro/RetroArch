/* The 3DS menu texture, its shipping functions against stand-ins for
 * the GPU cache and the transfer engine: RGUI is lent the texture's own
 * linear memory, at its pitch, for a 16-bit frame that fits (never a
 * 32-bit one or a larger one), and a frame drawn there is published
 * without a copy; another frame is copied in row by row. Either way
 * only the frame's rows, whole 8-row tiles of them, are flushed and
 * swizzled, and its quads are centred on each screen, scaled down to
 * fit. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <boolean.h>
#include <gfx/video_defines.h>

typedef int16_t s16;
typedef uint32_t u32;
#define CTRGU_RGBA4444 4

/* The cache and the transfer engine */
static size_t flushed;
static int copied_rows, copied_w;
static const void *copied_src;
static void GSPGPU_FlushDataCache(const void *p, u32 size) { flushed = size; }
static int ctrGuCopyImage(bool queued, const void *src, int src_w, int src_h,
      int src_fmt, bool src_tiled, void *dst, int dst_w, int dst_fmt,
      bool dst_tiled)
{
   copied_src  = src;
   copied_w    = src_w;
   copied_rows = src_h;
   return 0;
}

#include "menu_types.inc"

typedef struct
{
   struct
   {
      void *texture_linear;
      void *texture_swizzled;
      ctr_vertex_t *frame_coords;
      int texture_width;
      int texture_height;
   } menu;
   bool menu_texture_frame_enable;
} ctr_video_t;

#include "menu.inc"

static unsigned failures;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %u: %s\n", \
   (unsigned)__LINE__, #x); failures++; } } while (0)
#define QUAD(q, a, b, c, d) \
   ((q)->x0 == (a) && (q)->y0 == (b) && (q)->x1 == (c) && (q)->y1 == (d))

int main(void)
{
   static uint16_t linear[512 * 512];
   static uint16_t own[480 * 240];
   ctr_vertex_t coords[2];
   ctr_video_t ctr;
   size_t pitch = 0;
   uint16_t *lent;

   memset(&ctr, 0, sizeof(ctr));
   ctr.menu.texture_linear = linear;
   ctr.menu.frame_coords   = coords;
   ctr.menu.texture_width  = 512;
   ctr.menu.texture_height = 512;

   /* Lent: 16-bit, fitting the texture */
   lent = (uint16_t*)ctr_get_menu_framebuffer(&ctr, false,
         VIDEO_SCALE_PACK(320, 240), &pitch);
   CHECK(lent == linear && pitch == 512 * 2);
   CHECK(!ctr_get_menu_framebuffer(&ctr, true,
         VIDEO_SCALE_PACK(320, 240), &pitch));
   CHECK(!ctr_get_menu_framebuffer(&ctr, false,
         VIDEO_SCALE_PACK(640, 240), &pitch));
   CHECK(!ctr_get_menu_framebuffer(&ctr, false,
         VIDEO_SCALE_PACK(320, 600), &pitch));

   /* Drawn in place: published as it is, only its rows uploaded */
   lent[0] = 0x1234;
   lent[512 * 239 + 319] = 0x5678;
   memset(linear + 512 * 240, 0xAA, 512 * 2);
   ctr_set_texture_frame(&ctr, lent, false, VIDEO_SCALE_PACK(320, 240), 1.0f);
   CHECK(linear[0] == 0x1234 && linear[512 * 239 + 319] == 0x5678);
   CHECK(linear[512 * 240] == 0xAAAA);
   CHECK(ctr.menu_texture_frame_enable);
   CHECK(flushed == 512 * 240 * 2);
   CHECK(copied_src == linear && copied_w == 512 && copied_rows == 240);
   CHECK(QUAD(&coords[0], 40, 0, 360, 240));
   CHECK(QUAD(&coords[1], 0, 0, 320, 240));

   /* Its own buffer: copied in at the texture's pitch; rows rounded up
    * to whole tiles */
   memset(own, 0, sizeof(own));
   own[0]           = 0x0101;
   own[320 * 2 + 5] = 0x0202;
   ctr_set_texture_frame(&ctr, own, false, VIDEO_SCALE_PACK(320, 3), 1.0f);
   CHECK(linear[0] == 0x0101 && linear[512 * 2 + 5] == 0x0202);
   CHECK(flushed == 512 * 8 * 2 && copied_rows == 8);

   /* Wider than the top screen: scaled down to fit each */
   ctr_set_texture_frame(&ctr, own, false, VIDEO_SCALE_PACK(480, 240), 1.0f);
   CHECK(QUAD(&coords[0], 0, 20, 400, 220));
   CHECK(QUAD(&coords[1], 0, 40, 320, 200));
   CHECK(coords[0].u1 == 480 && coords[0].v1 == 240);

   if (failures)
      return 1;
   puts("menu_ctr: OK");
   return 0;
}
