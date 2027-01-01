#ifndef INPUT_OVERLAY_V2_ART_H
#define INPUT_OVERLAY_V2_ART_H

#include <boolean.h>

#include <formats/image.h>

#define OVERLAY_V2_DEFAULT_RADIUS 27u

enum overlay_gradient_mode
{
   OVERLAY_GRADIENT_OFF, OVERLAY_GRADIENT_EDGE, OVERLAY_GRADIENT_RADIAL,
   OVERLAY_GRADIENT_DOWN, OVERLAY_GRADIENT_UP, OVERLAY_GRADIENT_RIGHT,
   OVERLAY_GRADIENT_LEFT, OVERLAY_GRADIENT_DOWN_RIGHT,
   OVERLAY_GRADIENT_DOWN_LEFT, OVERLAY_GRADIENT_COUNT
};

const char *input_overlay_v2_gradient_name(unsigned mode);

enum overlay_button_finish
{
   OVERLAY_FINISH_FLAT, OVERLAY_FINISH_CONVEX, OVERLAY_FINISH_CONCAVE,
   OVERLAY_FINISH_GAMEPAD, OVERLAY_FINISH_RUBBER, OVERLAY_FINISH_KEY,
   OVERLAY_FINISH_METAL, OVERLAY_FINISH_GLASS, OVERLAY_FINISH_LIT,
   OVERLAY_FINISH_COUNT
};

const char *input_overlay_v2_finish_name(unsigned finish);

struct overlay_v2_style
{
   char kind[32];
   uint32_t fill, stroke; /* RRGGBBAA */
   uint8_t finish, gloss, illumination; /* Gloss 50 preserves the native finish. */
   uint8_t gradient, strength; /* Mode and percent. Zero strength defaults to 100. */
   unsigned radius;      /* Rounded rectangle corner percentage. */
   unsigned width;       /* Stroke as a percentage of the shorter side. */
};

bool input_overlay_v2_style_apply(struct overlay_v2_style *target,
      const struct overlay_v2_style *source, bool can_change_width);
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
enum overlay_art_layer
{
   OVERLAY_ART_WHOLE, OVERLAY_ART_RIM, OVERLAY_ART_CAP, OVERLAY_ART_KEY_PAIR
};

bool input_overlay_v2_has_rim(const char *ref);
bool input_overlay_v2_render_keyboard(struct texture_image *image,
      const char *name, bool paired, unsigned theme);
bool input_overlay_v2_render_layer(struct texture_image *image, const char *name,
      unsigned width, unsigned height, enum overlay_art_layer layer);
bool input_overlay_v2_render_art_sized(struct texture_image *image, const char *name,
      unsigned width, unsigned height);
bool input_overlay_v2_render_art(struct texture_image *image, const char *name);

#endif
