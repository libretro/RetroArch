#ifndef INPUT_OVERLAY_V2_ART_H
#define INPUT_OVERLAY_V2_ART_H

#include <boolean.h>

#include <formats/image.h>

#define OVERLAY_V2_DEFAULT_RADIUS 27u

struct overlay_v2_style
{
   char kind[32];
   uint32_t fill, stroke; /* RRGGBBAA */
   bool gradient;
   unsigned radius;      /* Rounded rectangle corner percentage. */
   unsigned width;       /* Stroke as a percentage of the shorter side. */
};

bool input_overlay_v2_style_parse(const char *ref, struct overlay_v2_style *style);
bool input_overlay_v2_style_format(const struct overlay_v2_style *style,
      char *out, size_t size);

/* Inline paths encode each 12-bit coordinate as two base64url digits.
 * A dot separates closed contours. */
#define OVERLAY_PATH_DIGITS "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_"
#define OVERLAY_PATH_LIMIT 4096
#define OVERLAY_PATH_COLORS 4

/* Render a comparison tile in caller-owned storage. */
bool input_overlay_v2_render_tile(uint32_t *pixels, const char *name);

/* Rasterize into a fresh texture slot. Its caller owns the pixels.
 * Two zero dimensions select the native size. Explicit axes are 1..4096. */
bool input_overlay_v2_render_art_sized(struct texture_image *image, const char *name,
      unsigned width, unsigned height);
bool input_overlay_v2_render_art(struct texture_image *image, const char *name);

#endif
