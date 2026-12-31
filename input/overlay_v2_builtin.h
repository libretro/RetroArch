#ifndef OVERLAY_V2_BUILTIN_H
#define OVERLAY_V2_BUILTIN_H

#include <file/config_file.h>

#define OVERLAY_V2_BUILTIN_PATH "builtin:neo-retropad"

#define OVERLAY_V2_OSK_PATH "builtin:keyboard"
#define OVERLAY_V2_PICKER_PATH "builtin:gamepads"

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

extern const struct overlay_builtin_pad overlay_builtin_pads[46];
const struct overlay_builtin_pad *overlay_builtin_find(const char *path);
/* Borrowed preset path, or NULL for file-based autoloading. */
const char *overlay_builtin_preferred(const char *preset, const char *playlist_db,
      const char *core_dbs, const char *extension);
/* Use a compiled preset only for a missing legacy default. */
const char *overlay_builtin_resolve(const char *path, bool osk);
config_file_t *overlay_builtin_load(const char *path);
config_file_t *overlay_v2_builtin_config(void);

#endif
