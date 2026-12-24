#include <formats/rqr.h>
#include <assert.h>
#include <string.h>

static rqr_grid_t grid, scratch, sampled;
static rqr_result_t result;
static uint8_t input[2954];
static unsigned scale, calls;

static void paint(void *ctx, unsigned x, unsigned y,
      unsigned w, unsigned h, bool dark)
{
   rqr_grid_t *out = (rqr_grid_t*)ctx;
   unsigned n = grid.bytes[0];
   unsigned i;
   assert(w && h && !(x % scale || y % scale || w % scale || h % scale));
   if (!calls++)
   {
      assert(!dark && !x && !y && w == h && w == (n + 8) * scale);
      memset(out, 0, sizeof(*out));
      out->bytes[0] = n;
      return;
   }
   assert(dark && h == scale && x >= 4 * scale && y >= 4 * scale);
   assert(x + w <= (n + 4) * scale && y + h <= (n + 4) * scale);
   for (i = 0; i < w / scale; i++)
   {
      unsigned bit = (y / scale - 4) * n + x / scale - 4 + i;
      out->bytes[1 + bit / 8] |= 1 << (bit % 8);
   }
}

static void check(size_t len, enum rqr_ecc ecc)
{
   unsigned n;
   assert(rqr_encode(&grid, &scratch, input, len, ecc));
   n = grid.bytes[0];
   calls = 0;
   assert(!rqr_draw(&grid, n + 7, paint, &sampled) && !calls);
   for (scale = 1; scale <= 3; scale++)
   {
      unsigned side = (n + 8) * scale;
      calls = 0;
      assert(rqr_draw(&grid, side + 1, paint, &sampled) == side);
      assert(!memcmp(&sampled, &grid, 1 + (n * n + 7) / 8));
      assert(rqr_decode(&sampled, &result));
      assert(result.length == len && !memcmp(input, result.bytes, len));
   }
   sampled.bytes[1 + (n * n - 1) / 8] ^= 1;
   assert(rqr_decode(&sampled, &result));
   assert(result.length == len && !memcmp(input, result.bytes, len));
}

int main(void)
{
   unsigned i;
   static const unsigned capacity[] = {2953, 2331, 1663, 1273};
   for (i = 0; i < sizeof(input); i++)
      input[i] = (uint8_t)i;
   for (i = 0; i < 4; i++)
   {
      check(0, i);
      check(17, i);
      check(256, i);
      check(capacity[i], i);
      assert(!rqr_encode(&grid, &scratch, input, capacity[i] + 1, i));
   }
   check(17, RQR_LOW);
   assert(grid.bytes[0] == 21);
   check(18, RQR_LOW);
   assert(grid.bytes[0] == 25);
   grid.bytes[0] = 22;
   assert(!rqr_decode(&grid, &result) && !result.length);
   assert(!rqr_encode(&grid, &grid, input, 1, RQR_LOW));
   assert(!rqr_encode(&grid, &scratch, NULL, 1, RQR_LOW));
   return 0;
}
