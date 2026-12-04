/* RGUI's camera preview: a turned camera's frame is read turned while
 * it is scaled into the thumbnail, every turn, at the picture's own
 * size and scaled down. Built against the shipping frontend by
 * build.py, as the thumbnail tests beside it. */
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>

#include "../../../menu/drivers/rgui.c"

#define TURN_W 6
#define TURN_H 4

static uint8_t  turn_y[TURN_H * 8];
static uint8_t  turn_cb[(TURN_H / 2) * 4];
static uint8_t  turn_cr[(TURN_H / 2) * 4];
static uint32_t turn_rgb[TURN_H][TURN_W];
static uint16_t turn_out[TURN_W * TURN_H + 2];

/* The source sample the upright picture's (ux, uy) is, turned
 * @rotation degrees clockwise to stand upright */
static void turn_source(unsigned rotation, unsigned ux, unsigned uy,
      unsigned *sx, unsigned *sy)
{
   switch (rotation)
   {
      case 90:  *sx = uy;              *sy = TURN_H - 1 - ux; break;
      case 180: *sx = TURN_W - 1 - ux; *sy = TURN_H - 1 - uy; break;
      case 270: *sx = TURN_W - 1 - uy; *sy = ux;              break;
      default:  *sx = ux;              *sy = uy;              break;
   }
}

int main(void)
{
   static const unsigned rotations[4] = { 0, 90, 180, 270 };
   rgui_t *rgui = (rgui_t*)calloc(1, sizeof(*rgui));
   struct retro_camera_planar_frame f;
   unsigned r, scale, x, y;

   assert(rgui);
   /* RGB565: every luma step below lands on its own value */
   argb32_to_pixel_platform_format = argb32_to_rgb565;
   for (y = 0; y < TURN_H; y++)
      for (x = 0; x < 8; x++)
         turn_y[y * 8 + x] = (uint8_t)(16 + (y * TURN_W + x) * 9);
   for (x = 0; x < sizeof(turn_cb); x++)
   {
      turn_cb[x] = (uint8_t)(100 + x * 7);
      turn_cr[x] = (uint8_t)(150 - x * 5);
   }
   for (y = 0; y < TURN_H; y++)
      image_yuv_420_to_rgb32(turn_rgb[y], TURN_W,
            turn_y + y * 8, 8, turn_cb + (y >> 1) * 4, 4,
            turn_cr + (y >> 1) * 4, 4, 1, TURN_W, 1, 0);

   f.planes[0]   = turn_y;  f.strides[0] = 8;
   f.planes[1]   = turn_cb; f.strides[1] = 4;
   f.planes[2]   = turn_cr; f.strides[2] = 4;
   f.chroma_step = 1;
   f.width       = TURN_W;
   f.height      = TURN_H;
   f.flags       = 0;

   for (r = 0; r < 4; r++)
      for (scale = 1; scale <= 2; scale++)
      {
         bool quarter = rotations[r] == 90 || rotations[r] == 270;
         unsigned uw  = quarter ? TURN_H : TURN_W;
         unsigned uh  = quarter ? TURN_W : TURN_H;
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
            fprintf(stderr, "turn %u/%u: %ux%u, expected %ux%u\n",
                  rotations[r], scale, VIDEO_SCALE_W(t->dims),
                  VIDEO_SCALE_H(t->dims), tw, th);
         assert(t->is_valid && VIDEO_SCALE_W(t->dims) == tw
               && VIDEO_SCALE_H(t->dims) == th);
         assert(turn_out[0] == 0xa5a5 && turn_out[tw * th + 1] == 0xa5a5);
         for (y = 0; y < th; y++)
            for (x = 0; x < tw; x++)
            {
               unsigned sx, sy;
               turn_source(rotations[r], (x * uw) / tw, (y * uh) / th,
                     &sx, &sy);
               if (t->data[y * tw + x]
                     != argb32_to_rgb565(turn_rgb[sy][sx]))
               {
                  fprintf(stderr, "turn %u/%u: (%u, %u) is not source "
                        "(%u, %u)\n", rotations[r], scale, x, y, sx, sy);
                  assert(0);
               }
            }
      }
   free(rgui->camera_row);
   free(rgui);
   puts("PASS: RGUI reads a turned camera frame turned while it scales it, every turn");
   return 0;
}
