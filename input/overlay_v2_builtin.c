/* Layout and bindings derived from libretro/common-overlays,
 * gamepads/neo-retropad/neo-retropad.cfg (d57cf07), CC BY 4.0.
 * https://github.com/libretro/common-overlays/tree/d57cf07/gamepads/neo-retropad
 * https://creativecommons.org/licenses/by/4.0/
 * Image filenames are replaced by editable procedural references. */
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <compat/msvc.h>
#include "overlay_v2_builtin.h"

#include "overlay_v2_builtin.inc"

config_file_t *overlay_v2_builtin_config(void)
{
   size_t i, used = sizeof(builtin_header) - 1;
   size_t cap = OVERLAY_V2_BUILTIN_CAPACITY;
   char *buf = (char*)malloc(cap);
   if (!buf)
      return NULL;
   memcpy(buf, builtin_header, used);
   for (i = 0; i < sizeof(builtin_rows) / sizeof(builtin_rows[0]); i++)
   {
      unsigned page = builtin_rows[i].page;
      unsigned desc = builtin_rows[i].desc;
      const char *suffix = builtin_suffixes[builtin_rows[i].suffix];
      const char *value = builtin_values[builtin_rows[i].value];
      int len;
      if (desc == 255)
         len = snprintf(buf + used, cap - used, "overlay%u%s = %s\n",
               page, suffix, value);
      else
         len = snprintf(buf + used, cap - used, "overlay%u_desc%u%s = %s\n",
               page, desc, suffix, value);
      if (len < 0 || (size_t)len >= cap - used)
      {
         free(buf);
         return NULL;
      }
      used += (size_t)len;
   }
   return config_file_new_take_string(buf, used, NULL);
}

const struct overlay_builtin_pad overlay_builtin_pads[4] = {
   { OVERLAY_V2_BUILTIN_PATH, "Neo-Retropad", "Neo-Retropad-custom.cfg" },
   { "builtin:classic-2", "Classic 2-Button", "Classic-2-custom.cfg" },
   { "builtin:classic-4", "Classic 4-Button", "Classic-4-custom.cfg" },
   { "builtin:arcade-6", "Arcade 6-Button", "Arcade-6-custom.cfg" }
};

const struct overlay_builtin_pad *overlay_builtin_find(const char *path)
{
   unsigned i;
   for (i = 0; path && i < sizeof(overlay_builtin_pads) / sizeof(*overlay_builtin_pads); i++)
      if (!strcmp(path, overlay_builtin_pads[i].path))
         return &overlay_builtin_pads[i];
   return NULL;
}

/* Centres and half extents in thousandths of the short screen edge.
 * Anchor left and right clusters independently so rotation keeps buttons round. */
struct pad_control
{
   const char *bind, *shape;
   int x, y, w, h;
};

static const struct pad_control pad_common[] = {
   { "dpad_area", NULL, 209, 0, 174, 174 },
   { "left", "dpad_left", 113, 0, 78, 56 },
   { "right", "dpad_right", 305, 0, 78, 56 },
   { "up", "dpad_up", 209, -96, 56, 78 },
   { "down", "dpad_down", 209, 96, 56, 78 },
   { "select", "button_select", -95, 0, 50, 36 },
   { "start", "button_start", 95, 0, 50, 36 },
   { "menu_toggle", "menu_hamburger", 0, 0, 39, 39 }
};

static const struct pad_control pad_two[] = {
   { "b", "button_b", 307, 41, 88, 88 },
   { "a", "button_a", 118, -41, 88, 88 }
};
static const struct pad_control pad_four[] = {
   { "y", "button_y", 357, 0, 72, 72 },
   { "x", "button_x", 232, -125, 72, 72 },
   { "b", "button_b", 232, 125, 72, 72 },
   { "a", "button_a", 107, 0, 72, 72 },
   { "l", "button_l1", -209, -280, 94, 58 },
   { "r", "button_r1", 232, -280, 94, 58 }
};
static const struct pad_control pad_six[] = {
   { "y", "button_y", 423, -60, 74, 74 },
   { "x", "button_x", 260, -99, 74, 74 },
   { "l", "button_l1", 97, -99, 74, 74 },
   { "b", "button_b", 423, 105, 74, 74 },
   { "a", "button_a", 260, 66, 74, 74 },
   { "r", "button_r1", 97, 66, 74, 74 }
};

config_file_t *overlay_builtin_load(const char *path)
{
   const struct overlay_builtin_pad *pad = overlay_builtin_find(path);
   const struct pad_control *face;
   const unsigned common = sizeof(pad_common) / sizeof(*pad_common);
   unsigned page, count;
   config_file_t *conf;
   if (!pad)
      return NULL;
   if (pad == overlay_builtin_pads)
      return overlay_v2_builtin_config();
   face = pad == overlay_builtin_pads + 1 ? pad_two
        : pad == overlay_builtin_pads + 2 ? pad_four : pad_six;
   count = common + (face == pad_two ? sizeof(pad_two) / sizeof(*pad_two) :
         face == pad_four ? sizeof(pad_four) / sizeof(*pad_four) :
         sizeof(pad_six) / sizeof(*pad_six));
   if (!(conf = config_file_new_alloc()))
      return NULL;
   config_set_uint(conf, "overlay_format_version", 2);
   config_set_uint(conf, "overlays", 2);
   for (page = 0; page < 2; page++)
   {
      unsigned i;
      char key[64], value[128];
      float width = page ? 1000 : 1778;
      float height = page ? 1778 : 1000;
      config_set_string(conf, page ? "overlay1_name" : "overlay0_name",
            page ? "portrait-gamepad" : "landscape-gamepad");
      config_set_string(conf, page ? "overlay1_rotation_target" : "overlay0_rotation_target",
            page ? "landscape-gamepad" : "portrait-gamepad");
      config_set_float(conf, page ? "overlay1_aspect_ratio" : "overlay0_aspect_ratio", width / height);
      config_set_string(conf, page ? "overlay1_normalized" : "overlay0_normalized", "true");
      config_set_string(conf, page ? "overlay1_full_screen" : "overlay0_full_screen", "true");
      config_set_uint(conf, page ? "overlay1_descs" : "overlay0_descs", count);
      for (i = 0; i < count; i++)
      {
         const struct pad_control *c = i < common ? pad_common + i : face + (i - common);
         float x = c->x, y = height - 370 + c->y;
         /* Negative face-cluster offsets anchor the left shoulder. */
         if (i >= common)
            x = x < 0 ? -x : width - x;
         else if (i >= 5)
         {
            x += width / 2;
            y = height - 94;
         }
         snprintf(key, sizeof(key), "overlay%u_desc%u", page, i);
         snprintf(value, sizeof(value), "%s,%.6f,%.6f,%s,%.6f,%.6f",
               c->bind, x / width, y / height, i < 5 ? "rect" : "radial",
               c->w / width, c->h / height);
         config_set_string(conf, key, value);
         if (c->shape)
         {
            snprintf(key, sizeof(key), "overlay%u_desc%u_overlay", page, i);
            snprintf(value, sizeof(value), "@shape/%s", c->shape);
            config_set_string(conf, key, value);
         }
         if (i < 5)
         {
            snprintf(key, sizeof(key), "overlay%u_desc%u_group", page, i);
            config_set_string(conf, key, "dpad");
            if (i)
            {
               snprintf(key, sizeof(key), "overlay%u_desc%u_reach_x", page, i);
               config_set_uint(conf, key, 0);
            }
         }
      }
   }
   return conf;
}
