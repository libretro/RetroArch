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
#include <string.h>
#include <retro_atomic.h>

#include <retro_miscellaneous.h>
#include <file/file_path.h>
#include <queues/mpsc_stack.h>

#include "../gfx_widgets.h"
#include "../gfx_animation.h"
#include "../gfx_display.h"
#include "../../tasks/tasks_internal.h"
#include "../gfx_surface.h"

/* Constants */
#define VOLUME_DURATION 3000

/* Widget state */
struct gfx_widget_volume_state
{
   uintptr_t tag;

   unsigned widget_width;
   unsigned widget_height;

   float bar_background[16];
   unsigned normal_rgb;
   float bar_normal[16];
   float bar_loud[16];
   float bar_loudest[16];
   float alpha;
   float text_alpha;
   float percent;
   float timer;   /* float alignment */

   bool mute;
   char db_label[48];
   char percent_label[16];
};

typedef struct gfx_widget_volume_state gfx_widget_volume_state_t;

/* A change from any thread, applied by the widgets' owner in iterate() */
#ifdef RETRO_ATOMIC_HAS_64
/* Absolute snapshots supersede one another. Keep the float bits and
 * mute flag together, with a nonzero tag even for unmuted unity gain. */
static retro_atomic_64_t volume_pending;
#else
struct volume_cmd
{
   mpsc_stack_node_t link;  /* first: the stack's, from push to drain */
   float db;
   bool  mute;
};

static mpsc_stack_t volume_pending;
#endif

static gfx_widget_volume_state_t p_w_volume_st = {
   (uintptr_t) &p_w_volume_st,
   0,
   0,
   COLOR_HEX_TO_FLOAT(BG_COLOR_DEFAULT, 1.0f),
   ICON_COLOR_BLUE,
   COLOR_HEX_TO_FLOAT(ICON_COLOR_BLUE, 1.0f),
   COLOR_HEX_TO_FLOAT(ICON_COLOR_YELLOW, 1.0f),
   COLOR_HEX_TO_FLOAT(ICON_COLOR_RED, 1.0f),
   0.0f,
   0.0f,
   1.0f,
   0.0f,
   false,
   {0},
   {0}
};

/* Split each horizontal band once at the fill boundary. No overlapping
 * alpha, texture upload or clipping state. Square bars use a single band. */
static void volume_bar_band(gfx_display_t *disp, void *userdata, unsigned dims,
      unsigned left, unsigned right, unsigned y, unsigned height,
      unsigned split, float *bg, float *fg)
{
   if (split < right)
   {
      unsigned start = MAX(left, split);
      gfx_display_draw_quad(disp, userdata, dims, start, y,
            VIDEO_SCALE_PACK(right - start, height), dims, bg, NULL);
   }
   if (split > left)
      gfx_display_draw_quad(disp, userdata, dims, left, y,
            VIDEO_SCALE_PACK(MIN(right, split) - left, height), dims, fg, NULL);
}

const gfx_volume_sample_t gfx_volume_samples[8] = {
   { "50%", 0.5f }, { "75%", 0.75f }, { "100%", 1.0f }, { "150%", 1.5f },
   { "200%", 2.0f }, { "250%", 2.5f }, { NULL, 0.0f }, { "25%", 0.25f }
};

static void gfx_widget_volume_frame(void* data, void *user_data)
{
   float pure_white[16]             = {
      1.00, 1.00, 1.00, 1.00,
      1.00, 1.00, 1.00, 1.00,
      1.00, 1.00, 1.00, 1.00,
      1.00, 1.00, 1.00, 1.00,
   };
   gfx_widget_volume_state_t *state        = &p_w_volume_st;

   video_frame_info_t *video_info          = (video_frame_info_t*)data;
   /* A real notification takes precedence, including during fade-out.
    * The preview never starts a timer or changes the live gain labels. */
   bool preview = video_info->widget_volume_preview && state->alpha <= 0.0f;

   if (state->alpha > 0.0f || preview)
   {
      const gfx_volume_sample_t *sample    = &gfx_volume_samples[
            preview && video_info->widget_volume_placing ? video_info->widget_preview_sample & 7 : 0];
      bool mute                            = preview ? !sample->label : state->mute;
      float percent                        = preview ? sample->level : state->percent;
      float text_alpha                     = preview ? 1.0f : state->text_alpha;
      dispgfx_widget_t *p_dispwidget       = (dispgfx_widget_t*)user_data;
      gfx_widget_font_data_t *font_regular = &p_dispwidget->gfx_widget_fonts.regular;

      void *userdata                       = video_info->userdata;
      unsigned video_width                 = VIDEO_SCALE_W(video_info->dims);
      unsigned video_height                = VIDEO_SCALE_H(video_info->dims);

      gfx_surface_t *const *icons          = p_dispwidget->gfx_widgets_icons_textures;
      unsigned padding                     = p_dispwidget->simple_widget_padding;

      float* backdrop_orig                 = p_dispwidget->backdrop_orig;

      uintptr_t volume_icon                = 0;
      unsigned icon_size                   = GFX_SURFACE_HANDLE(icons[MENU_WIDGETS_ICON_VOLUME_MED]) ? state->widget_height : padding;
      unsigned text_color                  = COLOR_TEXT_ALPHA(TEXT_COLOR_INFO, (unsigned)(text_alpha*255.0f));
      unsigned text_color_db               = COLOR_TEXT_ALPHA(TEXT_COLOR_FAINT, (unsigned)(text_alpha*255.0f));

      unsigned bar_x                       = icon_size;
      unsigned bar_height                  = font_regular->line_height / 2;
      unsigned bar_width                   = state->widget_width > bar_x + padding
            ? state->widget_width - bar_x - padding : 0;
      unsigned x = 0, y = 0, width = state->widget_width;
      unsigned bar_y                       = state->widget_height / 2 + bar_height;

      float *bar_background                = NULL;
      float *bar_foreground                = NULL;
      float bar_percentage                 = 0.0f;
      gfx_display_t            *p_disp     = (gfx_display_t*)video_info->disp_userdata;
      gfx_display_ctx_driver_t *dispctx    = p_disp->dispctx;

      /* Note: Volume + percentage text has no component
       * that extends below the baseline, so we shift
       * the text down by the font descender to achieve
       * better spacing */
      unsigned volume_text_y               = (bar_y / 2.0f)
         + font_regular->line_centre_offset
         + font_regular->line_descender;

      if (mute)
         volume_icon                       = GFX_SURFACE_HANDLE(icons[MENU_WIDGETS_ICON_VOLUME_MUTE]);
      else if (percent <= 1.0f)
      {
         if (percent <= 0.5f)
            volume_icon                    = GFX_SURFACE_HANDLE(icons[MENU_WIDGETS_ICON_VOLUME_MIN]);
         else
            volume_icon                    = GFX_SURFACE_HANDLE(icons[MENU_WIDGETS_ICON_VOLUME_MED]);

         bar_background                    = state->bar_background;
         bar_foreground                    = state->bar_normal;
         bar_percentage                    = percent;
      }
      else if (percent > 1.0f && percent <= 2.0f)
      {
         volume_icon                       = GFX_SURFACE_HANDLE(icons[MENU_WIDGETS_ICON_VOLUME_MAX]);

         bar_background                    = state->bar_normal;
         bar_foreground                    = state->bar_loud;
         bar_percentage                    = percent - 1.0f;
      }
      else
      {
         volume_icon                       = GFX_SURFACE_HANDLE(icons[MENU_WIDGETS_ICON_VOLUME_MAX]);

         bar_background                    = state->bar_loud;
         bar_foreground                    = state->bar_loudest;
         bar_percentage                    = percent - 2.0f;
      }

      if (bar_percentage > 1.0f)
         bar_percentage                    = 1.0f;

      /* Muting collapses the panel only when the speaker is available.
       * Keep the text fallback centered on a full-width panel. */
      if (mute && volume_icon)
         width = state->widget_height;
      if (video_info->widget_volume_position > RETRO_VIDEO_SCREEN_ANCHOR_TOP_LEFT)
      {
         unsigned right = video_width > width ? video_width - width : 0;
         unsigned bottom = video_height > state->widget_height
               ? video_height - state->widget_height : 0;
         switch (video_info->widget_volume_position)
         {
            case RETRO_VIDEO_SCREEN_ANCHOR_TOP:          x = right / 2; break;
            case RETRO_VIDEO_SCREEN_ANCHOR_TOP_RIGHT:    x = right; break;
            case RETRO_VIDEO_SCREEN_ANCHOR_LEFT:         y = bottom / 2; break;
            case RETRO_VIDEO_SCREEN_ANCHOR_RIGHT:        x = right; y = bottom / 2; break;
            case RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_LEFT:  y = bottom; break;
            case RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM:       x = right / 2; y = bottom; break;
            case RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT: x = right; y = bottom; break;
         }
      }
      /* Reserve the editor toolbar without changing the output viewport. */
      if (video_info->widget_volume_placing && y == 0)
         y = MIN(video_height / 12, video_height > state->widget_height
               ? video_height - state->widget_height : 0);
      bar_x += x;
      bar_y += y;
      volume_text_y += y;

      /* Backdrop */
      gfx_display_set_alpha(backdrop_orig, preview ? DEFAULT_BACKDROP : state->alpha);

      gfx_display_draw_quad(
            p_disp,
            userdata,
            VIDEO_SCALE_PACK(video_width, video_height),
            x, y,
            VIDEO_SCALE_PACK(width, state->widget_height),
            VIDEO_SCALE_PACK(video_width, video_height),
            backdrop_orig,
            NULL
            );

      /* Icon */
      if (volume_icon)
      {
         gfx_display_set_alpha(pure_white, text_alpha);

         gfx_display_blend_begin(dispctx, userdata);
         gfx_widgets_draw_icon(
               userdata,
               p_disp,
               VIDEO_SCALE_PACK(video_width, video_height),
               VIDEO_SCALE_PACK(icon_size, icon_size),
               volume_icon,
               x,
               y,
               0.0f, /* rad */
               1.0f, /* cos(rad)   = cos(0)  = 1.0f */
               0.0f, /* sine(rad)  = sine(0) = 0.0f */
               pure_white
               );
         gfx_display_blend_end(dispctx, userdata);
      }

      if (mute)
      {
         if (!GFX_SURFACE_HANDLE(icons[MENU_WIDGETS_ICON_VOLUME_MUTE]))
         {
            const char *text  = msg_hash_to_str(MSG_AUDIO_MUTED);
            gfx_widgets_draw_text(font_regular,
                  text,
                  x + width / 2,
                  y + state->widget_height / 2.0f
                  + font_regular->line_centre_offset,
                  VIDEO_SCALE_PACK(video_width, video_height),
                  text_color, TEXT_ALIGN_CENTER,
                  true);
         }
      }
      else
      {
         unsigned scale = video_info->widget_volume_height;
         unsigned rgb = video_info->widget_volume_color;
         unsigned split = bar_x + (unsigned)(bar_percentage * bar_width);
         unsigned radius, row = 0, extent = 0;
         if (scale && scale != 100)
         {
            unsigned h = MAX(1u, (bar_height * scale + 50) / 100);
            bar_y = bar_y + bar_height / 2 - h / 2;
            bar_height = h;
         }
         if (rgb != state->normal_rgb)
         {
            unsigned i;
            state->normal_rgb = rgb;
            for (i = 0; i < 16; i += 4)
            {
               state->bar_normal[i]     = HEX_R(rgb);
               state->bar_normal[i + 1] = HEX_G(rgb);
               state->bar_normal[i + 2] = HEX_B(rgb);
            }
         }
         gfx_display_set_alpha(bar_background, text_alpha);
         gfx_display_set_alpha(bar_foreground, text_alpha);

         /* Walk a quarter circle at pixel centers in doubled coordinates.
          * Merge equal insets and mirror the bands about the center. */
         radius = (MIN(bar_width, bar_height) / 2
               * video_info->widget_volume_rounding + 50) / 100;
         while (row < radius)
         {
            unsigned start = row;
            unsigned dy = 2 * (radius - row) - 1;
            unsigned dx = 2 * extent + 1;
            unsigned square = 4 * radius * radius;
            while (extent < radius && dx * dx + dy * dy <= square)
            {
               extent++;
               dx += 2;
            }
            if (extent == radius)
               break;
            do
            {
               row++;
               dy -= 2;
            } while (row < radius && dx * dx + dy * dy > square);
            volume_bar_band(p_disp, userdata, video_info->dims,
                  bar_x + radius - extent, bar_x + bar_width - radius + extent,
                  bar_y + start, row - start, split, bar_background, bar_foreground);
            volume_bar_band(p_disp, userdata, video_info->dims,
                  bar_x + radius - extent, bar_x + bar_width - radius + extent,
                  bar_y + bar_height - row, row - start, split, bar_background, bar_foreground);
         }
         if (bar_width && bar_height > 2 * row)
            volume_bar_band(p_disp, userdata, video_info->dims,
                  bar_x, bar_x + bar_width, bar_y + row, bar_height - 2 * row,
                  split, bar_background, bar_foreground);

         /* Text */
         gfx_widgets_draw_text(font_regular,
               preview ? msg_hash_to_str(MSG_WIDGET_PREVIEW) : state->db_label,
               x + width - MIN(padding, width), volume_text_y,
               VIDEO_SCALE_PACK(video_width, video_height),
               text_color_db,
               TEXT_ALIGN_RIGHT,
               false);

         gfx_widgets_draw_text(font_regular,
            preview ? sample->label : state->percent_label,
            bar_x, volume_text_y,
            VIDEO_SCALE_PACK(video_width, video_height),
            text_color,
            TEXT_ALIGN_LEFT,
            false);
      }
   }
}

static void gfx_widget_volume_timer_end(void *userdata)
{
   gfx_animation_ctx_entry_t entry;
   gfx_widget_volume_state_t *state = &p_w_volume_st;

   entry.cb             = NULL;
   entry.duration       = MSG_QUEUE_ANIMATION_DURATION;
   entry.easing_enum    = EASING_OUT_QUAD;
   entry.subject        = &state->alpha;
   entry.tag            = state->tag;
   entry.target_value   = 0.0f;
   entry.userdata       = NULL;

   gfx_animation_push_widget(&entry);

   entry.subject        = &state->text_alpha;

   gfx_animation_push_widget(&entry);
}

static void gfx_widget_volume_update_and_show_state(float new_volume, bool mute)
{
   gfx_timer_ctx_entry_t entry;
   gfx_widget_volume_state_t *state = &p_w_volume_st;

   gfx_animation_kill_widget_by_tag(&state->tag);

   /* The fade changes opacity only. Format once on the widget thread. */
   if (!mute)
   {
      state->percent = pow(10, new_volume / 20);
      snprintf(state->db_label, sizeof(state->db_label),
            new_volume >= 0 ? "+%.1f dB" : "%.1f dB", new_volume);
      snprintf(state->percent_label, sizeof(state->percent_label),
            "%d%%", (int)(state->percent * 100.0f));
   }
   state->alpha      = DEFAULT_BACKDROP;
   state->text_alpha = 1.0f;
   state->mute       = mute;

   entry.cb          = gfx_widget_volume_timer_end;
   entry.duration    = VOLUME_DURATION;
   entry.userdata    = NULL;

   gfx_animation_timer_start_widget(&state->timer, &entry);
}

void gfx_widget_volume_update_and_show(float new_volume, bool mute)
{
#ifdef RETRO_ATOMIC_HAS_64
   uint32_t bits;
   memcpy(&bits, &new_volume, sizeof(bits));
   retro_atomic_store_release_64(&volume_pending,
         ((int64_t)(mute ? 2 : 1) << 32) | bits);
#else
   struct volume_cmd *cmd = (struct volume_cmd*)malloc(sizeof(*cmd));
   if (!cmd)
      return;
   cmd->db   = new_volume;
   cmd->mute = mute;
   mpsc_stack_push(&volume_pending, &cmd->link);
#endif
}

#ifndef RETRO_ATOMIC_HAS_64
static void gfx_widget_volume_release(mpsc_stack_node_t *link)
{
   while (link)
   {
      mpsc_stack_node_t *next = link->next;
      free(link);
      link = next;
   }
}

#endif

static void gfx_widget_volume_iterate(void *user_data,
      unsigned dims, bool fullscreen,
      const char *dir_assets, char *font_path, bool is_threaded)
{
#ifdef RETRO_ATOMIC_HAS_64
   /* Avoid a read-modify-write on idle frames. Only iterate drains. */
   if (retro_atomic_load_relaxed_64(&volume_pending))
   {
      int64_t snapshot = retro_atomic_exchange_64(&volume_pending, 0);
      uint32_t bits = (uint32_t)snapshot;
      float db;
      memcpy(&db, &bits, sizeof(db));
      gfx_widget_volume_update_and_show_state(db, (snapshot >> 32) == 2);
   }
#else
   /* The stack is newest first. Each command is an absolute volume
    * and mute snapshot, so only the head can reach the next frame. */
   mpsc_stack_node_t *link = mpsc_stack_drain(&volume_pending);
   if (link)
   {
      const struct volume_cmd *cmd = (const struct volume_cmd*)link;
      gfx_widget_volume_update_and_show_state(cmd->db, cmd->mute);
      gfx_widget_volume_release(link);
   }
#endif
}

static void gfx_widget_volume_layout(
      void *data,
      bool is_threaded, const char *dir_assets, char *font_path)
{
   dispgfx_widget_t *p_dispwidget       = (dispgfx_widget_t*)data;
   gfx_widget_volume_state_t *state     = &p_w_volume_st;
   unsigned last_video_width            = VIDEO_SCALE_W(p_dispwidget->last_video_dims);
   gfx_widget_font_data_t *font_regular = &p_dispwidget->gfx_widget_fonts.regular;

   state->widget_height                 = font_regular->line_height * 4;
   state->widget_width                  = state->widget_height * 4;

   /* Volume widget cannot exceed screen width
    * > If it does, scale it down */
   if (state->widget_width > last_video_width)
   {
      state->widget_width  = last_video_width;
      state->widget_height = state->widget_width / 4;
   }
}

static void gfx_widget_volume_free(void)
{
   gfx_widget_volume_state_t *state     = &p_w_volume_st;
#ifdef RETRO_ATOMIC_HAS_64
   retro_atomic_store_release_64(&volume_pending, 0);
#else
   gfx_widget_volume_release(mpsc_stack_drain(&volume_pending));
#endif

   /* Kill all running animations */
   gfx_animation_kill_widget_by_tag(&state->tag);

   state->alpha = 0.0f;
}

static bool gfx_widget_volume_visible(void)
{
   gfx_widget_volume_state_t *state = &p_w_volume_st;
   return state->alpha > 0.0f;
}

const gfx_widget_t gfx_widget_volume = {
   NULL, /* init */
   gfx_widget_volume_free,
   NULL, /* context_reset */
   NULL, /* context_destroy */
   gfx_widget_volume_layout,
   gfx_widget_volume_iterate,
   gfx_widget_volume_frame,
   gfx_widget_volume_visible
};
