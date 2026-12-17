/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2014-2017 - Jean-André Santoni
 *  Copyright (C) 2015-2018 - Andre Leiradella
 *  Copyright (C) 2018-2020 - natinusala
 *  Copyright (C) 2019-2020 - James Leaver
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

#include <string/stdstring.h>
#include <file/file_path.h>
#include <formats/image.h>
#include <streams/image_texture_file.h>

#include "../gfx_widgets.h"
#include "../gfx_animation.h"
#include "../gfx_display.h"
#include "../../core_info.h"
#include "../../playlist.h"
#include "../../paths.h"

#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#include <compat/strl.h>
#include <queues/mpsc_stack.h>
#endif

#define LOAD_CONTENT_ANIMATION_FADE_IN_DURATION   466.0f
#define LOAD_CONTENT_ANIMATION_SLIDE_DURATION     666.0f
#define LOAD_CONTENT_ANIMATION_WAIT_DURATION      1000.0f
#define LOAD_CONTENT_ANIMATION_FADE_OUT_DURATION  433.0f

/* Widget state */

enum gfx_widget_load_content_animation_status
{
   GFX_WIDGET_LOAD_CONTENT_IDLE = 0,
   GFX_WIDGET_LOAD_CONTENT_BEGIN,
   GFX_WIDGET_LOAD_CONTENT_FADE_IN,
   GFX_WIDGET_LOAD_CONTENT_SLIDE,
   GFX_WIDGET_LOAD_CONTENT_WAIT,
   GFX_WIDGET_LOAD_CONTENT_FADE_OUT
};

struct gfx_widget_load_content_animation_state
{
   /* Hot fields - accessed every frame in _frame() */
   gfx_display_t *p_disp;
   gfx_surface_t *icon_texture;
   unsigned icon_loaded_size;   /* the icon_size its texture was made for */
   unsigned bg_shadow_height;
   unsigned margin_shadow_width;
   unsigned icon_size;
   unsigned content_name_color;
   unsigned system_name_color;
   unsigned content_name_width;
   unsigned system_name_width;

   unsigned bg_width;
   unsigned bg_height;

   float timer;      /* float alignment */
   float bg_x;
   float bg_y;
   float alpha;
   float slide_offset;
   float bg_shadow_top_y;
   float bg_shadow_bottom_y;
   float margin_shadow_left_x;
   float margin_shadow_right_x;
   float icon_x_start;
   float icon_x_end;
   float icon_y;

   float text_x_start;
   float text_x_end;
   float content_name_y;
   float system_name_y;

   float bg_alpha;
   float bg_underlay_alpha;
   float bg_shadow_alpha;

   float bg_color[16];
   float bg_underlay_color[16];
   float bg_shadow_top_color[16];
   float bg_shadow_bottom_color[16];
   float margin_shadow_left_color[16];
   float margin_shadow_right_color[16];
   float icon_color[16];

   enum gfx_widget_load_content_animation_status status;

   size_t content_name_len;
   size_t system_name_len;

   bool has_icon;

   /* Read progress as a percentage, drawn after the content name.
    * -1 means "no progress to show": the state for a load that did
    * not stream its content in ahead of time, and the state this
    * widget has always been in.  Read every frame while a load is
    * streaming, so it belongs with the hot fields rather than the
    * cold ones below. */
   int8_t progress;

   /* Cold fields - only touched at startup/layout, not per-frame.
    * Kept at end to avoid polluting cache lines used by _frame(). */
   char content_name[512];
   char system_name[512];
   char icon_directory[DIR_MAX_LENGTH];
   char icon_file[NAME_MAX_LENGTH];

   char icon_path[PATH_MAX_LENGTH];
};

typedef struct gfx_widget_load_content_animation_state gfx_widget_load_content_animation_state_t;

static gfx_widget_load_content_animation_state_t p_w_load_content_animation_st = {
   NULL,                               /* p_disp */
   NULL,                               /* icon_texture */
   0,                                  /* icon_loaded_size */
   0,                                  /* bg_shadow_height */
   0,                                  /* margin_shadow_width */
   0,                                  /* icon_size */
   0xE0E0E0FF,                         /* content_name_color */
   0xCFCFCFFF,                         /* system_name_color */
   0,                                  /* content_name_width */
   0,                                  /* system_name_width */

   0,                                  /* bg_width */
   0,                                  /* bg_height */

   0.0f,                               /* timer */
   0.0f,                               /* bg_x */
   0.0f,                               /* bg_y */
   0.0f,                               /* alpha */
   0.0f,                               /* slide_offset */
   0.0f,                               /* bg_shadow_top_y */
   0.0f,                               /* bg_shadow_bottom_y */
   0.0f,                               /* margin_shadow_left_x */
   0.0f,                               /* margin_shadow_right_x */
   0.0f,                               /* icon_x_start */
   0.0f,                               /* icon_x_end */
   0.0f,                               /* icon_y */

   0.0f,                               /* text_x_start */
   0.0f,                               /* text_x_end */
   0.0f,                               /* content_name_y */
   0.0f,                               /* system_name_y */

   0.95f,                              /* bg_alpha */
   0.5f,                               /* bg_underlay_alpha */
   0.4f,                               /* bg_shadow_alpha */

   COLOR_HEX_TO_FLOAT(0x000000, 1.0f), /* bg_color */
   COLOR_HEX_TO_FLOAT(0x505050, 1.0f), /* bg_underlay_color */
   COLOR_HEX_TO_FLOAT(0x000000, 0.0f), /* bg_shadow_top_color */
   COLOR_HEX_TO_FLOAT(0x000000, 0.0f), /* bg_shadow_bottom_color */
   COLOR_HEX_TO_FLOAT(0x000000, 0.0f), /* margin_shadow_left_color */
   COLOR_HEX_TO_FLOAT(0x000000, 0.0f), /* margin_shadow_right_color */
   COLOR_HEX_TO_FLOAT(0xE0E0E0, 1.0f), /* icon_color */

   GFX_WIDGET_LOAD_CONTENT_IDLE,       /* status */

   0,                                  /* content_name_len */
   0,                                  /* system_name_len */

   false,                              /* has_icon */

   -1,                                 /* progress */

   {'\0'},                             /* content_name */
   {'\0'},                             /* system_name */
   {'\0'},                             /* icon_directory */
   {'\0'},                             /* icon_file */
   {'\0'}                              /* icon_path */
};

/* Utilities */

static void gfx_widget_load_content_animation_reset(void)
{
   gfx_widget_load_content_animation_state_t *state = &p_w_load_content_animation_st;
   uintptr_t alpha_tag                              = (uintptr_t)&state->alpha;
   uintptr_t slide_offset_tag                       = (uintptr_t)&state->slide_offset;
   uintptr_t timer_tag                              = (uintptr_t)&state->timer;

   /* Kill any existing timers/animations */
   gfx_animation_kill_widget_by_tag(&timer_tag);
   gfx_animation_kill_widget_by_tag(&alpha_tag);
   gfx_animation_kill_widget_by_tag(&slide_offset_tag);

   /* Reset pertinent state parameters */
   state->status             = GFX_WIDGET_LOAD_CONTENT_IDLE;
   state->alpha              = 0.0f;
   state->slide_offset       = 0.0f;
   state->content_name[0]    = '\0';
   state->system_name[0]     = '\0';
   state->progress           = -1;
   state->icon_file[0]       = '\0';
   state->has_icon           = false;
   state->content_name_width = 0;
   state->system_name_width  = 0;
   state->content_name_len   = 0;
   state->system_name_len    = 0;

   gfx_surface_free(state->icon_texture);
   state->icon_texture = NULL;
}

static void gfx_widget_load_content_animation_load_icon(void)
{
   gfx_widget_load_content_animation_state_t *state = &p_w_load_content_animation_st;

   /* In all cases, unload any existing icon texture */
   gfx_surface_free(state->icon_texture);
   state->icon_texture = NULL;

   /* If widget has a valid icon set, load it */
   if (state->has_icon)
   {
      char path[PATH_MAX_LENGTH];
      fill_pathname_join_special(path, state->icon_directory,
            state->icon_file, sizeof(path));
      state->icon_texture = gfx_surface_new_still(
            gfx_display_texture_filter());
      /* At the size it is drawn: a theme's system icon is a few
       * hundred pixels square for a box some seventy across, so the
       * rest was only decoded, uploaded and minified away.  The rows
       * go through the downscale sink straight to that size, on the
       * main thread as before - the animation plays while the content
       * loads, when a task could not be relied on to land in time.
       * No size yet (layout has not run): the icon whole. */
      if (state->icon_size)
      {
         image_texture_request_t req;
         /* On the heap: gfx_surface_submit_image takes the image,
          * struct and pixels both, and frees it once uploaded */
         struct texture_image *img = (struct texture_image*)
            calloc(1, sizeof(*img));
         req.rgba            = gfx_surface_wants_rgba();
         req.want_10bit      = false;
         req.want_fp16       = false;
         req.want_compressed = false;
         if (img)
         {
            img->supports_rgba = req.rgba;
            if (image_texture_load_request_sink(img, path, &req,
                     state->icon_size, &image_texture_downscale_sink))
            {
               image_texture_scale(img, 0, state->icon_size);
               gfx_surface_submit_image(state->icon_texture, img);
            }
            else
            {
               image_texture_free(img);
               free(img);
            }
         }
      }
      else
         gfx_surface_submit_file(state->icon_texture, path,
               gfx_surface_wants_rgba());
      state->icon_loaded_size = state->icon_size;
   }
}

/* Callbacks */

static void gfx_widget_load_content_animation_fade_out_cb(void *userdata)
{
   /* Animation is complete - reset widget */
   gfx_widget_load_content_animation_reset();
}

static void gfx_widget_load_content_animation_wait_cb(void *userdata)
{
   gfx_widget_load_content_animation_state_t *state = (gfx_widget_load_content_animation_state_t*)userdata;
   uintptr_t alpha_tag                              = (uintptr_t)&state->alpha;
   gfx_animation_ctx_entry_t animation_entry;

   /* Trigger fade out animation */
   state->alpha                 = 1.0f;

   animation_entry.easing_enum  = EASING_OUT_QUAD;
   animation_entry.tag          = alpha_tag;
   animation_entry.duration     = LOAD_CONTENT_ANIMATION_FADE_OUT_DURATION;
   animation_entry.target_value = 0.0f;
   animation_entry.subject      = &state->alpha;
   animation_entry.cb           = gfx_widget_load_content_animation_fade_out_cb;
   animation_entry.userdata     = NULL;

   gfx_animation_push_widget(&animation_entry);
   state->status = GFX_WIDGET_LOAD_CONTENT_FADE_OUT;
}

static void gfx_widget_load_content_animation_slide_cb(void *userdata)
{
   gfx_widget_load_content_animation_state_t *state = (gfx_widget_load_content_animation_state_t*)userdata;
   gfx_timer_ctx_entry_t timer;

   /* Start wait timer */
   timer.duration = LOAD_CONTENT_ANIMATION_WAIT_DURATION;
   timer.cb       = gfx_widget_load_content_animation_wait_cb;
   timer.userdata = state;

   gfx_animation_timer_start_widget(&state->timer, &timer);
   state->status = GFX_WIDGET_LOAD_CONTENT_WAIT;
}

static void gfx_widget_load_content_animation_fade_in_cb(void *userdata)
{
   gfx_widget_load_content_animation_state_t *state = (gfx_widget_load_content_animation_state_t*)userdata;
   uintptr_t slide_offset_tag                       = (uintptr_t)&state->slide_offset;
   gfx_animation_ctx_entry_t animation_entry;

   /* Trigger slide animation */
   state->slide_offset          = 0.0f;

   animation_entry.easing_enum  = EASING_IN_OUT_QUAD;
   animation_entry.tag          = slide_offset_tag;
   animation_entry.duration     = LOAD_CONTENT_ANIMATION_SLIDE_DURATION;
   animation_entry.target_value = 1.0f;
   animation_entry.subject      = &state->slide_offset;
   animation_entry.cb           = gfx_widget_load_content_animation_slide_cb;
   animation_entry.userdata     = state;

   gfx_animation_push_widget(&animation_entry);
   state->status = GFX_WIDGET_LOAD_CONTENT_SLIDE;
}

/* Widget interface */

/* Set the read percentage shown after the content name, or -1 to
 * show none.  Safe to call whether or not the animation is running:
 * a value set while idle is simply what the next animation starts
 * with, and the reset on start clears it. */
static void gfx_widget_set_load_content_progress_state(int8_t progress)
{
   p_w_load_content_animation_st.progress =
         (progress > 100) ? 100 : progress;
}

/* A start or a progress update from any thread, applied by the
 * widgets' owner in iterate(). A start carries what was resolved for
 * it on the producer's thread, under the names the widget keeps. */
struct load_content_cmd
{
   mpsc_stack_node_t link;  /* first: the stack's, from push to drain */
   bool   start;
   int8_t progress;         /* not a start */
};

/* Progress updates need only the common header. */
struct load_content_start_cmd
{
   struct load_content_cmd base;
   size_t content_name_len;
   size_t system_name_len;
   bool   resolved;
   bool   has_icon;
   char   content_name[512];
   char   system_name[512];
   char   icon_directory[DIR_MAX_LENGTH];
   char   icon_file[NAME_MAX_LENGTH];
   char   icon_path[PATH_MAX_LENGTH];
};

static mpsc_stack_t load_content_pending;

void gfx_widget_set_load_content_progress(int8_t progress)
{
   struct load_content_cmd *cmd = (struct load_content_cmd*)
      malloc(sizeof(*cmd));
   if (!cmd)
      return;
   cmd->start    = false;
   cmd->progress = progress;
   mpsc_stack_push(&load_content_pending, &cmd->link);
}

static bool gfx_widget_start_load_content_animation_resolve(
      struct load_content_start_cmd *state)
{

   const char *content_path                         = path_get(RARCH_PATH_CONTENT);
   const char *core_path                            = path_get(RARCH_PATH_CORE);
   playlist_t *playlist                             = playlist_get_cached();
   core_info_t *core_info                           = NULL;

   bool playlist_entry_found                        = false;
   bool has_content                                 = false;
   bool has_system                                  = false;
   bool has_db_name                                 = false;

   state->content_name[0]   = '\0';
   state->system_name[0]    = '\0';
   /* The directory the widgets set at init, before any start */
   strlcpy(state->icon_directory, dispwidget_get_ptr()->monochrome_png_path,
         sizeof(state->icon_directory));
   state->icon_file[0]      = '\0';
   state->icon_path[0]      = '\0';
   state->content_name_len  = 0;
   state->system_name_len   = 0;
   state->has_icon          = false;

   /* Sanity check - we require a valid core path,
    * and must reject the dummy/builtin core.
    * Content-less cores are allowed: the absence of
    * content alone is not a reason to skip the animation,
    * only the builtin dummy core must be filtered out. */
   if (   (!core_path || !*core_path)
       || memcmp(core_path, "builtin", 7) == 0)
      return false;

   /* Check core validity */
   if (!core_info_find(core_path, &core_info))
      return false;

   core_path = core_info->path;

   /* Parse content path
    * > If we have a cached playlist, attempt to find
    *   the entry label for the current content
    * > Skip playlist lookup for content-less cores */
   if (playlist && content_path && *content_path)
   {
      const struct playlist_entry *entry = NULL;
#ifdef HAVE_MENU
      menu_handle_t *menu                = menu_state_get_ptr()->driver_data;

      /* If we have an active menu, playlist entry
       * index can be obtained directly */
      if (menu)
      {
         if (playlist_index_is_valid(
               playlist, menu->rpl_entry_selection_ptr,
               content_path, core_path))
            playlist_get_index(
                  playlist, menu->rpl_entry_selection_ptr,
                  &entry);
      }
      else
#endif
      {
         /* No menu - have to search playlist... */
         playlist_get_index_by_path(playlist, content_path,
               &entry);

         if (   entry
             && entry->core_path && *entry->core_path)
         {
            const char *entry_core_file = path_basename_nocompression(
                  entry->core_path);

            /* Check whether core matches... */
            if (    (!entry_core_file || !*entry_core_file)
                || !string_starts_with(entry_core_file,
                     core_info->core_file_id.str))
               entry = NULL;
         }
      }

      /* If playlist entry is valid, extract all
       * available information */
      if (entry)
      {
         playlist_entry_found = true;

         /* Get entry label */
         if (entry->label && *entry->label)
         {
            state->content_name_len = strlcpy(state->content_name,
                  entry->label, sizeof(state->content_name));
            has_content = true;
         }

         /* Get entry db_name, */
         if (entry->db_name && *entry->db_name)
         {
            state->system_name_len = fill_pathname(
                  state->system_name, entry->db_name, "",
                  sizeof(state->system_name));

            has_system  = true;
            has_db_name = true;
         }
      }

      /* If content was found in playlist but the entry
       * did not have a db_name, use playlist name itself
       * as the system name */
      if (      playlist_entry_found
            && !has_system)
      {
         const char *playlist_path = playlist_get_conf_path(playlist);

         if (playlist_path && *playlist_path)
         {
            size_t system_name_len;
            char new_system_name[512];

            fill_pathname(new_system_name, playlist_path, "", sizeof(new_system_name));
            system_name_len = fill_pathname_base(
                  state->system_name, new_system_name,
                  sizeof(state->system_name));

            /* Exclude history and favourites playlists */
            if (   string_ends_with_size(state->system_name, "_history",
                     system_name_len, STRLEN_CONST("_history"))
                || string_ends_with_size(state->system_name, "_favorites",
                     system_name_len, STRLEN_CONST("_favorites")))
               state->system_name[0] = '\0';

            /* Check whether a valid system name was found */
            if (*state->system_name)
            {
               state->system_name_len = system_name_len;
               has_system  = true;
               has_db_name = true;
            }
         }
      }
   }

   /* If we haven't yet set the content name,
    * use content file name as a fallback, or
    * the core display name for content-less cores */
   if (!has_content)
   {
      if (content_path && *content_path)
         state->content_name_len = fill_pathname(
               state->content_name, path_basename(content_path),
               "", sizeof(state->content_name));
      else if (core_info->display_name && *core_info->display_name)
         state->content_name_len = strlcpy(state->content_name,
               core_info->display_name, sizeof(state->content_name));
      else
         state->content_name_len = strlcpy_lit(state->content_name,
               "RetroArch", sizeof(state->content_name));
   }

   /* Check whether system name has been set or if the name
    * is a copy of info file database with multiple entries */
   if (!has_system || memchr(state->system_name, '|', state->system_name_len))
   {
      /* Use core display name, if available */
      if (core_info->display_name && *core_info->display_name)
         state->system_name_len = strlcpy(state->system_name,
               core_info->display_name, sizeof(state->system_name));
      /* Otherwise, just use 'RetroArch' as a fallback */
      else
         state->system_name_len = strlcpy_lit(state->system_name,
               "RetroArch", sizeof(state->system_name));
   }

   /* > Content name has been determined
    * > System name has been determined
    * All that remains is the icon */

   /* Skip all icon filesystem checks if no icon directory
    * is set */
   if (!*state->icon_directory)
      goto icon_done;

   /* Get icon filename
    * > Use db_name, if available */
   if (has_db_name)
   {
      fill_pathname(state->icon_file,
            state->system_name,
            ".png",
            sizeof(state->icon_file));

      fill_pathname_join_special(state->icon_path,
            state->icon_directory, state->icon_file,
            sizeof(state->icon_path));

      state->has_icon = path_is_valid(state->icon_path);
   }

   /* > If db_name is unavailable (or was extracted
    *   from a playlist with non-standard naming),
    *   try to extract a valid system from the core
    *   itself */
   if (!state->has_icon)
   {
      const char *core_db_name           = NULL;
      struct string_list *databases_list =
            core_info->databases_list;

      /* We can only use the core db_name if the
       * core is associated with exactly one database */
      if (    databases_list
          && (databases_list->size == 1))
         core_db_name = databases_list->elems[0].data;

      if (   (core_db_name && *core_db_name)
          && !string_is_equal(core_db_name, state->system_name))
      {
         fill_pathname(state->icon_file,
               core_db_name,
               ".png",
               sizeof(state->icon_file));

         fill_pathname_join_special(state->icon_path,
               state->icon_directory, state->icon_file,
               sizeof(state->icon_path));

         state->has_icon = path_is_valid(state->icon_path);
      }
   }

   /* > If no system-specific icon is available,
    *   use default 'retroarch' icon as a fallback */
   if (!state->has_icon)
   {
      strlcpy_lit(state->icon_file, "retroarch.png", sizeof(state->icon_file));
      fill_pathname_join_special(state->icon_path,
            state->icon_directory, state->icon_file,
            sizeof(state->icon_path));

      state->has_icon = path_is_valid(state->icon_path);
   }

icon_done:

   /* Truncate long system names */
   if (state->system_name_len > 54)
   {
      state->system_name[51]  = '.';
      state->system_name[52]  = '.';
      state->system_name[53]  = '.';
      state->system_name[54]  = '\0';
      state->system_name_len  = 54;
   }

   return true;
}

bool gfx_widget_start_load_content_animation(void)
{
   bool resolved;
   struct load_content_start_cmd *cmd = (struct load_content_start_cmd*)
      malloc(sizeof(*cmd));
   if (!cmd)
      return false;
   resolved      = gfx_widget_start_load_content_animation_resolve(cmd);
   cmd->base.start = true;
   cmd->resolved = resolved;
   /* The owner may free it from here on */
   mpsc_stack_push(&load_content_pending, &cmd->base.link);
   return resolved;
}

/* The owner's side: a start resets the widget and takes what was
 * resolved for it; a progress update only takes the value. */
static void gfx_widget_load_content_animation_apply_pending(void)
{
   gfx_widget_load_content_animation_state_t *state =
         &p_w_load_content_animation_st;
   mpsc_stack_node_t *link =
         mpsc_stack_reverse(mpsc_stack_drain(&load_content_pending));

   while (link)
   {
      struct load_content_cmd *base = (struct load_content_cmd*)link;
      link = link->next;
      if (!base->start)
         gfx_widget_set_load_content_progress_state(base->progress);
      else
      {
         struct load_content_start_cmd *cmd = (struct load_content_start_cmd*)base;
         gfx_widget_load_content_animation_reset();
         if (cmd->resolved)
         {
            strlcpy(state->content_name, cmd->content_name,
                  sizeof(state->content_name));
            strlcpy(state->system_name, cmd->system_name,
                  sizeof(state->system_name));
            strlcpy(state->icon_directory, cmd->icon_directory,
                  sizeof(state->icon_directory));
            strlcpy(state->icon_file, cmd->icon_file,
                  sizeof(state->icon_file));
            strlcpy(state->icon_path, cmd->icon_path,
                  sizeof(state->icon_path));
            state->content_name_len = cmd->content_name_len;
            state->system_name_len  = cmd->system_name_len;
            state->has_icon         = cmd->has_icon;
            state->status           = GFX_WIDGET_LOAD_CONTENT_BEGIN;
         }
      }
      free(base);
   }
}

/* Widget layout() */

static void gfx_widget_load_content_animation_calculate(
      dispgfx_widget_t *p_dispwidget,
      gfx_widget_load_content_animation_state_t *state)
{
   int content_name_width;
   int system_name_width;
   int text_width;

   unsigned last_video_width            = VIDEO_SCALE_W(p_dispwidget->last_video_dims);
   unsigned widget_padding              = p_dispwidget->simple_widget_padding;

   gfx_widget_font_data_t *font_regular = &p_dispwidget->gfx_widget_fonts.regular;
   gfx_widget_font_data_t *font_bold    = &p_dispwidget->gfx_widget_fonts.bold;

   /* Get overall text width
    * > Uses cached string lengths to avoid per-call strlen() */
   content_name_width = font_driver_get_message_width(
         font_bold->font, state->content_name,
         state->content_name_len, 1.0f);
   system_name_width = font_driver_get_message_width(
         font_regular->font, state->system_name,
         state->system_name_len, 1.0f);

   state->content_name_width = (content_name_width > 0) ?
         (unsigned)content_name_width : 0;
   state->system_name_width  = (system_name_width > 0) ?
         (unsigned)system_name_width : 0;

   text_width = (state->content_name_width > state->system_name_width)
         ? (int)state->content_name_width
         : (int)state->system_name_width;

   /* Now we have the text width, can determine
    * final icon/text x draw positions */
   state->icon_x_end = ((int)last_video_width - text_width -
         (int)state->icon_size - (3 * (int)widget_padding)) >> 1;
   if (state->icon_x_end < (int)widget_padding)
      state->icon_x_end = widget_padding;

   state->text_x_end = state->icon_x_end +
         (float)(state->icon_size + widget_padding);
}

static void gfx_widget_load_content_animation_layout(
      void *data,
      bool is_threaded, const char *dir_assets, char *font_path)
{
   dispgfx_widget_t *p_dispwidget                   = (dispgfx_widget_t*)data;
   gfx_widget_load_content_animation_state_t *state = &p_w_load_content_animation_st;

   unsigned last_video_width                        = VIDEO_SCALE_W(p_dispwidget->last_video_dims);
   unsigned last_video_height                       = VIDEO_SCALE_H(p_dispwidget->last_video_dims);
   unsigned widget_padding                          = p_dispwidget->simple_widget_padding;

   gfx_widget_font_data_t *font_regular             = &p_dispwidget->gfx_widget_fonts.regular;
   gfx_widget_font_data_t *font_bold                = &p_dispwidget->gfx_widget_fonts.bold;

   /* Icon layout */
   state->icon_size = (unsigned)((((float)font_regular->line_height +
         (float)font_bold->line_height) * 1.6f) + 0.5f);
   /* The icon is made at the size it is drawn: made for another, it
    * is made again */
   if (state->icon_texture && state->icon_loaded_size != state->icon_size)
      gfx_widget_load_content_animation_load_icon();
   state->icon_x_start = (float)(last_video_width  - state->icon_size) * 0.5f;
   state->icon_y       = (float)(last_video_height - state->icon_size) * 0.5f;
   /* > Note: cannot determine state->icon_x_end
    *   until text strings are set */

   /* Background layout */
   state->bg_width  = last_video_width;
   state->bg_height = state->icon_size + (widget_padding * 2);
   state->bg_x      = 0.0f;
   state->bg_y      = (float)(last_video_height - state->bg_height) * 0.5f;

   /* Background shadow layout */
   state->bg_shadow_height   = (unsigned)((float)state->bg_height * 0.3f);
   state->bg_shadow_top_y    = state->bg_y - (float)state->bg_shadow_height;
   state->bg_shadow_bottom_y = state->bg_y + (float)state->bg_height;

   /* Margin shadow layout */
   state->margin_shadow_width   = widget_padding;
   state->margin_shadow_left_x  = 0.0f;
   state->margin_shadow_right_x = (float)(last_video_width - widget_padding);

   /* Text layout */
   state->text_x_start   = state->icon_x_start +
         (float)(state->icon_size + widget_padding);
   state->content_name_y = state->icon_y +
         ((float)state->icon_size * 0.3f) +
         (float)font_bold->line_centre_offset;
   state->system_name_y  = state->icon_y +
         ((float)state->icon_size * 0.7f) +
         (float)font_regular->line_centre_offset;
   /* > Note: cannot determine state->text_x_end
    *   until text strings are set */

   /* Recalculate end positions if layout changes after start */
   if (state->status > GFX_WIDGET_LOAD_CONTENT_BEGIN)
      gfx_widget_load_content_animation_calculate(p_dispwidget, state);
}

/* Widget iterate() */

static void gfx_widget_load_content_animation_iterate(void *user_data,
      unsigned dims, bool fullscreen,
      const char *dir_assets, char *font_path,
      bool is_threaded)
{
   gfx_widget_load_content_animation_state_t *state = &p_w_load_content_animation_st;

   gfx_widget_load_content_animation_apply_pending();

   if (state->status == GFX_WIDGET_LOAD_CONTENT_BEGIN)
   {
      dispgfx_widget_t *p_dispwidget       = (dispgfx_widget_t*)user_data;
      uintptr_t alpha_tag                  = (uintptr_t)&state->alpha;

      gfx_animation_ctx_entry_t animation_entry;

      /* Load icon texture */
      gfx_widget_load_content_animation_load_icon();

      /* Calculate positions */
      gfx_widget_load_content_animation_calculate(p_dispwidget, state);

      /* Pre-set color alpha values for the bg_alpha == 1.0
       * case (FADE_IN, SLIDE, WAIT states). The _frame() function
       * will only recalculate these when bg_alpha < 1.0 (FADE_OUT). */
      state->bg_shadow_top_color[3]     = state->bg_shadow_alpha;
      state->bg_shadow_top_color[7]     = state->bg_shadow_alpha;
      state->bg_shadow_bottom_color[11] = state->bg_shadow_alpha;
      state->bg_shadow_bottom_color[15] = state->bg_shadow_alpha;
      gfx_display_set_alpha(state->bg_color, state->bg_alpha);
      gfx_display_set_alpha(state->bg_underlay_color, state->bg_underlay_alpha);

      /* Trigger fade in animation */
      state->alpha                 = 0.0f;

      animation_entry.easing_enum  = EASING_OUT_QUAD;
      animation_entry.tag          = alpha_tag;
      animation_entry.duration     = LOAD_CONTENT_ANIMATION_FADE_IN_DURATION;
      animation_entry.target_value = 1.0f;
      animation_entry.subject      = &state->alpha;
      animation_entry.cb           = gfx_widget_load_content_animation_fade_in_cb;
      animation_entry.userdata     = state;

      gfx_animation_push_widget(&animation_entry);
      state->status = GFX_WIDGET_LOAD_CONTENT_FADE_IN;
   }
}

/* Widget frame() */

static void gfx_widget_load_content_animation_frame(void *data, void *user_data)
{
   gfx_widget_load_content_animation_state_t *state = &p_w_load_content_animation_st;

   if (state->status != GFX_WIDGET_LOAD_CONTENT_IDLE)
   {
      float bg_alpha;
      float icon_alpha;
      float text_alpha;

      float icon_x;
      float text_x;
      video_frame_info_t *video_info       = (video_frame_info_t*)data;
      dispgfx_widget_t *p_dispwidget       = (dispgfx_widget_t*)user_data;

      unsigned video_width                 = VIDEO_SCALE_W(video_info->dims);
      unsigned video_height                = VIDEO_SCALE_H(video_info->dims);
      void *userdata                       = video_info->userdata;

      gfx_widget_font_data_t *font_regular = &p_dispwidget->gfx_widget_fonts.regular;
      gfx_widget_font_data_t *font_bold    = &p_dispwidget->gfx_widget_fonts.bold;
      size_t msg_queue_size                = p_dispwidget->current_msgs_size;
      gfx_display_t            *p_disp     = state->p_disp;
      gfx_display_ctx_driver_t *dispctx    = p_disp->dispctx;

      /* Frame-local copies of the tintable colours.  This function runs
       * on the video thread, while gfx_widgets_iterate() and the
       * gfx_animation_update() callbacks own
       * p_w_load_content_animation_st on the main thread.  Tinting in
       * place made the video thread a second writer to that struct. */
      float bg_color[16];
      float bg_underlay_color[16];
      float bg_shadow_top_color[16];
      float bg_shadow_bottom_color[16];
      float icon_color[16];
      float margin_shadow_left_color[16];
      float margin_shadow_right_color[16];
      unsigned content_name_color          = state->content_name_color;
      unsigned system_name_color           = state->system_name_color;

      memcpy(bg_color, state->bg_color, sizeof(bg_color));
      memcpy(bg_underlay_color, state->bg_underlay_color,
            sizeof(bg_underlay_color));
      memcpy(bg_shadow_top_color, state->bg_shadow_top_color,
            sizeof(bg_shadow_top_color));
      memcpy(bg_shadow_bottom_color, state->bg_shadow_bottom_color,
            sizeof(bg_shadow_bottom_color));
      memcpy(icon_color, state->icon_color, sizeof(icon_color));
      memcpy(margin_shadow_left_color, state->margin_shadow_left_color,
            sizeof(margin_shadow_left_color));
      memcpy(margin_shadow_right_color, state->margin_shadow_right_color,
            sizeof(margin_shadow_right_color));

#ifdef HAVE_MENU
      /* Draw nothing if menu is currently active */
      if (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE)
         return;
#endif

      /* Determine status-dependent opacity/position
       * values */
      switch (state->status)
      {
         case GFX_WIDGET_LOAD_CONTENT_FADE_IN:
            bg_alpha   = 1.0f;
            icon_alpha = state->alpha;
            text_alpha = 0.0f;
            icon_x     = state->icon_x_start;
            text_x     = state->text_x_start;
            break;
         case GFX_WIDGET_LOAD_CONTENT_SLIDE:
            bg_alpha   = 1.0f;
            icon_alpha = 1.0f;
            /* Use 'slide_offset' as the alpha value
             * > Saves having to trigger two animations
             * NOTE: This couples text opacity to the slide position
             * (EASING_IN_OUT_QUAD curve). If a different fade-in curve
             * for text is ever needed, a separate animation must be
             * added with its own float target. */
            text_alpha = state->slide_offset;
            icon_x     = state->icon_x_start + (state->slide_offset *
                  (state->icon_x_end - state->icon_x_start));
            text_x     = state->text_x_start + (state->slide_offset *
                  (state->text_x_end - state->text_x_start));
            break;
         case GFX_WIDGET_LOAD_CONTENT_WAIT:
            bg_alpha   = 1.0f;
            icon_alpha = 1.0f;
            text_alpha = 1.0f;
            icon_x     = state->icon_x_end;
            text_x     = state->text_x_end;
            break;
         case GFX_WIDGET_LOAD_CONTENT_FADE_OUT:
            bg_alpha   = state->alpha;
            icon_alpha = state->alpha;
            text_alpha = state->alpha;
            icon_x     = state->icon_x_end;
            text_x     = state->text_x_end;
            break;
         case GFX_WIDGET_LOAD_CONTENT_BEGIN:
         default:
            bg_alpha   = 1.0f;
            icon_alpha = 0.0f;
            text_alpha = 0.0f;
            icon_x     = state->icon_x_start;
            text_x     = state->text_x_start;
            break;
      }

      /* Draw background */
      if (bg_alpha > 0.0f)
      {
         /* > Set opacity
          * Only recompute alpha values when bg_alpha < 1.0
          * (FADE_OUT state). During FADE_IN, SLIDE, WAIT and BEGIN,
          * bg_alpha is 1.0 and the default color values already
          * have the correct opacity from layout/init. */
         if (bg_alpha < 1.0f)
         {
            float shadow_a = bg_alpha * state->bg_shadow_alpha;
            bg_shadow_top_color[3]     = shadow_a;
            bg_shadow_top_color[7]     = shadow_a;
            bg_shadow_bottom_color[11] = shadow_a;
            bg_shadow_bottom_color[15] = shadow_a;

            gfx_display_set_alpha(bg_color, bg_alpha * state->bg_alpha);
            gfx_display_set_alpha(bg_underlay_color,
                  bg_alpha * state->bg_underlay_alpha);
         }

         /* > Background underlay */
         gfx_display_draw_quad(
               p_disp,
               userdata,
               VIDEO_SCALE_PACK(video_width, video_height),
               0,
               0,
               VIDEO_SCALE_PACK(video_width, video_height),
               VIDEO_SCALE_PACK(video_width, video_height),
               bg_underlay_color,
               NULL);

         /* > Background shadow */
         gfx_display_draw_quad(
               p_disp,
               userdata,
               VIDEO_SCALE_PACK(video_width, video_height),
               state->bg_x,
               state->bg_shadow_top_y,
               VIDEO_SCALE_PACK(state->bg_width, state->bg_shadow_height),
               VIDEO_SCALE_PACK(video_width, video_height),
               bg_shadow_top_color,
               NULL);

         gfx_display_draw_quad(
               p_disp,
               userdata,
               VIDEO_SCALE_PACK(video_width, video_height),
               state->bg_x,
               state->bg_shadow_bottom_y,
               VIDEO_SCALE_PACK(state->bg_width, state->bg_shadow_height),
               VIDEO_SCALE_PACK(video_width, video_height),
               bg_shadow_bottom_color,
               NULL);

         /* > Background */
         gfx_display_draw_quad(
               p_disp,
               userdata,
               VIDEO_SCALE_PACK(video_width, video_height),
               state->bg_x,
               state->bg_y,
               VIDEO_SCALE_PACK(state->bg_width, state->bg_height),
               VIDEO_SCALE_PACK(video_width, video_height),
               bg_color,
               NULL);
      }

      /* Draw icon */
      if (icon_alpha > 0.0f)
      {
         gfx_display_set_alpha(icon_color, icon_alpha);

         if (GFX_SURFACE_HANDLE(state->icon_texture))
         {
            gfx_display_blend_begin(dispctx, userdata);

            gfx_widgets_draw_icon(
                  userdata,
                  p_disp,
                  VIDEO_SCALE_PACK(video_width, video_height),
                  VIDEO_SCALE_PACK(state->icon_size, state->icon_size),
                  GFX_SURFACE_HANDLE(state->icon_texture),
                  icon_x,
                  state->icon_y,
                  0.0f, /* rad */
                  1.0f, /* cos(rad)   = cos(0)  = 1.0f */
                  0.0f, /* sine(rad)  = sine(0) = 0.0f */
                  icon_color);

            gfx_display_blend_end(dispctx, userdata);
         }
         /* If there is no icon, draw a placeholder
          * (otherwise layout will look terrible...) */
         else
            gfx_display_draw_quad(
                  p_disp,
                  userdata,
                  VIDEO_SCALE_PACK(video_width, video_height),
                  icon_x,
                  state->icon_y,
                  VIDEO_SCALE_PACK(state->icon_size, state->icon_size),
                  VIDEO_SCALE_PACK(video_width, video_height),
                  icon_color,
		  NULL);
      }

      /* Draw text */
      /* Use a minimum threshold that maps to at least 1/255
       * alpha. Values below this produce text_alpha_int == 0,
       * meaning fully transparent text - skip the draw entirely. */
      if (text_alpha > (1.0f / 255.0f))
      {
         unsigned text_alpha_int = (unsigned)(text_alpha * 255.0f);
         bool text_drawn         = false;

         /* > Set opacity */
         content_name_color = COLOR_TEXT_ALPHA(content_name_color,
               text_alpha_int);
         system_name_color  = COLOR_TEXT_ALPHA(system_name_color,
               text_alpha_int);

         /* > Content name, with the read percentage after it while
          *   the content is still streaming in */
         if (state->content_name_len > 0)
         {
            if (state->progress >= 0)
            {
               char with_progress[540];
               size_t _len = strlcpy(with_progress, state->content_name,
                     sizeof(with_progress));
               snprintf(with_progress + _len,
                     sizeof(with_progress) - _len, "  %d%%",
                     (int)state->progress);
               gfx_widgets_draw_text(
                     font_bold,
                     with_progress,
                     text_x,
                     state->content_name_y,
                     VIDEO_SCALE_PACK(video_width, video_height),
                     content_name_color,
                     TEXT_ALIGN_LEFT,
                     true);
            }
            else
               gfx_widgets_draw_text(
                     font_bold,
                     state->content_name,
                     text_x,
                     state->content_name_y,
                     VIDEO_SCALE_PACK(video_width, video_height),
                     content_name_color,
                     TEXT_ALIGN_LEFT,
                     true);
            text_drawn = true;
         }

         /* > System name */
         if (state->system_name_len > 0)
         {
            gfx_widgets_draw_text(
                  font_regular,
                  state->system_name,
                  text_x,
                  state->system_name_y,
                  VIDEO_SCALE_PACK(video_width, video_height),
                  system_name_color,
                  TEXT_ALIGN_LEFT,
                  true);
            text_drawn = true;
         }

         /* Only flush text if we actually drew something */
         if (text_drawn)
         {
            /* If the message queue is active, must flush the
             * text here to avoid overlaps */
            if (msg_queue_size > 0)
            {
               gfx_widgets_flush_text(VIDEO_SCALE_PACK(video_width,
                     video_height), font_regular);
               gfx_widgets_flush_text(VIDEO_SCALE_PACK(video_width,
                     video_height), font_bold);
            }
            /* Must also flush text if it overlaps the edge of
             * the screen (otherwise it will bleed through the
             * 'margin' shadows) */
            else
            {
               if (state->system_name_width > video_width -
                     (unsigned)text_x - state->margin_shadow_width)
                  gfx_widgets_flush_text(VIDEO_SCALE_PACK(video_width,
                        video_height), font_regular);

               if (state->content_name_width > video_width -
                     (unsigned)text_x - state->margin_shadow_width)
                  gfx_widgets_flush_text(VIDEO_SCALE_PACK(video_width,
                        video_height), font_bold);
            }
         }
      }

      /* Draw 'margin' shadows
       * > This ensures rendered text is cleanly
       *   truncated when it exceeds the width of
       *   the screen */
      if (bg_alpha > 0.0f)
      {
         /* > Set opacity */
         margin_shadow_left_color[3]   = bg_alpha;
         margin_shadow_left_color[11]  = bg_alpha;
         margin_shadow_right_color[7]  = bg_alpha;
         margin_shadow_right_color[15] = bg_alpha;

         /* > Left */
         gfx_display_draw_quad(
               p_disp,
               userdata,
               VIDEO_SCALE_PACK(video_width, video_height),
               state->margin_shadow_left_x,
               state->bg_y,
               VIDEO_SCALE_PACK(state->margin_shadow_width, state->bg_height),
               VIDEO_SCALE_PACK(video_width, video_height),
               margin_shadow_left_color,
	       NULL);

         /* > Right */
         gfx_display_draw_quad(
               p_disp,
               userdata,
               VIDEO_SCALE_PACK(video_width, video_height),
               state->margin_shadow_right_x,
               state->bg_y,
               VIDEO_SCALE_PACK(state->margin_shadow_width, state->bg_height),
               VIDEO_SCALE_PACK(video_width, video_height),
               margin_shadow_right_color,
	       NULL);
      }
   }
}

/* Widget context_reset() */

static void gfx_widget_load_content_animation_context_reset(
      bool is_threaded,
      unsigned dims, bool fullscreen,
      const char *dir_assets, char *font_path,
      char* menu_png_path,
      char* widgets_png_path)
{
   gfx_widget_load_content_animation_state_t *state = &p_w_load_content_animation_st;

   /* Cache icon directory */
   if (!menu_png_path || !*menu_png_path)
      state->icon_directory[0] = '\0';
   else
      strlcpy(state->icon_directory, menu_png_path,
            sizeof(state->icon_directory));

   /* Reload icon texture */
   gfx_widget_load_content_animation_load_icon();
}

/* Widget context_destroy() */

static void gfx_widget_load_content_animation_context_destroy(void)
{
   gfx_widget_load_content_animation_state_t *state = &p_w_load_content_animation_st;

   gfx_surface_free(state->icon_texture);
   state->icon_texture = NULL;
}

/* Widget free() */

static void gfx_widget_load_content_animation_free(void)
{
   mpsc_stack_node_t *link = mpsc_stack_drain(&load_content_pending);
   while (link)
   {
      mpsc_stack_node_t *next = link->next;
      free(link);
      link                    = next;
   }
   gfx_widget_load_content_animation_reset();
}

static bool gfx_widget_load_content_animation_init(
      gfx_display_t *p_disp,
      gfx_animation_t *p_anim,
      bool video_is_threaded, bool fullscreen)
{
   gfx_widget_load_content_animation_state_t *state =
      &p_w_load_content_animation_st;

   state->p_disp = p_disp;

   return false;
}
/* Widget definition */

static bool gfx_widget_load_content_animation_visible(void)
{
   gfx_widget_load_content_animation_state_t *state =
      &p_w_load_content_animation_st;
   return state->status != GFX_WIDGET_LOAD_CONTENT_IDLE;
}

const gfx_widget_t gfx_widget_load_content_animation = {
   gfx_widget_load_content_animation_init,
   gfx_widget_load_content_animation_free,
   gfx_widget_load_content_animation_context_reset,
   gfx_widget_load_content_animation_context_destroy,
   gfx_widget_load_content_animation_layout,
   gfx_widget_load_content_animation_iterate,
   gfx_widget_load_content_animation_frame,
   gfx_widget_load_content_animation_visible
};
