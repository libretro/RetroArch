#ifndef LIBRETRO_RQR_H
#define LIBRETRO_RQR_H

#include <stddef.h>
#include <stdint.h>
#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

enum rqr_ecc { RQR_LOW, RQR_MEDIUM, RQR_QUARTILE, RQR_HIGH };

/* Side followed by row-major modules, low bit first, no row padding. */
typedef struct rqr_grid
{
   uint8_t bytes[3918];
} rqr_grid_t;

typedef struct rqr_result
{
   size_t length;
   uint8_t bytes[8896];
} rqr_result_t;

/* All storage is caller-owned, disjoint and borrowed only during the call.
 * Byte mode, smallest fitting version. Outputs are valid on success only. */
bool rqr_encode(rqr_grid_t *grid, rqr_grid_t *scratch,
      const uint8_t *bytes, size_t length, enum rqr_ecc ecc);
bool rqr_decode(const rqr_grid_t *grid, rqr_result_t *result);

/* Byte order in memory. Alpha is ignored. Y8 also accepts a planar
 * camera luma plane. MONO1 packs white bits MSB first, zero is black.
 * Supply the actual accessible byte count and pitch. */
enum rqr_pixels { RQR_Y8, RQR_RGB24, RQR_BGR24, RQR_RGBA32, RQR_BGRA32, RQR_ARGB32, RQR_MONO1 };

typedef struct rqr_image
{
   const uint8_t *pixels;
   size_t size, pitch;
   unsigned width, height;
   enum rqr_pixels format;
} rqr_image_t;

/* Borrow a top-down image for this call. Scan for a single dark-on-light
 * symbol under roughly uniform illumination and affine geometry.
 * No staging image or grid. The result must not overlap the input. */
bool rqr_scan(const rqr_image_t *image, rqr_result_t *result);

/* Emit an opaque light square then dark horizontal runs, relative to
 * its top left. Includes four quiet modules. Returns actual pixel side
 * (<= limit), or zero without drawing if invalid or too small. */
typedef void (*rqr_rect_t)(void *ctx, unsigned x, unsigned y,
      unsigned width, unsigned height, bool dark);
unsigned rqr_draw(const rqr_grid_t *grid, unsigned limit,
      rqr_rect_t rect, void *ctx);

RETRO_END_DECLS
#endif
