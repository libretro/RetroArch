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
#ifndef __VIDEO_SCREEN_SHADERS_H
#define __VIDEO_SCREEN_SHADERS_H

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_miscellaneous.h>
#include <retro_atomic.h>
#include <libretro.h>

#include "video_screen_prefs.h"

RETRO_BEGIN_DECLS

#define VIDEO_SCREEN_SHADERS_SLOTS RETRO_VIDEO_SCREENS_MAX

struct video_shader;
struct shader_load_deferred;
struct glslang_last_pass;

/* The driver's answers about each slot, by release stores; the main
 * thread reads them with acquire in its frame step, and stores failed
 * itself for a generation whose load did not begin or ended without
 * one. Generations are never 0 and never reused. */
typedef struct video_screen_shaders_report
{
   retro_atomic_int_t built[VIDEO_SCREEN_SHADERS_SLOTS];    /* last generation built (a chain or a template) */
   retro_atomic_int_t failed[VIDEO_SCREEN_SHADERS_SLOTS];   /* last generation that could not be built */
   retro_atomic_int_t refused[VIDEO_SCREEN_SHADERS_SLOTS];  /* last generation it cannot run now */
   retro_atomic_int_t released[VIDEO_SCREEN_SHADERS_SLOTS]; /* no chain from a generation up to this is left */
   retro_atomic_int_t wanted[VIDEO_SCREEN_SHADERS_SLOTS];   /* vulkan, glcore: chains still needed from the current one */
} video_screen_shaders_report_t;

/* One preset file in use */
typedef struct video_screen_shaders_slot
{
   char path[PATH_MAX_LENGTH];        /* resolved; "" free */
   struct video_shader *preset;       /* parsed here, then only lent */
   void *read;                        /* parsed on a task: no preset yet */
   struct glslang_last_pass *last_pass; /* of preset, or NULL: not read */
   void *files;                       /* ... for its first load, or NULL */
   unsigned type;                     /* enum rarch_shader_type */
   unsigned screens;                  /* the screens on it */
   unsigned posted;                   /* screens returned since they picked it */
   int gen;
   bool failed;                       /* parse or build failed: None */
   bool refused;                      /* the driver cannot run it now */
   bool named;                        /* a map has lent its preset */
   bool built;                        /* its built line logged */
   struct shader_load_deferred *load; /* in flight, on the heap */
} video_screen_shaders_slot_t;

/* A preset no slot holds, kept until no chain from it is left */
typedef struct video_screen_shaders_retired
{
   struct video_screen_shaders_retired *next;
   struct video_shader *preset;
   struct shader_load_deferred *load; /* dropped, reading preset until let go */
   unsigned slot;
   int gen;
   bool named;
} video_screen_shaders_retired_t;

enum video_screen_shader_state
{
   VIDEO_SCREEN_SHADER_STATE_NONE = 0, /* no file */
   VIDEO_SCREEN_SHADER_STATE_LOADING,
   VIDEO_SCREEN_SHADER_STATE_RUNNING,
   VIDEO_SCREEN_SHADER_STATE_FAILED    /* drawn as None */
};

/* The screens' own shader preset files. Main thread only, but for the
 * report the driver writes. */
typedef struct video_screen_shaders
{
   /* Each screen's own file as the user picked it or the file holds it;
    * kept while its Shader is not File, for the row's Left and Right.
    * "" none. */
   char path[RETRO_VIDEO_SCREENS_MAX][PATH_MAX_LENGTH];
   video_screen_shaders_slot_t slot[VIDEO_SCREEN_SHADERS_SLOTS];
   video_screen_shaders_report_t report;
   video_screen_shaders_retired_t *retired;
   char directory[PATH_MAX_LENGTH];
   char scratch[PATH_MAX_LENGTH];     /* the frame's: a file resolved */
   unsigned types;                    /* the last frame's @types */
   int next_gen;
   bool later;                        /* prepare may leave files to a task */
} video_screen_shaders_t;

/* Resolve and parse configured files when preferences change. With
 * @store's later set they are read on a task where there is one: a
 * screen draws as it did until its file is built. */
void video_screen_shaders_prepare(video_screen_shaders_t *store,
      const video_screen_values_t *resolved, unsigned num_screens,
      const char *shader_dir);

/* Main thread, once a frame: takes the files a task has read, each a new
 * generation */
void video_screen_shaders_read(video_screen_shaders_t *store);

/* Main thread, once a frame. Takes
 * the driver's report; frees each retired preset whose generation was
 * never named or is released and that no load reads; sets @map's
 * unshaded (whole: the None screens too), own, own_slot, own_preset,
 * own_gen and own_report, own_gen of a slot with no own_preset its
 * newest retired generation.
 * @types: the 1u << RARCH_SHADER_ bits the driver runs for a screen.
 * @shaders_on: video_shader_enable and shader_active. Returns the
 * screens whose file failed, was refused or does not run here, each
 * once while it keeps that file. */
unsigned video_screen_shaders_frame(video_screen_shaders_t *store,
      const video_screen_values_t *resolved, unsigned num_screens,
      unsigned types, bool shaders_on,
      video_views_map_t *map);

/* The main preset changed: each refused slot gets a new generation. */
void video_screen_shaders_main_changed(video_screen_shaders_t *store);
/* Content unloaded: every slot retired, the paths cleared. */
void video_screen_shaders_unload(video_screen_shaders_t *store);
/* The driver is gone, its chains and loads with it: retired presets
 * freed, the report cleared, each parsed file a new generation. */
void video_screen_shaders_driver_gone(video_screen_shaders_t *store);
/* Screen @screen's file as of the last frame */
enum video_screen_shader_state video_screen_shaders_state(
      const video_screen_shaders_t *store, unsigned screen);

RETRO_END_DECLS

#endif
