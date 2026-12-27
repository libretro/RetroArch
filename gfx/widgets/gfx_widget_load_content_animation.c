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
#include "../../msg_hash.h"
#include "../../playlist.h"
#include "../../paths.h"

#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#include <compat/strl.h>
#include <retro_atomic.h>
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

#define LOAD_CONTENT_NAME_SIZE 512
/* Keep space on both sides so a resize never has to move the title. */
#define LOAD_PROGRESS_SPACE (sizeof("100%  ") - 1)
#define LOAD_CONTENT_TITLE(cmd) ((cmd)->title_storage + LOAD_PROGRESS_SPACE)
struct load_content_start_cmd
{
   size_t content_name_len;
   size_t system_name_len;
   bool   resolved;
   bool   has_icon;
   char   title_storage[LOAD_CONTENT_NAME_SIZE + 2 * LOAD_PROGRESS_SPACE];
   char   system_name[55]; /* 54 displayed bytes plus terminator */
   size_t icon_file_offset;
   char   icon_path[PATH_MAX_LENGTH];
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
   unsigned content_name_width;
   unsigned system_name_width;

   unsigned bg_width;
   gfx_widget_indicator_label_t preview;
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

   float bg_color[16];
   float bg_underlay_color[16];
   float bg_shadow_top_color[16];
   float bg_shadow_bottom_color[16];
   float margin_shadow_left_color[16];
   float margin_shadow_right_color[16];
   float icon_color[16];

   enum gfx_widget_load_content_animation_status status;

   /* Own the resolved start command until the animation resets. */
   struct load_content_start_cmd *current;

   /* Layout measures the base name. Drawing includes the optional
    * percentage, updated by the widget owner on progress changes. */
   int8_t progress;
   uint8_t progress_len;
   bool progress_first;
};

typedef struct gfx_widget_load_content_animation_state gfx_widget_load_content_animation_state_t;

static gfx_widget_load_content_animation_state_t p_w_load_content_animation_st = {
   NULL,                               /* p_disp */
   NULL,                               /* icon_texture */
   0,                                  /* icon_loaded_size */
   0,                                  /* bg_shadow_height */
   0,                                  /* margin_shadow_width */
   0,                                  /* icon_size */
   0,                                  /* content_name_width */
   0,                                  /* system_name_width */

   0,                                  /* bg_width */
   { NULL, 0, 0 },                     /* preview */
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

   COLOR_HEX_TO_FLOAT(0x000000, 0.95f), /* bg_color */
   COLOR_HEX_TO_FLOAT(0x505050, 0.5f),  /* bg_underlay_color */
   { 0,0,0,0.4f, 0,0,0,0.4f, 0,0,0,0,    0,0,0,0    }, /* top */
   { 0,0,0,0,    0,0,0,0,    0,0,0,0.4f, 0,0,0,0.4f }, /* bottom */
   { 0,0,0,1,    0,0,0,0,    0,0,0,1,    0,0,0,0    }, /* left */
   { 0,0,0,0,    0,0,0,1,    0,0,0,0,    0,0,0,1    }, /* right */
   COLOR_HEX_TO_FLOAT(0xE0E0E0, 1.0f), /* icon_color */

   GFX_WIDGET_LOAD_CONTENT_IDLE,       /* status */

   NULL,                               /* current */
   -1,                                 /* progress */
   0,                                  /* progress_len */
   false                               /* progress_first */
};

/* Utilities */

/* Reserve one start record for the common sequential case. Resolve
 * outside the publication gate, retaining exclusive ownership through
 * display. Overlapping producers and replacements use separate storage. */
static struct load_content_start_cmd load_content_slot;
static retro_atomic_int_t load_content_slot_busy;

static void load_content_release(struct load_content_start_cmd *cmd)
{
   if (cmd == &load_content_slot)
      retro_atomic_store_release_int(&load_content_slot_busy, 0);
   else
      free(cmd);
}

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
   state->progress           = -1;
   state->progress_len       = 0;
   state->progress_first     = false;
   state->content_name_width = 0;
   state->system_name_width  = 0;
   load_content_release(state->current);
   state->current = NULL;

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
   if (state->current && state->current->has_icon)
   {
      const struct load_content_start_cmd *cmd = state->current;
      struct texture_image img = {0};
      bool ready = false;
      state->icon_texture = gfx_surface_new_still(
            gfx_display_texture_filter());
      if (!state->icon_texture)
         return;
      img.supports_rgba = gfx_surface_wants_rgba();
#if defined(HAVE_MENU) && defined(HAVE_XMB)
      ready = xmb_monochrome_image(cmd->icon_path + cmd->icon_file_offset, &img);
#endif
      /* At the size it is drawn: a theme's system icon is a few
       * hundred pixels square for a box some seventy across, so the
       * rest was only decoded, uploaded and minified away.  The rows
       * go through the downscale sink straight to that size, on the
       * main thread as before - the animation plays while the content
       * loads, when a task could not be relied on to land in time.
       * No size yet (layout has not run): the icon whole. */
      if (!ready && cmd->icon_file_offset)
      {
         if (state->icon_size)
         {
            image_texture_request_t req;
            req.rgba            = img.supports_rgba;
            req.want_10bit      = false;
            req.want_fp16       = false;
            req.want_compressed = false;
            req.jpeg_thumbnail  = true;
            ready = image_texture_load_request_sink(&img, cmd->icon_path, &req,
                  state->icon_size, &image_texture_downscale_sink);
         }
         else
            gfx_surface_submit_file(state->icon_texture, cmd->icon_path,
                  img.supports_rgba);
      }
      if (ready)
      {
         if (state->icon_size)
            image_texture_scale(&img, 0, state->icon_size);
         gfx_surface_take_image(state->icon_texture, &img);
      }
      image_texture_free(&img);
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

   state->status = GFX_WIDGET_LOAD_CONTENT_FADE_OUT;
   if (!gfx_animation_push_widget(&animation_entry))
      gfx_widget_load_content_animation_fade_out_cb(NULL);
}

static void gfx_widget_load_content_animation_slide_cb(void *userdata)
{
   gfx_widget_load_content_animation_state_t *state = (gfx_widget_load_content_animation_state_t*)userdata;
   gfx_timer_ctx_entry_t timer;

   /* Start wait timer */
   timer.duration = LOAD_CONTENT_ANIMATION_WAIT_DURATION;
   timer.cb       = gfx_widget_load_content_animation_wait_cb;
   timer.userdata = state;

   state->status = GFX_WIDGET_LOAD_CONTENT_WAIT;
   if (!gfx_animation_timer_start_widget(&state->timer, &timer))
      gfx_widget_load_content_animation_wait_cb(state);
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

   state->status = GFX_WIDGET_LOAD_CONTENT_SLIDE;
   if (!gfx_animation_push_widget(&animation_entry))
      gfx_widget_load_content_animation_slide_cb(state);
}

/* Widget interface */

/* Set the read percentage shown after the content name, or -1 to
 * show none.  Safe to call whether or not the animation is running:
 * a value set while idle is simply what the next animation starts
 * with, and the reset on start clears it. */
static void gfx_widget_set_load_content_progress_state(int8_t progress)
{
   gfx_widget_load_content_animation_state_t *state = &p_w_load_content_animation_st;
   char *title;
   char *out;
   unsigned digits;

   if (!state->current)
      return;
   if (progress > 100)
      progress = 100;
   if (progress == state->progress)
      return;
   state->progress = progress;
   state->progress_len = 0;
   title = LOAD_CONTENT_TITLE(state->current);
   out = title + state->current->content_name_len;
   *out = '\0';
   if (progress < 0 || !state->current->content_name_len)
      return;

   digits = progress == 100 ? 3 : progress >= 10 ? 2 : 1;
   state->progress_len = (uint8_t)(digits + 3);
   if (state->progress_first)
      out = title - state->progress_len;
   else
   {
      *out++ = ' ';
      *out++ = ' ';
   }
   if (digits == 3)
      *out++ = '1';
   if (digits >= 2)
      *out++ = '0' + (progress / 10) % 10;
   *out++ = '0' + progress % 10;
   *out++ = '%';
   if (state->progress_first)
   {
      *out++ = ' ';
      *out = ' ';
   }
   else
      *out = '\0';
}

/* Only the last start and the last progress following it can be visible.
 * Serialize start replacement with the owner's take, never with progress
 * producers. The progress store orders each start against those producers.
 * Zero means idle, 1..256 encode the full signed byte range. */
static struct load_content_start_cmd *load_content_pending;
static retro_atomic_int_t load_content_busy;
static retro_atomic_int_t load_content_progress;

void gfx_widget_set_load_content_progress(int8_t progress)
{
   retro_atomic_store_release_int(&load_content_progress, progress + 129);
}

static struct load_content_start_cmd *load_content_replace(
      struct load_content_start_cmd *cmd)
{
   struct load_content_start_cmd *old;
   while (!retro_atomic_cas_int(&load_content_busy, 0, 1)) {}
   old = load_content_pending;
   load_content_pending = cmd;
   if (cmd)
      gfx_widget_set_load_content_progress(-1);
   else
      retro_atomic_store_release_int(&load_content_progress, 0);
   retro_atomic_store_release_int(&load_content_busy, 0);
   return old;
}

/* Drop an incomplete final character at a byte limit. */
static size_t load_content_utf8_prefix(const char *text, size_t len)
{
   size_t start = len;
   unsigned char lead;
   while (start && ((unsigned char)text[start - 1] & 0xc0) == 0x80)
      start--;
   if (!start)
      return 0;
   lead = (unsigned char)text[--start];
   return len - start < (lead >= 0xf0 ? 4u : lead >= 0xe0 ? 3u :
         lead >= 0xc0 ? 2u : 1u) ? start : len;
}

static bool load_content_icon_available(const struct load_content_start_cmd *cmd)
{
#if defined(HAVE_MENU) && defined(HAVE_XMB)
   if (xmb_monochrome_image(cmd->icon_path + cmd->icon_file_offset, NULL))
      return true;
#endif
   return cmd->icon_file_offset && path_is_valid(cmd->icon_path);
}

static bool gfx_widget_start_load_content_animation_resolve(
      struct load_content_start_cmd *state)
{

   /* Borrow only while resolving. The queued path owns its bytes. */
   const char *icon_directory = dispwidget_get_ptr()->monochrome_png_path;
   const char *content_path                         = path_get(RARCH_PATH_CONTENT);
   const char *core_path                            = path_get(RARCH_PATH_CORE);
   playlist_t *playlist                             = playlist_get_cached();
   core_info_t *core_info                           = NULL;

   bool has_content                                 = false;
   char system_path[512];
   char *icon_file;
   size_t icon_room;
   const char *system_name                          = NULL;
   bool has_db_name                                 = false;

   LOAD_CONTENT_TITLE(state)[0]   = '\0';
   state->icon_file_offset  = 0;
   state->icon_path[0]      = '\0';
   state->content_name_len  = 0;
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
         /* Get entry label */
         if (entry->label && *entry->label)
         {
            state->content_name_len = strlcpy(LOAD_CONTENT_TITLE(state),
                  entry->label, LOAD_CONTENT_NAME_SIZE);
            has_content = true;
         }

         /* Get entry db_name, */
         if (entry->db_name && *entry->db_name)
         {
            fill_pathname(system_path, entry->db_name, "", sizeof(system_path));
            system_name = system_path;
         }
      }

      /* If content was found in playlist but the entry
       * did not have a db_name, use playlist name itself
       * as the system name */
      if (entry && !system_name)
      {
         const char *playlist_path = playlist_get_conf_path(playlist);

         if (playlist_path && *playlist_path)
         {
            size_t system_name_len;
            size_t path_len = fill_pathname(system_path, playlist_path,
                  "", sizeof(system_path));
            system_name = path_basename(system_path);
            system_name_len = path_len - (system_name - system_path);

            /* Exclude history and favourites playlists */
            if (   !system_name_len
                || string_ends_with_size(system_name, "_history",
                     system_name_len, STRLEN_CONST("_history"))
                || string_ends_with_size(system_name, "_favorites",
                     system_name_len, STRLEN_CONST("_favorites")))
               system_name = NULL;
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
               LOAD_CONTENT_TITLE(state), path_basename(content_path),
               "", LOAD_CONTENT_NAME_SIZE);
      else if (core_info->display_name && *core_info->display_name)
         state->content_name_len = strlcpy(LOAD_CONTENT_TITLE(state),
               core_info->display_name, LOAD_CONTENT_NAME_SIZE);
      else
         state->content_name_len = strlcpy_lit(LOAD_CONTENT_TITLE(state),
               "RetroArch", LOAD_CONTENT_NAME_SIZE);
   }

   /* Check whether system name has been set or if the name
    * is a copy of info file database with multiple entries */
   has_db_name = system_name != NULL;
   if (!system_name || strchr(system_name, '|'))
      system_name = (core_info->display_name && *core_info->display_name)
            ? core_info->display_name : "RetroArch";

   /* Keep the filename even without an assets directory. Never
    * probe the working directory or a truncated path for a PNG. */
   if (*icon_directory)
   {
      size_t offset = fill_pathname_join_special(state->icon_path,
            icon_directory, "", sizeof(state->icon_path));
      if (offset < sizeof(state->icon_path))
         state->icon_file_offset = offset;
   }
   icon_file = state->icon_path + state->icon_file_offset;
   icon_room = sizeof(state->icon_path) - state->icon_file_offset;
   if (icon_room > NAME_MAX_LENGTH)
      icon_room = NAME_MAX_LENGTH;

   /* Get icon filename
    * > Use db_name, if available */
   if (has_db_name)
   {
      state->has_icon = fill_pathname(icon_file, system_name, ".png", icon_room)
            < icon_room && load_content_icon_available(state);
   }

   /* > If db_name is unavailable (or was extracted
    *   from a playlist with non-standard naming),
    *   try to extract a valid system from the core
    *   itself */
   if (!state->has_icon)
   {
      size_t len;
      const char *name = core_info_first_database(core_info, true, &len);
      if (name && (!system_name || strlen(system_name) != len ||
               memcmp(name, system_name, len)))
      {
         core_info_copy_token(icon_file, icon_room, name, len);
         path_remove_extension(icon_file);
         state->has_icon = strlcat(icon_file, ".png", icon_room) < icon_room
               && load_content_icon_available(state);
      }
   }

   /* > If no system-specific icon is available,
    *   use default 'retroarch' icon as a fallback */
   if (!state->has_icon)
   {
      state->has_icon = strlcpy_lit(icon_file, "retroarch.png", icon_room)
            < icon_room && load_content_icon_available(state);
   }

   /* Copy helpers can return the untruncated source length. */
   if (state->content_name_len >= LOAD_CONTENT_NAME_SIZE - 1)
   {
      state->content_name_len = load_content_utf8_prefix(LOAD_CONTENT_TITLE(state),
            strlen(LOAD_CONTENT_TITLE(state)));
      LOAD_CONTENT_TITLE(state)[state->content_name_len] = '\0';
   }

   /* Keep the unabridged name for icon lookup above. Only the
    * displayed label needs to survive the producer. */
   state->system_name_len = strlcpy(state->system_name, system_name,
         sizeof(state->system_name));
   if (state->system_name_len > 54)
   {
      size_t end = load_content_utf8_prefix(state->system_name, 51);
      memcpy(state->system_name + end, "...", sizeof("..."));
      state->system_name_len = end + 3;
   }

   return true;
}

bool gfx_widget_start_load_content_animation(void)
{
   bool resolved;
   struct load_content_start_cmd *cmd =
         retro_atomic_cas_int(&load_content_slot_busy, 0, 1)
         ? &load_content_slot : (struct load_content_start_cmd*)malloc(sizeof(*cmd));
   if (!cmd)
      return false;
   resolved      = gfx_widget_start_load_content_animation_resolve(cmd);
   cmd->resolved = resolved;
   load_content_release(load_content_replace(cmd));
   return resolved;
}

static void gfx_widget_load_content_animation_apply_pending(void)
{
   gfx_widget_load_content_animation_state_t *state =
         &p_w_load_content_animation_st;
   struct load_content_start_cmd *cmd;
   int progress;

   /* Never wait on a producer in the frame loop. */
   if (!retro_atomic_load_relaxed_int(&load_content_progress) ||
       !retro_atomic_cas_int(&load_content_busy, 0, 1))
      return;
   cmd = load_content_pending;
   load_content_pending = NULL;
   progress = retro_atomic_exchange_int(&load_content_progress, 0);
   retro_atomic_store_release_int(&load_content_busy, 0);

   if (cmd)
   {
      gfx_widget_load_content_animation_reset();
      if (!cmd->resolved)
      {
         load_content_release(cmd);
         return;
      }
      state->current = cmd;
      state->status  = GFX_WIDGET_LOAD_CONTENT_BEGIN;
   }
   if (progress)
      gfx_widget_set_load_content_progress_state((int8_t)(progress - 129));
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
         font_bold->font, LOAD_CONTENT_TITLE(state->current),
         state->current->content_name_len, 1.0f);
   system_name_width = font_driver_get_message_width(
         font_regular->font, state->current->system_name,
         state->current->system_name_len, 1.0f);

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

   /* Decide once per layout, even if progress arrives after the slide.
    * Reserve room for all three digits to avoid jumping at 10 or 100. */
   {
      int width = font_driver_get_message_width(font_bold->font,
            "  100%", LOAD_PROGRESS_SPACE, 1.0f);
      bool first = state->text_x_end + state->content_name_width +
            MAX(0, width) + widget_padding > last_video_width;
      if (first != state->progress_first)
      {
         int8_t progress = state->progress;
         state->progress_first = first;
         state->progress = -1;
         gfx_widget_set_load_content_progress_state(progress);
      }
   }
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
   state->icon_x_start = ((float)last_video_width  - state->icon_size) * 0.5f;
   state->icon_y       = ((float)last_video_height - state->icon_size) * 0.5f;
   /* > Note: cannot determine state->icon_x_end
    *   until text strings are set */

   /* Background layout */
   state->preview.text = NULL;
   state->bg_width  = last_video_width;
   state->bg_height = state->icon_size + (widget_padding * 2);
   state->bg_x      = 0.0f;
   state->bg_y      = ((float)last_video_height - state->bg_height) * 0.5f;

   /* Background shadow layout */
   state->bg_shadow_height   = (unsigned)((float)state->bg_height * 0.3f);
   state->bg_shadow_top_y    = state->bg_y - (float)state->bg_shadow_height;
   state->bg_shadow_bottom_y = state->bg_y + (float)state->bg_height;

   /* Margin shadow layout */
   state->margin_shadow_width   = widget_padding;
   state->margin_shadow_left_x  = 0.0f;
   state->margin_shadow_right_x = (float)last_video_width - widget_padding;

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

      /* Trigger fade in animation */
      state->alpha                 = 0.0f;

      animation_entry.easing_enum  = EASING_OUT_QUAD;
      animation_entry.tag          = alpha_tag;
      animation_entry.duration     = LOAD_CONTENT_ANIMATION_FADE_IN_DURATION;
      animation_entry.target_value = 1.0f;
      animation_entry.subject      = &state->alpha;
      animation_entry.cb           = gfx_widget_load_content_animation_fade_in_cb;
      animation_entry.userdata     = state;

      state->status = GFX_WIDGET_LOAD_CONTENT_FADE_IN;
      if (!gfx_animation_push_widget(&animation_entry))
         gfx_widget_load_content_animation_fade_in_cb(state);
   }
}

/* Borrow fixed vertex colours at full opacity. Only the video thread's
 * scratch space is modified during fades, preserving gradient edges. */
static INLINE float *load_content_tint(float *base, float alpha, float *scratch)
{
   if (alpha == 1.0f)
      return base;

   memcpy(scratch, base, 16 * sizeof(float));
   scratch[3]  *= alpha;
   scratch[7]  *= alpha;
   scratch[11] *= alpha;
   scratch[15] *= alpha;
   return scratch;
}

/* Widget frame() */

static void gfx_widget_load_content_animation_frame(void *data, void *user_data)
{
   gfx_widget_load_content_animation_state_t *state = &p_w_load_content_animation_st;

   video_frame_info_t *video_info = (video_frame_info_t*)data;
   bool preview = video_info->widget_load_placing;

   if (preview || state->status != GFX_WIDGET_LOAD_CONTENT_IDLE)
   {
      float bg_alpha;
      float icon_alpha;
      float text_alpha;

      float icon_x;
      float text_x;
      float dy = 0.0f;
      const char *sample = NULL;
      uintptr_t icon;
      dispgfx_widget_t *p_dispwidget       = (dispgfx_widget_t*)user_data;

      unsigned video_width                 = VIDEO_SCALE_W(video_info->dims);
      unsigned video_height                = VIDEO_SCALE_H(video_info->dims);
      void *userdata                       = video_info->userdata;

      gfx_widget_font_data_t *font_regular = &p_dispwidget->gfx_widget_fonts.regular;
      gfx_widget_font_data_t *font_bold    = &p_dispwidget->gfx_widget_fonts.bold;
      size_t msg_queue_size                = p_dispwidget->current_msgs_size;
      gfx_display_t            *p_disp     = state->p_disp;
      gfx_display_ctx_driver_t *dispctx    = p_disp->dispctx;

      float faded[7][16];
      unsigned content_name_color          = video_info->widget_load_title_color << 8;
      unsigned system_name_color           = video_info->widget_load_system_color << 8;

#ifdef HAVE_MENU
      /* Draw nothing if menu is currently active */
      if (!preview && (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE))
         return;
#endif

      /* Determine status-dependent opacity/position
       * values */
      /* Keep the banner, both shadows, the icon and both text baselines
       * together. Leave the editor toolbar above the top shadow. */
      if (video_info->widget_load_position == 1 || video_info->widget_load_position == 3)
      {
         float travel = state->bg_y - state->bg_shadow_height;
         if (travel > 0.0f)
            dy = video_info->widget_load_position == 3 ? travel
               : (preview ? MIN(travel, video_height / 12.0f) : 0.0f) - travel;
      }
      icon = preview ? GFX_SURFACE_HANDLE(p_dispwidget->gfx_widgets_icons_textures[MENU_WIDGETS_ICON_INFO])
                     : GFX_SURFACE_HANDLE(state->icon_texture);
      switch (preview ? GFX_WIDGET_LOAD_CONTENT_WAIT : state->status)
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

      if (preview)
      {
         int padding = (int)p_dispwidget->simple_widget_padding;
         static const char *const titles[] = {
            "RetroArch", "RetroArch  0%", "RetroArch  25%",
            "RetroArch  50%", "RetroArch  75%", "RetroArch  100%"
         };
         sample = titles[video_info->widget_preview_sample % 6];
         if (state->preview.text != sample)
         {
            int title, subtitle;
            state->preview.text = sample;
            state->preview.len = strlen(sample);
            title = font_driver_get_message_width(font_bold->font, sample, state->preview.len, 1.0f);
            subtitle = font_driver_get_message_width(font_regular->font, "Libretro", 8, 1.0f);
            state->preview.width = MAX(title, subtitle);
         }
         icon_x = ((int)video_width - state->preview.width - (int)state->icon_size - 3 * padding) / 2;
         if (icon_x < padding)
            icon_x = padding;
         text_x = icon_x + state->icon_size + padding;
      }

      /* Draw background */
      if (bg_alpha > 0.0f)
      {
         /* Keep the canvas and its controls visible during placement. */
         if (!preview)
            gfx_display_draw_quad(
               p_disp,
               userdata,
               VIDEO_SCALE_PACK(video_width, video_height),
               0,
               0,
               VIDEO_SCALE_PACK(video_width, video_height),
               VIDEO_SCALE_PACK(video_width, video_height),
               load_content_tint(state->bg_underlay_color, bg_alpha, faded[0]),
               NULL);

         /* > Background shadow */
         gfx_display_draw_quad(
               p_disp,
               userdata,
               VIDEO_SCALE_PACK(video_width, video_height),
               state->bg_x,
               state->bg_shadow_top_y + dy,
               VIDEO_SCALE_PACK(state->bg_width, state->bg_shadow_height),
               VIDEO_SCALE_PACK(video_width, video_height),
               load_content_tint(state->bg_shadow_top_color, bg_alpha, faded[1]),
               NULL);

         gfx_display_draw_quad(
               p_disp,
               userdata,
               VIDEO_SCALE_PACK(video_width, video_height),
               state->bg_x,
               state->bg_shadow_bottom_y + dy,
               VIDEO_SCALE_PACK(state->bg_width, state->bg_shadow_height),
               VIDEO_SCALE_PACK(video_width, video_height),
               load_content_tint(state->bg_shadow_bottom_color, bg_alpha, faded[2]),
               NULL);

         /* > Background */
         gfx_display_draw_quad(
               p_disp,
               userdata,
               VIDEO_SCALE_PACK(video_width, video_height),
               state->bg_x,
               state->bg_y + dy,
               VIDEO_SCALE_PACK(state->bg_width, state->bg_height),
               VIDEO_SCALE_PACK(video_width, video_height),
               load_content_tint(state->bg_color, bg_alpha, faded[3]),
               NULL);
      }

      /* Draw icon */
      if (icon_alpha > 0.0f)
      {
         float *icon_color = load_content_tint(state->icon_color, icon_alpha, faded[4]);

         if (icon)
         {
            gfx_display_blend_begin(dispctx, userdata);

            gfx_widgets_draw_icon(
                  userdata,
                  p_disp,
                  VIDEO_SCALE_PACK(video_width, video_height),
                  VIDEO_SCALE_PACK(state->icon_size, state->icon_size),
                  icon,
                  icon_x,
                  state->icon_y + dy,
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
                  state->icon_y + dy,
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

         /* > Content name, with the read percentage while
          *   the content is still streaming in */
         if (preview || state->current->content_name_len > 0)
         {
            gfx_widgets_draw_text_len(
                  font_bold,
                  preview ? sample : LOAD_CONTENT_TITLE(state->current) -
                     (state->progress_first ? state->progress_len : 0),
                  preview ? state->preview.len : state->current->content_name_len + state->progress_len,
                  text_x,
                  state->content_name_y + dy,
                  VIDEO_SCALE_PACK(video_width, video_height),
                  content_name_color,
                  TEXT_ALIGN_LEFT,
                  true);
            text_drawn = true;
         }

         /* > System name */
         if (preview || state->current->system_name_len > 0)
         {
            gfx_widgets_draw_text_len(
                  font_regular,
                  preview ? "Libretro" : state->current->system_name,
                  preview ? 8 : state->current->system_name_len,
                  text_x,
                  state->system_name_y + dy,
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
               if (!preview && state->system_name_width > video_width -
                     (unsigned)text_x - state->margin_shadow_width)
                  gfx_widgets_flush_text(VIDEO_SCALE_PACK(video_width,
                        video_height), font_regular);

               if (!preview && state->content_name_width > video_width -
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
         gfx_display_draw_quad(
               p_disp,
               userdata,
               VIDEO_SCALE_PACK(video_width, video_height),
               state->margin_shadow_left_x,
               state->bg_y + dy,
               VIDEO_SCALE_PACK(state->margin_shadow_width, state->bg_height),
               VIDEO_SCALE_PACK(video_width, video_height),
               load_content_tint(state->margin_shadow_left_color, bg_alpha, faded[5]),
	       NULL);

         /* > Right */
         gfx_display_draw_quad(
               p_disp,
               userdata,
               VIDEO_SCALE_PACK(video_width, video_height),
               state->margin_shadow_right_x,
               state->bg_y + dy,
               VIDEO_SCALE_PACK(state->margin_shadow_width, state->bg_height),
               VIDEO_SCALE_PACK(video_width, video_height),
               load_content_tint(state->margin_shadow_right_color, bg_alpha, faded[6]),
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

   /* A context reset may select a different artwork directory. */
   if (state->current && state->current->has_icon)
   {
      struct load_content_start_cmd *cmd = state->current;
      char file[NAME_MAX_LENGTH];
      size_t len = strlcpy(file, cmd->icon_path + cmd->icon_file_offset,
            sizeof(file));
      size_t joined = fill_pathname_join_special(cmd->icon_path,
            menu_png_path ? menu_png_path : "", file, sizeof(cmd->icon_path));
      if (joined >= sizeof(cmd->icon_path))
      {
         /* Keep the filename for the next reset, but never submit
          * a truncated path to the loader. */
         memcpy(cmd->icon_path, file, len + 1);
         cmd->icon_file_offset = 0;
         gfx_surface_free(state->icon_texture);
         state->icon_texture = NULL;
         return;
      }
      cmd->icon_file_offset = joined - len;
   }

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
   load_content_release(load_content_replace(NULL));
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
