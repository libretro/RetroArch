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

#include <math.h>
#include <string.h>
#include <stdlib.h>
#include <string/stdstring.h>
#include <file/file_path.h>
#include <formats/image.h>
#include "menu_media_browser.h"
#include "menu_cbs.h"
#include "menu_dirwalk.h"
#include "menu_displaylist.h"
#include "menu_setting.h"
#include "../frontend/frontend_driver.h"
#include "../frontend/clipboard.h"
#include "../runloop.h"
#include "menu_media_controls.h"
#include "../gfx/video_driver.h"
#ifdef HAVE_TEMPORAL_UPSCALER
#include "../gfx/video_upscaler.h"
#endif
#include "../gfx/video_shader_parse.h"
#include "../gfx/gfx_display.h"
#include "../gfx/gfx_surface.h"
#include "../gfx/gfx_menu_mask.h"
#ifdef HAVE_AUDIOMIXER
#include "../gfx/gfx_music_player.h"
#endif
#include "../msg_hash_lbl_str.h"
#include "../configuration.h"
#include "../defaults.h"
#include "../playlist.h"
#include "../audio/audio_driver.h"
#include "../paths.h"
#ifdef HAVE_MENU_DVD
#include "../gfx/gfx_dvd_player.h"
#endif

struct menu_media_queue
{
   char **names;
   char *directory;
   size_t count, position;
   bool pictures;
#ifdef HAVE_AUDIOMIXER
   gfx_music_player_t *prepared;
   bool attempted;
#endif
};

bool menu_media_open_dvd_file(gfx_thumbnail_t *primary,
      gfx_thumbnail_t *secondary, const char *path)
{
#ifdef HAVE_MENU_DVD
   if (!config_get_ptr()->bools.multimedia_builtin_mediaplayer_enable
         || !gfx_dvd_player_candidate(path)) return false;
   gfx_thumbnail_reset(secondary);
   if (primary->dvd_player) gfx_thumbnail_reset(primary);
   return gfx_dvd_player_open(primary, path);
#else
   (void)primary; (void)secondary; (void)path;
   return false;
#endif
}

bool menu_media_music_supported(const char *path)
{
#ifdef HAVE_AUDIOMIXER
   return path && path_is_media_type(path) == RARCH_CONTENT_MUSIC
      && config_get_ptr()->bools.multimedia_builtin_mediaplayer_enable
      && audio_driver_mixer_extension_supported(path_get_extension(path));
#else
   (void)path;
   return false;
#endif
}

static char *menu_media_name_copy(const char *name)
{
   size_t size = strlen(name) + 1;
   char *copy = (char *)malloc(size);
   if (copy)
      memcpy(copy, name, size);
   return copy;
}

static int menu_media_name_compare(const void *left, const void *right)
{
   const char *a = *(const char *const *)left;
   const char *b = *(const char *const *)right;
   const unsigned char *x = (const unsigned char *)a;
   const unsigned char *y = (const unsigned char *)b;
   while (*x && *y)
   {
      if (*x >= '0' && *x <= '9' && *y >= '0' && *y <= '9')
      {
         const unsigned char *xe, *ye;
         size_t nx, ny;
         int order;
         while (*x == '0')
            x++;
         while (*y == '0')
            y++;
         xe = x;
         ye = y;
         while (*xe >= '0' && *xe <= '9')
            xe++;
         while (*ye >= '0' && *ye <= '9')
            ye++;
         nx = (size_t)(xe - x);
         ny = (size_t)(ye - y);
         if (nx != ny)
            return nx < ny ? -1 : 1;
         order = memcmp(x, y, nx);
         if (order)
            return order;
         x = xe;
         y = ye;
      }
      else
      {
         unsigned cx = *x++, cy = *y++;
         if (cx >= 'A' && cx <= 'Z')
            cx += 'a' - 'A';
         if (cy >= 'A' && cy <= 'Z')
            cy += 'a' - 'A';
         if (cx != cy)
            return cx < cy ? -1 : 1;
      }
   }
   if (*x != *y)
      return *x ? 1 : -1;
   return strcmp(a, b);
}

static bool menu_media_queue_item(const struct menu_row *item, bool pictures)
{
   enum image_type_enum type;
   if (!item->path || item->type == FILE_TYPE_DIRECTORY)
      return false;
   type = image_texture_get_type(item->path);
   if (pictures)
      return item->type == FILE_TYPE_IMAGEVIEWER
         && (type == IMAGE_TYPE_PNG || type == IMAGE_TYPE_JPEG
            || type == IMAGE_TYPE_BMP || type == IMAGE_TYPE_TGA
            || type == IMAGE_TYPE_WEBP || type == IMAGE_TYPE_GIF);
   return image_type_is_movie(type) || menu_media_music_supported(item->path);
}

#ifdef HAVE_AUDIOMIXER
static void menu_media_queue_discard(menu_media_queue_t *q)
{
   if (q->prepared) gfx_music_player_close(q->prepared);
   q->prepared = NULL;
   q->attempted = false;
}

void menu_media_queue_prepare(menu_media_queue_t *q, gfx_music_player_t *player)
{
   const char *name;
   char *path;
   size_t size;
   if (!q) return;
   if (!config_get_ptr()->bools.media_player_continuous || !player)
   {
      if (q->attempted)
      {
         gfx_music_player_link(player, NULL);
         menu_media_queue_discard(q);
      }
      return;
   }
   if (q->position + 1 >= q->count) return;
   if (!q->attempted)
   {
      if (!gfx_music_player_near_end(player) ||
            strcmp(path_basename(gfx_music_player_path(player)), q->names[q->position]))
         return;
      /* A failed open can leave an offer unclaimed. Retire it before
       * preparing another file or publishing a new queue slot. */
      if (q->prepared) menu_media_queue_discard(q);
      q->attempted = true;
      name = q->names[q->position + 1];
      if (!menu_media_music_supported(name)) return;
      size = strlen(q->directory) + strlen(name) + 2;
      if (!(path = (char*)malloc(size))) return;
      fill_pathname_join_special(path, q->directory, name, size);
      q->prepared = gfx_music_player_prepare_next(path);
      free(path);
   }
   if (q->prepared) gfx_music_player_link(player, q->prepared);
}
#endif

void menu_media_queue_free(menu_media_queue_t *queue)
{
   size_t i;
   if (!queue)
      return;
#ifdef HAVE_AUDIOMIXER
   menu_media_queue_discard(queue);
#endif
   for (i = 0; i < queue->count; i++)
      free(queue->names[i]);
   free(queue->names);
   free(queue->directory);
   free(queue);
}

bool menu_media_picture_supported(const struct menu_row *item)
{
   return menu_media_queue_item(item, true);
}

static menu_media_queue_t *menu_media_queue_build(struct menu_state *menu_st, bool pictures)
{
   menu_media_queue_t *queue;
   menu_rows_t *list, *stack;
   const char *selected, *directory;
   size_t i;
   if (!menu_st || !menu_st->entries.list)
      return NULL;
   list = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
   stack = MENU_LIST_GET(menu_st->entries.list, 0);
   if (!list || !stack || !stack->size || menu_st->selection_ptr >= list->size)
      return NULL;
   selected = list->list[menu_st->selection_ptr].path;
   if (!menu_media_queue_item(&list->list[menu_st->selection_ptr], pictures))
      return NULL;
   directory = stack->list[stack->size - 1].path;
   if (!directory || !*directory || list->size > (size_t)-1 / sizeof(char *))
      return NULL;
   queue = (menu_media_queue_t *)calloc(1, sizeof(*queue));
   if (!queue)
      return NULL;
   queue->pictures = pictures;
   queue->names = (char **)calloc(list->size, sizeof(char *));
   queue->directory = menu_media_name_copy(directory);
   if (!queue->names || !queue->directory)
      goto failed;
   for (i = 0; i < list->size; i++)
      if (menu_media_queue_item(&list->list[i], pictures))
      {
         const char *name = list->list[i].path;
         char *copy = menu_media_name_copy(name);
         if (!copy)
            goto failed;
         queue->names[queue->count++] = copy;
      }
   qsort(queue->names, queue->count, sizeof(char *), menu_media_name_compare);
   for (i = 0; i < queue->count; i++)
      if (string_is_equal(selected, queue->names[i]))
      {
         queue->position = i;
         return queue;
      }
failed:
   menu_media_queue_free(queue);
   return NULL;
}

menu_media_queue_t *menu_media_queue_new(struct menu_state *menu_st)
{
   return menu_media_queue_build(menu_st, false);
}

menu_media_queue_t *menu_picture_queue_new(struct menu_state *menu_st)
{
   return menu_media_queue_build(menu_st, true);
}

void menu_media_queue_position(const menu_media_queue_t *queue,
      unsigned *position, unsigned *count)
{
   *position = queue ? (unsigned)queue->position + 1 : 0;
   *count = queue ? (unsigned)queue->count : 0;
}

unsigned menu_media_queue_directions(const menu_media_queue_t *queue)
{
   if (!queue)
      return 0;
   return (queue->position ? 1u : 0u)
      | (queue->position + 1 < queue->count ? 2u : 0u);
}

const char *menu_media_queue_name(const menu_media_queue_t *queue, unsigned position)
{
   return queue && position && position <= queue->count
      ? queue->names[position - 1] : NULL;
}

/* Step a player that outlives the browser selection. */
bool menu_media_queue_play_adjacent(menu_media_queue_t *queue, int direction,
      gfx_thumbnail_t *player, char *title, size_t title_len)
{
   if (!direction || !queue)
      return false;
   return menu_media_queue_play_at(queue,
         (unsigned)queue->position + (direction < 0 ? 0 : 2), player, title, title_len);
}

bool menu_media_queue_play_at(menu_media_queue_t *queue, unsigned position,
      gfx_thumbnail_t *player, char *title, size_t title_len)
{
   const char *name;
   char *path;
   size_t next = position - 1, size;
   bool opened = true;
   if (!player || !queue || !position || next >= queue->count
         || next == queue->position || !title || !title_len)
      return false;
   name = queue->names[next];
   size = strlen(queue->directory) + strlen(name) + 2;
   if (!(path = (char*)malloc(size)))
      return false;
   fill_pathname_join_special(path, queue->directory, name, size);
#ifdef HAVE_AUDIOMIXER
   if (menu_media_music_supported(name))
      opened = gfx_thumbnail_request_music_file(path, player);
   else
#endif
   if (queue->pictures || image_type_is_movie(image_texture_get_type(name)))
      gfx_thumbnail_request_file(path, player,
            config_get_ptr()->uints.gfx_thumbnail_upscale_threshold);
   else
      opened = false;
   free(path);
   if (opened)
   {
      queue->position = next;
      strlcpy(title, name, title_len);
   }
   return opened;
}

bool menu_media_queue_step(
      menu_media_queue_t *queue, struct menu_state *menu_st, int direction)
{
   if (!queue || !direction)
      return false;
   return menu_media_queue_select(queue, menu_st,
         (unsigned)queue->position + (direction > 0 ? 2 : 0));
}

bool menu_media_queue_select(menu_media_queue_t *queue,
      struct menu_state *menu_st, unsigned position)
{
   menu_rows_t *list, *stack;
   size_t next = position - 1, i;
   if (!queue || !position || !menu_st || !menu_st->entries.list
         || next >= queue->count || next == queue->position)
      return false;
   list = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
   stack = MENU_LIST_GET(menu_st->entries.list, 0);
   if (!list || !stack || !stack->size || menu_st->selection_ptr >= list->size
         || !string_is_equal(
               stack->list[stack->size - 1].path, queue->directory)
         || !string_is_equal(list->list[menu_st->selection_ptr].path,
               queue->names[queue->position]))
      return false;
   for (i = 0; i < list->size; i++)
      if (menu_media_queue_item(&list->list[i], queue->pictures)
            && string_is_equal(list->list[i].path, queue->names[next]))
      {
#ifdef HAVE_AUDIOMIXER
         if (next == queue->position + 1 && queue->attempted && queue->prepared)
            gfx_music_player_offer(&queue->prepared);
         else
            menu_media_queue_discard(queue);
         queue->attempted = false;
#endif
         queue->position = next;
         menu_st->selection_ptr = i;
         if (menu_st->driver_ctx && menu_st->driver_ctx->navigation_set)
            menu_st->driver_ctx->navigation_set(menu_st->userdata, true);
         return true;
      }
   return false;
}

static bool menu_media_movie_row(const struct menu_row *item)
{
   enum image_type_enum type;
   if (item->type != FILE_TYPE_MOVIE || !item->path)
      return false;
   type = image_texture_get_type(item->path);
   return image_type_is_movie(type);
}

void menu_media_viewer_begin(struct menu_media_controls *media,
      struct menu_state *menu_st)
{
   menu_rows_t *list = menu_st && menu_st->entries.list
      ? MENU_LIST_GET_SELECTION(menu_st->entries.list, 0) : NULL;
   media->viewer_opened_on_movie = list && menu_st->selection_ptr < list->size
      && menu_media_movie_row(&list->list[menu_st->selection_ptr]);
   media->viewer_origin_known = true;
}

static bool menu_media_viewer_row(const struct menu_row *item, bool include_movies)
{
   return item->type == FILE_TYPE_IMAGEVIEWER || item->type == FILE_TYPE_IMAGE
      || (include_movies && menu_media_movie_row(item));
}

bool menu_media_step_viewer(struct menu_media_controls *media,
      struct menu_state *menu_st, enum menu_action action, bool wrap)
{
   menu_rows_t *list;
   size_t next;
   bool home = action == MENU_ACTION_SCROLL_HOME;
   if ((!home && action != MENU_ACTION_DOWN && action != MENU_ACTION_UP)
         || !menu_st || !menu_st->entries.list)
      return false;
   list = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
   next = menu_st->selection_ptr;
   if (!media->viewer_origin_known)
      menu_media_viewer_begin(media, menu_st);
   if (!list || next >= list->size || !menu_media_viewer_row(&list->list[next], media->viewer_opened_on_movie))
      return false;

   /* Browser row zero may be the parent directory. Scan forward
    * for a picture and stop at the current image at the latest. */
   if (home)
   {
      if (!menu_media_selected_is_image(menu_st))
         return false;
      next = 0;
      while (next < menu_st->selection_ptr && !menu_media_viewer_row(&list->list[next], false))
         next++;
   }

   while (!home)
   {
      if (action == MENU_ACTION_DOWN)
      {
         if (++next == list->size)
         {
            if (!wrap)
               return true;
            next = 0;
         }
      }
      else if (next)
         next--;
      else if (wrap)
         next = list->size - 1;
      else
         return true;

      if (next == menu_st->selection_ptr)
         return true;
      if (menu_media_viewer_row(&list->list[next], media->viewer_opened_on_movie))
         break;
   }
   if (next != menu_st->selection_ptr)
   {
      /* Manual browsing can skip between pictures and movies outside
       * the playback queue. Rebuild it for the new selection. */
      menu_media_queue_free(media->queue);
      media->queue = NULL;
      menu_st->selection_ptr = next;
      if (menu_st->driver_ctx && menu_st->driver_ctx->navigation_set)
         menu_st->driver_ctx->navigation_set(menu_st->userdata, true);
   }
   return true;
}

bool menu_media_selected_is_image(const struct menu_state *menu_st)
{
   const menu_rows_t *list;
   unsigned type;
   if (!menu_st || !menu_st->entries.list)
      return false;
   list = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
   if (!list || menu_st->selection_ptr >= list->size)
      return false;
   type = list->list[menu_st->selection_ptr].type;
   return type == FILE_TYPE_IMAGEVIEWER || type == FILE_TYPE_IMAGE;
}

bool menu_media_selected_is_viewable(struct menu_state *menu_st)
{
   menu_rows_t *list;
   unsigned type;
   if (!menu_st || !menu_st->entries.list)
      return false;
   list = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
   if (!list || menu_st->selection_ptr >= list->size)
      return false;
   type = list->list[menu_st->selection_ptr].type;
   return type != FILE_TYPE_DIRECTORY && type != FILE_TYPE_IMAGE
      && type != FILE_TYPE_SHADER_PRESET && type != FILE_TYPE_SHADER;
}

const char *menu_media_selected_history_image(struct menu_state *menu_st)
{
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
   const struct playlist_entry *entry = NULL;
   playlist_t *playlist = playlist_get_cached();
   const struct menu_row *item;
   menu_rows_t *list;
   enum image_type_enum type;
   bool images, music;
   if (!menu_st || !menu_st->entries.list || !playlist)
      return NULL;
   list = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
   if (!list || menu_st->selection_ptr >= list->size)
      return NULL;
   item = &list->list[menu_st->selection_ptr];
   images = g_defaults.image_history
      && config_get_ptr()->bools.multimedia_builtin_imageviewer_enable
      && string_is_equal(playlist_get_conf_path(playlist),
            playlist_get_conf_path(g_defaults.image_history));
   music = g_defaults.music_history && string_is_equal(playlist_get_conf_path(playlist),
         playlist_get_conf_path(g_defaults.music_history));
   if (item->type != FILE_TYPE_RPL_ENTRY || (!images && !music))
      return NULL;
   playlist_get_index(playlist, item->entry_idx, &entry);
   if (!entry || !entry->path || !*entry->path)
      return NULL;
   if (music)
      return menu_media_music_supported(entry->path) && !strstr(entry->path, "://")
         && !path_contains_compressed_file(entry->path) ? entry->path : NULL;
   type = image_texture_get_type(entry->path);
   if (type == IMAGE_TYPE_NONE || type == IMAGE_TYPE_DDS
         || image_type_is_movie(type)
         || strstr(entry->path, "://")
         || path_contains_compressed_file(entry->path))
      return NULL;
   return entry->path;
#else
   return NULL;
#endif
}

bool menu_media_selected_in_history(struct menu_state *menu_st)
{
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
   const char *path = menu_media_selected_history_image(menu_st);
   return path && path_is_valid(path);
#else
   return false;
#endif
}


bool menu_media_open_selected_file(struct menu_state *menu_st,
      gfx_thumbnail_t *primary, gfx_thumbnail_t *secondary,
      char *title, size_t title_len)
{
   const char *history = NULL;
   menu_rows_t *list, *stack;
   const char *name, *directory;
   enum image_type_enum type;
   bool music = false;
   bool dvd = false;
   gfx_thumbnail_path_data_t *paths = menu_st ? menu_st->thumbnail_path_data : NULL;
   if (!menu_st || !menu_st->entries.list || !paths || !primary || !secondary) return false;
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
   if ((history = menu_media_selected_history_image(menu_st)))
   {
      directory = NULL;
      name = path_basename(history);
   }
   else
#endif
   {
      list = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
      stack = MENU_LIST_GET(menu_st->entries.list, 0);
      if (!list || menu_st->selection_ptr >= list->size || !stack || !stack->size) return false;
      if (!menu_media_selected_is_viewable(menu_st)) return false;
      name = list->list[menu_st->selection_ptr].path;
      directory = stack->list[stack->size - 1].path;
   }
   type = image_texture_get_type(name);
#ifdef HAVE_AUDIOMIXER
   music = path_is_media_type(name) == RARCH_CONTENT_MUSIC
      && config_get_ptr()->bools.multimedia_builtin_mediaplayer_enable
      && audio_driver_mixer_extension_supported(path_get_extension(name));
#endif
#ifdef HAVE_MENU_DVD
   dvd = config_get_ptr()->bools.multimedia_builtin_mediaplayer_enable
      && gfx_dvd_player_candidate(name)
      && !string_is_equal_noncase(path_get_extension(name), "iso");
#endif
   if (!music && !dvd && (type == IMAGE_TYPE_NONE || type == IMAGE_TYPE_DDS)) return false;
   if (history ? !gfx_thumbnail_set_content_image_path(paths, history)
               : !gfx_thumbnail_set_content_image(paths, directory, name))
      return false;
#ifdef HAVE_MENU_DVD
   if (dvd)
   {
      if (gfx_thumbnail_has_file(primary, paths->content_path) && primary->dvd_player)
         goto opened;
      gfx_thumbnail_reset(secondary);
      if (primary->dvd_player) gfx_thumbnail_reset(primary);
      if (!gfx_dvd_player_open(primary, paths->content_path)) return false;
      goto opened;
   }
#endif
#ifndef GFX_MEDIA_ONLY
   if (image_type_is_movie(type))
      menu_tiles_take_preview(primary, paths->content_path);
#endif
   if ((!music || primary->music_player)
         && gfx_thumbnail_has_file(primary, paths->content_path))
      gfx_thumbnail_reset(secondary);
   else if ((!music || secondary->music_player)
         && gfx_thumbnail_has_file(secondary, paths->content_path))
      gfx_thumbnail_reset(primary);
   else
   {
      gfx_thumbnail_reset(primary);
      gfx_thumbnail_reset(secondary);
#ifdef HAVE_AUDIOMIXER
      if (music)
      {
         if (!gfx_thumbnail_request_music_file(paths->content_path, primary)) return false;
      }
      else
#endif
         gfx_thumbnail_request_file(paths->content_path, primary,
               config_get_ptr()->uints.gfx_thumbnail_upscale_threshold);
   }
#ifdef HAVE_MENU_DVD
opened:
#endif
   /* The title goes with the file shown.  Left to the menu drivers, it
    * was only refreshed when the fullscreen view had been asked for
    * with START: Ozone's viewer opened by OK kept the first file's
    * title through every Up/Down to the next image. */
   if (title && title_len
         && !menu_update_fullscreen_thumbnail_label(title, title_len,
            false, NULL))
      *title = '\0';
   return true;
}

#ifndef GFX_MEDIA_ONLY
#include <queues/task_queue.h>
#include <streams/file_stream.h>
#include <vfs/vfs_implementation.h>
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__) && !defined(LEGACY_WIN32)
#include <wchar.h>
#include <encodings/utf.h>
#define MENU_TILES_NATIVE_MOVE
#elif defined(__linux__) && defined(RENAME_NOREPLACE) && !defined(ANDROID)
#include <fcntl.h>
#define MENU_TILES_NATIVE_MOVE
#endif
#include "../tasks/task_image_art_path.h"
#include <memory/mem_stats.h>
#include <retro_atomic.h>
#include "menu_icon_policy.h"

static struct menu_icon_policy icon_policy = {256, 0, 256, 256};

struct menu_icon_batch
{
   struct texture_image images[8];
   gfx_surface_t *slots[8];
   struct
   {
      menu_icon_render_t render;
      unsigned shape;
      unsigned limit;
   } masks[8];
   unsigned count;
   unsigned used;
   bool parallel;
   bool sprite_masks;
   bool coverage_only;
   unsigned canvas;
   unsigned capacity;
#ifdef HAVE_THREADS
   retro_atomic_int_t uploaded;
   bool queued;
#endif
};

void menu_icon_configure(void)
{
   settings_t *settings = config_get_ptr();
   unsigned choice = settings->uints.menu_icon_resolution;
   unsigned dims = video_driver_get_ui_dims();
   unsigned local = video_state_get_ptr()->local_memory_mb;
   uint64_t total = 0, available = 0;
   if (!choice || choice > 3)
   {
      total = mem_stats_total();
#ifndef PS2
      /* PS2 estimates free space by allocating most of the heap. */
      available = mem_stats_free();
#endif
   }
   icon_policy = menu_icon_policy_for(choice, MIN(VIDEO_SCALE_W(dims),
            VIDEO_SCALE_H(dims)), total, available, local,
         settings->bools.menu_texture_mipmapping);
}

void menu_icon_layout(unsigned pixels)
{
   menu_icon_policy_layout(&icon_policy, pixels);
}

unsigned menu_icon_limit(size_t count)
{
   return menu_icon_policy_limit(&icon_policy, count);
}

/* A single ink needs only a coverage average. Include transparent
 * pixels in the colour check to preserve their RGB on empty blocks.
 * Keep the common scales constant in the inner loops. */
static bool menu_icon_reduce_mask(uint32_t *p, unsigned w, unsigned h,
      unsigned step)
{
   uint32_t *out = p;
   uint32_t rgb = p[0] & 0xffffff;
   unsigned x, y;
   for (y = 0; y < h; y++)
   {
      uint32_t diff = 0;
      const uint32_t *row = p + y * w;
      for (x = 0; x < w; x++)
         diff |= row[x] ^ rgb;
      if (diff & 0xffffff)
         return false;
   }

   for (y = 0; y < h; y += step)
   {
      const uint32_t *row = p + y * w;
      if (step == 2)
      {
         for (x = 0; x < w; x += 2)
         {
            unsigned a = (row[x] >> 24) + (row[x + 1] >> 24)
                       + (row[x + w] >> 24) + (row[x + w + 1] >> 24);
            *out++ = rgb | (((a + 2) >> 2) << 24);
         }
      }
      else if (step == 3)
      {
         for (x = 0; x < w; x += 3)
         {
            unsigned i, a = 0;
            for (i = 0; i < 3; i++)
            {
               const uint32_t *q = row + x + i * w;
               a += (q[0] >> 24) + (q[1] >> 24) + (q[2] >> 24);
            }
            *out++ = rgb | (((a + 4) / 9) << 24);
         }
      }
      else
      {
         for (x = 0; x < w; x += 4)
         {
            unsigned i, a = 0;
            for (i = 0; i < 4; i++)
            {
               const uint32_t *q = row + x + i * w;
               a += (q[0] >> 24) + (q[1] >> 24)
                  + (q[2] >> 24) + (q[3] >> 24);
            }
            *out++ = rgb | (((a + 8) >> 4) << 24);
         }
      }
   }
   return true;
}

/* Resolve the native canvas into its own prefix before upload. Weight
 * straight RGB by coverage so transparent texels cannot darken edges.
 * All generated canvases divide evenly by the reduction factor. */
void menu_icon_reduce(struct texture_image *image, unsigned limit)
{
   unsigned x, y, w = image->width, h = image->height;
   unsigned step = (MAX(w, h) + limit - 1) / limit;
   uint32_t *p = image->pixels, *out = p;
   if (step <= 1 || !w || !h || w % step || h % step)
      return;
   if (step <= 4 && menu_icon_reduce_mask(p, w, h, step))
   {
      image->width  /= step;
      image->height /= step;
      return;
   }
   for (y = 0; y < h; y += step)
      for (x = 0; x < w; x += step)
      {
         unsigned row, col, a = 0, r = 0, g = 0, b = 0;
         for (row = y; row < y + step; row++)
            for (col = x; col < x + step; col++)
            {
               uint32_t c = p[row * w + col];
               unsigned alpha = c >> 24;
               a += alpha;
               r += ((c >> 16) & 255) * alpha;
               g += ((c >> 8) & 255) * alpha;
               b += (c & 255) * alpha;
            }
         *out++ = a
            ? (((a + step * step / 2) / (step * step)) << 24)
            | (((r + a / 2) / a) << 16) | (((g + a / 2) / a) << 8)
            | ((b + a / 2) / a)
            : p[y * w + x] & 0xffffff;
      }
   image->width  /= step;
   image->height /= step;
}

/* Synchronous icon uploads borrow writable scratch. A rejected
 * texture can be retried at a smaller size without another allocation.
 * Never retry a busy surface or alter the user's configured ceiling. */
static bool menu_icon_submit_limit(gfx_surface_t *surface,
      struct texture_image *image, unsigned limit)
{
   if (!surface || surface->inflight)
      return false;
   menu_icon_reduce(image, limit);
   for (;;)
   {
      unsigned side = MAX(image->width, image->height);
      if (gfx_surface_submit_image_now_borrowed(surface, image))
         return true;
      if (side <= 64 || surface->inflight || !image->pixels)
         return false;
      menu_icon_reduce(image, side / 2);
      if (MAX(image->width, image->height) >= side)
         return false;
   }
}

bool menu_icon_submit(gfx_surface_t *surface, struct texture_image *image,
      size_t count)
{
   return menu_icon_submit_limit(surface, image, menu_icon_limit(count));
}

#ifdef HAVE_RQR
/* Three finder squares with the action in the fourth corner.
 * All coordinates are on a 64-pixel mask. */
static void menu_qr_icon_rect(uint32_t *p, unsigned x, unsigned y,
      unsigned w, unsigned h, bool fill)
{
   for (; h; h--, y++)
      memset(p + 64 * y + x, fill ? 0xff : 0, w * sizeof(*p));
}

static void menu_qr_icon_render(uint32_t *p, unsigned type)
{
   unsigned i;
   memset(p, 0, 64 * 64 * sizeof(*p));
   for (i = 0; i < 3; i++)
   {
      unsigned x = i == 1 ? 40 : 4;
      unsigned y = i == 2 ? 40 : 4;
      menu_qr_icon_rect(p, x, y, 20, 20, true);
      menu_qr_icon_rect(p, x + 4, y + 4, 12, 12, false);
      menu_qr_icon_rect(p, x + 8, y + 8, 4, 4, true);
   }
   menu_qr_icon_rect(p, 28, 4, 8, 4, true);
   menu_qr_icon_rect(p, 32, 8, 4, 8, true);
   menu_qr_icon_rect(p, 28, 20, 4, 12, true);
   menu_qr_icon_rect(p, 4, 28, 8, 8, true);
   menu_qr_icon_rect(p, 16, 28, 12, 4, true);
   menu_qr_icon_rect(p, 20, 32, 4, 4, true);
   menu_qr_icon_rect(p, 28, 40, 4, 8, true);
   menu_qr_icon_rect(p, 28, 56, 4, 4, true);
   menu_qr_icon_rect(p, 40, 28, 8, 4, true);
   menu_qr_icon_rect(p, 56, 28, 4, 4, true);
   switch (type)
   {
      case MENU_SETTING_QR_SHARE:
         /* Outgoing arrow. */
         menu_qr_icon_rect(p, 40, 36, 20, 5, true);
         menu_qr_icon_rect(p, 55, 36, 5, 20, true);
         for (i = 0; i < 20; i++)
            menu_qr_icon_rect(p, 36 + i, 55 - i, 5, 5, true);
         break;
      case MENU_SETTING_QR_PASTE:
         menu_qr_icon_rect(p, 37, 38, 22, 22, true);
         menu_qr_icon_rect(p, 41, 42, 14, 14, false);
         menu_qr_icon_rect(p, 43, 35, 10, 10, true);
         menu_qr_icon_rect(p, 44, 49, 8, 4, true);
         break;
      case MENU_SETTING_QR_SCAN:
         for (i = 0; i < 4; i++)
         {
            menu_qr_icon_rect(p, i & 1 ? 51 : 36, i & 2 ? 56 : 36, 9, 4, true);
            menu_qr_icon_rect(p, i & 1 ? 56 : 36, i & 2 ? 53 : 36, 4, 7, true);
         }
         menu_qr_icon_rect(p, 36, 46, 24, 4, true);
         break;
      case MENU_SETTING_QR_UNDO:
         for (i = 0; i < 10; i++)
            menu_qr_icon_rect(p, 35 + i, 45 - i, 1, 2 * i + 1, true);
         menu_qr_icon_rect(p, 44, 43, 13, 5, true);
         menu_qr_icon_rect(p, 55, 46, 5, 12, true);
         menu_qr_icon_rect(p, 48, 56, 10, 4, true);
         break;
   }
}

void menu_qr_icons_load(gfx_surface_t **icons)
{
   struct texture_image image = {0};
   unsigned i;
   bool threaded = video_driver_thread_wrapper_active();
   image.supports_rgba = gfx_surface_wants_rgba();
   for (i = 0; i < MENU_QR_ICON_COUNT; i++)
   {
      gfx_surface_t *surface = gfx_surface_still(&icons[i], gfx_display_texture_filter());
      if (!surface || surface->handle || surface->inflight)
         continue;
      if (!image.pixels)
         image.pixels = (uint32_t*)malloc(64 * 64 * sizeof(*image.pixels));
      if (!image.pixels)
         return;
      image.width = image.height = 64;
      menu_qr_icon_render(image.pixels, MENU_SETTING_QR_SHARE + i);
      /* Queue owned pixels alongside the other threaded uploads.
       * A synchronous upload can race the renderer on its own thread. */
      if (threaded)
         gfx_surface_take_image(surface, &image);
      else
         menu_icon_submit(surface, &image, 0);
   }
   free(image.pixels);
}
#endif

static menu_icon_batch_t *menu_icon_batch_begin_sized(unsigned canvas_pixels,
      bool masks, bool sprite_masks, unsigned count)
{
#ifdef HAVE_THREADS
   bool parallel = masks && image_texture_set_has_pool();
   /* Allow a 256-square canvas plus XMB's eight crossing counts per
    * row. Serial batches pack reduced masks into at most 1 MiB. */
   if (count && canvas_pixels && canvas_pixels <= 256 * 258
         && (parallel || (!masks && sprite_masks) || video_driver_thread_wrapper_active()))
   {
      menu_icon_batch_t *batch;
      unsigned capacity = MIN(count, 8u) * canvas_pixels;
      if (!parallel && capacity > 512 * 512)
      {
         /* Only the current raster needs a full canvas. Leave room
          * for seven reduced icons at either the list or grid limit.
          * Larger images still flush before the next reservation. */
         unsigned side = MAX(icon_policy.limit, icon_policy.grid_limit);
         capacity = MIN(512 * 512, canvas_pixels + 7 * side * side);
      }
      batch = (menu_icon_batch_t*)malloc(sizeof(*batch)
            + capacity * sizeof(uint32_t));
      if (batch)
      {
         retro_atomic_int_init(&batch->uploaded, 0);
         batch->queued = false;
         batch->sprite_masks = sprite_masks;
         batch->coverage_only = false;
         batch->parallel = parallel;
         batch->canvas   = canvas_pixels;
         batch->capacity = capacity;
         batch->count    = 0;
         batch->used     = 0;
         return batch;
      }
   }
#else
   (void)canvas_pixels;
   (void)masks;
   (void)sprite_masks;
   (void)count;
#endif
   return NULL;
}

menu_icon_batch_t *menu_icon_batch_begin(unsigned canvas_pixels, bool masks,
      bool sprite_masks)
{
   return menu_icon_batch_begin_sized(canvas_pixels, masks, sprite_masks, 8);
}

#ifdef HAVE_THREADS
static bool menu_icon_load_masks(const struct texture_image *images,
      unsigned count, enum texture_filter_type filter, uintptr_t *ids)
{
   video_driver_state_t *video = video_state_get_ptr();
   return video->poke && video->poke->load_menu_masks
      && video->poke->load_menu_masks(video->data, images, count, filter, ids, false);
}

/* Equal-size button masks reserve room for RGBA, but only touch the
 * leading coverage bytes unless the driver declines the compact path. */
static bool menu_icon_load_coverage(const struct texture_image *images,
      unsigned count, enum texture_filter_type filter, uintptr_t *ids)
{
   video_driver_state_t *video = video_state_get_ptr();
   unsigned i;
   if (video->poke && video->poke->load_menu_masks
         && video->poke->load_menu_masks(video->data, images, count, filter, ids, true))
      return true;

   for (i = 0; i < count; i++)
      gfx_menu_mask_expand(&images[i]);
   return menu_icon_load_masks(images, count, filter, ids);
}

static void menu_icon_render_mask(unsigned i, void *data)
{
   menu_icon_batch_t *batch = (menu_icon_batch_t*)data;
   struct texture_image *img = &batch->images[i];
   if (batch->masks[i].render)
   {
      unsigned limit = batch->masks[i].limit;
      batch->masks[i].render(img,
            batch->masks[i].shape, limit);
      menu_icon_reduce(img, limit);
   }
}

static void menu_icon_batch_render(menu_icon_batch_t *batch)
{
   unsigned i;
   for (i = 0; i < batch->count; i++)
      if (batch->masks[i].render)
      {
         image_texture_set_run_pooled(batch->count, menu_icon_render_mask, batch);
         break;
      }
}

static unsigned menu_icon_batch_upload(menu_icon_batch_t *batch)
{
   return gfx_surface_submit_stills_now(batch->slots, batch->images,
         batch->count, batch->coverage_only ? menu_icon_load_coverage
         : batch->sprite_masks ? menu_icon_load_masks : NULL);
}

static uintptr_t menu_icon_batch_post(void *data)
{
   menu_icon_batch_t *batch = (menu_icon_batch_t*)data;
   unsigned uploaded = menu_icon_batch_upload(batch);
   retro_atomic_store_release_int(&batch->uploaded, (int)uploaded);
   return 0;
}

static uintptr_t menu_icon_batch_fence(void *data)
{
   (void)data;
   return 0;
}
#endif

void menu_icon_batch_flush(menu_icon_batch_t *batch)
{
#ifdef HAVE_THREADS
   unsigned i, uploaded;
   if (!batch || !batch->count)
      return;
   if (batch->queued)
   {
      int done = retro_atomic_load_acquire_int(&batch->uploaded);
      if (done < 0)
      {
         /* Deferred commands precede a later mailbox command. */
         video_thread_run_blocking(menu_icon_batch_fence, NULL);
         done = retro_atomic_load_acquire_int(&batch->uploaded);
      }
      uploaded = (unsigned)done;
      batch->queued = false;
   }
   else
   {
      menu_icon_batch_render(batch);
      uploaded = menu_icon_batch_upload(batch);
   }
   if (uploaded != batch->count)
      for (i = 0; i < batch->count; i++)
      {
         struct texture_image *img = &batch->images[i];
         unsigned side = MAX(img->width, img->height);
         if (!batch->slots[i]->handle && side > 64)
            menu_icon_submit_limit(batch->slots[i], img, side / 2);
      }
   batch->count = batch->used = 0;
#else
   (void)batch;
#endif
}

void menu_icon_batch_advance(menu_icon_batch_t **current, menu_icon_batch_t **spare)
{
#ifdef HAVE_THREADS
   menu_icon_batch_t *batch = *current;
   if (!*spare || (batch->count < ARRAY_SIZE(batch->slots)
            && batch->capacity - batch->used >= batch->canvas))
      return;
   menu_icon_batch_render(batch);
   /* Finish the previous upload only after rasterizing the next
    * group. Its surfaces are now safe to retry and its pixels reusable. */
   menu_icon_batch_flush(*spare);
   retro_atomic_store_release_int(&batch->uploaded, -1);
   if (!video_thread_run_queued(menu_icon_batch_post, batch))
      menu_icon_batch_post(batch);
   batch->queued = true;
   *current = *spare;
   *spare = batch;
#else
   (void)current;
   (void)spare;
#endif
}

uint32_t *menu_icon_batch_pixels(menu_icon_batch_t *batch, uint32_t *fallback)
{
   if (!batch)
      return fallback;
   if (batch->count == ARRAY_SIZE(batch->slots)
         || batch->capacity - batch->used < batch->canvas)
      menu_icon_batch_flush(batch);
   return (uint32_t*)(batch + 1) + batch->used;
}

void menu_icon_batch_coverage(menu_icon_batch_t *batch, gfx_surface_t *surface,
      const uint8_t *mask, unsigned size, bool rgba)
{
   struct texture_image image = {0};
   if (!surface || surface->handle || surface->inflight)
      return;
   image.pixels = menu_icon_batch_pixels(batch, NULL);
   image.width = image.height = size;
   image.supports_rgba = rgba;
   memcpy(image.pixels, mask, size * size);
   batch->coverage_only = true;
   menu_icon_batch_submit(batch, surface, &image, size);
}

void menu_icon_batch_submit(menu_icon_batch_t *batch, gfx_surface_t *surface,
      struct texture_image *image, unsigned limit)
{
   if (!surface || surface->inflight)
      return;
   /* Replacements retire the previous handle on the caller. */
   if (!batch || surface->handle)
   {
      menu_icon_submit_limit(surface, image, limit);
      return;
   }
   menu_icon_reduce(image, limit);
   batch->masks[batch->count].render = NULL;
   batch->slots[batch->count]    = surface;
   batch->images[batch->count++] = *image;
   batch->used += image->width * image->height;
}

/* Reserve a full independent canvas per pending raster. Only the
 * calling thread touches surfaces, before and after the worker join. */
bool menu_icon_batch_mask(menu_icon_batch_t *batch, gfx_surface_t *surface,
      menu_icon_render_t render, unsigned shape, unsigned limit, bool rgba)
{
   struct texture_image img = {0};
   unsigned i;
   if (!batch || !batch->parallel || !surface || surface->inflight || surface->handle)
      return false;
   img.pixels = menu_icon_batch_pixels(batch, NULL);
   img.supports_rgba = rgba;
   i = batch->count++;
   batch->images[i]       = img;
   batch->slots[i]        = surface;
   batch->masks[i].render = render;
   batch->masks[i].shape  = shape;
   batch->masks[i].limit  = limit;
   batch->used += batch->canvas;
   return true;
}

void menu_icon_batch_end(menu_icon_batch_t *batch)
{
   if (batch)
   {
      menu_icon_batch_flush(batch);
      free(batch);
   }
}

#if defined(HAVE_OZONE) || defined(HAVE_XMB)
static void menu_tile_icons_build(menu_tile_icon_set_t *icons, bool pixel_grid);
#endif
#include "menu_tiles.inc"
#if defined(HAVE_OZONE) || defined(HAVE_XMB) || defined(HAVE_MATERIALUI) || defined(HAVE_PIX16) || defined(HAVE_RGUI)
#include "drivers/menu_system_art.inc"
#if defined(HAVE_OZONE) || defined(HAVE_XMB) || defined(HAVE_PIX16) || defined(HAVE_MATERIALUI)
#include "menu_quick_icons.inc"
#endif
#endif

#if defined(HAVE_OZONE) || defined(HAVE_XMB) || defined(HAVE_PIX16)
/* Signed distance to a rounded rectangle, given half extents. */
static double menu_tile_box_distance(double x, double y,
      double w, double h, double radius)
{
   double dx = fabs(x) - w + radius;
   double dy = fabs(y) - h + radius;
   if (dx <= 0.0 || dy <= 0.0)
      return MAX(dx, dy) - radius;
   return sqrt(dx * dx + dy * dy) - radius;
}

/* Separate masks let selection and hover change the two ink colours
 * without rerasterising the archive. The zipper needs only half the width. */
static void menu_tile_archive_mask(uint32_t *pixels, unsigned width,
      unsigned first_row, unsigned rows)
{
   unsigned x, y;
   for (y = first_row; y < first_row + rows; y++)
   {
      /* Between the 16-pixel corner arcs the archive is a solid
       * 180-pixel span with both edges on pixel boundaries. */
      if (width == 256 && y >= 38 && y < 218)
      {
         for (x = 0; x < 38; x++)
            *pixels++ = 0x00ffffffu;
         for (; x < 218; x++)
            *pixels++ = 0xffffffffu;
         for (; x < width; x++)
            *pixels++ = 0x00ffffffu;
         continue;
      }
      for (x = 0; x < width; x++)
      {
         double u = x + 0.5 - width * 0.5;
         double v = y + 0.5;
         double d;
         if (width == 256)
            d = menu_tile_box_distance(u, v - 128, 90, 106, 16);
         else if (y < 118)
         {
            /* Alternating teeth meet along a continuous spine. */
            int row = y < 22 ? 0 : (int)(y - 22) / 12;
            double tooth = menu_tile_box_distance(u + (row & 1 ? -7 : 7),
                  v - (28 + 12 * row), 18, 5, 3);
            double spine = MAX(fabs(u) - 6, 22 - v);
            d = MIN(tooth, spine);
         }
         else if (y < 143)
         {
            double slider = menu_tile_box_distance(u, v - 128, 29, 10, 9);
            double neck = MAX(fabs(u) - 12, 128 - v);
            d = MIN(slider, neck);
         }
         else
         {
            double pull = menu_tile_box_distance(u, v - 172, 25, 29, 9);
            double hole = menu_tile_box_distance(u, v - 177, 14, 12, 5);
            d = MAX(pull, -hole);
         }
         *pixels++ = 0x00ffffffu |
               ((uint32_t)(255.0 * MAX(0.0, MIN(1.0, 0.5 - d)) + 0.5) << 24);
      }
   }
}

/* White coverage masks for the browser. The toolbar uses a 128-unit
 * grid. Convert distances to output pixels before resolving coverage. */
static void menu_tile_mask(uint32_t *pixels, unsigned icon, unsigned size,
      unsigned first_row, unsigned rows)
{
   const bool full = icon == MENU_TILE_PARENT || icon == MENU_TILE_LANDSCAPE ||
         icon == MENU_TILE_MUSIC || icon == MENU_TILE_FOLDER ||
         icon == MENU_TILE_FILE || icon == MENU_TILE_MOVIE;
   double scale = size / (full ? 256.0 : 128.0);
   const bool mirror_x = icon == MENU_TILE_PARENT || icon == MENU_TILE_CLEAR ||
         icon == MENU_TILE_GRID || icon == MENU_TILE_IMAGE || icon == MENU_TILE_PLAY_DISC;
   unsigned columns = mirror_x ? (size + 1) / 2 : size;
   unsigned x, y;
   for (y = first_row; y < first_row + rows; y++)
   {
      uint32_t *row = pixels;
      double py = (y + 0.5) / scale;
      /* Leave room for edge coverage at both source resolutions. */
      if ((icon == MENU_TILE_IMAGE && (py < 14 || py > 114))
            || (icon == MENU_TILE_LANDSCAPE && (py < 65 || py > 181)))
      {
         for (x = 0; x < size; x++)
            *pixels++ = 0x00ffffffu;
         continue;
      }
      for (x = 0; x < columns; x++)
      {
         double px = (x + 0.5) / scale;
         double d;
         if (icon == MENU_TILE_PARENT)
         {
            double u = fabs(px - 128.0f);
            double head = MAX((32.0f + u - py) * 0.707107f, py - 128.0f);
            double stem = MAX(u - 32.0f, MAX(120.0f - py, py - 224.0f));
            d = MIN(head, stem);
         }
         else if (icon == MENU_TILE_FOLDER)
         {
            /* Keep the front clear for embedded folder thumbnails. */
            double body = menu_tile_box_distance(px-128, py-142, 122, 82, 13);
            double tab = menu_tile_box_distance(px-73, py-56, 67, 24, 12);
            tab = MAX(tab, (px-py-71)*0.707107);
            d = MIN(body, MAX(tab, py-52));
         }
         else if (icon == MENU_TILE_FILE)
         {
            /* Fold the top right corner and punch out three text lines. */
            double page = menu_tile_box_distance(px-128, py-128, 84, 108, 13);
            double fold = menu_tile_box_distance(px-188, py-44, 37, 37, 9);
            double line = menu_tile_box_distance(px-128, fabs(py-135)-17, 54, 6, 6);
            double last = menu_tile_box_distance(px-110, py-186, 36, 6, 6);
            page = MAX(page, (px-py-133)*0.707107);
            d = MIN(MAX(page, -fold), MAX((px-py-148)*0.707107,
                     menu_tile_box_distance(px-185, py-44, 24, 27, 7)));
            d = MAX(d, -MIN(line, last));
         }
         else if (icon == MENU_TILE_MOVIE)
         {
            double frame = menu_tile_box_distance(px-128, py-128, 120, 88, 14);
            double holes = menu_tile_box_distance(fabs(px-128)-99,
                  fabs(fabs(py-128)-40)-20, 9, 12, 3);
            double play = MAX(99-px, (px-177+1.5*fabs(py-128))*0.5547);
            d = MAX(frame, -MIN(holes, play));
         }
         else if (icon == MENU_TILE_BACK || icon == MENU_TILE_CHEVRON || icon == MENU_TILE_CLEAR)
         {
            double u = icon == MENU_TILE_BACK ? px-47 :
                  icon == MENU_TILE_CHEVRON ? 81-px : fabs(px-64);
            double v = fabs(py-64);
            double t = MIN(33.0, MAX(0.0, (u+v)*0.5));
            d = sqrt((u-t)*(u-t)+(v-t)*(v-t))-5.0;
         }
         else if (icon == MENU_TILE_MUSIC)
         {
            /* Offset the second stem and note head along the beam. */
            double x = px - 12;
            double offset = x < 128 ? 0 : 104;
            double u = x - 64 - offset;
            double v = py - 196 + offset * 0.1875;
            double a = (u - 0.25 * v) * 0.765;
            double b = (v + 0.25 * u) * 0.97;
            double head = sqrt(a * a + b * b) - 27;
            double stem = MAX(fabs(u - 23) - 11, MAX(-127 - v, v + 5));
            double beam = menu_tile_box_distance(x - 139,
                  py - 62 + (x - 139) * 0.1875, 63, 18, 8);
            d = MIN(head, MIN(stem, beam));
         }
         else if (icon == MENU_TILE_IMAGE)
            d = menu_tile_box_distance(px - 64, py - 64, 62, 49, 8);
         else if (icon == MENU_TILE_LANDSCAPE)
         {
            /* Round sun above two overlapping 45-degree peaks. Clip
             * both slopes to a common baseline inside the frame. */
            double dx = px - 60;
            double dy = py - 84;
            double left = fabs(px - 86) + 134 - py;
            double right = fabs(px - 152) + 106 - py;
            double hills = MAX(MIN(left, right) * 0.707107, py - 180);
            d = hills;
            if (fabs(dx) < 19 && fabs(dy) < 19)
            {
               double sun = sqrt(dx * dx + dy * dy) - 18;
               d = MIN(sun, hills);
            }
         }
         else if (icon == MENU_TILE_CHECK)
         {
            /* Project onto the two strokes meeting at (54, 82).
             * Clamping the projections rounds the tips and join. */
            double dx = px - 54.0;
            double dy = py - 82.0;
            double a  = -(dx + dy) * 0.5;
            double b  = (dx - dy) * 0.5;
            double left, right;
            a = MAX(0.0, MIN(18.0, a));
            b = MAX(0.0, MIN(38.0, b));
            left  = (dx + a) * (dx + a) + (dy + a) * (dy + a);
            right = (dx - b) * (dx - b) + (dy + b) * (dy + b);
            d = sqrt(MIN(left, right)) - 4.5;
         }
         else if (icon == MENU_TILE_PLAY_DISC)
         {
            double dx = px-64;
            double dy = py-64;
            double radius_sq = dx*dx + dy*dy;
            /* Both source resolutions have at most half a design unit
             * of antialiasing on either side of the 63-unit radius. */
            if (radius_sq <= 62.5 * 62.5)
            {
               *pixels++ = 0xffffffffu;
               continue;
            }
            if (radius_sq >= 63.5 * 63.5)
            {
               *pixels++ = 0x00ffffffu;
               continue;
            }
            d = sqrt(radius_sq) - 63;
         }
         else if (icon == MENU_TILE_PLAY)
            d = menu_media_wedge(px-47, fabs(py-64), 47, 3, 1.35);
         else if (icon == MENU_TILE_SEARCH)
         {
            double dx = px - 51.0f;
            double dy = py - 51.0f;
            double r2 = dx * dx + dy * dy;
            /* The 4.5-unit stroke around radius 28 has at most a
             * half-unit antialiased edge at either source size. */
            if (r2 >= 24 * 24 && r2 <= 32 * 32)
               d = -1.0;
            else if (r2 <= 23 * 23 || r2 >= 33 * 33)
               d = 1.0;
            else
               d = fabs(sqrt(r2) - 28.0) - 4.5;
            if (px > 65 && py > 65 && px < 104 && py < 104)
            {
               double t = (px + py) * 0.5;
               double handle;
               t = MAX(71.0, MIN(98.0, t));
               dx = px - t;
               dy = py - t;
               handle = sqrt(dx * dx + dy * dy) - 5.0;
               d = MIN(d, handle);
            }
         }
         else if (icon == MENU_TILE_GRID)
         {
            double dx = fabs(fabs(px - 64.0f) - 32.0f) - 18.0f;
            double dy = fabs(fabs(py - 64.0f) - 32.0f) - 18.0f;
            dx = MAX(0.0f, dx);
            dy = MAX(0.0f, dy);
            d = sqrt(dx * dx + dy * dy) - 8.0f;
         }
         else
         {
            int row = py < 44 ? 0 : py < 84 ? 1 : 2;
            double dy = py - (24 + row * 40);
            double left = 12.0f;
            double right = 116.0f;
            double dx;
            if (icon == MENU_TILE_LIST)
            {
               if (px < 28.0f)
                  right = left;
               else
                  left = 44.0f;
            }
            else
               right -= 38 * (icon == MENU_TILE_DESCENDING ? 2 - row : row);
            dx = MAX(0.0f, MAX(left - px, px - right));
            d = sqrt(dx * dx + dy * dy) - 8.0f;
         }
         *pixels++ = 0x00ffffffu |
               ((uint32_t)(255.0f * MAX(0.0f, MIN(1.0f, 0.5f - d*scale)) + 0.5f) << 24);
      }
      for (; x < size; x++)
         *pixels++ = row[size - 1 - x];
   }
}

static uintptr_t menu_tile_texture(void *data, unsigned type)
{
   menu_tile_icon_set_t *icons = (menu_tile_icon_set_t*)data;
   if (type == FILE_TYPE_DIRECTORY)
      return GFX_SURFACE_HANDLE(icons->surfaces[MENU_TILE_FOLDER]);
   if (type == FILE_TYPE_PLAIN)
      return GFX_SURFACE_HANDLE(icons->surfaces[MENU_TILE_FILE]);
   if (type == FILE_TYPE_MOVIE)
      return GFX_SURFACE_HANDLE(icons->surfaces[MENU_TILE_MOVIE]);
   if (type == FILE_TYPE_MUSIC)
      return GFX_SURFACE_HANDLE(icons->surfaces[MENU_TILE_MUSIC]);
   if (type == FILE_TYPE_IMAGE && icons->theme.landscape_icon)
      return GFX_SURFACE_HANDLE(icons->surfaces[MENU_TILE_IMAGE]);
   if (type == FILE_TYPE_CARCHIVE && icons->theme.zipper_icon)
      return GFX_SURFACE_HANDLE(icons->surfaces[MENU_TILE_ARCHIVE]);
   return type == FILE_TYPE_PARENT_DIRECTORY
         ? GFX_SURFACE_HANDLE(icons->surfaces[MENU_TILE_PARENT]) : 0;
}

/* Each Pix16 output cell covers either 2x2 samples or four such blocks. */
static INLINE unsigned menu_tile_alpha_2x2(const uint32_t *p, unsigned stride)
{
   return (p[0] >> 24) + (p[1] >> 24)
         + (p[stride] >> 24) + (p[stride + 1] >> 24);
}

static void menu_tile_render(struct texture_image *img, unsigned i, bool pixel_grid)
{
   uint32_t *pixels = img->pixels;
   bool archive = i == MENU_TILE_ARCHIVE || i == MENU_TILE_ZIPPER;
   unsigned height = archive || !pixel_grid ? 256 : 128;
   unsigned width = i == MENU_TILE_ZIPPER ? height / 2 : height;
   /* Reflect completed upload rows so Pix16 also avoids reducing
    * source bands for the bottom half of a symmetric mask. */
   bool mirror_y = i == MENU_TILE_ARCHIVE || i == MENU_TILE_IMAGE ||
         i == MENU_TILE_MOVIE || i == MENU_TILE_BACK || i == MENU_TILE_CHEVRON ||
         i == MENU_TILE_CLEAR || i == MENU_TILE_PLAY || i == MENU_TILE_PLAY_DISC ||
         i == MENU_TILE_GRID || i == MENU_TILE_LIST;
   unsigned y, rows;
   img->height = pixel_grid ? 64 : height;
   rows = mirror_y ? img->height / 2 : img->height;
   if (pixel_grid)
   {
      unsigned step = height / 64;
      uint32_t *band = pixels + 64 * 64;
      unsigned x;
      img->width = width / step;
      for (y = 0; y < rows; y++)
      {
         if (archive)
            menu_tile_archive_mask(band, width, y * step, step);
         else
            menu_tile_mask(band, i, width, y * step, step);
         for (x = 0; x < img->width; x++)
         {
            const uint32_t *cell = band + x * step;
            unsigned coverage = menu_tile_alpha_2x2(cell, width);
            if (step == 4)
            {
               coverage += menu_tile_alpha_2x2(cell + 2, width);
               coverage += menu_tile_alpha_2x2(cell + 2 * width, width);
               coverage += menu_tile_alpha_2x2(cell + 2 * width + 2, width);
            }
            pixels[y * img->width + x] = coverage >= 127 * step * step
                  ? 0xffffffffu : 0x00ffffffu;
         }
      }
   }
   else
   {
      img->width = width;
      if (archive)
         menu_tile_archive_mask(pixels, width, 0, rows);
      else
         menu_tile_mask(pixels, i, width, 0, rows);
   }
   for (y = rows; y < img->height; y++)
      memmove(pixels + y * img->width, pixels + (img->height - 1 - y) * img->width,
            img->width * sizeof(*pixels));
}

static void menu_tile_render_mask(struct texture_image *img, unsigned i, unsigned limit)
{
   (void)limit;
   menu_tile_render(img, i, false);
}

static void menu_tile_icons_build(menu_tile_icon_set_t *icons, bool pixel_grid)
{
   enum texture_filter_type filter = gfx_display_texture_filter();
   /* Pix16 uploads 64-cell masks. Keep only the four largest source
    * rows needed to resolve one output row alongside the upload. */
   size_t pixel_count = pixel_grid ? 64 * 64 + 4 * 256 : 256 * 256;
   uint32_t *scratch = NULL;
   menu_icon_batch_t *batch;
   menu_icon_batch_t *spare = NULL;
   unsigned i;
   batch = menu_icon_batch_begin((unsigned)pixel_count, !pixel_grid, !pixel_grid);
   if (!batch && !(scratch = (uint32_t*)malloc(pixel_count * sizeof(*scratch))))
      return;
   if (batch && !pixel_grid && video_driver_thread_wrapper_active())
      spare = menu_icon_batch_begin((unsigned)pixel_count, true, true);
   for (i = 0; i < MENU_TILE_ICON_COUNT; i++)
   {
      struct texture_image img = {0};
      gfx_surface_t *surface = gfx_surface_still(&icons->surfaces[i],
            pixel_grid ? TEXTURE_FILTER_NEAREST : filter);
      if (spare)
         menu_icon_batch_advance(&batch, &spare);
      if (!pixel_grid && menu_icon_batch_mask(batch, surface,
               menu_tile_render_mask, i, icon_policy.grid_limit, false))
         continue;
      img.pixels = menu_icon_batch_pixels(batch, scratch);
      menu_tile_render(&img, i, pixel_grid);
      menu_icon_batch_submit(batch, surface, &img, icon_policy.grid_limit);
   }
   menu_icon_batch_end(batch);
   menu_icon_batch_end(spare);
   free(scratch);
   retro_atomic_store_release_int(&icons->ready, 1);
}

/* Cache handles on the drawing thread. A Quick Menu frame may copy
 * this theme while the menu thread is still preparing the surfaces. */
const menu_tiles_theme_t *menu_tile_icons_theme(menu_tile_icon_set_t *icons)
{
   menu_tiles_theme_t *theme = &icons->theme;
   if (theme->icon_texture || !retro_atomic_load_acquire_int(&icons->ready))
      return theme;
   theme->userdata = icons;
   theme->icon_texture = menu_tile_texture;
   theme->play_backplate = GFX_SURFACE_HANDLE(icons->surfaces[MENU_TILE_PLAY_DISC]);
   theme->chevron_icon = GFX_SURFACE_HANDLE(icons->surfaces[MENU_TILE_CHEVRON]);
   theme->back_icon = GFX_SURFACE_HANDLE(icons->surfaces[MENU_TILE_BACK]);
   theme->clear_icon = GFX_SURFACE_HANDLE(icons->surfaces[MENU_TILE_CLEAR]);
   theme->landscape_icon = GFX_SURFACE_HANDLE(icons->surfaces[MENU_TILE_LANDSCAPE]);
   theme->zipper_icon = GFX_SURFACE_HANDLE(icons->surfaces[MENU_TILE_ZIPPER]);
   theme->check_icon = GFX_SURFACE_HANDLE(icons->surfaces[MENU_TILE_CHECK]);
   theme->play_icon = GFX_SURFACE_HANDLE(icons->surfaces[MENU_TILE_PLAY]);
   theme->search_icon = GFX_SURFACE_HANDLE(icons->surfaces[MENU_TILE_SEARCH]);
   theme->sort_icon[0] = GFX_SURFACE_HANDLE(icons->surfaces[MENU_TILE_ASCENDING]);
   theme->sort_icon[1] = GFX_SURFACE_HANDLE(icons->surfaces[MENU_TILE_DESCENDING]);
   theme->view_icon[0] = GFX_SURFACE_HANDLE(icons->surfaces[MENU_TILE_GRID]);
   theme->view_icon[1] = GFX_SURFACE_HANDLE(icons->surfaces[MENU_TILE_LIST]);
   return theme;
}

void menu_tile_icons_init(menu_tile_icon_set_t *icons, bool pixel_grid)
{
   menu_tile_icons_free(icons);
   menu_tile_icons_build(icons, pixel_grid);
   menu_quick_icons_init(&icons->theme);
   menu_tile_icons_theme(icons);
}

void menu_tile_icons_defer(menu_tile_icon_set_t *icons, menu_media_controls_t *media)
{
   menu_tile_icons_free(icons);
   menu_quick_icons_defer(&icons->theme, media, true);
   /* A video reset may leave the current browser page visible. */
   if (retro_atomic_load_acquire_int(&tiles_active))
   {
      media->pending_tiles = NULL;
      menu_tile_icons_build(icons, false);
   }
   else
      media->pending_tiles = icons;
}

void menu_tile_icons_free(menu_tile_icon_set_t *icons)
{
   unsigned i;
   for (i = 0; i < MENU_TILE_ICON_COUNT; i++)
   {
      gfx_surface_free(icons->surfaces[i]);
      icons->surfaces[i] = NULL;
   }
   menu_quick_icons_free(&icons->theme);
   icons->theme = menu_tiles_default_theme;
   retro_atomic_int_init(&icons->ready, 0);
}

#endif
#endif
