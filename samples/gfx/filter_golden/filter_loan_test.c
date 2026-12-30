/* Exercise the pitch contract between driver loans and software filters. */
#include <limits.h>
#include <stdio.h>
#include "../../../gfx/video_driver.h"

static uint32_t pixels[16];
/* Memory the driver would not have read, and refuses for reading */
static bool uncached;
static bool filter_reads = true;

static bool get_framebuffer(void *data, struct retro_framebuffer *fb)
{
   const struct retro_framebuffer *loan = (const struct retro_framebuffer*)data;
   fb->pitch = loan->pitch;
   fb->data = loan->data;
   fb->format = loan->format;
   fb->memory_flags = uncached ? 0 : RETRO_MEMORY_TYPE_CACHED;
   if (!(fb->access_flags & RETRO_MEMORY_ACCESS_WRITE))
      return false;
   if (((fb->access_flags & RETRO_MEMORY_ACCESS_READ) != 0) != filter_reads)
      return false;
   return true;
}

static int check_loan(unsigned bpp, size_t stride, void *address, bool usable,
      const void *input)
{
   video_poke_interface_t poke = {0};
   struct retro_framebuffer loan = {0};
   unsigned pitch = 3 * bpp;
   void *result;
   poke.get_current_software_framebuffer = get_framebuffer;
   loan.data = address;
   loan.pitch = stride;
   loan.format = bpp == 4 ? RETRO_PIXEL_FORMAT_XRGB8888 : RETRO_PIXEL_FORMAT_RGB565;
   result = video_driver_filter_lend(&poke, &loan, VIDEO_SCALE_PACK(3, 2), bpp, &pitch,
         input, 3 * bpp, 2, filter_reads);
   if (result == (usable ? address : NULL) && pitch == (usable ? stride : 3 * bpp))
      return 1;
   fprintf(stderr, "Filter loan mismatch for %u-byte pixels, pitch %zu, expected %s\n",
         bpp, stride, usable ? "loan" : "fallback");
   return 0;
}

static int check(unsigned bpp, size_t stride, void *address, bool usable)
{
   static uint32_t separate_input[8];
   return check_loan(bpp, stride, address, usable, separate_input);
}

int main(void)
{
   unsigned bpp;
   int ok = 1;
   for (bpp = 2; bpp <= 4; bpp *= 2)
   {
      uint8_t *base = (uint8_t*)pixels;
      ok &= check_loan(bpp, 3 * bpp, base, false, base);
      ok &= check_loan(bpp, 3 * bpp, base + bpp, false, base);
      ok &= check_loan(bpp, 3 * bpp, base, false, base + bpp);
      ok &= check_loan(bpp, 3 * bpp, base + 6 * bpp, true, base);
      ok &= check_loan(bpp, 3 * bpp, base, true, base + 6 * bpp);
      ok &= check(bpp, 3 * bpp, pixels, true);
      ok &= check(bpp, 4 * bpp, pixels, true);
      ok &= check(bpp, 2 * bpp, pixels, false);
      ok &= check(bpp, 3 * bpp + 1, pixels, false);
      ok &= check(bpp, 4 * bpp, (uint8_t*)pixels + 1, false);
      /* Uncached memory only for a filter that does not read it */
      uncached     = true;
      ok &= check(bpp, 3 * bpp, pixels, false);
      filter_reads = false;
      ok &= check(bpp, 3 * bpp, pixels, true);
      ok &= check_loan(bpp, 3 * bpp, base, false, base);
      uncached     = false;
      ok &= check(bpp, 3 * bpp, pixels, true);
      filter_reads = true;
#if SIZE_MAX > UINT_MAX
      ok &= check(bpp, (size_t)UINT_MAX + 1 + 4 * bpp, pixels, false);
#endif
   }
   if (ok)
      puts("Filter loan pitch and fallback checks passed.");
   return ok ? 0 : 1;
}
