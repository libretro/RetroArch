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
#include "video_driver.h"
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
      if (string_is_equal(store->slot[i].path, path))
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
   if (     store->later
         && (slot->read = video_driver_shader_read_start(slot->path)))
      return;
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

/* A new generation of @slot's file: nothing built or refused */
static void video_screen_shaders_regen(video_screen_shaders_t *store,
      video_screen_shaders_slot_t *slot)
{
   slot->gen     = ++store->next_gen;
   slot->failed  = !slot->preset;
   slot->refused = false;
   slot->built   = false;
}

void video_screen_shaders_read(video_screen_shaders_t *store)
{
   unsigned i;
   for (i = 0; i < VIDEO_SCREEN_SHADERS_SLOTS; i++)
   {
      video_screen_shaders_slot_t *slot = &store->slot[i];
      if (     !slot->read
            || !video_driver_shader_read_take(&slot->read, false,
               &slot->preset, &slot->last_pass, &slot->files))
         continue;
      /* the driver may have released the one it was read as */
      video_screen_shaders_regen(store, slot);
   }
}

/* Slot @i's preset onto the retired list, the slot free */
static void video_screen_shaders_retire(video_screen_shaders_t *store,
      unsigned i)
{
   video_screen_shaders_slot_t *slot = &store->slot[i];
   if (slot->preset)
   {
      video_screen_shaders_retired_t *retired =
         (video_screen_shaders_retired_t*)malloc(sizeof(*retired));
      if (retired)
      {
         retired->next   = store->retired;
         retired->preset = slot->preset;
         retired->load   = slot->load;
         retired->slot   = i;
         retired->gen    = slot->gen;
         retired->named  = slot->named;
         store->retired  = retired;
      }
      /* A load in flight keeps its slot until it can be listed */
      else if (slot->load)
         return;
      /* A lent preset is leaked rather than freed under a chain */
      else if (!slot->named)
         free(slot->preset);
   }
   video_driver_shader_read_drop(&slot->read);
   free(slot->last_pass);
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   video_shader_files_free(slot->files);
#endif
   memset(slot, 0, sizeof(*slot));
}

/* Frees each retired preset whose generation was never named or is
 * released, and that no load reads */
static void video_screen_shaders_reap(video_screen_shaders_t *store)
{
   video_screen_shaders_retired_t **link = &store->retired;
   while (*link)
   {
      video_screen_shaders_retired_t *retired = *link;
      if (     retired->load
            || (   retired->named
                && retro_atomic_load_acquire_int(
                     &store->report.released[retired->slot]) < retired->gen))
      {
         link = &retired->next;
         continue;
      }
      *link = retired->next;
      free(retired->preset);
      free(retired);
   }
}

void video_screen_shaders_prepare(video_screen_shaders_t *store,
      const video_screen_values_t *resolved, unsigned num_screens,
      const char *shader_dir)
{
   unsigned i, s;
   unsigned files = 0;

   if (num_screens > RETRO_VIDEO_SCREENS_MAX)
      num_screens = RETRO_VIDEO_SCREENS_MAX;
   strlcpy(store->directory, shader_dir, sizeof(store->directory));
   for (i = 0; i < VIDEO_SCREEN_SHADERS_SLOTS; i++)
      store->slot[i].screens = 0;
   for (s = 0; s < num_screens; s++)
   {
      if (     resolved[s].shader != VIDEO_SCREEN_SHADER_FILE
            || !video_screen_shaders_resolve(store, s, shader_dir))
         continue;
      if ((i = video_screen_shaders_find(store, store->scratch))
            < VIDEO_SCREEN_SHADERS_SLOTS)
         store->slot[i].screens |= 1u << s;
      else
         files |= 1u << s;
   }

   /* Retired before the new files take slots, so there is always one */
   for (i = 0; i < VIDEO_SCREEN_SHADERS_SLOTS; i++)
      if (*store->slot[i].path && !store->slot[i].screens)
         video_screen_shaders_retire(store, i);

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
         video_screen_shaders_fill(store, &store->slot[i]);
      }
      store->slot[i].screens |= 1u << s;
   }
   /* A screen that left a file posts again when it picks it again */
   for (i = 0; i < VIDEO_SCREEN_SHADERS_SLOTS; i++)
      store->slot[i].posted &= store->slot[i].screens;
}

unsigned video_screen_shaders_frame(video_screen_shaders_t *store,
      const video_screen_values_t *resolved, unsigned num_screens,
      unsigned types, bool shaders_on,
      video_views_map_t *map)
{
   unsigned i, s;
   const video_screen_shaders_retired_t *retired;
   unsigned posts = 0;

   if (num_screens > RETRO_VIDEO_SCREENS_MAX)
      num_screens = RETRO_VIDEO_SCREENS_MAX;
   store->types = types;

   for (i = 0; i < VIDEO_SCREEN_SHADERS_SLOTS; i++)
   {
      video_screen_shaders_slot_t *slot = &store->slot[i];
      if (!*slot->path)
         continue;
      if (retro_atomic_load_acquire_int(&store->report.failed[i])
            == slot->gen)
         slot->failed  = true;
      if (retro_atomic_load_acquire_int(&store->report.refused[i])
            == slot->gen)
         slot->refused = true;
   }
   map->unshaded   = 0;
   map->own        = 0;
   map->own_slot   = 0;
   map->own_report = &store->report;
   memset((void*)map->own_preset, 0, sizeof(map->own_preset));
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
         if (store->slot[i].screens & bit)
            break;
      if (i == VIDEO_SCREEN_SHADERS_SLOTS)
      {
         map->unshaded |= bit;
         continue;
      }
      slot = &store->slot[i];
      if (     slot->failed
            || slot->refused
            || !(types & (1u << slot->type)))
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
         /* one still being read has no preset to lend */
         slot->named          = slot->preset != NULL;
      }
   }

   for (i = 0; i < VIDEO_SCREEN_SHADERS_SLOTS; i++)
   {
      video_screen_shaders_slot_t *slot = &store->slot[i];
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
   video_screen_shaders_reap(store);
   /* A slot no screen draws from releases its newest retired
    * generation through the driver's frame */
   for (retired = store->retired; retired; retired = retired->next)
      if (     !map->own_preset[retired->slot]
            && map->own_gen[retired->slot] < retired->gen)
         map->own_gen[retired->slot] = retired->gen;
   return posts;
}

void video_screen_shaders_main_changed(video_screen_shaders_t *store)
{
   unsigned i;
   for (i = 0; i < VIDEO_SCREEN_SHADERS_SLOTS; i++)
   {
      video_screen_shaders_slot_t *slot = &store->slot[i];
      if (     *slot->path
            && (   slot->refused
                || retro_atomic_load_acquire_int(&store->report.refused[i])
                   == slot->gen))
         video_screen_shaders_regen(store, slot);
   }
}

void video_screen_shaders_unload(video_screen_shaders_t *store)
{
   unsigned i, s;
   for (s = 0; s < RETRO_VIDEO_SCREENS_MAX; s++)
      store->path[s][0] = '\0';
   for (i = 0; i < VIDEO_SCREEN_SHADERS_SLOTS; i++)
      if (*store->slot[i].path)
         video_screen_shaders_retire(store, i);
   video_screen_shaders_reap(store);
}

void video_screen_shaders_driver_gone(video_screen_shaders_t *store)
{
   unsigned i;
   while (store->retired)
   {
      video_screen_shaders_retired_t *retired = store->retired;
      store->retired = retired->next;
      free(retired->preset);
      free(retired);
   }
   for (i = 0; i < VIDEO_SCREEN_SHADERS_SLOTS; i++)
   {
      video_screen_shaders_slot_t *slot = &store->slot[i];
      retro_atomic_store_release_int(&store->report.built[i], 0);
      retro_atomic_store_release_int(&store->report.failed[i], 0);
      retro_atomic_store_release_int(&store->report.refused[i], 0);
      retro_atomic_store_release_int(&store->report.released[i], 0);
      retro_atomic_store_release_int(&store->report.wanted[i], 0);
      /* A file that did not parse had nothing on the driver */
      if (slot->preset)
      {
         video_screen_shaders_regen(store, slot);
         slot->named = false;
      }
   }
}

enum video_screen_shader_state video_screen_shaders_state(
      const video_screen_shaders_t *store, unsigned screen)
{
   unsigned i;
   const video_screen_shaders_slot_t *slot;
   if (screen >= RETRO_VIDEO_SCREENS_MAX)
      return VIDEO_SCREEN_SHADER_STATE_NONE;
   for (i = 0; i < VIDEO_SCREEN_SHADERS_SLOTS; i++)
      if (store->slot[i].screens & (1u << screen))
         break;
   if (i == VIDEO_SCREEN_SHADERS_SLOTS)
      return VIDEO_SCREEN_SHADER_STATE_NONE;
   slot = &store->slot[i];
   if (     slot->failed
         || slot->refused
         || !(store->types & (1u << slot->type)))
      return VIDEO_SCREEN_SHADER_STATE_FAILED;
   if (slot->built)
      return VIDEO_SCREEN_SHADER_STATE_RUNNING;
   return VIDEO_SCREEN_SHADER_STATE_LOADING;
}
