/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2014-2017 - Jean-André Santoni
 *  Copyright (C) 2015-2018 - Andre Leiradella
 *  Copyright (C) 2018-2020 - natinusala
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

#include <compat/strl.h>
#include <retro_atomic.h>
#include <queues/mpsc_stack.h>

#include "../gfx_widgets.h"
#include "../gfx_animation.h"
#include "../gfx_display.h"
#include "../../configuration.h"

#define SCREENSHOT_DURATION_IN            66
#define SCREENSHOT_DURATION_OUT           SCREENSHOT_DURATION_IN*10

/* A screenshot or a state slot shown, from any thread, with the
 * settings it was taken under; applied by the widgets' owner in
 * iterate() */
struct screenshot_cmd
{
   mpsc_stack_node_t link;  /* first: the stack's, from push to drain */
   size_t   length;
   unsigned flash_mode;
   unsigned show_duration;
   bool     state_slot;
   bool     show;           /* the names are to be shown */
   char     shotname[256];
   char     filename[256];
};

static mpsc_stack_t screenshot_pending;

/* Hold captions through asynchronous decode and display. A burst can
 * still queue more requests than the two ordinary in-flight records. */
static struct screenshot_cmd screenshot_slots[2];
static retro_atomic_int_t screenshot_busy[2];

static struct screenshot_cmd *screenshot_acquire(void)
{
   unsigned i;
   for (i = 0; i < 2; i++)
      if (retro_atomic_cas_int(&screenshot_busy[i], 0, 1))
         return &screenshot_slots[i];
   return (struct screenshot_cmd*)malloc(sizeof(struct screenshot_cmd));
}

static void screenshot_release(struct screenshot_cmd *cmd)
{
   unsigned i;
   if (!cmd)
      return;
   for (i = 0; i < 2; i++)
      if (cmd == &screenshot_slots[i])
      {
         retro_atomic_store_release_int(&screenshot_busy[i], 0);
         return;
      }
   free(cmd);
}

struct gfx_widget_screenshot_state
{
   gfx_surface_t *texture;
   /* The next image, decoding on the task queue while the widget keeps
    * showing the current one; swapped in with its caption once it has
    * landed, so a new slot never blanks the widget in between */
   gfx_surface_t *texture_next;

   unsigned video_height;
   unsigned texture_dims;

   unsigned dims;
   unsigned thumbnail_dims;
   unsigned shotname_length;

   float scale_factor;
   float y;
   float alpha;
   float timer;         /* float alignment */

   struct screenshot_cmd *current;
   struct screenshot_cmd *next;

   /* Flash-only requests need not retain a caption record. */
   retro_atomic_int_t flash_mode;
};

typedef struct gfx_widget_screenshot_state gfx_widget_screenshot_state_t;

static gfx_widget_screenshot_state_t p_w_screenshot_st;

/* Animation callback: the draw thread. Settings come from the latch,
 * never live. */
static void gfx_widget_screenshot_fadeout(void *userdata)
{
   gfx_animation_ctx_entry_t entry;
   gfx_widget_screenshot_state_t *state = &p_w_screenshot_st;
   (void)userdata;

   entry.cb             = NULL;
   entry.easing_enum    = EASING_OUT_QUAD;
   entry.subject        = &state->alpha;
   entry.tag            = (uintptr_t)&state->alpha;
   entry.target_value   = 0.0f;
   entry.userdata       = NULL;

   switch (retro_atomic_load_relaxed_int(&state->flash_mode))
   {
      case NOTIFICATION_SHOW_SCREENSHOT_FLASH_FAST:
         entry.duration = SCREENSHOT_DURATION_OUT/2;
         break;
      case NOTIFICATION_SHOW_SCREENSHOT_FLASH_NORMAL:
      default:
         entry.duration = SCREENSHOT_DURATION_OUT;
         break;
   }

   if (!gfx_animation_push_widget(&entry))
      state->alpha = 0.0f;
}

static void gfx_widget_screenshot_dispose(void *userdata)
{
   gfx_widget_screenshot_state_t *state = &p_w_screenshot_st;

   screenshot_release(state->current);
   screenshot_release(state->next);
   state->current = NULL;
   state->next = NULL;
   gfx_surface_free(state->texture);
   gfx_surface_free(state->texture_next);
   state->texture      = NULL;
   state->texture_next = NULL;
}

static void gfx_widgets_play_screenshot_flash(unsigned flash_mode)
{
   gfx_animation_ctx_entry_t entry;
   gfx_widget_screenshot_state_t *state = &p_w_screenshot_st;

   entry.cb             = gfx_widget_screenshot_fadeout;
   entry.easing_enum    = EASING_IN_QUAD;
   entry.subject        = &state->alpha;
   entry.tag            = (uintptr_t)&state->alpha;
   entry.target_value   = 0.5f;
   entry.userdata       = NULL;

   switch (flash_mode)
   {
      case NOTIFICATION_SHOW_SCREENSHOT_FLASH_FAST:
         entry.duration = SCREENSHOT_DURATION_IN/2;
         break;
      case NOTIFICATION_SHOW_SCREENSHOT_FLASH_NORMAL:
      default:
         entry.duration = SCREENSHOT_DURATION_IN;
         break;
   }

   if (!gfx_animation_push_widget(&entry))
      state->alpha = 0.0f;
}

static void gfx_widget_screenshot_push(void *data, bool state_slot,
      const char *shotname, const char *filename)
{
   settings_t *settings       = config_get_ptr();
   struct screenshot_cmd *cmd;
   if (!state_slot && !settings->bools.notification_show_screenshot &&
         settings->uints.notification_show_screenshot_flash == NOTIFICATION_SHOW_SCREENSHOT_FLASH_OFF)
      return;
   cmd = screenshot_acquire();
   if (!cmd)
      return;
   (void)data;
   cmd->flash_mode    = settings->uints.notification_show_screenshot_flash;
   cmd->show_duration = settings->uints.notification_show_screenshot_duration;
   cmd->state_slot    = state_slot;
   cmd->show          = shotname && filename && (state_slot
         || settings->bools.notification_show_screenshot);
   cmd->shotname[0]   = '\0';
   cmd->filename[0]   = '\0';
   if (cmd->show)
   {
      cmd->length = strlcpy(cmd->shotname, shotname, sizeof(cmd->shotname));
      if (cmd->length >= sizeof(cmd->shotname))
      {
         cmd->length = sizeof(cmd->shotname) - 1;
         while (cmd->length && ((unsigned char)shotname[cmd->length] & 0xc0) == 0x80)
            cmd->length--;
         cmd->shotname[cmd->length] = '\0';
      }
      strlcpy(cmd->filename, filename, sizeof(cmd->filename));
   }
   mpsc_stack_push(&screenshot_pending, &cmd->link);
}

static void screenshot_cancel_display(void)
{
   uintptr_t tag = (uintptr_t)&p_w_screenshot_st.timer;
   gfx_animation_kill_widget_by_tag(&tag);
   tag = (uintptr_t)&p_w_screenshot_st.y;
   gfx_animation_kill_widget_by_tag(&tag);
   gfx_widget_screenshot_dispose(NULL);
}

void gfx_widget_state_slot_show(
      void *data,
      const char *shotname, const char *filename)
{
   gfx_widget_screenshot_push(data, true, shotname, filename);
}

void gfx_widget_screenshot_taken(
      void *data,
      const char *shotname, const char *filename)
{
   gfx_widget_screenshot_push(data, false, shotname, filename);
}

/* Animation callback: the draw thread. Settings come from the latch,
 * never live. */
static void gfx_widget_screenshot_end(void *userdata)
{
   gfx_animation_ctx_entry_t entry;
   gfx_widget_screenshot_state_t *state = &p_w_screenshot_st;
   unsigned duration;

   (void)userdata;
   if (!state->current)
      return;

   duration             = state->current->show_duration;
   entry.cb             = gfx_widget_screenshot_dispose;
   entry.easing_enum    = EASING_OUT_QUAD;
   entry.subject        = &state->y;
   /* Its own tag: a new slot or shot coming in kills the slide-out,
    * so its dispose never takes the image that replaces this one */
   entry.tag            = (uintptr_t)&state->y;
   entry.target_value   = -((float)VIDEO_SCALE_H(state->dims));
   entry.userdata       = NULL;

   if (state->current->state_slot)
   {
      entry.target_value = (float)state->video_height;
      duration           = NOTIFICATION_SHOW_SCREENSHOT_DURATION_FAST;
   }

   switch (duration)
   {
      case NOTIFICATION_SHOW_SCREENSHOT_DURATION_FAST:
         entry.duration = MSG_QUEUE_ANIMATION_DURATION/1.25;
         break;
      case NOTIFICATION_SHOW_SCREENSHOT_DURATION_VERY_FAST:
      case NOTIFICATION_SHOW_SCREENSHOT_DURATION_INSTANT:
         entry.duration = MSG_QUEUE_ANIMATION_DURATION/1.5;
         break;
      case NOTIFICATION_SHOW_SCREENSHOT_DURATION_NORMAL:
      default:
         entry.duration = MSG_QUEUE_ANIMATION_DURATION;
         break;
   }

   if (!gfx_animation_push_widget(&entry))
      gfx_widget_screenshot_dispose(NULL);
}

static void gfx_widget_screenshot_context_destroy(void)
{
   uintptr_t tag = (uintptr_t)&p_w_screenshot_st.alpha;
   gfx_animation_kill_widget_by_tag(&tag);
   p_w_screenshot_st.alpha = 0.0f;
   screenshot_cancel_display();
}

static void gfx_widget_screenshot_free(void)
{
   mpsc_stack_node_t *link              = mpsc_stack_drain(&screenshot_pending);

   while (link)
   {
      mpsc_stack_node_t *next = link->next;
      screenshot_release((struct screenshot_cmd*)link);
      link                    = next;
   }

   gfx_widget_screenshot_context_destroy();
}

static void gfx_widget_screenshot_frame(void* data, void *user_data)
{
   float pure_white[16]          = {
      1.00, 1.00, 1.00, 1.00,
      1.00, 1.00, 1.00, 1.00,
      1.00, 1.00, 1.00, 1.00,
      1.00, 1.00, 1.00, 1.00,
   };
   video_frame_info_t *video_info       = (video_frame_info_t*)data;
   void *userdata                       = video_info->userdata;
   dispgfx_widget_t *p_dispwidget       = (dispgfx_widget_t*)user_data;
   gfx_display_t            *p_disp     = (gfx_display_t*)video_info->disp_userdata;
   gfx_widget_screenshot_state_t *state = &p_w_screenshot_st;
   gfx_widget_font_data_t* font_regular = &p_dispwidget->gfx_widget_fonts.regular;
   bool preview = video_info->widget_shot_placing;

   if (preview || state->current)
   {
      const struct screenshot_cmd *cmd = state->current;
      bool slot = !preview && cmd->state_slot;
      int height = VIDEO_SCALE_H(video_info->dims);
      int width = VIDEO_SCALE_W(video_info->dims);
      int box_h = preview ? (int)(font_regular->line_height * 4)
            : (int)VIDEO_SCALE_H(state->dims);
      int padding = (box_h - font_regular->line_height * 2.0f) / 2.0f;
      unsigned box = preview ? VIDEO_SCALE_PACK(width, box_h) : state->dims;
      unsigned thumb = state->thumbnail_dims;
      unsigned limit = state->shotname_length;
      uint32_t name_color = slot ? TEXT_COLOR_INFO : (video_info->widget_shot_name_color << 8) | 255;
      float top = preview ? 0.0f : state->y;
      if (preview)
      {
         int thumb_w = MIN(width / 3, box_h * 4 / 3);
         int available = width - thumb_w - 2 * padding;
         if (box_h <= 0 || box_h > height || !thumb_w)
            return;
         thumb = VIDEO_SCALE_PACK(thumb_w, box_h);
         limit = available > 0 && font_regular->glyph_width
               ? available / font_regular->glyph_width : 0;
      }
      /* The existing slide runs from zero to -box_h. Mirror it at the
       * bottom or extend its travel to clear the screen from center. */
      if (!slot && video_info->widget_shot_position == 3)
         top = height - box_h - top;
      else if (!slot && video_info->widget_shot_position == 2 && box_h > 0)
      {
         int center = (height - box_h) / 2;
         top += center * (1.0f + top / box_h);
      }
      else if (preview)
         top = MIN(height - box_h, MAX(18, height / 12));

      gfx_display_set_alpha(p_dispwidget->backdrop_orig, DEFAULT_BACKDROP);

      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_info->dims,
            0, top,
            box,
            video_info->dims,
            p_dispwidget->backdrop_orig,
            NULL
            );

      gfx_display_set_alpha(pure_white, 0.5f);

      if (!preview)
         state->video_height = height;

      if (!preview && GFX_SURFACE_HANDLE(state->texture))
      {
         gfx_widgets_draw_icon(
               userdata,
               p_disp,
               video_info->dims,
               thumb,
               GFX_SURFACE_HANDLE(state->texture),
               0,
               top,
               0.0f, /* rad */
               1.0f, /* cos(rad)   = cos(0)  = 1.0f */
               0.0f, /* sine(rad)  = sine(0) = 0.0f */
               pure_white
               );
      }
      else
      {
         float background_color[16]        = {
               0.0f, 0.0f, 0.0f, 1.0f,
               0.0f, 0.0f, 0.0f, 1.0f,
               0.0f, 0.0f, 0.0f, 1.0f,
               0.0f, 0.0f, 0.0f, 1.0f,
         };

         /* Darken background */
         gfx_display_draw_quad(
               p_disp,
               userdata,
               video_info->dims,
               0,
               top,
               thumb,
               video_info->dims,
               background_color,
               NULL);
         if (preview && VIDEO_SCALE_W(thumb) > 8 && box_h > 8)
         {
            /* Procedural placeholder, with no capture or texture upload. */
            gfx_display_draw_quad(p_disp, userdata, video_info->dims,
                  4, top + 4, VIDEO_SCALE_PACK(VIDEO_SCALE_W(thumb) - 8, box_h - 8),
                  video_info->dims, pure_white, NULL);
            gfx_display_draw_quad(p_disp, userdata, video_info->dims,
                  VIDEO_SCALE_W(thumb) / 3, top + box_h / 3,
                  VIDEO_SCALE_PACK(VIDEO_SCALE_W(thumb) / 3, box_h / 3),
                  video_info->dims, background_color, NULL);
         }
      }

      gfx_widgets_draw_text(font_regular,
            slot
                  ? msg_hash_to_str(MSG_STATE_SLOT)
                  : msg_hash_to_str(MSG_SCREENSHOT_SAVED),
            VIDEO_SCALE_W(thumb) + padding,
            padding + font_regular->line_ascender + top,
            video_info->dims,
            slot ? TEXT_COLOR_FAINT : (video_info->widget_shot_title_color << 8) | 255,
            TEXT_ALIGN_LEFT,
            true);

      if (limit)
      {
         float x = VIDEO_SCALE_W(thumb) + padding;
         float y = box_h - padding
               - font_regular->line_descender + top;
         if (preview)
         {
            static const char sample[] = "RetroArch.png";
            static const char compact[] = "1.png";
            const char *name = limit >= sizeof(sample) - 1 ? sample
                  : limit >= sizeof(compact) - 1 ? compact : "1";
            gfx_widgets_draw_text_len(font_regular, name,
                  name == sample ? sizeof(sample) - 1 : name == compact ? sizeof(compact) - 1 : 1,
                  x, y, video_info->dims, name_color, TEXT_ALIGN_LEFT, true);
         }
         else if (cmd->length <= limit)
            gfx_widgets_draw_text_len(font_regular, cmd->shotname, cmd->length,
                  x, y, video_info->dims, name_color, TEXT_ALIGN_LEFT, true);
         else
         {
            char shotname[256];
            gfx_animation_ctx_ticker_t ticker;
            ticker.idx        = anim_widgets_get_ptr()->ticker_idx;
            ticker.len        = limit;
            ticker.s          = shotname;
            ticker.s_len      = sizeof(shotname);
            ticker.selected   = true;
            ticker.str        = cmd->shotname;
            ticker.spacer     = NULL;
            gfx_animation_ticker_widget(&ticker);
            gfx_widgets_draw_text(font_regular, shotname, x, y, video_info->dims,
                  name_color, TEXT_ALIGN_LEFT, true);
         }
      }
   }

   /* Flash effect */
   if (!preview && state->alpha > 0.0f)
   {
      gfx_display_set_alpha(pure_white, state->alpha);
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_info->dims,
            0, 0,
            video_info->dims,
            video_info->dims,
            pure_white,
            NULL
            );
   }
}

static void gfx_widget_screenshot_iterate(
      void *user_data,
      unsigned dims, bool fullscreen,
      const char *dir_assets, char *font_path,
      bool is_threaded)
{
   struct screenshot_cmd *request = NULL;
   dispgfx_widget_t *p_dispwidget       = (dispgfx_widget_t*)user_data;
   gfx_widget_screenshot_state_t *state = &p_w_screenshot_st;
   gfx_widget_font_data_t* font_regular = &p_dispwidget->gfx_widget_fonts.regular;
   unsigned padding                     = p_dispwidget->simple_widget_padding;
   unsigned duration;
   unsigned flash = NOTIFICATION_SHOW_SCREENSHOT_FLASH_OFF;
   mpsc_stack_node_t *link              =
         mpsc_stack_reverse(mpsc_stack_drain(&screenshot_pending));

   while (link)
   {
      struct screenshot_cmd *cmd = (struct screenshot_cmd*)link;
      link                       = link->next;
      if (!cmd->state_slot && cmd->flash_mode != NOTIFICATION_SHOW_SCREENSHOT_FLASH_OFF)
         flash = cmd->flash_mode;
      if (cmd->state_slot && !cmd->show)
      {
         screenshot_release(request);
         request = NULL;
         screenshot_cancel_display();
      }
      if (cmd->show && cmd->filename[0])
      {
         screenshot_release(request);
         request = cmd;
      }
      else
         screenshot_release(cmd);
   }

   /* Multiple shots drained together share a single visible flash. */
   if (flash != NOTIFICATION_SHOW_SCREENSHOT_FLASH_OFF)
   {
      uintptr_t tag = (uintptr_t)&state->alpha;
      gfx_animation_kill_widget_by_tag(&tag);
      retro_atomic_store_relaxed_int(&state->flash_mode, (int)flash);
      gfx_widgets_play_screenshot_flash(flash);
   }

   /* Load the screenshot: on the task queue, not here on the main
    * thread, where a whole screenshot's decode was a hitch just after
    * it was taken; and to the size it is shown at, not the frame's.
    * The image fits a box four lines tall (eight for a state slot), so
    * four times that on the longer edge is all a landscape shot as wide
    * as 4:1 (or any portrait one) is drawn at - the rest of a 4K frame
    * would only have been decoded, uploaded and minified away. */
   if (request)
   {
      unsigned box_h = font_regular->line_height * 4
         * (request->state_slot ? 2 : 1);
      uintptr_t tag  = (uintptr_t)&state->timer;

      /* The last one's timer must not end this one (and dispose of its
       * texture) while it decodes: the new timer starts once it lands,
       * as starting it used to kill the old one here */
      gfx_animation_kill_widget_by_tag(&tag);
      tag = (uintptr_t)&state->y;
      gfx_animation_kill_widget_by_tag(&tag);
      /* Decoded beside the image on show, which stays up (loaded) until
       * this one lands: freeing it here blanked the widget, backdrop
       * and all, for the frames the decode took. Only a decode this
       * one supersedes is dropped. */
      gfx_surface_free(state->texture_next);
      state->texture_next = gfx_surface_new_still(
            gfx_display_texture_filter_latched());
      screenshot_release(state->next);
      state->next = request;
      /* Nothing queued leaves no decode in hand: the widget comes up
       * below without the image, as a failed decode always has */
      gfx_surface_submit_path_capped(state->texture_next, request->filename,
            gfx_surface_wants_rgba(), 4 * box_h);
   }

   /* Start its animation once the decode has landed (dims) or failed
    * (no decode in hand, no dims) */
   if (     state->next
         && (   !state->texture_next
             ||  state->texture_next->dims
             || !state->texture_next->decoding))
   {
      video_driver_state_t *video_st = video_state_get_ptr();
      gfx_timer_ctx_entry_t timer;

      /* The new image and its caption replace the shown ones together */
      gfx_surface_free(state->texture);
      state->texture      = state->texture_next;
      state->texture_next = NULL;
      screenshot_release(state->current);
      state->current = state->next;
      state->next = NULL;
      duration = state->current->show_duration;
      state->video_height = VIDEO_SCALE_H(dims);
      state->y            = 0.0f;
      state->texture_dims = state->texture ? state->texture->dims : 0;

      /* No image (an empty slot, a failed decode): lay out the box an
       * image would have, so the placeholder is drawn and the caption
       * stays where it is. The core's geometry is always there - the
       * cached frame is not before the first frame or after it was
       * invalidated, and reading it takes the frame cache's lock - and
       * gives the same box: its width is set from the core's aspect
       * below whatever the image's own. */
      if (     !state->texture_dims
            && video_st
            && video_st->av_info.geometry.base_width
            && video_st->av_info.geometry.base_height)
         state->texture_dims = VIDEO_SCALE_PACK(
               video_st->av_info.geometry.base_width,
               video_st->av_info.geometry.base_height);

      state->dims   = VIDEO_SCALE_PACK(VIDEO_SCALE_W(dims),
            font_regular->line_height * 4);

      state->scale_factor = gfx_widgets_get_thumbnail_scale_factor(
            state->dims, state->texture_dims);

      /* State slot is double size and at the bottom */
      if (state->current->state_slot)
      {
         VIDEO_SCALE_PUT_H(state->dims, VIDEO_SCALE_H(state->dims) * 2);
         state->scale_factor *= 2;
         state->y             = VIDEO_SCALE_H(dims)
                              - VIDEO_SCALE_H(state->dims);
         duration             = NOTIFICATION_SHOW_SCREENSHOT_DURATION_FAST;
      }

      state->thumbnail_dims   = VIDEO_SCALE_PACK(
            VIDEO_SCALE_W(state->texture_dims) * state->scale_factor,
            VIDEO_SCALE_H(state->texture_dims) * state->scale_factor);

      /* Set image aspect ratio according to core geometry */
      if (video_st && video_st->av_info.geometry.aspect_ratio > 0 &&
            VIDEO_SCALE_W(state->texture_dims) && VIDEO_SCALE_H(state->texture_dims))
      {
         float thumbnail_aspect = (float)VIDEO_SCALE_W(state->texture_dims)
            / (float)VIDEO_SCALE_H(state->texture_dims);
         float core_aspect      = video_st->av_info.geometry.aspect_ratio;

         VIDEO_SCALE_PUT_W(state->thumbnail_dims,
               VIDEO_SCALE_W(state->thumbnail_dims)
               / (thumbnail_aspect / core_aspect));
      }

      {
         unsigned used = VIDEO_SCALE_W(state->thumbnail_dims) + padding * 2;
         state->shotname_length = font_regular->glyph_width && VIDEO_SCALE_W(dims) > used
               ? (VIDEO_SCALE_W(dims) - used) / font_regular->glyph_width : 0;
      }

      timer.cb                = gfx_widget_screenshot_end;
      timer.userdata          = p_dispwidget;

      switch (duration)
      {
         case NOTIFICATION_SHOW_SCREENSHOT_DURATION_FAST:
            timer.duration = 2000;
            break;
         case NOTIFICATION_SHOW_SCREENSHOT_DURATION_VERY_FAST:
            timer.duration = 500;
            break;
         case NOTIFICATION_SHOW_SCREENSHOT_DURATION_INSTANT:
            timer.duration = 1;
            break;
         case NOTIFICATION_SHOW_SCREENSHOT_DURATION_NORMAL:
         default:
            timer.duration = 5000;
            break;
      }

      if (!gfx_animation_timer_start_widget(&state->timer, &timer))
         gfx_widget_screenshot_end(NULL);
   }
}

static bool gfx_widget_screenshot_init(
      gfx_display_t *p_disp,
      gfx_animation_t *p_anim,
      bool video_is_threaded, bool fullscreen)
{
   return false;
}

static bool gfx_widget_screenshot_visible(void)
{
   gfx_widget_screenshot_state_t *state = &p_w_screenshot_st;
   return state->current || state->alpha > 0.0f;
}

const gfx_widget_t gfx_widget_screenshot = {
   gfx_widget_screenshot_init,
   gfx_widget_screenshot_free,
   NULL, /* context_reset*/
   gfx_widget_screenshot_context_destroy,
   NULL, /* layout */
   gfx_widget_screenshot_iterate,
   gfx_widget_screenshot_frame,
   gfx_widget_screenshot_visible
};
