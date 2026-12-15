#ifndef OVERLAY_H
#define OVERLAY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct overlay_image
{
   uint32_t *pixels;
   unsigned width, height;
};

enum overlay_hitbox
{
   OVERLAY_HITBOX_RECT,
   OVERLAY_HITBOX_RADIAL
};

struct overlay_button
{
   double x, y, rx, ry;
   enum overlay_hitbox hitbox;
   char *binding;
   char *descriptor;
   bool normalized, modified;
   struct overlay_image image;
};

struct overlay_layout
{
   char *name;
   double aspect, x, y, width, height;
   struct overlay_image background;
   struct overlay_button *buttons;
   unsigned count;
};

struct overlay_file
{
   struct overlay_layout *layouts;
   unsigned count;
   char *path;
   char *original;
   size_t original_size;
};

bool overlay_load(struct overlay_file *file, const char *path,
      char *error, size_t error_size);
void overlay_free(struct overlay_file *file);
bool overlay_save(struct overlay_file *file, char *error, size_t error_size);
void overlay_render(const struct overlay_layout *layout, uint32_t *pixels,
      unsigned width, unsigned height);
struct overlay_button *overlay_button_at(struct overlay_layout *layout,
      double x, double y);

#endif
