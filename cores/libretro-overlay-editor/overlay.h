#ifndef LIBRETRO_OVERLAY_EDITOR_OVERLAY_H
#define LIBRETRO_OVERLAY_EDITOR_OVERLAY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct overlay_editor_image
{
   uint32_t *pixels;
   unsigned width, height;
};

enum overlay_editor_hitbox
{
   OVERLAY_EDITOR_HITBOX_RECT,
   OVERLAY_EDITOR_HITBOX_RADIAL
};

struct overlay_editor_button
{
   double x, y, rx, ry;
   enum overlay_editor_hitbox hitbox;
   char *binding;
   char *descriptor;
   bool normalized, modified;
   struct overlay_editor_image image;
};

struct overlay_editor_layout
{
   char *name;
   double aspect, x, y, width, height;
   struct overlay_editor_image background;
   struct overlay_editor_button *buttons;
   unsigned count;
};

struct overlay_editor_file
{
   struct overlay_editor_layout *layouts;
   unsigned count;
   char *path;
   char *original;
   size_t original_size;
};

bool overlay_editor_load(struct overlay_editor_file *file, const char *path,
      char *error, size_t error_size);
void overlay_editor_file_free(struct overlay_editor_file *file);
bool overlay_editor_save(struct overlay_editor_file *file, char *error, size_t error_size);
void overlay_editor_render(const struct overlay_editor_layout *layout, uint32_t *pixels,
      unsigned width, unsigned height);
struct overlay_editor_button *overlay_editor_button_at(struct overlay_editor_layout *layout,
      double x, double y);

#endif
