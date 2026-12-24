#include <formats/rqr.h>
#include "qrcodegen.inc"
#include "version_db.inc"
#include "decode.inc"

#if qrcodegen_BUFFER_LEN_MAX > 3918 || QUIRC_MAX_PAYLOAD > 8896
#error Update rqr storage sizes
#endif

static unsigned rqr_side(const rqr_grid_t *grid)
{
   unsigned n = grid ? grid->bytes[0] : 0;
   return n >= 21 && n <= 177 && (n - 17) % 4 == 0 ? n : 0;
}

bool rqr_encode(rqr_grid_t *grid, rqr_grid_t *scratch,
      const uint8_t *bytes, size_t length, enum rqr_ecc ecc)
{
   struct qrcodegen_Segment segment;
   if (!grid || !scratch || grid == scratch || (!bytes && length)
         || length > 2953 || (unsigned)ecc > RQR_HIGH)
      return false;
   segment.mode      = qrcodegen_Mode_BYTE;
   segment.numChars  = (int)length;
   segment.data      = bytes;
   segment.bitLength = (int)length * 8;
   return qrcodegen_encodeSegmentsAdvanced(&segment, 1,
         (enum qrcodegen_Ecc)ecc, 1, 40, qrcodegen_Mask_AUTO, false,
         scratch->bytes, grid->bytes);
}

bool rqr_decode(const rqr_grid_t *grid, rqr_result_t *result)
{
   struct quirc_code code;
   struct quirc_data data = {0};
   if (!result)
      return false;
   result->length = 0;
   if (!(code.size = rqr_side(grid)))
      return false;
   code.cell_bitmap = grid->bytes + 1;
   data.payload     = result->bytes;
   if (rqr_decode_modules(&code, &data) != QUIRC_SUCCESS)
      return false;
   result->length = data.payload_len;
   return true;
}

unsigned rqr_draw(const rqr_grid_t *grid, unsigned limit,
      rqr_rect_t rect, void *ctx)
{
   unsigned n     = rqr_side(grid);
   unsigned scale = limit / (n + 8);
   unsigned side  = scale * (n + 8);
   unsigned y;
   if (!rect || !n || !scale)
      return 0;
   rect(ctx, 0, 0, side, side, false);
   for (y = 0; y < n; y++)
   {
      unsigned x, start = 0;
      for (x = 0; x <= n; x++)
      {
         if (x < n && qrcodegen_getModule(grid->bytes, x, y))
            continue;
         if (x > start)
            rect(ctx, (start + 4) * scale, (y + 4) * scale,
                  (x - start) * scale, scale, true);
         start = x + 1;
      }
   }
   return side;
}
