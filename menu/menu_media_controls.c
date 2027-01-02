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

#include <stdio.h>
#include <math.h>
#include <formats/rpdf.h>
#include <stdlib.h>
#include <string.h>
#include <string/stdstring.h>

#include "menu_media_controls.h"
#include "../gfx/gfx_surface.h"
#include "../gfx/gfx_anim_preview.h"
#include "menu_media_browser.h"
#include "menu_dirwalk.h"
#include "menu_cbs.h"
#include "../gfx/video_defines.h"
#include "../configuration.h"
#include "../gfx/gfx_media_display.h"

#include "../frontend/clipboard.h"
#include <streams/image_texture_file.h>
#include "menu_media_picker.inc"

#ifdef HAVE_CLIPBOARD_IMAGE_WRITE
bool menu_media_copy_image(menu_media_controls_t *media, struct rpdf *pdf,
      unsigned page, struct gfx_spread_reader *reader, bool clipboard,
      const struct texture_image *external)
{
   const gfx_media_target_t *target = &media->controls.target;
   struct texture_image image = {0};
   const char *path = target->source_path;
   bool ok = false;
   if (!media->fullscreen || !target->image)
      return false;
   if (clipboard)
      return frontend_clipboard_set_image(external);
   if (reader && target->spread_active)
      return frontend_clipboard_set_image(gfx_spread_view(reader));
   /* Opening a sidebar preview gives the controls an artwork slot with
    * no source path. Match the displayed file before decoding it. */
   if (!path && media->artwork)
   {
      const gfx_thumbnail_path_data_t *paths = menu_state_get_ptr()->thumbnail_path_data;
      if (paths)
      {
         if (gfx_thumbnail_has_file(media->artwork, paths->left_path))
            path = paths->left_path;
         else if (gfx_thumbnail_has_file(media->artwork, paths->right_path))
            path = paths->right_path;
         else if (gfx_thumbnail_has_file(media->artwork, paths->content_path))
            path = paths->content_path;
      }
   }
   if (pdf ? gfx_thumbnail_read_view(&image, pdf, page, NULL, NULL, false)
           : path && image_texture_load(&image, path))
      ok = frontend_clipboard_set_image(&image);
   image_texture_free(&image);
   return ok;
}

bool menu_media_copy_thumbnail(menu_media_controls_t *media, const struct texture_image *external)
{
   const gfx_media_target_t *target = &media->controls.target;
   gfx_thumbnail_t *picture = (gfx_thumbnail_t*)target->user;
   return target->image && picture && menu_media_copy_image(media, picture->document,
         picture->document_page, picture->reader, picture->clipboard_image, external);
}
#endif

struct menu_media_mode
{
   unsigned dims;
   float hz;
};
static struct menu_media_mode menu_media_modes[3];
static gfx_media_slots_t menu_media_slots;
static menu_media_controls_t *menu_media_display_owner;
static const void *menu_media_display_identity;
static struct menu_media_mode menu_media_source;
static unsigned menu_media_num, menu_media_den;

static void menu_media_set_mode(unsigned dims, float hz)
{
   unsigned slot;
   if (dims == menu_media_source.dims && hz == menu_media_source.hz)
      return;
   menu_media_source.dims = dims;
   menu_media_source.hz   = hz;
   slot = gfx_media_write_slot(&menu_media_slots);
   menu_media_modes[slot] = menu_media_source;
   gfx_media_publish_slot(&menu_media_slots, slot);
}

static void menu_media_display_publish(menu_media_controls_t *media, bool clear)
{
   settings_t *settings = config_get_ptr();
   bool desktop = settings->bools.media_player_refresh_rate
      && !settings->uints.crt_switch_resolution;
   if (!clear && (settings->bools.media_player_crt_switch || desktop)
         && (media->controls.target.user || media->queue))
   {
      const gfx_media_playback_state_t *state = &media->controls.playback;
      unsigned dims;
      float hz;
      bool reset = false;
      if (menu_media_display_owner != media
            || (!media->queue
               && (menu_media_display_identity != media->controls.target.identity
                  || menu_media_source.dims != state->dims))
            || state->seek_failed || state->cadence_unstable)
      {
         video_display_server_media_refresh(0, 0);
         reset = true;
      }
      menu_media_display_owner = media;
      menu_media_display_identity = media->controls.target.identity;
      if (gfx_media_display_source(state, &dims, &hz)
            && (reset || dims != menu_media_source.dims
               || hz < menu_media_source.hz * 0.9991f
               || hz > menu_media_source.hz * 1.0009f))
      {
         menu_media_num = state->cadence_num;
         menu_media_den = state->cadence_den;
         menu_media_set_mode(dims, hz);
      }
      else if (reset)
      {
         menu_media_num = menu_media_den = 0;
         menu_media_set_mode(0, 0.0f);
      }
      video_display_server_media_refresh(
            desktop ? menu_media_num : 0, desktop ? menu_media_den : 0);
   }
   else if (menu_media_display_owner == media)
   {
      video_display_server_media_refresh(0, 0);
      menu_media_display_owner = NULL;
      menu_media_display_identity = NULL;
      menu_media_set_mode(0, 0.0f);
   }
}

bool menu_media_controls_display(unsigned *dims, float *hz)
{
   const struct menu_media_mode *mode;
   gfx_media_receive_slot(&menu_media_slots);
   mode = &menu_media_modes[gfx_media_read_slot(&menu_media_slots)];
   if (dims) *dims = mode->dims;
   if (hz) *hz = mode->hz;
   return mode->dims != 0;
}

bool menu_media_controls_continuous(menu_media_controls_t *media, bool shown)
{
   if (!shown && !menu_media_controls_settings_active(media))
   {
      media->viewer_origin_known = media->viewer_opened_on_movie = false;
      menu_media_queue_free(media->queue);
      media->queue = NULL;
      return false;
   }
   if (shown && !media->viewer_origin_known)
      menu_media_viewer_begin(media, menu_state_get_ptr());
   if (!media->queue)
      media->queue = menu_media_queue_new(menu_state_get_ptr());
   return media->queue && config_get_ptr()->bools.media_player_continuous;
}

bool menu_media_controls_complete(menu_media_controls_t *media)
{
   if (!config_get_ptr()->bools.media_player_continuous || !media->queue
         || !menu_media_queue_step(media->queue, menu_state_get_ptr(), 1))
   {
#ifdef HAVE_AUDIOMIXER
      menu_media_queue_prepare(media->queue, NULL);
#endif
      return false;
   }
   /* The completed file can remain the playback target until the next frame. */
   gfx_media_controls_cancel_pointer(&media->controls);
   return true;
}

static bool menu_media_controls_step(void *user, int direction)
{
   menu_media_controls_t *media = (menu_media_controls_t*)user;
   return menu_media_queue_step(media->queue, menu_state_get_ptr(), direction);
}

static bool menu_media_controls_open_settings(void *user, bool shaders)
{
   menu_media_controls_t *media = (menu_media_controls_t*)user;
   struct menu_state *menu_st = menu_state_get_ptr();
   void (*hide)(void *) = media->settings_hide;
   void *hide_user = media->settings_user;
   menu_rows_t *stack = menu_st->entries.list
      ? MENU_LIST_GET(menu_st->entries.list, 0) : NULL;
   if (!stack || !stack->size || !media->settings_show)
      return false;
   media->settings_depth = stack->size;
   media->settings_selection = menu_st->selection_ptr;
   media->settings_parent = (uintptr_t)stack->list[stack->size - 1].path;
   media->settings_shaders = shaders;
   media->settings_open = true;
   if (generic_action_ok_displaylist_push(NULL, NULL,
            shaders ? msg_hash_to_str(MENU_ENUM_LABEL_SHADER_OPTIONS) : "", 0,
            menu_st->selection_ptr, 0, shaders ? ACTION_OK_DL_PUSH_DEFAULT
               : ACTION_OK_DL_MEDIA_PLAYER_SETTINGS_LIST) != 0)
   {
      media->settings_open = false;
      return false;
   }
#ifdef HAVE_AUDIOMIXER
   menu_media_queue_prepare(media->queue, NULL);
#endif
   media->statusbars_active = false;
   menu_media_display_publish(media, true);
   media_pick_close(media);
   gfx_media_controls_reset(&media->controls);
   media->controls.settings_preview = true;
   gfx_media_controls_publish(&media->controls, &media->mailbox);
   if (hide)
      hide(hide_user);
   return true;
}

static bool menu_media_controls_settings(void *user)
{
   return menu_media_controls_open_settings(user, false);
}

static bool menu_media_controls_shaders(void *user)
{
   return menu_media_controls_open_settings(user, true);
}

static bool menu_media_controls_image_state(void *user, int64_t now,
      gfx_media_playback_state_t *out)
{
   gfx_thumbnail_t *thumbnail = (gfx_thumbnail_t*)user;
   (void)now;
   memset(out, 0, sizeof(*out));
   out->dims   = thumbnail->dims;
   out->paused = true;
   return retro_atomic_load_acquire_int(&thumbnail->status)
      == GFX_THUMBNAIL_STATUS_AVAILABLE;
}

/* The picture a viewer shows as itself: artwork shown for an entry
 * keeps every key for its browser. */
static gfx_thumbnail_t *menu_media_controls_picture(
      const menu_media_controls_t *media,
      gfx_thumbnail_t *primary, gfx_thumbnail_t *secondary)
{
   const gfx_thumbnail_path_data_t *paths =
      menu_state_get_ptr()->thumbnail_path_data;
   const char *path = media->picture_path;
   gfx_thumbnail_t *picture;
   if (primary && primary->clipboard_image)
      return primary;
   if ((!path || !*path) && paths)
      path = paths->content_path;
   if (!path || !*path)
      return NULL;
   picture = gfx_thumbnail_has_file(primary, path) ? primary
      : gfx_thumbnail_has_file(secondary, path) ? secondary
      : NULL;
   if (     !picture
         || retro_atomic_load_acquire_int(&picture->status)
            != GFX_THUMBNAIL_STATUS_AVAILABLE)
      return NULL;
   return picture;
}

bool menu_media_controls_settings_active(const menu_media_controls_t *media)
{
   return media->settings_open || media->settings_returning;
}

void menu_media_controls_settings_iterate(menu_media_controls_t *media)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *stack;
   if (!media->settings_open) return;
   stack = menu_st->entries.list ? MENU_LIST_GET(menu_st->entries.list, 0) : NULL;
   if (!stack || stack->size < media->settings_depth)
      media->settings_open = false;
   else if (stack->size == media->settings_depth)
   {
      if (menu_dirwalk_pending() || MENU_ENTRIES_NEEDS_REFRESH(menu_st)) return;
      media->settings_open = false;
      if (stack->size && media->settings_show
            && (uintptr_t)stack->list[stack->size - 1].path == media->settings_parent
            && menu_st->selection_ptr == media->settings_selection)
      {
         media->settings_returning = true;
         media->settings_show(media->settings_user);
      }
   }
}

void menu_media_controls_resume(menu_media_controls_t *media,
      const gfx_media_target_t *target, int64_t now)
{
   gfx_media_playback_state_t state;
   if (!media->resume_path || !target || !target->user
         || !target->source_path || !*target->source_path)
      return;
   if (string_is_equal(media->resume_path, target->source_path))
   {
      if (!target->state || !target->pause || !target->seek
            || !target->state(target->user, now, &state)
            || !state.seekable || state.seeking
            || !target->pause(target->user, media->resume.paused, now))
         return;
      if (media->resume_audio_track && target->request_audio && target->audio_tracks)
      {
         unsigned i;
         int index = (int)(media->resume_audio_track - 1);
         for (i = 0; i < target->audio_track_count; i++)
            if (target->audio_tracks[i].supported
                  && target->audio_tracks[i].info.index == index) break;
         if (i < target->audio_track_count && !target->request_audio(target->user, index))
            return;
      }
      if (!target->seek(target->user, media->resume.position_us, now)) return;
   }
   free(media->resume_path);
   media->resume_path = NULL;
}

/* Independent of transport visibility: paused media and still pictures also
 * auto-hide their bars. Use the menu clock, never query a clock here. */
static bool menu_media_statusbars_update(menu_media_controls_t *media,
      const gfx_media_target_t *target, const menu_input_pointer_t *pointer,
      int64_t now, bool external_image)
{
   settings_t *settings = config_get_ptr();
   bool active = media->fullscreen || (target && target->user);
   bool valid = pointer && pointer->type != MENU_POINTER_DISABLED
      && !(pointer->flags & MENU_INP_PTR_FLG_RESET);
   bool hidden;
   bool hide_windowed = false;
   unsigned mode = settings->uints.media_player_statusbars;
#if defined(ANDROID) || TARGET_OS_IOS
   /* The phone viewer fills the app surface even when the desktop
    * video_fullscreen preference is unset. */
   (void)external_image;
#else
   hide_windowed = !external_image && settings->bools.media_player_statusbars_windowed_hide
         && !settings->bools.video_fullscreen;
#endif
   /* Opening the viewer and presenting its first page can be seconds
    * apart. Give the first ready target a full interval, but do not
    * wake the bars on subsequent page changes. */
   if (!media->statusbars_active)
      media->statusbars_waiting_for_content = true;
   if (media->statusbars_waiting_for_content && target && target->user)
   {
      media->statusbars_activity = now;
      media->statusbars_waiting_for_content = false;
   }
   if (!active || !media->statusbars_active || now < media->statusbars_activity
         || (valid && (!media->statusbars_pointer_valid
               || pointer->pos != media->statusbars_pointer
               || (pointer->flags & MENU_INP_PTR_FLG_PRESSED))))
      media->statusbars_activity = now;
   media->statusbars_active = active;
   media->statusbars_pointer_valid = valid;
   if (valid) media->statusbars_pointer = pointer->pos;
   hidden = active && !media->settings_open && (mode == 2
      || (mode != 1 && (now - media->statusbars_activity >= 3000000
            || hide_windowed)));
   media->statusbars_auto_hidden = hidden && mode == 0 && !hide_windowed;
   if (hidden == media->controls.statusbars_hidden) return false;
   media->controls.statusbars_hidden = hidden;
   return true;
}

#if defined(HAVE_OVERLAY) && defined(HAVE_GFX_WIDGETS)
static bool menu_media_editable(const menu_media_controls_t *media)
{
   return media->fullscreen && media->controls.target.user
         && !media->controls.target.image && !media->controls.settings_preview
         && !menu_media_controls_settings_active(media)
         && !config_get_ptr()->bools.kiosk_mode_enable
         && !menu_media_placement_active();
}

static bool menu_media_edit_hit(const gfx_media_rect_t *r, int x, int y)
{
   return x >= r->x && x < r->x + r->w && y >= r->y && y < r->y + r->h;
}

/* Publish exactly the target used by input. A top-docked transport
 * needs room for its timeline before the pencil. */
static void menu_media_edit_layout(menu_media_controls_t *media,
      int width, int height, const menu_input_pointer_t *pointer)
{
   gfx_media_controls_t *c = &media->controls;
   gfx_media_rect_t *r = &c->layout.edit;
   int size = MIN(width / 6, MAX(16, height / 12));
   r->w = r->h = 0;
   if (media->native_edit_button || !menu_media_editable(media)
         || c->statusbars_hidden || !c->visible || !c->layout.unit)
   {
      media->edit_pressed = false;
      return;
   }
   r->x = size / 4;
   r->y = MAX((int)media->edit_header_height, size + size / 4);
   if (c->layout.top)
      r->y = MAX(r->y, c->layout.panel.y + c->layout.panel.h);
   if (r->y + size > height)
   {
      media->edit_pressed = false;
      return;
   }
   r->w = r->h = size;
   if (!pointer || pointer->type == MENU_POINTER_DISABLED ||
         (pointer->flags & (MENU_INP_PTR_FLG_RESET | MENU_INP_PTR_FLG_DRAGGED)))
      media->edit_pressed = false;
}
#endif

/* Some drivers report down before their next frame poll. Capture the
 * same target in both paths and never start a seek under the pencil. */
void menu_media_controls_press(menu_media_controls_t *media, int x, int y, int64_t now)
{
   if (media->picker)
   {
      if (media->pick_pressed == -1)
         media->pick_pressed = media_pick_hit(media, x, y);
      return;
   }
#if defined(HAVE_OVERLAY) && defined(HAVE_GFX_WIDGETS)
   if (!media->controls.held && !media->edit_pressed)
      media->edit_pressed = menu_media_edit_hit(&media->controls.layout.edit, x, y);
   if (media->edit_pressed)
      return;
#endif
   gfx_media_controls_pointer(&media->controls, x, y, true, true, now);
}

static void menu_media_prepare_icons(menu_media_controls_t *media);

bool menu_media_controls_update(menu_media_controls_t *media,
      const gfx_media_target_t *target, unsigned width, unsigned height,
      const menu_input_pointer_t *pointer, int64_t now)
{
   settings_t *settings = config_get_ptr();
   gfx_media_target_t active;
   bool subtitle_changed = false;
   bool old_tip = media->controls.mouse_tip;
   bool old_dragging = media->controls.dragging;
   int old_x = media->controls.last_x, old_y = media->controls.last_y;
   struct menu_state *menu = menu_state_get_ptr();
   bool bars_hidden, bars_changed;
   menu_media_controls_resume(media, target, now);
   if (media->settings_open) return false;
   if (menu->external_image_row && (!media->fullscreen ||
            menu->external_image_row != menu->selection_ptr + 1))
   {
#ifdef HAVE_CLIPBOARD_IMAGE_WRITE
      menu_driver_release_viewer_image();
#endif
      menu->external_image_row = 0;
   }
   bars_changed = menu_media_statusbars_update(media, target, pointer, now,
         menu->external_image_row != 0);
#if defined(HAVE_OVERLAY) && defined(HAVE_GFX_WIDGETS)
   if (menu_media_placement_active())
      pointer = NULL;
#endif
   if (media->image_editing)
   {
      media->statusbars_activity = now;
      media->controls.statusbars_hidden = false;
      pointer = NULL;
   }
   bars_hidden = media->controls.statusbars_hidden;
   if (!bars_hidden)
   {
      width = width > media->statusbar_width ? width - media->statusbar_width : 0;
      height = height > media->statusbar_height ? height - media->statusbar_height : 0;
   }
   memset(&active, 0, sizeof(active));
   if (target)
   {
      enum image_type_enum type;
      active = *target;
      if (!settings->bools.menu_thumbnail_preview_audio) active.select_audio = NULL;
      type = target->source_path ? image_texture_get_type(target->source_path) : IMAGE_TYPE_NONE;
      active.subtitle_tracks = settings->bools.media_player_subtitles
         && (active.dvd_command || image_type_is_movie(type));
      active.docked = media->dock_media_controls;
      if (active.docked && !active.image && active.subtitle_tracks)
      {
         const gfx_media_subtitle_view_t *sub = gfx_media_subtitle_view(media->subtitle);
         /* Keep CC accessible without reserving a blank track label. */
         active.compact_captions = !sub || !sub->track_count;
      }
      active.settings_user = media;
      active.open_picker = media_pick_open;
      active.settings = active.user ? menu_media_controls_settings : NULL;
      active.shaders = active.user && disp_get_ptr()->dispctx
         && disp_get_ptr()->dispctx->media_shader_draw
         ? menu_media_controls_shaders : NULL;
      if (media->queue && active.user && !active.dvd_command && !active.document_page)
      {
         menu_media_queue_position(media->queue, &active.queue_position, &active.queue_count);
         active.navigation_user = media;
         active.step = menu_media_controls_step;
         active.directions = menu_media_queue_directions(media->queue);
      }
   }
   gfx_media_controls_configure(&media->controls,
         settings->uints.media_player_seek_seconds,
         settings->uints.media_player_controls_timeout);
   memcpy(active.placement, settings->uints.media_control_layout, sizeof(active.placement));
   memcpy(active.shortcut, settings->uints.media_control_shortcut, sizeof(active.shortcut));
   memcpy(active.appearance, settings->uints.media_control_appearance, sizeof(active.appearance));
   active.style = settings->uints.media_control_style;
   active.extra = settings->media_extra;
   active.extra_count = settings->media_extra_count;
   active.extra_buffer = &media->extra_buffer;
   active.controls_top = settings->bools.media_player_controls_top;
   media->controls.scale_percent = settings->uints.media_player_controls_scale;
   if (gfx_media_controls_update(&media->controls, &active, width, height, now))
   {
      bool valid = pointer && pointer->type != MENU_POINTER_DISABLED
         && !(pointer->flags & MENU_INP_PTR_FLG_RESET);
#if defined(HAVE_OVERLAY) && defined(HAVE_GFX_WIDGETS)
      if (!media->picker) menu_media_edit_layout(media, width, height, pointer);
#endif
      media->controls.layout.image_hidden_bars = 0;
      media->controls.layout.image_selected = 0;
      media->controls.layout.image_hidden_buttons = 0;
      if (active.image && media->image_layout)
         media->image_layout(&media->controls, width, height);
      if (pointer && (pointer->flags & MENU_INP_PTR_FLG_RESET))
         gfx_media_controls_cancel(&media->controls);
      if (valid && (pointer->flags & MENU_INP_PTR_FLG_PRESSED))
         menu_media_controls_press(media, VIDEO_POS_X(pointer->pos),
               VIDEO_POS_Y(pointer->pos), now);
      else if (!media->picker)
         gfx_media_controls_pointer(&media->controls,
               pointer ? VIDEO_POS_X(pointer->pos) : 0,
               pointer ? VIDEO_POS_Y(pointer->pos) : 0, false, valid, now);
      /* A drag cancels a button even if the pointer returns before
       * release. Keep the held gesture for timeline scrubs and pans. */
      if (valid && (pointer->flags & MENU_INP_PTR_FLG_DRAGGED))
      {
         if (media->picker) media->pick_pressed = -5;
         media->edit_pressed = false;
         media->controls.press_target = -1;
      }
   }
   {
      bool changed = false;
      bool seeking = media->controls.playback.seeking;
      const char *path = media->controls.target.source_path;
      enum image_type_enum type = path ? image_texture_get_type(path) : IMAGE_TYPE_NONE;
      bool enabled = settings->bools.media_player_subtitles
         && (image_type_is_movie(type) || !path);
      if (enabled && active.subtitle_tracks && !media->subtitle)
         media->subtitle = gfx_media_subtitle_new();
      if (media->subtitle)
         changed = gfx_media_subtitle_update(media->subtitle, media->controls.target.identity,
               path, media->controls.playback.position_us,
               (int64_t)settings->ints.media_player_subtitle_delay * 1000, enabled);
      if (media->controls.subtitle_requested)
      {
         media->controls.subtitle_requested = false;
         if (active.dvd_command)
            active.dvd_command(active.user, 1u << RETRO_DEVICE_ID_JOYPAD_R3);
         else if (enabled)
            gfx_media_subtitle_next(media->subtitle);
      }
      /* Cue text is cleared while seeking. Track selection persists. */
      media->controls.subtitle_active = enabled && active.subtitle_tracks &&
            gfx_media_subtitle_active(media->subtitle);
      subtitle_changed = changed || seeking != media->subtitle_seeking;
      if (subtitle_changed && (!seeking || !media->subtitle_seeking))
         gfx_media_subtitle_publish_current(&media->subtitle_mailbox,
               seeking ? NULL : media->subtitle);
      media->subtitle_seeking = seeking;
      /* A ready picture without shader support has no toolbar target. */
      if (media->controls.target.identity
            || (active.image && active.user && !active.shaders))
      {
         media->context_reset = false;
         media->settings_returning = false;
      }
   }
   media->controls.external_image = menu->external_image_row != 0;
   media->controls.statusbars_hidden = bars_hidden;
   /* A picture's toolbar goes with its status bars: hidden bars leave
    * the picture the whole viewport. */
   if (media->controls.target.image)
      media->controls.visible = !bars_hidden;
   /* Time the hover on the input thread so paused software viewers
    * also redraw when a stationary mouse reaches the deadline. */
   media->controls.mouse_tip = false;
   if (!media->dock_media_controls && media->controls.visible &&
         pointer && pointer->type == MENU_POINTER_MOUSE &&
         !(pointer->flags & (MENU_INP_PTR_FLG_PRESSED | MENU_INP_PTR_FLG_RESET)) &&
         media->controls.hover >= 0)
   {
      int hit = media->controls.hover;
      if (!media->tip_deadline || hit != media->tip_button)
      {
         media->tip_button = hit;
         media->tip_deadline = now + 400000;
      }
      media->controls.mouse_tip = (unsigned)hit == GFX_MEDIA_COUNT(media->controls.layout) ||
            now >= media->tip_deadline;
   }
   else
      media->tip_deadline = 0;
   if (media->controls.target.user)
      menu_media_prepare_icons(media);
   gfx_media_controls_publish(&media->controls, &media->mailbox);
   menu_media_display_publish(media, false);
   return media_pick_update(media, width, height, pointer, now) ||
         (media->controls.pan_capture && (old_x != media->controls.last_x || old_y != media->controls.last_y)) ||
         bars_changed || subtitle_changed || old_dragging != media->controls.dragging ||
         old_tip != media->controls.mouse_tip ||
         (media->controls.mouse_tip && (old_x != media->controls.last_x ||
               old_y != media->controls.last_y));
}

void menu_media_draw_thumbnail(const gfx_media_view_t *view, bool opaque,
      void *userdata, unsigned video_dims, gfx_thumbnail_t *thumbnail,
      float x, float y, unsigned dims, float alpha, gfx_thumbnail_shadow_t *shadow)
{
   gfx_thumbnail_draw_media(view, opaque, userdata, video_dims, thumbnail,
         x, y, dims, alpha, shadow);
}

void menu_media_controls_thumbnail(menu_media_controls_t *media,
      gfx_thumbnail_t *primary, gfx_thumbnail_t *secondary, bool shown,
      unsigned width, unsigned height, const menu_input_pointer_t *pointer,
      int64_t now)
{
   gfx_media_target_t target;
   gfx_media_playback_state_t state;
   bool once, completed;
   if (media->resume_path)
   {
      gfx_media_controls_thumbnail_target(primary, &target);
      if (!target.source_path
            || !string_is_equal(media->resume_path, target.source_path))
         gfx_media_controls_thumbnail_target(secondary, &target);
      menu_media_controls_resume(media, &target, now);
   }
   if (media->settings_open) return;
   if (!shown && media->fullscreen)
   {
      gfx_thumbnail_leave_spread(primary);
      gfx_thumbnail_leave_spread(secondary);
   }
   /* Keep the image toolbar open while the mouse rests on a button.
    * The panel gaps and the picture itself still time out normally. */
   if (shown && media->controls.target.image && media->controls.mouse_tip
         && (unsigned)media->controls.hover < media->controls.layout.button_count
         && pointer && pointer->type == MENU_POINTER_MOUSE)
      media->statusbars_activity = now;
   media->fullscreen = shown;
   if (shown && media->artwork)
   {
      /* Artwork belongs to the playlist. Never treat its game path as
       * an image source or offer document navigation for the cover. */
      memset(&target, 0, sizeof(target));
      target.user       = media->artwork;
      target.identity   = media->artwork;
      target.state      = menu_media_controls_image_state;
      target.image      = true;
      target.image_dims = media->artwork->dims;
      menu_media_controls_update(media, &target, width, height, pointer, now);
      return;
   }
   once = menu_media_controls_continuous(media, shown);
#ifdef HAVE_AUDIOMIXER
   menu_media_queue_prepare(media->queue, (struct gfx_music_player*)(
         primary && primary->music_player ? primary->music_player :
         secondary ? secondary->music_player : NULL));
#endif
   completed = gfx_thumbnail_take_completed(primary);
   completed = gfx_thumbnail_take_completed(secondary) || completed;
   memset(&target, 0, sizeof(target));
   if (once && completed)
      menu_media_controls_complete(media);
   if (shown)
   {
      if (gfx_thumbnail_get_playback_state(primary, now, &state))
      {
         gfx_thumbnail_set_repeat(primary, !once);
         gfx_media_controls_thumbnail_target(primary, &target);
      }
      else if (gfx_thumbnail_get_playback_state(secondary, now, &state))
      {
         gfx_thumbnail_set_repeat(secondary, !once);
         gfx_media_controls_thumbnail_target(secondary, &target);
      }
   }
   else
   {
#ifdef HAVE_MENU_DVD
      if (primary && primary->dvd_player) gfx_thumbnail_reset(primary);
      if (secondary && secondary->dvd_player) gfx_thumbnail_reset(secondary);
#endif
      gfx_thumbnail_set_repeat(primary, true);
      gfx_thumbnail_set_repeat(secondary, true);
   }
   if (shown && !target.user)
   {
      gfx_thumbnail_t *picture = menu_media_controls_picture(media,
            primary, secondary);
      if (picture)
      {
         target.user     = picture;
         target.identity = picture->clipboard_image ? (const void*)picture
               : (const void*)(uintptr_t)picture->file_hash;
         target.state    = menu_media_controls_image_state;
         target.image    = true;
         target.image_dims = picture->dims;
         if (!picture->clipboard_image)
         {
            target.spread = gfx_thumbnail_toggle_spread;
            target.spread_active = picture->spread;
            target.scroll_spread = gfx_thumbnail_scroll_spread;
            target.source_path = media->picture_path && *media->picture_path ? media->picture_path :
                  menu_state_get_ptr()->thumbnail_path_data->content_path;
         }
         if (picture->document)
         {
            target.identity = picture->document;
            if (rpdf_chapters(picture->document)) target.chapter = gfx_thumbnail_document_chapter;
            target.document_page = gfx_thumbnail_document_step;
            target.document_boundary = gfx_thumbnail_document_boundary;
            target.directions = gfx_media_page_directions(picture->document_page,
                  rpdf_pages(picture->document), picture->spread);
         }
      }
   }
   menu_media_controls_update(media, &target, width, height, pointer, now);
}

bool menu_media_controls_action(
      menu_media_controls_t *media, enum menu_action action, int64_t now)
{
   enum gfx_media_action command;
   struct menu_state *menu_st = menu_state_get_ptr();
   bool file_navigation = !media->controls.target.dvd_command
      && media->fullscreen && menu_st->scroll.steps
      && (action == MENU_ACTION_UP || action == MENU_ACTION_DOWN);
   bool image_navigation = (!media->controls.target.user
         || media->controls.target.image)
      && (action == MENU_ACTION_UP || action == MENU_ACTION_DOWN
         || action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT);
   if (media->picker)
   {
      media_pick_action(media, action, now);
      return true;
   }
   /* Home belongs to the spread reader. Browser row zero may be "..".
    * Documents already have their own page boundary handler. */
   if (action == MENU_ACTION_SCROLL_HOME && media->fullscreen
         && !media->settings_open && media->controls.target.spread_active
         && media->controls.target.scroll_spread && !media->controls.target.document_boundary
         && !menu_input_dialog_get_display_kb())
   {
      media->controls.target.scroll_spread(media->controls.target.user, GFX_SPREAD_HOME);
      return true;
   }
   if (media->fullscreen && !media->settings_open && !media->controls.row_focus &&
       media->controls.target.spread_active && media->controls.target.scroll_spread &&
       !menu_input_dialog_get_display_kb() && (action==MENU_ACTION_UP || action==MENU_ACTION_DOWN ||
       action==MENU_ACTION_SCROLL_UP || action==MENU_ACTION_SCROLL_DOWN))
   {
      float step=(action==MENU_ACTION_UP || action==MENU_ACTION_SCROLL_UP) ? -0.12f : 0.12f;
      media->controls.target.scroll_spread(media->controls.target.user,step);
      return true;
   }
   if (media->fullscreen && !file_navigation
         && !media->settings_open && media->controls.target.image
         && !menu_input_dialog_get_display_kb())
   {
      gfx_media_controls_t *c = &media->controls;
      /* RetroPad X uses the same dual view toggle as the toolbar. */
      if (action == MENU_ACTION_SEARCH && c->target.spread)
      {
         if (c->target.spread(c->target.user, c->target.source_path))
            c->row_focus = false;
         return true;
      }
      /* Consume Home/End even at the boundary, before the file list
       * can move its selection and discard the open document. */
      if (c->target.document_boundary &&
            (action == MENU_ACTION_SCROLL_HOME || action == MENU_ACTION_SCROLL_END))
      {
         c->target.document_boundary(c->target.user, action == MENU_ACTION_SCROLL_END);
         return true;
      }
      if (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
      {
         /* A file spread owns horizontal navigation even at its ends.
          * Falling through would load a single image from the browser. */
         if (!c->row_focus && c->target.spread_active
               && c->target.scroll_spread && !c->target.document_page)
         {
            c->target.scroll_spread(c->target.user,
                  action == MENU_ACTION_RIGHT ? 1.0f : -1.0f);
            return true;
         }
         if (!c->row_focus)
            return c->target.document_page &&
                  c->target.document_page(c->target.user, action == MENU_ACTION_RIGHT);
         return gfx_media_controls_action(c, action == MENU_ACTION_RIGHT
               ? GFX_MEDIA_NEXT : GFX_MEDIA_PREVIOUS, now);
      }
      if ((action == MENU_ACTION_DOWN && c->target.document_page) ||
          action == MENU_ACTION_START || (c->row_focus && action == MENU_ACTION_UP))
      {
         media->statusbars_activity = now;
         return gfx_media_controls_action(c, action == MENU_ACTION_UP || c->row_focus
               ? GFX_MEDIA_UNFOCUS : GFX_MEDIA_FOCUS, now);
      }
   }
   if (media->controls.target.dvd_command)
   {
      gfx_media_controls_t *c = &media->controls;
      unsigned id = 16;
      if (menu_input_dialog_get_display_kb()) return false;
      if (action == MENU_ACTION_START)
      {
         c->row_focus = !c->row_focus;
         c->visible = true;
         c->last_activity = now;
         gfx_media_controls_publish(c, &media->mailbox);
         return true;
      }
      if (!c->row_focus)
      {
         switch (action)
         {
            case MENU_ACTION_UP: id = RETRO_DEVICE_ID_JOYPAD_UP; break;
            case MENU_ACTION_DOWN: id = RETRO_DEVICE_ID_JOYPAD_DOWN; break;
            case MENU_ACTION_LEFT: id = RETRO_DEVICE_ID_JOYPAD_LEFT; break;
            case MENU_ACTION_RIGHT: id = RETRO_DEVICE_ID_JOYPAD_RIGHT; break;
            case MENU_ACTION_OK: id = RETRO_DEVICE_ID_JOYPAD_B; break;
            case MENU_ACTION_SELECT: id = RETRO_DEVICE_ID_JOYPAD_Y; break;
            case MENU_ACTION_SCROLL_UP: id = RETRO_DEVICE_ID_JOYPAD_L; break;
            case MENU_ACTION_SCROLL_DOWN: id = RETRO_DEVICE_ID_JOYPAD_R; break;
            case MENU_ACTION_INFO: id = RETRO_DEVICE_ID_JOYPAD_L3; break;
            default: break;
         }
         if (id < 16)
         {
            c->target.dvd_command(c->target.user, 1u << id);
            return true;
         }
      }
   }
   /* Browsing pictures keeps an already unobstructed view unobstructed.
    * A still image need not have a transport/shader toolbar target. */
   if (action != MENU_ACTION_NOOP
         && !((image_navigation || file_navigation) && media->controls.statusbars_hidden))
      media->statusbars_activity = now;
   if (menu_input_dialog_get_display_kb())
      return false;
#if defined(HAVE_OVERLAY) && defined(HAVE_GFX_WIDGETS)
   if (action == MENU_ACTION_INFO && menu_media_editable(media))
   {
      gfx_media_controls_cancel(&media->controls);
      return menu_media_placement_start(true) == 0;
   }
#endif
   /* The browser may change selection before the next viewer update.
    * Do not dispatch a held control against the outgoing file. */
   if ((file_navigation || image_navigation) && media->controls.held)
      gfx_media_controls_cancel_pointer(&media->controls);
   if (file_navigation)
   {
      /* Held directions and wheel notches browse the list, including pictures
       * beside movies. Keep each repeat to one item rather than skipping
       * files with the list's accelerated scrolling. */
      menu_st->scroll.steps = 1;
      media->controls.row_focus = false;
      return false;
   }
   if (!media->controls.target.user)
      return false;
   /* Still images keep the viewer's directional file navigation. */
   if (image_navigation)
      return false;
   /* Leave unhandled picture actions to the viewer. */
   if (media->controls.target.image)
   {
      if (action == MENU_ACTION_CANCEL || action == MENU_ACTION_SELECT)
      {
         menu_media_display_publish(media, true);
         gfx_media_controls_cancel(&media->controls);
      }
      else if (action == MENU_ACTION_OK
            && gfx_media_controls_action(&media->controls,
               GFX_MEDIA_ACTIVATE, now))
      {
         gfx_media_controls_publish(&media->controls, &media->mailbox);
         return true;
      }
      return false;
   }
   switch (action)
   {
      case MENU_ACTION_OK: command = GFX_MEDIA_ACTIVATE; break;
      case MENU_ACTION_LEFT: command = GFX_MEDIA_PREVIOUS; break;
      case MENU_ACTION_RIGHT: command = GFX_MEDIA_NEXT; break;
      case MENU_ACTION_DOWN: command = GFX_MEDIA_FOCUS; break;
      case MENU_ACTION_UP: command = GFX_MEDIA_UNFOCUS; break;
      case MENU_ACTION_START: command = GFX_MEDIA_STOP; break;
      case MENU_ACTION_SCROLL_UP: command = GFX_MEDIA_SEEK_BACK; break;
      case MENU_ACTION_SCROLL_DOWN: command = GFX_MEDIA_SEEK_FORWARD; break;
      case MENU_ACTION_CANCEL:
      case MENU_ACTION_SELECT:
         menu_media_display_publish(media, true);
         gfx_media_controls_cancel(&media->controls);
         return false;
      default: return true;
   }
   gfx_media_controls_action(&media->controls, command, now);
   gfx_media_controls_publish(&media->controls, &media->mailbox);
   return true;
}

/* Only unwind a picker opened from the viewer's Shaders button.
 * Ordinary preset loads must never toggle a viewer into settings. */
bool menu_media_controls_preset_applied(menu_media_controls_t *media)
{
   return media->settings_open && media->settings_shaders
      && menu_media_controls_toggle_shaders(media);
}

bool menu_media_controls_toggle_shaders(menu_media_controls_t *media)
{
   const gfx_media_target_t *target = &media->controls.target;
   if (media->settings_open)
   {
      struct menu_state *menu_st = menu_state_get_ptr();
      menu_rows_t *stack         = menu_st->entries.list
         ? MENU_LIST_GET(menu_st->entries.list, 0) : NULL;
      if (!stack || stack->size <= media->settings_depth)
         return false;
      /* settings_iterate() shows the picture once the list is back */
      while (stack->size > media->settings_depth)
      {
         size_t selection = menu_st->selection_ptr;
         size_t size      = stack->size;
         menu_entries_pop_stack(&selection, 0,
               size == media->settings_depth + 1);
         menu_st->selection_ptr = selection;
         if (stack->size >= size)
            break;
      }
      return true;
   }
   return target->user && target->shaders
      && target->shaders(target->settings_user);
}

bool menu_media_controls_release(menu_media_controls_t *media,
      unsigned x, unsigned y, int64_t now)
{
   const gfx_media_rect_t *panel = &media->controls.layout.panel;
   if (media->picker)
   {
      media_pick_release(media, x, y, now);
      return true;
   }
   if (!media->controls.target.user) return false;
#if defined(HAVE_OVERLAY) && defined(HAVE_GFX_WIDGETS)
   if (media->edit_pressed)
   {
      media->edit_pressed = false;
      gfx_media_controls_cancel(&media->controls);
      if (menu_media_editable(media) && menu_media_edit_hit(&media->controls.layout.edit, x, y))
         menu_media_placement_start(true);
      return true;
   }
#endif
   /* Off a picture's toolbar the click is the viewer's. */
   if (media->controls.pan_capture || media->controls.pan_moved)
   {
      bool dragged = media->controls.pan_moved ||
            (media->controls.held && ((int)x != media->controls.last_x || (int)y != media->controls.last_y));
      gfx_media_controls_release(&media->controls, (int)x, (int)y, now);
      gfx_media_controls_publish(&media->controls, &media->mailbox);
      return dragged;
   }
   /* Hidden image controls have no hit area. Keep pan release above
    * this check so a drag still consumes its own release. */
   if (media->controls.target.image && media->controls.statusbars_hidden)
   {
      gfx_media_controls_cancel_pointer(&media->controls);
      return false;
   }
   if (     media->controls.target.image
         && (   (int)x <  panel->x || (int)x >= panel->x + panel->w
             || (int)y <  panel->y || (int)y >= panel->y + panel->h))
      return false;
   gfx_media_controls_release(&media->controls, (int)x, (int)y, now);
   gfx_media_controls_publish(&media->controls, &media->mailbox);
   return true;
}

void menu_media_controls_context_reset(menu_media_controls_t *media, bool preserve)
{
   gfx_media_target_t *target = &media->controls.target;
   if (!preserve)
   {
      free(media->resume_path);
      media->resume_path = NULL;
   }
   else if (!media->resume_path && target->user && target->state
         && target->source_path && *target->source_path
         && target->state(target->user, menu_state_get_ptr()->current_time_us,
               &media->resume) && media->resume.seekable)
   {
      if (media->resume.seeking)
         media->resume.position_us = media->resume.seek_target_us;
      media->resume_audio_track = target->audio_track_index >= 0
         ? (unsigned)target->audio_track_index + 1 : 0;
      media->resume_path = strdup(target->source_path);
   }
   gfx_media_subtitle_suspend(media->subtitle);
   media->context_reset = true;
   media->subtitle_seeking = false;
   gfx_media_subtitle_publish(&media->subtitle_mailbox, NULL);
   media_pick_close(media);
   gfx_media_controls_reset(&media->controls);
   media->controls.settings_preview = media->settings_open;
   gfx_media_controls_publish(&media->controls, &media->mailbox);
}

void menu_media_controls_subtitle_caption(const gfx_media_subtitle_view_t *view,
      char *text, size_t size)
{
   const char *track;
   if (!size)
      return;
   text[0] = '\0';
   if (!view->track_count && !view->discovering)
      return;
   track = view->off ? msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DISABLED)
      : view->discovering ? msg_hash_to_str(MSG_LOADING)
      : view->track;
   snprintf(text, size, "CC: %s", track);
}

void menu_media_controls_free_extras(menu_media_controls_t *media)
{
   unsigned i;
   free(media->extra_buffer.data);
   memset(&media->extra_buffer, 0, sizeof(media->extra_buffer));
   for (i = 0; i < 3; i++)
      free(media->mailbox.extra[i].data);
   memset(media->mailbox.extra, 0, sizeof(media->mailbox.extra));
}

void menu_media_controls_cancel(menu_media_controls_t *media)
{
   media->artwork = NULL;
   free(media->resume_path);
   media->resume_path = NULL;
   menu_media_display_publish(media, true);
   menu_media_queue_free(media->queue);
   media->queue = NULL;
   gfx_media_subtitle_free(media->subtitle);
   media->subtitle = NULL;
   media->context_reset = false;
   media->settings_open = media->settings_returning = false;
   media->viewer_origin_known = media->viewer_opened_on_movie = false;
   media->edit_pressed = false;
   media->fullscreen = media->statusbars_active = false;
   media->statusbars_pointer_valid = false;
   media->subtitle_seeking = false;
   gfx_media_subtitle_publish(&media->subtitle_mailbox, NULL);
   media_pick_close(media);
   gfx_media_controls_reset(&media->controls);
   gfx_media_controls_publish(NULL, &media->mailbox);
}

uint32_t menu_media_fill(unsigned style, bool panel)
{
   static const uint32_t colors[] = { 0x354f61, 0x2257a0, 0x00766d,
      0x64449e, 0xa62c42, 0xa84b12, 0x485166, 0x000000 };
   unsigned opacity = (style >> (panel ? 12 : 4)) & 15;
   unsigned alpha = (10 - MIN(10u, opacity))*255/10;
   return (alpha << 24) | (panel ? 0x060f14 : colors[style & 7]);
}

int menu_media_radius(unsigned style, const gfx_media_rect_t *r)
{
   int amount = (style >> 8) & 15;
   return MIN(r->w, r->h) * MIN(10, amount) / 20;
}

int menu_media_inset(int radius, int y)
{
   double d = radius - y - 0.5;
   return radius - (int)(sqrt(radius*(double)radius - d*d) + 0.5);
}

int menu_media_track_rect(gfx_media_rect_t *bar, unsigned style)
{
   unsigned shape = MEDIA_ICON_STYLE(style);
   if (shape == MEDIA_TRACK_THIN && bar->h > 0)
   {
      int height = MAX(1, bar->h / 4);
      bar->y += (bar->h - height) / 2;
      bar->h = height;
   }
   return shape == MEDIA_TRACK_ROUNDED ? MIN(bar->w, bar->h) / 2 : 0;
}

int menu_media_thumb_rect(gfx_media_rect_t *thumb, const gfx_media_rect_t *track,
      int progress, unsigned style)
{
   unsigned shape = MEDIA_SHAPE(style);
   int size;
   if (!shape)
      return 0;
   size = MIN(track->w, thumb->h);
   thumb->x = track->x + MAX(0, MIN(progress - size / 2, track->w - size));
   thumb->y = track->y - (size - track->h) / 2;
   thumb->w = thumb->h = size;
   return shape == MEDIA_SHAPE_CIRCLE ? size / 2 :
         shape == MEDIA_SHAPE_ROUNDED ? size / 4 : 0;
}

static void menu_media_quad(gfx_display_t *display, void *userdata,
      unsigned dims, const gfx_media_rect_t *rect, float r, float g,
      float b, float a)
{
   float color[16];
   unsigned i;
   if (rect->w <= 0 || rect->h <= 0) return;
   for (i = 0; i < 4; i++)
   {
      color[4*i] = r; color[4*i+1] = g;
      color[4*i+2] = b; color[4*i+3] = a;
   }
   gfx_display_draw_quad(display, userdata, dims, rect->x, rect->y,
         VIDEO_SCALE_PACK(rect->w, rect->h), dims, color, NULL);
}

static void menu_media_button_fill(gfx_display_t *display, void *userdata,
      unsigned dims, gfx_media_rect_t fill, int radius,
      float red, float green, float blue, float alpha)
{
   int y;
   gfx_media_rect_t line = fill;
   line.h = 1;
   for (y = 0; y < radius; y++)
   {
      int dx = menu_media_inset(radius, y);
      line.x = fill.x + dx;
      line.w = fill.w - dx*2;
      line.y = fill.y + y;
      menu_media_quad(display, userdata, dims, &line, red, green, blue, alpha);
      line.y = fill.y + fill.h - y - 1;
      menu_media_quad(display, userdata, dims, &line, red, green, blue, alpha);
   }
   fill.y += radius;
   fill.h -= radius*2;
   menu_media_quad(display, userdata, dims, &fill, red, green, blue, alpha);
}

/* Keep the handle inside the painted track even at either endpoint.
 * The existing seek hit box and pointer-to-time mapping stay unchanged. */
bool menu_media_timeline_thumb(const gfx_media_view_t *view, int progress,
      gfx_media_rect_t *thumb)
{
   const gfx_media_rect_t *track = &view->layout.timeline;
   int gap, overhang;
   if (view->image || !view->playback.seekable || view->playback.duration_us <= 0 ||
         track->w <= 0 || track->h <= 0)
      return false;
   gap = track->y - view->layout.panel.y - view->layout.unit;
   overhang = MIN(MAX(0,gap-1),view->dragging ? track->h/2 : track->h/4);
   thumb->w = MIN(track->w,view->dragging ? track->h : MAX(2,track->h/2));
   thumb->h = track->h + 2*overhang;
   thumb->x = track->x + MAX(0,MIN(progress-thumb->w/2,track->w-thumb->w));
   thumb->y = track->y - overhang;
   return true;
}

static int64_t menu_media_time_tick(int64_t us, int64_t duration_us)
{
   if (us <= 0)
      return 0;
   if (duration_us > 0 && duration_us < 1000000)
   {
      if (us > duration_us)
         us = duration_us;
      return us < 1000 ? 1 : us / 1000;
   }
   return us / 1000000;
}

void menu_media_controls_time(char *out, size_t size, int64_t us,
      int64_t duration_us)
{
   int64_t tick = menu_media_time_tick(us, duration_us);
   if (duration_us > 0 && duration_us < 1000000)
      snprintf(out, size, "0:00:00.%03u", (unsigned)tick);
   else
      snprintf(out, size, "%u:%02u:%02u", (unsigned)(tick / 3600),
            (unsigned)((tick / 60) % 60), (unsigned)(tick % 60));
}

struct menu_ass_context
{
   gfx_display_t *display;
   void *userdata;
   const font_data_t *font;
   unsigned dims;
};

static void menu_ass_rect(void *user, int x, int y, int w, int h, uint32_t color)
{
   struct menu_ass_context *ctx = (struct menu_ass_context*)user;
   gfx_media_rect_t rect;
   rect.x = x; rect.y = y; rect.w = w; rect.h = h;
   menu_media_quad(ctx->display, ctx->userdata, ctx->dims, &rect,
         ((color >> 16) & 255)/255.0f, ((color >> 8) & 255)/255.0f,
         (color & 255)/255.0f, (color >> 24)/255.0f);
}

static int menu_ass_glyph(void *user, const char *text, int x, int y, int px,
      uint32_t color, unsigned flags, int paint)
{
   struct menu_ass_context *ctx = (struct menu_ass_context*)user;
   float scale = px / ctx->font->size;
   if (!paint)
      return font_driver_get_message_width((void*)ctx->font, text, strlen(text), scale);
   color = (color << 8) | (color >> 24);
   gfx_display_draw_text(ctx->font, text, (float)x, y + px * 0.85f,
         ctx->dims, color, TEXT_ALIGN_LEFT, scale, true, 0.0f, false);
   if (flags & 1)
      gfx_display_draw_text(ctx->font, text, x + 1.0f, y + px * 0.85f,
            ctx->dims, color, TEXT_ALIGN_LEFT, scale, false, 0.0f, false);
   return 0;
}

int menu_media_ass_draw(menu_media_controls_t *media, rsubtitle_ass_target_t *target)
{
   int64_t time_us;
   rsubtitle_srt_t *track = gfx_media_subtitle_acquire(&media->subtitle_mailbox, &time_us);
   int drawn;
   if (!track) return 0;
   if (menu_media_view(media)->visible && menu_media_view(media)->layout.panel.h > 0)
   {
      const gfx_media_layout_t *layout = &menu_media_view(media)->layout;
      int pad = layout->unit / 4;
      int top = layout->top ? layout->panel.y + layout->panel.h + pad : 0;
      int bottom = layout->top ? 0 : target->height - layout->panel.y + pad;
      drawn = rsubtitle_ass_render_inset(track, time_us, target, top, bottom);
   }
   else
      drawn = rsubtitle_ass_render(track, time_us, target);
   rsubtitle_srt_free(track);
   return drawn;
}

static void menu_media_subtitle_draw(menu_media_controls_t *media,
      gfx_display_t *display, void *userdata, unsigned dims,
      const font_data_t *font)
{
   char wrapped[GFX_MEDIA_SUBTITLE_TEXT_SIZE];
   char *lines[8];
   char *line;
   unsigned count = 0, i;
   int width = media->content_width ? media->content_width : VIDEO_SCALE_W(dims);
   int height = VIDEO_SCALE_H(dims);
   int line_height, glyph_width, max_width, bottom;
   unsigned alignment;
   uint32_t color;
   float scale;
   const gfx_media_subtitle_view_t *subtitle;
   gfx_media_receive_slot(&media->subtitle_mailbox.slots);
   subtitle = gfx_media_subtitle_current(&media->subtitle_mailbox);
   if (!font || font->size <= 0.0f || width < 96 || height < 96) return;
   {
      struct menu_ass_context ctx;
      rsubtitle_ass_target_t target;
      ctx.display = display; ctx.userdata = userdata; ctx.font = font; ctx.dims = dims;
      target.user = &ctx; target.width = width; target.height = height;
      target.glyph = menu_ass_glyph; target.rect = menu_ass_rect;
      if (menu_media_ass_draw(media, &target)) return;
   }
   if (!subtitle->text[0]) return;
   alignment = subtitle->alignment;
   color = subtitle->argb;
   color = color ? (color << 8) | (color >> 24) : 0xffffffffU;
   line_height = height / 28;
   if (line_height < 12)
      line_height = 12;
   scale = line_height * 0.8f / font->size;
   glyph_width = font_driver_get_message_width((void*)font, "M", 1, scale);
   if (glyph_width <= 0)
      return;
   max_width = width * 4 / 5;
   wrapped[0] = '\0';
   word_wrap_wideglyph(wrapped, sizeof(wrapped), subtitle->text,
         strlen(subtitle->text), max_width / glyph_width, 200, 8);
   line = wrapped;
   while (*line && count < ARRAY_SIZE(lines))
   {
      char *next = strchr(line, '\n');
      lines[count++] = line;
      if (!next)
         break;
      *next = '\0';
      line = next + 1;
   }
   bottom = menu_media_view(media)->visible && !menu_media_view(media)->layout.top ? menu_media_view(media)->layout.panel.y - line_height / 2
      : height - line_height;
   if (alignment >= 7)
      bottom = ((int)count + 1) * line_height;
   else if (alignment >= 4)
      bottom = (height + (int)count * line_height) / 2;
   if (menu_media_view(media)->visible && menu_media_view(media)->layout.top)
      bottom = MAX(bottom, menu_media_view(media)->layout.panel.y + menu_media_view(media)->layout.panel.h
            + ((int)count + 1) * line_height);
   for (i = 0; i < count; i++)
   {
      gfx_media_rect_t background;
      int text_width = font_driver_get_message_width((void*)font, lines[i],
            strlen(lines[i]), scale);
      int y = bottom - ((int)count - (int)i) * line_height;
      float line_scale = scale;
      float center = width * 0.5f;
      if (y < line_height || y > height - line_height)
         continue;
      if (text_width > max_width)
      {
         line_scale *= (float)max_width / text_width;
         text_width = max_width;
      }
      if (alignment % 3 == 1)
         center = (width - max_width + text_width) * 0.5f;
      else if (alignment && !(alignment % 3))
         center = (width + max_width - text_width) * 0.5f;
      background.x = (int)(center - text_width * 0.5f) - line_height / 4;
      background.y = y;
      background.w = text_width + line_height / 2;
      background.h = line_height;
      menu_media_quad(display, userdata, dims, &background,
            0.0f, 0.0f, 0.0f, 0.75f);
      gfx_display_draw_text(font, lines[i], center,
            y + line_height * 0.8f, dims, color,
            TEXT_ALIGN_CENTER, line_scale, false, 0.0f, false);
   }
}

void menu_media_controls_frame(menu_media_controls_t *media, bool retained_picture)
{
   /* Keep the toolbar and zoom with the outgoing texture. The mailbox
    * replaces pending snapshots, so the first replacement frame gets
    * the latest layout without retaining any input callbacks. */
   if (retained_picture && menu_media_view(media)->image)
      return;
   gfx_media_receive_slot(&media->mailbox.slots);
}

/* Keep localized labels inside the same bounds as their hit targets. */
static float menu_media_fit_text(const font_data_t *font, const char *text,
      float scale, int width)
{
   int measured;
   if (width <= 0)
      return 0.0f;
   measured = font_driver_get_message_width((void*)font, text, strlen(text), scale);
   return measured > width ? scale * (float)width / measured : scale;
}

enum menu_media_icon menu_media_icon_for(const gfx_media_view_t *view, unsigned index)
{
   unsigned end = view->layout.button_count;
   if (index < GFX_MEDIA_COUNT(view->layout))
      index = GFX_MEDIA_BINDING(view->layout, index);
   if (view->spread && index + 1 + view->shaders == end) return MEDIA_ICON_SPREAD;
   if (view->pages && (index == 2 || index == 3)) return index == 2 ? MEDIA_ICON_BACK : MEDIA_ICON_FORWARD;
   if (view->chapters && (index == 4 || index == 5)) return index == 4 ? MEDIA_ICON_PREVIOUS : MEDIA_ICON_NEXT;
   if (view->image && index < 2) return MEDIA_ICON_COUNT; /* Draw the zoom label. */
   if (view->shaders && index == --end)
      return MEDIA_ICON_SHADER;
   if (view->subtitle_tracks && index == --end)
      return MEDIA_ICON_CC;
   if (view->audio_tracks && index == --end)
      return MEDIA_ICON_AUDIO;
   switch (index)
   {
      case 0: return view->playback.paused ? MEDIA_ICON_PLAY : MEDIA_ICON_PAUSE;
      case 1: return MEDIA_ICON_BACK;
      case 2: return MEDIA_ICON_FORWARD;
      case 3: return view->dvd ? MEDIA_ICON_COUNT : MEDIA_ICON_STOP;
      case 4: return MEDIA_ICON_PREVIOUS;
      case 5: return MEDIA_ICON_NEXT;
      default: return MEDIA_ICON_SETTINGS;
   }
}

/* Signed distance to a rounded box with half extents w,h. */
static double menu_media_box(double x, double y, double w, double h, double r)
{
   double dx = fabs(x) - w + r;
   double dy = fabs(y) - h + r;
   if (dx <= 0.0 || dy <= 0.0)
      return MAX(dx, dy) - r;
   return sqrt(dx * dx + dy * dy) - r;
}

/* Round the three corners by measuring distance to an inset triangle.
 * y is folded onto the upper half. Outside the sloping segment the
 * nearest point is either the tip or the end of the vertical base. */
double menu_media_wedge(double x, double y, double width, double radius, double slope)
{
   double normal = sqrt(1 + slope * slope);
   double tip = width - radius * normal;
   double height = (tip - radius) / slope;
   double t = (slope * (tip - x) + y) / (1 + slope * slope);
   double dx, dy;
   if (x <= radius && y <= height)
      return -x;
   if (t <= 0)
   {
      dx = x - tip;
      dy = y;
   }
   else if (t >= height)
   {
      dx = x - radius;
      dy = y - height;
   }
   else
      return MAX(-x, (x - width + y * slope) / normal);
   return sqrt(dx * dx + dy * dy) - radius;
}

/* Centred coordinates on a 96px grid. The transport pairs share
 * geometry so their weights and antialiasing mirror exactly. */
static double menu_media_glyph_distance(unsigned icon, double x, double y)
{
   double a, b;
   double u = fabs(x);
   double v = fabs(y);
   switch (icon)
   {
      case MEDIA_ICON_PLAY:
         return menu_media_wedge(x + 21, v, 46, 3, 1.25);
      case MEDIA_ICON_PAUSE:
         return menu_media_box(u - 17, y, 7, 35, 3);
      case MEDIA_ICON_STOP:
         return menu_media_box(x, y, 30, 30, 5);
      case MEDIA_ICON_BACK:
      case MEDIA_ICON_FORWARD:
         if (icon == MEDIA_ICON_BACK)
            x = -x;
         /* The two wedges leave a gap around x = 0 wider than
          * the antialias fringe. Only one can contribute coverage. */
         return menu_media_wedge(x < 0 ? x + 40 : x - 2, v, 39, 2.5, 1.25);
      case MEDIA_ICON_PREVIOUS:
      case MEDIA_ICON_NEXT:
         if (icon == MEDIA_ICON_PREVIOUS)
            x = -x;
         if (x < 17)
            return menu_media_wedge(x + 32, v, 46, 3, 1.25);
         return menu_media_box(x - 26, y, 6, 35, 3);
      case MEDIA_ICON_SETTINGS:
         if (v > 14)
         {
            x += y < 0 ? 14 : 6;
            y = v - 26;
         }
         else
            x -= 13;
         a = menu_media_box(u, y, 41, 3.5, 3.5);
         b = sqrt(x * x + y * y) - 9;
         return MIN(a, b);
      case MEDIA_ICON_AUDIO:
         a = menu_media_box(x + 30, y, 10, 14, 2);
         b = MAX(x + 5, (v - x - 40) * 0.707107);
         b = MAX(b, -x - 26);
         if (x < 0)
            return MIN(a, b);
         x += 8;
         a = sqrt(x * x + y * y);
         b = MIN(fabs(a - 26), fabs(a - 43)) - 3.5;
         return MAX(b, (v - x) * 0.707107);
      case MEDIA_ICON_CC:
         a = menu_media_box(x, y, 42, 32, 7);
         x += x < 0 ? 17 : -17;
         b = menu_media_box(x, y, 13, 17, 9);
         b = MAX(b, -menu_media_box(x - 5, y, 11, 10, 3));
         return MAX(a, -b);
      case MEDIA_ICON_SHADER:
         a = menu_media_box((x+y)*0.707107, (x-y)*0.707107, 30, 30, 3);
         b = sqrt(x * x + y * y);
         return MIN(MAX(a, 18 - b), b - 10);
      case MEDIA_ICON_SPREAD:
         a = menu_media_box(u - 22, y, 19, 32, 4);
         b = menu_media_box(u - 22, y, 12, 25, 1);
         return MAX(a, -b);
      default:
         return 1.0;
   }
}

/* Keep transport state and labels tied to the action. Only the mask
 * changes, including the cutout on solid discs and rounded tiles. */
double menu_media_icon_distance(unsigned icon, double x, double y)
{
   unsigned style = icon / MEDIA_ICON_BASE_COUNT;
   double glyph, edge;
   if (!style)
      return menu_media_glyph_distance(icon, x, y);
   glyph = menu_media_glyph_distance(icon % MEDIA_ICON_BASE_COUNT,
         x * 1.5, y * 1.5) / 1.5;
   edge = style == 3 ? menu_media_box(x, y, 42, 42, 12)
                     : sqrt(x*x + y*y) - 44;
   if (style == 1)
      return MIN(glyph, fabs(edge + 3) - 3);
   return MAX(edge, -glyph);
}

static bool menu_media_icon_mirrors_x(unsigned icon)
{
   icon %= MEDIA_ICON_BASE_COUNT;
   return icon == MEDIA_ICON_PAUSE || icon == MEDIA_ICON_STOP
         || icon == MEDIA_ICON_SHADER || icon == MEDIA_ICON_SPREAD;
}

#if defined(HAVE_RGUI) || (defined(HAVE_GFX_WIDGETS) && defined(HAVE_OVERLAY))
/* RGUI and the media editor share masks. Resolve coverage once per
 * button size into one bit per pixel, with bit zero on the left. */
void menu_media_icon_rows(enum menu_media_icon icon, unsigned size, uint32_t *rows)
{
   unsigned x, y;
   /* The slider positions differ above and below the centre. */
   bool mirror_y = icon % MEDIA_ICON_BASE_COUNT != MEDIA_ICON_SETTINGS;
   bool mirror_x = menu_media_icon_mirrors_x(icon);
   unsigned limit = mirror_y ? (size + 1) / 2 : size;
   unsigned cols = mirror_x ? (size + 1) / 2 : size;
   double step = 96.0 / size;
   for (y = 0; y < limit; y++)
   {
      uint32_t bits = 0;
      for (x = 0; x < cols; x++)
      {
         double u = (x + 0.5 - size * 0.5) * step;
         double v = (y + 0.5 - size * 0.5) * step;
         bool ink;
         /* Snap narrow horizontal and vertical strokes to whole pixels.
          * Even-sized buttons have no sample on the centre line. */
         if (icon == MEDIA_ICON_SETTINGS)
         {
            int pitch = (size + 2) / 4;
            int dy = (int)y - (int)(size / 2);
            int band = dy < -pitch/2 ? -1 : dy > pitch/2 ? 1 : 0;
            int dx = (int)x - (int)(size / 2) - (band < 0
                  ? -pitch/2 : band > 0 ? -pitch/3 : pitch/2);
            int r = (size + 1) / 8;
            dy -= band * pitch;
            ink = (fabs(u) < 41 && (dy == 0 || (size >= 24 && dy == -1)))
                  || dx*dx + dy*dy < r*r + 1;
         }
         else if (icon == MEDIA_ICON_SPREAD)
         {
            unsigned edge = size / 10;
            unsigned border = (size + 6) / 12;
            unsigned col = MIN(x, size-1-x);
            unsigned row = MIN(y, size-1-y);
            unsigned end = (size-1)/2;
            ink = col >= edge && col < end && row >= size/6
                  && (col < edge+border || col+border >= end || row < size/6+border);
         }
         else if (icon == MEDIA_ICON_CC && size < 24)
         {
            unsigned cell = size / 2;
            unsigned col = x < cell ? x : x + 1 - (size-cell);
            unsigned row = MIN(y, size-1-y);
            unsigned stroke = (size+2)/10;
            unsigned top = size/6;
            ink = row >= top && x > 0 && x+1 < size
                  && !(row >= top+stroke && col >= 2 && col+1 < cell
                     && (col < 2+stroke || row < top+2*stroke));
         }
         else if (icon == MEDIA_ICON_AUDIO && u >= 0)
            ink = menu_media_icon_distance(icon, u, v) <= MAX(0.0, step*0.6 - 3.5);
         else
            ink = menu_media_icon_distance(icon, u, v) <= 0;
         if (ink)
         {
            bits |= UINT32_C(1) << x;
            if (mirror_x)
               bits |= UINT32_C(1) << (size - 1 - x);
         }
      }
      rows[y] = bits;
      if (mirror_y)
         rows[size - 1 - y] = bits;
   }
}
#endif

void menu_media_icons_init(menu_media_controls_t *media)
{
   media->pending_icon_styles = (1u << (MEDIA_ICON_COUNT / MEDIA_ICON_BASE_COUNT)) - 1;
}

static void menu_media_prepare_icons(menu_media_controls_t *media)
{
   const gfx_media_layout_t *layout = &media->controls.layout;
   /* Transparent margins on the 96-unit grid, allowing for antialiasing.
    * An unlisted trailing icon gets zero inset and renders in full. */
   static const uint8_t inset[MEDIA_ICON_COUNT][2] = {
      {22, 12}, {23, 12}, {6, 16}, {6, 16}, /* play, pause, back, forward */
      {17, 17}, {14, 12}, {14, 12}, {6, 12}, /* stop, previous, next, settings */
      {6, 5}, {5, 15}, {5, 5}, {6, 15}  /* audio, captions, shader, spread */
   };
   enum texture_filter_type filter;
   uint32_t *pixels;
   unsigned i, x, y, needed = 0;
   unsigned uploading = retro_atomic_load_relaxed_int(&media->uploading_icon_styles);
   bool threaded;

   /* Completions install handles on the main thread. Let the reader
    * see a style only after its last outstanding upload has landed. */
   if (uploading)
   {
      unsigned busy = 0;
      for (i = 0; i < MEDIA_ICON_COUNT; i++)
         if (media->icons[i] && media->icons[i]->inflight)
            busy |= 1u << (i / MEDIA_ICON_BASE_COUNT);
      if (busy != uploading)
         retro_atomic_store_release_int(&media->uploading_icon_styles, busy);
      uploading = busy;
   }
   if (!media->pending_icon_styles)
      return;
   for (i = 0; i < GFX_MEDIA_COUNT(*layout); i++)
      needed |= 1u << MEDIA_ICON_STYLE(GFX_MEDIA_STYLE(*layout, i));
   needed &= media->pending_icon_styles;
   if (!needed)
      return;

   /* Include both play and pause even when only one is visible. As
    * with context init, a failed upload keeps the text fallback. */
   media->pending_icon_styles &= ~needed;
   filter = gfx_display_texture_filter();
   threaded = video_driver_thread_wrapper_active();
   /* Direct uploads borrow one canvas. Queued uploads take each
    * canvas until completion. Publish the layout only after marking
    * its new styles busy so the reader uses labels in the meantime. */
   if (threaded)
      retro_atomic_store_release_int(&media->uploading_icon_styles, uploading | needed);
   pixels = NULL;
   for (i = 0; i < MEDIA_ICON_COUNT; i++)
   {
      struct texture_image img = {0};
      /* Smaller decorated masks keep the additional texture budget bounded. */
      unsigned side = i < MEDIA_ICON_BASE_COUNT ? 192 : 96;
      unsigned pad_x = inset[i][0] * (side / 96);
      unsigned pad_y = inset[i][1] * (side / 96);
      unsigned rows = i % MEDIA_ICON_BASE_COUNT == MEDIA_ICON_SETTINGS ? side - pad_y : side / 2;
      bool mirror = menu_media_icon_mirrors_x(i);
      unsigned cols = mirror ? side / 2 : side - pad_x;
      if (!(needed & (1u << (i / MEDIA_ICON_BASE_COUNT))))
         continue;
      if (!pixels && !(pixels = (uint32_t*)malloc(side * side * sizeof(*pixels))))
         break;
      img.width = img.height = side;
      img.pixels = pixels;
      for (y = 0; y < pad_y * side; y++)
         pixels[y] = 0xffffffu;
      for (y = pad_y; y < rows; y++)
      {
         for (x = 0; x < pad_x; x++)
            pixels[y * side + x] = pixels[y * side + side - 1 - x] = 0xffffffu;
         for (; x < cols; x++)
         {
            double d = menu_media_icon_distance(i,
                  (x + 0.5 - side / 2) * (96.0 / side),
                  (y + 0.5 - side / 2) * (96.0 / side)) * (side / 96.0);
            unsigned alpha = d >= 0.5 ? 0 : d <= -0.5 ? 255
                  : (unsigned)(255.0 * (0.5 - d) + 0.5);
            pixels[y * side + x] = (alpha << 24) | 0xffffffu;
         }
         for (; x < side - pad_x; x++)
            pixels[y * side + x] = pixels[y * side + side - 1 - x];
      }
      for (; y < side; y++)
         memmove(pixels + y * side, pixels + (side - y - 1) * side,
               side * sizeof(*pixels));
      if (threaded)
      {
         gfx_surface_take_image(gfx_surface_still(&media->icons[i], filter), &img);
         pixels = img.pixels;
      }
      else
         gfx_surface_submit_image_now_borrowed(
               gfx_surface_still(&media->icons[i], filter), &img);
   }
   free(pixels);
}

void menu_media_icons_free(menu_media_controls_t *media)
{
   unsigned i;
   media->pending_quick = NULL;
   media->pending_tiles = NULL;
   media->pending_icon_styles = 0;
   for (i = 0; i < MEDIA_ICON_COUNT; i++)
   {
      gfx_surface_free(media->icons[i]);
      media->icons[i] = NULL;
   }
   retro_atomic_store_release_int(&media->uploading_icon_styles, 0);
}

static bool menu_media_draw_icon(menu_media_controls_t *media, gfx_display_t *display,
      void *userdata, unsigned dims, const font_data_t *font, unsigned index,
      enum menu_media_icon icon, bool enabled, bool active, const char *label)
{
   const gfx_media_view_t *view = menu_media_view(media);
   const gfx_media_rect_t *button = GFX_MEDIA_BUTTON(view->layout, index);
   int size = MIN(button->w,button->h);
   int x = button->x + (button->w-size)/2;
   int y = button->y + (button->h-size)/2;
   uintptr_t texture;
   float tint[16];
   unsigned i;
   unsigned style = MEDIA_ICON_STYLE(GFX_MEDIA_STYLE(view->layout, index));
   unsigned mask = icon + style * MEDIA_ICON_BASE_COUNT;
   if (icon == MEDIA_ICON_COUNT
         || (retro_atomic_load_acquire_int(&media->uploading_icon_styles) & (1u << style))
         || !(texture = GFX_SURFACE_HANDLE(media->icons[mask])))
      return false;
   if (icon == MEDIA_ICON_BACK || icon == MEDIA_ICON_FORWARD || icon == MEDIA_ICON_AUDIO)
   {
      float scale = size*0.68f/font->size;
      int gap = MAX(1,size/10);
      int width = font_driver_get_message_width((void*)font,label+1,strlen(label+1),scale);
      bool right = icon == MEDIA_ICON_FORWARD;
      if (width + size + gap + 2 > button->w)
         return false;
      x = button->x + (button->w-size-width-gap)/2;
      gfx_display_draw_text(font,label+1,right ? x : x+size+gap,y+size*0.76f,
            dims,enabled ? 0xffffffffU : 0x808080ffU,TEXT_ALIGN_LEFT,scale,false,0.0f,false);
      if (right)
         x += width+gap;
   }
   for (i = 0; i < 16; i++)
      tint[i] = i%4 == 3 ? 1.0f : active ? 0.10f : enabled ? 1.0f : 0.5f;
   gfx_display_draw_quad(display,userdata,dims,x,y,VIDEO_SCALE_PACK(size,size),dims,tint,&texture);
   return true;
}

enum msg_hash_enums menu_media_tip_label(const gfx_media_view_t *view,
      unsigned i)
{
   unsigned end = view->layout.button_count;
   if (i < GFX_MEDIA_COUNT(view->layout))
      i = GFX_MEDIA_BINDING(view->layout, i);
   if (view->spread && i + 1 + view->shaders == end)
      return view->spread_active ? MENU_ENUM_LABEL_VALUE_MEDIA_SINGLE_VIEW : MENU_ENUM_LABEL_VALUE_MEDIA_MULTI_VIEW;
   if (view->pages && (i == 2 || i == 3))
      return i == 2 ? MENU_ENUM_LABEL_VALUE_MEDIA_PREV_PAGE : MENU_ENUM_LABEL_VALUE_MEDIA_NEXT_PAGE;
   if ((view->chapters || view->dvd) && (i == 4 || i == 5))
      return i == 4 ? MENU_ENUM_LABEL_VALUE_MEDIA_PREV_CHAPTER : MENU_ENUM_LABEL_VALUE_MEDIA_NEXT_CHAPTER;
   if (view->image && i < 2)
      return i ? MENU_ENUM_LABEL_VALUE_MEDIA_ZOOM_IN : MENU_ENUM_LABEL_VALUE_MEDIA_ZOOM_OUT;
   if (view->shaders && i == --end)
      return MENU_ENUM_LABEL_VALUE_MEDIA_TIP_SHADERS;
   if (view->subtitle_tracks && i == --end)
      return MENU_ENUM_LABEL_VALUE_MEDIA_TIP_SUBTITLES;
   if (view->audio_tracks && i == --end)
      return MENU_ENUM_LABEL_VALUE_MEDIA_TIP_AUDIO;
   switch (i)
   {
      case 0:
         return view->playback.paused ? MENU_ENUM_LABEL_VALUE_MEDIA_TIP_PLAY
                                      : MENU_ENUM_LABEL_VALUE_MEDIA_TIP_PAUSE;
      case 1: return MENU_ENUM_LABEL_VALUE_MEDIA_TIP_BACK;
      case 2: return MENU_ENUM_LABEL_VALUE_MEDIA_TIP_FORWARD;
      case 3: return view->dvd ? MENU_ENUM_LABEL_VALUE_MEDIA_TIP_DVD
                               : MENU_ENUM_LABEL_VALUE_MEDIA_TIP_STOP;
      case 4: return MENU_ENUM_LABEL_VALUE_MEDIA_TIP_PREVIOUS;
      case 5: return MENU_ENUM_LABEL_VALUE_MEDIA_TIP_NEXT;
      default: return MENU_ENUM_LABEL_VALUE_MEDIA_TIP_SETTINGS;
   }
}

const char *menu_media_tip(const gfx_media_view_t *view, char *time_text,
      size_t capacity, int *center)
{
   const gfx_media_rect_t *track = &view->layout.timeline;
   if (!view->visible)
      return NULL;
   if (view->dragging && view->playback.duration_us > 0)
   {
      *center = track->x + (int)(track->w * ((double)view->drag_us / view->playback.duration_us));
      menu_media_controls_time(time_text,capacity,view->drag_us,view->playback.duration_us);
      return time_text;
   }
   if (!view->mouse_tip)
      return NULL;
   if (view->timeline_hover_x >= 0)
   {
      *center = view->timeline_hover_x;
      menu_media_controls_time(time_text,capacity,view->hover_us,view->playback.duration_us);
      return time_text;
   }
   if ((unsigned)view->hover < GFX_MEDIA_COUNT(view->layout))
   {
      const gfx_media_rect_t *button = GFX_MEDIA_BUTTON(view->layout, view->hover);
      *center = button->x + button->w/2;
      return msg_hash_to_str(menu_media_tip_label(view,view->hover));
   }
   return NULL;
}

void menu_media_controls_draw(menu_media_controls_t *media,
      gfx_display_t *display, void *userdata, unsigned dims,
      const font_data_t *font)
{
   menu_media_controls_draw_custom(media, display, userdata, dims, font, NULL, NULL, NULL);
}

static void menu_media_draw_counter(menu_media_controls_t *media,
      const font_data_t *font, unsigned dims, float scale, int64_t position)
{
   struct menu_media_label_cache *cache = &media->labels;
   const gfx_media_view_t *view = menu_media_view(media);
   int64_t duration = view->playback.duration_us;
   int64_t tick = menu_media_time_tick(position, duration);
   int width = view->layout.clock.w;
   uint32_t generation = font_driver_get_generation();
   char *text = cache->caption;
   bool changed = !cache->length || tick != cache->tick
         || duration != cache->duration_us || cache->track != view->audio_track_number
         || (cache->track && strcmp(text + cache->language_offset, view->audio_language));

   if (changed)
   {
      /* Two times (16 bytes each), separators, track and 63-byte language
       * fit in the caption. Build directly in its final storage. */
      size_t len;
      cache->tick        = tick;
      cache->duration_us = duration;
      cache->track       = view->audio_track_number;
      menu_media_controls_time(text, sizeof(cache->caption), position, duration);
      len = strlen(text);
      memcpy(text + len, " / ", 3);
      len += 3;
      menu_media_controls_time(text + len, sizeof(cache->caption) - len, duration, duration);
      len += strlen(text + len);
      if (cache->track)
      {
         snprintf(text + len, sizeof(cache->caption) - len, " | A%u ", cache->track);
         len += strlen(text + len);
         cache->language_offset = len;
         strlcpy(text + len, view->audio_language, sizeof(cache->caption) - len);
         len += strlen(text + len);
      }
      cache->length = len;
   }
   if (changed || cache->font != font || cache->generation != generation
         || cache->width != width || cache->scale != scale)
   {
      cache->font         = font;
      cache->generation   = generation;
      cache->width        = width;
      cache->scale        = scale;
      cache->fitted_scale = menu_media_fit_text(font, text, scale, width);
   }
   gfx_display_draw_text_len(font, text, cache->length, (float)view->layout.clock.x,
         (float)(view->layout.clock.y + view->layout.clock.h), dims,
         0xffffffffU, TEXT_ALIGN_LEFT, cache->fitted_scale, false, 0.0f, false);
}

#if defined(HAVE_OVERLAY) && defined(HAVE_GFX_WIDGETS)
/* A small scanline mask works on both software and GPU menus without
 * requiring a driver-specific icon texture. */
void menu_media_draw_edit(const gfx_media_view_t *view, void *ctx,
      unsigned dims, menu_grid_rect_t rect)
{
   static const unsigned char spans[][2] = {
      {11,13}, {10,14}, {9,15}, {8,16}, {7,16}, {6,13}, {5,12}, {4,11},
      {3,10}, {2,9}, {1,8}, {1,7}, {1,6}, {1,5}, {0,4}, {0,2}
   };
   const gfx_media_rect_t *r = &view->layout.edit;
   int y, size = r->w * 3 / 4;
   int x = r->x + (r->w - size) / 2;
   int top = r->y + (r->h - size) / 2;
   if (!size || !view->visible || view->settings_preview || view->statusbars_hidden
         || view->image || menu_media_placement_active())
      return;
   for (y = 0; y < 16; y++)
   {
      int left = spans[y][0] * size / 16;
      int right = spans[y][1] * size / 16;
      int start = y * size / 16;
      int end = (y + 1) * size / 16;
      if (end > start && right > left)
         rect(ctx, dims, x + left, top + start, right - left, end - start, 0xff00ffff);
   }
}

struct menu_media_edit_gpu
{
   gfx_display_t *display;
   void *userdata;
};

static void menu_media_edit_rect(void *ctx, unsigned dims, int x, int y,
      unsigned w, unsigned h, uint32_t color)
{
   struct menu_media_edit_gpu *gpu = (struct menu_media_edit_gpu*)ctx;
   gfx_media_rect_t r;
   r.x = x;
   r.y = y;
   r.w = w;
   r.h = h;
   menu_media_quad(gpu->display, gpu->userdata, dims, &r,
         ((color >> 16) & 255) / 255.0f, ((color >> 8) & 255) / 255.0f,
         (color & 255) / 255.0f, (color >> 24) / 255.0f);
}
#endif

void menu_media_controls_draw_custom(menu_media_controls_t *media,
      gfx_display_t *display, void *userdata, unsigned dims,
      const font_data_t *font, menu_media_button_t draw_button,
      menu_media_timeline_t timeline, void *driver)
{
   const gfx_media_view_t *view;
   gfx_media_rect_t bar;
   struct menu_media_label_cache *cache = &media->labels;
   const char *labels[10];
   unsigned i;
   int64_t position;
   float step = 0.0f;
   float scale;
   view = menu_media_view(media);
   menu_media_subtitle_draw(media, display, userdata, dims, font);
   gfx_media_receive_slot(&media->pick_slots);
   {
      const menu_media_pick_view_t *p = &media->pick_views[gfx_media_read_slot(&media->pick_slots)];
      if (p->rows && font && font->size > 0.0f)
      {
         gfx_media_rect_t row = p->panel;
         row.h /= (int)p->rows + 1;
         menu_media_button_fill(display, userdata, dims, p->panel, row.h / 5,
               0.07f, 0.08f, 0.11f, 0.98f);
         for (i = 0; i <= p->rows; i++, row.y += row.h)
         {
            if (i == p->focus + 1)
               menu_media_button_fill(display, userdata, dims, row, row.h / 6,
                     0.10f, 0.36f, 0.55f, 1.0f);
            scale = menu_media_fit_text(font, p->label[i], row.h * 0.48f / font->size,
                  row.w - row.h);
            gfx_display_draw_text(font, p->label[i], row.x + (i ? row.h / 3 : row.w / 2),
                  row.y + row.h * 0.5f + font->size * scale * 0.36f, dims,
                  0xffffffffU, i ? TEXT_ALIGN_LEFT : TEXT_ALIGN_CENTER, scale, false, 0.0f, false);
         }
         return;
      }
   }
#if defined(HAVE_OVERLAY) && defined(HAVE_GFX_WIDGETS)
   /* The editor draws the draft transport over the live frame. */
   if (menu_media_placement_active())
      return;
#endif
   if (media->animate_buttons && view->visible && view->layout.unit)
   {
      int64_t dt = display->frame_time - media->button_time;
      if (!media->button_time || dt < 0 || dt > 250000 ||
            media->button_count != GFX_MEDIA_COUNT(view->layout))
      {
         memset(media->highlight, 0, sizeof(media->highlight));
         memset(media->press, 0, sizeof(media->press));
         dt = 16667;
      }
      media->button_time = display->frame_time;
      media->button_count = GFX_MEDIA_COUNT(view->layout);
      step = dt / 100000.0f;
   }
   else
      media->button_time = 0;
   if (!view->visible || !view->layout.unit) return;
#if defined(HAVE_OVERLAY) && defined(HAVE_GFX_WIDGETS)
   if (view->layout.edit.w)
   {
      struct menu_media_edit_gpu gpu;
      gpu.display = display;
      gpu.userdata = userdata;
      menu_media_draw_edit(view, &gpu, dims, menu_media_edit_rect);
   }
#endif
   if (!view->image || !view->layout.custom)
      menu_media_quad(display, userdata, dims, &view->layout.panel, 0.025f, 0.025f, 0.025f,
         (view->layout.style & 0xf000) ? (menu_media_fill(view->layout.style, true) >> 24)/255.0f : 0.92f);
   bar = view->layout.timeline;
   bar.w = 0;
   position = view->dragging ? view->drag_us : view->playback.position_us;
   if (view->playback.duration_us > 0)
   {
      double fraction = (double)position / (double)view->playback.duration_us;
      if (fraction < 0.0) fraction = 0.0;
      if (fraction > 1.0) fraction = 1.0;
      bar.w = (int)(view->layout.timeline.w * fraction);
   }
   if (!view->image && view->layout.timeline.w && timeline)
      timeline(driver, display, userdata, dims, view, bar.w);
   else if (!view->image && view->layout.timeline.w)
   {
      gfx_media_rect_t thumb, track = view->layout.timeline;
      unsigned style = view->layout.timeline_style;
      int radius = menu_media_track_rect(&track, style);
      menu_media_button_fill(display, userdata, dims, track, radius, 0.3f, 0.3f, 0.3f, 1.0f);
      track.w = bar.w;
      if (bar.w > 0)
         menu_media_button_fill(display, userdata, dims, track, MIN(radius, bar.w / 2),
               0.1f, 0.8f, 0.8f, 1.0f);
      if (menu_media_timeline_thumb(view, bar.w, &thumb))
      {
         radius = menu_media_thumb_rect(&thumb, &view->layout.timeline, bar.w, style);
         menu_media_button_fill(display, userdata, dims, thumb, radius, 1.0f, 1.0f, 1.0f, 1.0f);
      }
   }
   if (!font || font->size <= 0.0f) return;
   scale = view->layout.unit * 0.75f / font->size;
   if (!view->image && view->layout.clock.w > 0)
      menu_media_draw_counter(media, font, dims, scale * view->layout.clock.h / view->layout.unit, position);
   if (!view->image && view->layout.track.w && view->queue_count)
   {
      const gfx_media_rect_t *track = &view->layout.track;
      char caption[32];
      snprintf(caption, sizeof(caption), "%u/%u", view->queue_position, view->queue_count);
      gfx_display_draw_text(font, caption, (float)track->x, (float)(track->y + track->h),
            dims, 0xffffffffU, TEXT_ALIGN_LEFT,
            menu_media_fit_text(font, caption, scale * track->h / view->layout.unit, track->w),
            false, 0.0f, false);
   }
   labels[0] = view->playback.paused ? ">" : "||";
   if (!view->image && (!cache->seek_back[0] || cache->seek_seconds != view->seek_seconds))
   {
      cache->seek_seconds = view->seek_seconds;
      snprintf(cache->seek_back, sizeof(cache->seek_back), "-%u", cache->seek_seconds);
      snprintf(cache->seek_forward, sizeof(cache->seek_forward), "+%u", cache->seek_seconds);
   }
   labels[1] = cache->seek_back;
   labels[2] = cache->seek_forward;
   labels[3] = view->dvd ? "DVD" : "[]";
   labels[4] = "|<";
   labels[5] = ">|";
   labels[6] = "...";
   if (view->image)
   {
      labels[0] = "-";
      labels[1] = "+";
      labels[2] = "<";
      labels[3] = ">";
   }
   if (view->audio_tracks)
   {
      if (!cache->audio[0] || cache->audio_number != view->audio_track_number)
      {
         cache->audio_number = view->audio_track_number;
         snprintf(cache->audio, sizeof(cache->audio), "A%u", cache->audio_number);
      }
      labels[view->layout.button_count - (view->subtitle_tracks ? 2 : 1) - (view->shaders ? 1 : 0)] = cache->audio;
   }
   if (view->subtitle_tracks)
      labels[view->layout.button_count - 1 - (view->shaders ? 1 : 0)] = "CC";
   if (view->shaders)
      labels[view->layout.button_count - 1] = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SHADER_OPTIONS);
   for (i = 0; i < GFX_MEDIA_COUNT(view->layout); i++)
   {
      unsigned action = GFX_MEDIA_BINDING(view->layout, i);
      unsigned seconds = GFX_MEDIA_INTERVAL(view->layout, i);
      char jump[12];
      const char *caption_text = labels[action];
      const gfx_media_rect_t *button = GFX_MEDIA_BUTTON(view->layout, i);
      bool enabled = view->pages && (action == 2 || action == 3)
            ? (view->directions & (action == 2 ? 1u : 2u)) != 0
            : (view->spread && action+1+view->shaders==view->layout.button_count) || (view->image && action < 2) || (view->chapters && action < 6) || (view->audio_tracks
            && action + (view->subtitle_tracks ? 2 : 1) + (view->shaders ? 1 : 0) == view->layout.button_count)
            || (view->subtitle_tracks && action + 1 + (view->shaders ? 1 : 0) == view->layout.button_count)
            || (view->shaders && action + 1 == view->layout.button_count)
            || action == 6 || (view->dvd && action == 3) || (action >= 4
            ? (view->directions & (action == 4 ? 1u : 2u)) != 0
            : !action || view->playback.seekable);
      bool focused = view->layout.image_selected ? view->layout.image_selected == i + 1
            : (view->row_focus && view->focus == i) || view->hover == (int)i;
      bool active = false;
      float label_scale = scale;
      if (button->w <= 4)
         continue;
      if (seconds && (action == MEDIA_SLOT_BACK || action == MEDIA_SLOT_FORWARD))
      {
         snprintf(jump, sizeof(jump), "%c%u", action == MEDIA_SLOT_BACK ? '-' : '+', seconds);
         caption_text = jump;
      }
      if (draw_button && !(GFX_MEDIA_STYLE(view->layout, i) & 0xf000))
      {
         /* On pictures the first button is Shaders, never Play/Pause. */
         if (draw_button(driver, display, userdata, dims, button,
                  !view->image && !action, view->playback.paused, focused, enabled, i))
            continue;
      }
      else
      {
         enum menu_media_icon icon = menu_media_icon_for(view,i);
         gfx_media_rect_t fill = *button;
         int radius;
         float light = focused ? 1.0f : 0.0f;
         if (!view->layout.image_selected && media->animate_buttons && i < MEDIA_BUTTON_CAPACITY)
         {
            bool over = enabled && view->hover == (int)i;
            float h = media->highlight[i] + (over ? step : -step);
            float p = media->press[i] + (over && view->button_pressed ? step : -step) * 1.5f;
            int inset;
            h = media->highlight[i] = h < 0 ? 0 : h > 1 ? 1 : h;
            p = media->press[i] = p < 0 ? 0 : p > 1 ? 1 : p;
            light = view->row_focus && view->focus == i ? 1.0f :
                  h * h * (3.0f - 2.0f * h);
            /* Keep the icon and pointer target stationary. */
            inset = (int)((fill.w < fill.h ? fill.w : fill.h) * 0.075f * p + 0.5f);
            fill.x += inset;
            fill.w -= inset * 2;
            inset = (inset + 1) / 2;
            fill.y += inset;
            fill.h -= inset * 2;
         }
         active = enabled && ((icon == MEDIA_ICON_SPREAD && view->spread_active) || (icon == MEDIA_ICON_CC && view->subtitle_active) ||
               (icon == MEDIA_ICON_SHADER && display->media_shader_active));
         radius = view->image || MEDIA_SHAPE(GFX_MEDIA_STYLE(view->layout, i))
               || (!active && !focused)
               ? menu_media_radius(GFX_MEDIA_STYLE(view->layout, i), &fill) : 0;
         if (view->layout.image_selected && i < 8 && (view->layout.image_hidden_buttons & (1u << i)))
         {
            menu_media_button_fill(display, userdata, dims, fill, radius,
                  focused ? 0.6f : 0.25f, 0.16f, 0.16f, 0.75f);
            enabled = active = false;
         }
         else if (!view->image && (GFX_MEDIA_STYLE(view->layout, i) & 0xfff) && !active && !focused)
         {
            uint32_t color = menu_media_fill(GFX_MEDIA_STYLE(view->layout, i), false);
            float red = ((color >> 16) & 255)/255.0f;
            float green = ((color >> 8) & 255)/255.0f;
            float blue = (color & 255)/255.0f;
            float alpha = (color >> 24)/255.0f;
            menu_media_button_fill(display, userdata, dims, fill, radius,
                  red, green, blue, alpha);
         }
         else if (active)
            menu_media_button_fill(display, userdata, dims, fill, radius,
                  0.65f + light * 0.35f, 0.94f + light * 0.06f,
                  0.92f + light * 0.08f, 1.0f);
         else
            menu_media_button_fill(display, userdata, dims, fill, radius,
                  0.16f - light * 0.11f, 0.16f + light * 0.29f,
                  0.16f + light * 0.29f, 1.0f);
         if (menu_media_draw_icon(media,display,userdata,dims,font,i,icon,enabled,active,caption_text))
            continue;
      }
      if (button->w < 2 * button->h || strlen(caption_text) > 2)
         label_scale = menu_media_fit_text(font, caption_text, scale, button->w - 4);
      gfx_display_draw_text(font, caption_text, button->x + button->w * 0.5f,
            button->y + button->h * 0.5f + font->size * label_scale * 0.4f, dims,
            active ? 0x191919ffU : enabled ? 0xffffffffU : 0x808080ffU, TEXT_ALIGN_CENTER,
            label_scale, false, 0.0f, false);
   }
   if (view->subtitle_tracks && !view->compact_captions && view->layout.panel.w > 0)
   {
      char track[160];
      float track_scale;
      menu_media_controls_subtitle_caption(
            gfx_media_subtitle_current(&media->subtitle_mailbox), track, sizeof(track));
      track_scale = menu_media_fit_text(font, track, scale * 0.8f, view->layout.panel.w);
      gfx_display_draw_text(font, track, (float)view->layout.panel.x,
            (float)(view->layout.panel.y + 4 * view->layout.unit), dims,
            0xffffffffU, TEXT_ALIGN_LEFT, track_scale, false, 0.0f, false);
   }
   if (!draw_button)
   {
      char elapsed[24];
      int center;
      const char *tip = menu_media_tip(view,elapsed,sizeof(elapsed),&center);
      if (tip)
      {
         gfx_media_rect_t box;
         int pad = view->layout.unit/3;
         int width = VIDEO_SCALE_W(dims);
         int measured = font_driver_get_message_width((void*)font,tip,strlen(tip),scale);
         int available = MAX(1,width-4*pad);
         float fit = measured > available ? scale * (float)available / measured : scale;
         box.w = MIN(measured,available)+2*pad;
         box.h = view->layout.unit+2*pad;
         box.x = MAX(pad,MIN(center-box.w/2,width-box.w-pad));
         box.y = view->layout.top ? view->layout.panel.y + view->layout.panel.h + pad
               : MAX(0,view->layout.panel.y-box.h-pad);
         menu_media_quad(display,userdata,dims,&box,0.96f,0.96f,0.96f,1.0f);
         gfx_display_draw_text(font,tip,box.x+box.w/2,box.y+pad+view->layout.unit*0.75f,
               dims,0x202020ffU,TEXT_ALIGN_CENTER,fit,false,0.0f,false);
      }
   }
}
