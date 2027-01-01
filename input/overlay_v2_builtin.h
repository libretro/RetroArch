#ifndef OVERLAY_V2_BUILTIN_H
#define OVERLAY_V2_BUILTIN_H

#include <file/config_file.h>

#define OVERLAY_V2_BUILTIN_PATH "builtin:neo-retropad"

#define OVERLAY_V2_OSK_PATH "builtin:keyboard"
#define OVERLAY_V2_OSK_ONE_HANDED "builtin:keyboard-one-handed"
#define OVERLAY_V2_OSK_PICKER_PATH "builtin:keyboards"
#define OVERLAY_V2_PICKER_PATH "builtin:gamepads"

enum overlay_keyboard_theme
{
   OVERLAY_KEYBOARD_CLASSIC,
   OVERLAY_KEYBOARD_DARK,
   OVERLAY_KEYBOARD_LIGHT,
   OVERLAY_KEYBOARD_TRANSLUCENT,
   OVERLAY_KEYBOARD_THEME_COUNT
};

struct overlay_builtin_keyboard
{
   const char *path;
   const char *name;
   float scale;
   unsigned gap;
};

extern const struct overlay_builtin_keyboard overlay_builtin_keyboards[4];
const struct overlay_builtin_keyboard *overlay_builtin_keyboard_find(const char *path);
void overlay_builtin_keyboard_size(const struct overlay_builtin_keyboard *keyboard,
      float aspect, float *width, float *height);

struct pad_control;

struct overlay_builtin_pad
{
   const char *path;
   const char *name;
   const char *filename;
   const struct pad_control *center;
   unsigned center_count;
   const struct pad_control *face;
   unsigned face_count;
   unsigned sticks;
};

extern const struct overlay_builtin_pad overlay_builtin_pads[58];
const struct overlay_builtin_pad *overlay_builtin_find(const char *path);
/* Borrowed preset path, or NULL for file-based autoloading. */
const char *overlay_builtin_preferred(const char *preset, const char *playlist_db,
      const char *core_dbs, const char *extension);
/* The compiled preset for a legacy default that is missing, or NULL when
 * @path is not one. */
const char *overlay_builtin_stand_in(const char *path, bool osk);
/* Use a compiled preset only for a missing legacy default. One on a share
 * is not looked for: that is up to its load. */
const char *overlay_builtin_resolve(const char *path, bool osk);
config_file_t *overlay_builtin_load(const char *path);
config_file_t *overlay_v2_builtin_config(void);

#endif
