/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */
#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <file/file_path.h>
#include <string/stdstring.h>

#include "video_screen_shaders.h"
#include "video_shader_parse.h"
#include "../verbosity.h"

/* Screen @s's file resolved into store->scratch; false: no file */
static bool video_screen_shaders_resolve(video_screen_shaders_t *store,
      unsigned s, const char *shader_dir)
{
   const char *path = store->path[s];
   if (!*path)
      return false;
   if (string_is_empty(shader_dir) || path_is_absolute(path))
      strlcpy(store->scratch, path, sizeof(store->scratch));
   else
      fill_pathname_join(store->scratch, shader_dir, path,
            sizeof(store->scratch));
   return true;
}

/* The slot holding @path, or VIDEO_SCREEN_SHADERS_SLOTS */
static unsigned video_screen_shaders_find(const video_screen_shaders_t *store,
      const char *path)
{
   unsigned i;
   for (i = 0; i < VIDEO_SCREEN_SHADERS_SLOTS; i++)
      if (string_is_equal(store->slots[i].path, path))
         break;
   return i;
}

static unsigned video_screen_shaders_first(unsigned screens)
{
   unsigned s = 0;
   while (s < RETRO_VIDEO_SCREENS_MAX && !(screens & (1u << s)))
      s++;
   return s;
}

static void video_screen_shaders_fill(video_screen_shaders_t *store,
      video_screen_shaders_slot_t *slot)
{
   strlcpy(slot->path, store->scratch, sizeof(slot->path));
   slot->gen    = ++store->next_gen;
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   slot->type   = video_shader_parse_type(slot->path);
   slot->preset = (struct video_shader*)calloc(1, sizeof(*slot->preset));
   if (     !slot->preset
         || !video_shader_load_preset_unwatched(slot->path, slot->preset)
         || !slot->preset->passes)
   {
      free(slot->preset);
      slot->preset = NULL;
      slot->failed = true;
   }
#else
   slot->failed = true;
#endif
}

unsigned video_screen_shaders_frame(video_screen_shaders_t *store,
      const video_screen_values_t *resolved, unsigned num_screens,
      const char *shader_dir, unsigned types, bool shaders_on,
      video_views_map_t *map)
{
   unsigned i, s;
   unsigned files = 0;
   unsigned posts = 0;

   if (num_screens > RETRO_VIDEO_SCREENS_MAX)
      num_screens = RETRO_VIDEO_SCREENS_MAX;

   for (i = 0; i < VIDEO_SCREEN_SHADERS_SLOTS; i++)
      store->slots[i].screens = 0;
   for (s = 0; s < num_screens; s++)
   {
      if (     resolved[s].shader != VIDEO_SCREEN_SHADER_FILE
            || !video_screen_shaders_resolve(store, s, shader_dir))
         continue;
      if ((i = video_screen_shaders_find(store, store->scratch))
            < VIDEO_SCREEN_SHADERS_SLOTS)
         store->slots[i].screens |= 1u << s;
      else
         files |= 1u << s;
   }

   /* Freed before the new files take slots, so there is always one */
   for (i = 0; i < VIDEO_SCREEN_SHADERS_SLOTS; i++)
   {
      video_screen_shaders_slot_t *slot = &store->slots[i];
      if (*slot->path && !slot->screens)
      {
         free(slot->preset);
         memset(slot, 0, sizeof(*slot));
      }
   }

   for (s = 0; s < num_screens; s++)
   {
      if (!(files & (1u << s)))
         continue;
      video_screen_shaders_resolve(store, s, shader_dir);
      if ((i = video_screen_shaders_find(store, store->scratch))
            == VIDEO_SCREEN_SHADERS_SLOTS)
      {
         if ((i = video_screen_shaders_find(store, ""))
               == VIDEO_SCREEN_SHADERS_SLOTS)
            continue;
         video_screen_shaders_fill(store, &store->slots[i]);
      }
      store->slots[i].screens |= 1u << s;
   }

   map->unshaded   = 0;
   map->own        = 0;
   map->own_slot   = 0;
   map->own_report = &store->report;
   memset(map->own_preset, 0, sizeof(map->own_preset));
   memset(map->own_gen, 0, sizeof(map->own_gen));
   for (s = 0; s < num_screens; s++)
   {
      video_screen_shaders_slot_t *slot;
      unsigned bit = 1u << s;
      if (resolved[s].shader == VIDEO_SCREEN_SHADER_NONE)
         map->unshaded |= bit;
      if (resolved[s].shader != VIDEO_SCREEN_SHADER_FILE)
         continue;
      for (i = 0; i < VIDEO_SCREEN_SHADERS_SLOTS; i++)
         if (store->slots[i].screens & bit)
            break;
      if (i == VIDEO_SCREEN_SHADERS_SLOTS)
      {
         map->unshaded |= bit;
         continue;
      }
      slot = &store->slots[i];
      if (slot->failed || !(types & (1u << slot->type)))
      {
         map->unshaded |= bit;
         if (!(slot->posted & bit))
         {
            if (!slot->posted)
               RARCH_WARN("[Video] Screen %u shader preset could not be loaded: %s\n",
                     s + 1, path_basename(slot->path));
            slot->posted |= bit;
            posts        |= bit;
         }
      }
      else if (!shaders_on)
         map->unshaded |= bit;
      else
      {
         map->own            |= bit;
         map->own_slot       |= (uint32_t)i << (s * 4);
         map->own_preset[i]   = slot->preset;
         map->own_gen[i]      = slot->gen;
      }
   }

   for (i = 0; i < VIDEO_SCREEN_SHADERS_SLOTS; i++)
   {
      video_screen_shaders_slot_t *slot = &store->slots[i];
      if (     slot->preset
            && !slot->built
            && retro_atomic_load_acquire_int(&store->report.built[i])
               == slot->gen)
      {
         slot->built = true;
         RARCH_LOG("[Video] Screen %u shader preset built: %s\n",
               video_screen_shaders_first(slot->screens) + 1,
               path_basename(slot->path));
      }
   }
   return posts;
}

void video_screen_shaders_unload(video_screen_shaders_t *store)
{
   unsigned s;
   for (s = 0; s < RETRO_VIDEO_SCREENS_MAX; s++)
      store->path[s][0] = '\0';
}
