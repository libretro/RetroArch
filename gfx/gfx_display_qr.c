#include "gfx_display.h"
#include <formats/rqr.h>

struct gfx_qr_target
{
   gfx_display_t *display;
   void *userdata;
   unsigned dims;
   int x, y;
};

static void gfx_qr_rect(void *ctx, unsigned x, unsigned y,
      unsigned w, unsigned h, bool dark)
{
   struct gfx_qr_target *target = (struct gfx_qr_target*)ctx;
   static float black[16] = {0,0,0,1, 0,0,0,1, 0,0,0,1, 0,0,0,1};
   static float white[16] = {1,1,1,1, 1,1,1,1, 1,1,1,1, 1,1,1,1};
   gfx_display_draw_quad(target->display, target->userdata, target->dims,
         target->x + (int)x, target->y + (int)y, VIDEO_SCALE_PACK(w, h),
         target->dims, dark ? black : white, NULL);
}

unsigned gfx_display_draw_qr(gfx_display_t *display, void *userdata,
      unsigned dims, int x, int y, unsigned limit, const struct rqr_grid *grid)
{
   struct gfx_qr_target target;
   unsigned width = VIDEO_SCALE_W(dims);
   unsigned height = VIDEO_SCALE_H(dims);
   if (!display || x < 0 || y < 0 || (unsigned)x >= width || (unsigned)y >= height)
      return 0;
   if (limit > width - x)
      limit = width - x;
   if (limit > height - y)
      limit = height - y;
   target.display  = display;
   target.userdata = userdata;
   target.dims     = dims;
   target.x        = x;
   target.y        = y;
   return rqr_draw(grid, limit, gfx_qr_rect, &target);
}
