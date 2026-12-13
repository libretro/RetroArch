/* RGUI's camera preview: a turned camera's frame is read turned while
 * it is scaled into the thumbnail, every turn, at the picture's own
 * size and scaled down, for a frame narrower than one vector of picked
 * pixels and one wider. Built against the shipping frontend by
 * build.py, as the thumbnail tests beside it. */
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>

#include "../../../menu/drivers/rgui.c"

#define TURN_MAX_W 40
#define TURN_MAX_H 24
#define TURN_STRIDE 48

static uint8_t  turn_y[TURN_MAX_H * TURN_STRIDE];
static uint8_t  turn_cb[(TURN_MAX_H / 2) * TURN_STRIDE];
static uint8_t  turn_cr[(TURN_MAX_H / 2) * TURN_STRIDE];
static uint32_t turn_rgb[TURN_MAX_H][TURN_MAX_W];
static uint16_t turn_out[TURN_MAX_W * TURN_MAX_H + 2];

/* The source sample the upright picture's (ux, uy) is, for a @w x @h
 * frame turned @rotation degrees clockwise to stand upright */
static void turn_source(unsigned rotation, unsigned w, unsigned h,
      unsigned ux, unsigned uy, unsigned *sx, unsigned *sy)
{
   switch (rotation)
   {
      case 90:  *sx = uy;         *sy = h - 1 - ux; break;
      case 180: *sx = w - 1 - ux; *sy = h - 1 - uy; break;
      case 270: *sx = w - 1 - uy; *sy = ux;         break;
      default:  *sx = ux;         *sy = uy;         break;
   }
}

int main(void)
{
   static const unsigned rotations[4] = { 0, 90, 180, 270 };
   static const unsigned sizes[2][2]  = { { 6, 4 }, { TURN_MAX_W, TURN_MAX_H } };
   rgui_t *rgui = (rgui_t*)calloc(1, sizeof(*rgui));
   struct retro_camera_planar_frame f;
   unsigned size, r, scale, x, y;
   uint32_t seed = 1;

   assert(rgui);
   /* RGB565: each sample's own colour, near enough */
   argb32_to_pixel_platform_format = argb32_to_rgb565;
   for (x = 0; x < sizeof(turn_y); x++)
   {
      seed      = seed * 1103515245u + 12345u;
      turn_y[x] = (uint8_t)(seed >> 16);
   }
   for (x = 0; x < sizeof(turn_cb); x++)
   {
      seed       = seed * 1103515245u + 12345u;
      turn_cb[x] = (uint8_t)(seed >> 16);
      turn_cr[x] = (uint8_t)(seed >> 24);
   }

   for (size = 0; size < 2; size++)
   {
      unsigned w = sizes[size][0], h = sizes[size][1];
      image_yuv_420_to_rgb32(&turn_rgb[0][0], TURN_MAX_W,
            turn_y, TURN_STRIDE, turn_cb, TURN_STRIDE, turn_cr, TURN_STRIDE,
            1, w, h, 0);

      f.planes[0]   = turn_y;  f.strides[0] = TURN_STRIDE;
      f.planes[1]   = turn_cb; f.strides[1] = TURN_STRIDE;
      f.planes[2]   = turn_cr; f.strides[2] = TURN_STRIDE;
      f.chroma_step = 1;
      f.width       = w;
      f.height      = h;
      f.flags       = 0;

      for (r = 0; r < 4; r++)
         for (scale = 1; scale <= 2; scale++)
         {
            bool quarter = rotations[r] == 90 || rotations[r] == 270;
            unsigned uw  = quarter ? h : w;
            unsigned uh  = quarter ? w : h;
            unsigned tw  = uw / scale, th = uh / scale;
            thumbnail_t *t = &rgui->camera_thumbnail;

            f.rotation  = rotations[r];
            t->data     = turn_out + 1;
            t->max_dims = VIDEO_SCALE_PACK(tw, th);
            t->is_valid = false;
            memset(turn_out, 0xa5, sizeof(turn_out));
            rgui_camera_planar(rgui, &f);
            if (     VIDEO_SCALE_W(t->dims) != tw
                  || VIDEO_SCALE_H(t->dims) != th)
               fprintf(stderr, "%ux%u turn %u/%u: %ux%u, expected %ux%u\n",
                     w, h, rotations[r], scale, VIDEO_SCALE_W(t->dims),
                     VIDEO_SCALE_H(t->dims), tw, th);
            assert(t->is_valid && VIDEO_SCALE_W(t->dims) == tw
                  && VIDEO_SCALE_H(t->dims) == th);
            assert(turn_out[0] == 0xa5a5 && turn_out[tw * th + 1] == 0xa5a5);
            for (y = 0; y < th; y++)
               for (x = 0; x < tw; x++)
               {
                  unsigned sx, sy;
                  turn_source(rotations[r], w, h, (x * uw) / tw,
                        (y * uh) / th, &sx, &sy);
                  if (t->data[y * tw + x]
                        != argb32_to_rgb565(turn_rgb[sy][sx]))
                  {
                     fprintf(stderr, "%ux%u turn %u/%u: (%u, %u) is not "
                           "source (%u, %u)\n", w, h, rotations[r], scale,
                           x, y, sx, sy);
                     assert(0);
                  }
               }
         }
   }
   free(rgui->camera_row);
   free(rgui);
   puts("PASS: RGUI reads a turned camera frame turned while it scales it, every turn");
   return 0;
}
