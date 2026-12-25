/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (image_cms.h).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#ifndef __LIBRETRO_SDK_FORMAT_IMAGE_CMS_H
#define __LIBRETRO_SDK_FORMAT_IMAGE_CMS_H

#include <stdint.h>
#include <stddef.h>

#include <retro_common_api.h>
#include <boolean.h>

RETRO_BEGIN_DECLS

/* Colour management for the still decoders: an image's own colour
 * space (tone curves and primaries, from an ICC profile, PNG's
 * gAMA/cHRM or a BMP V4/V5 header) converted to sRGB.
 *
 * A space that converts to sRGB without changing a pixel gives no
 * transform at all (image_cms_new returns NULL), so untagged and
 * sRGB images cost nothing.  Otherwise the transform is tables built
 * once, applied in place to rows or a palette as they are made. */

/* A tone curve, code value in [0,1] to linear light:
 *   SRGB   the sRGB curve
 *   PARA   x >= d ? (a x + b)^g + e : c x + f   (p: g a b c d e f)
 *   TABLE  n big-endian 16-bit samples, borrowed until image_cms_new */
enum image_cms_curve_type
{
   IMAGE_CMS_CURVE_SRGB = 0,
   IMAGE_CMS_CURVE_PARA,
   IMAGE_CMS_CURVE_TABLE
};

struct image_cms_curve
{
   const uint8_t *table;
   double         p[7];
   unsigned       n;
   int            type;
};

/* Per-channel curves, then (when has_matrix) linear R,G,B to CIE XYZ
 * relative to D50, row-major; without one the primaries are sRGB's */
struct image_cms_space
{
   struct image_cms_curve curve[3];
   double                 to_xyz[9];
   bool                   has_matrix;
};

/* sRGB: curves and primaries */
void image_cms_space_srgb(struct image_cms_space *s);

/* Every channel decoded as code^exponent.  An exponent within 1% of
 * 2.2 is taken as the sRGB curve it is written to stand for. */
void image_cms_space_set_gamma(struct image_cms_space *s, double exponent);

/* Primaries from chromaticities: white x,y then red, green and blue
 * x,y.  False (and @s untouched) for a degenerate set. */
bool image_cms_space_set_primaries(struct image_cms_space *s,
      const double xy[8]);

/* Primaries from the CIE XYZ of each, column per primary as a BMP
 * V4 header gives them (X of red, green, blue first); their sum is
 * the white point.  False (and @s untouched) for a degenerate set. */
bool image_cms_space_set_endpoints(struct image_cms_space *s,
      const double xyz[9]);

/* A matrix/TRC ICC profile, RGB or grey, read where it lies; curve
 * tables stay borrowed from @icc until image_cms_new.  False for a
 * profile of another kind or a broken one. */
bool image_cms_space_from_icc(struct image_cms_space *s,
      const uint8_t *icc, size_t len);

/* Whether @icc is a grey profile (one curve, no primaries) */
bool image_cms_icc_is_gray(const uint8_t *icc, size_t len);

typedef struct image_cms image_cms_t;

/* With 10-bit tables too, for image_cms_row_2101010 */
#define IMAGE_CMS_10BIT (1u << 0)

/* The transform from @s to sRGB, or NULL when it would change no
 * pixel (or memory ran out: then the image is left as it is) */
image_cms_t *image_cms_new(const struct image_cms_space *s, unsigned flags);

/* Optional caller-owned temporary space, borrowed during construction. */
image_cms_t *image_cms_new_with_scratch(const struct image_cms_space *s,
      unsigned flags, double scratch[3][256]);

void image_cms_free(image_cms_t *cms);

/* @n pixels in place, alpha kept: @rgba, red in the low byte and
 * blue at bits 16-23 (R,G,B,A bytes on a little-endian host); else
 * blue low and red at 16-23 (ARGB words) */
void image_cms_row(const image_cms_t *cms, uint32_t *px, size_t n,
      bool rgba);

/* @n pixels of four bytes in place, alpha kept: R,G,B,A with @rgba,
 * else B,G,R,A, on any host */
void image_cms_row_bytes(const image_cms_t *cms, uint8_t *px, size_t n,
      bool rgba);

/* @n R,G,B,A byte quads from @src to RGBA words at @dst, converted on
 * the way (@src may not be 4-byte aligned) */
void image_cms_row_rgba8(const image_cms_t *cms, uint32_t *dst,
      const uint8_t *src, size_t n);

/* @n XRGB2101010 pixels in place (red at 29:20), the top two bits
 * kept; needs IMAGE_CMS_10BIT */
void image_cms_row_2101010(const image_cms_t *cms, uint32_t *px,
      size_t n);

RETRO_END_DECLS

#endif
