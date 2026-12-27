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

#include <compat/strl.h>
#include <string/stdstring.h>

#include "../gfx_display.h"
#include "../gfx_widgets.h"
#include <queues/mpsc_stack.h>

#include "../../cheevos/cheevos.h"

#include <limits.h>

#define CHEEVO_LBOARD_ARRAY_SIZE 4
#define CHEEVO_LBOARD_SCORE_SIZE 24 /* Includes the terminator. */
#define CHEEVO_CHALLENGE_ARRAY_SIZE 8

#define CHEEVO_LBOARD_DISPLAY_PADDING 3

#define CHEEVO_PROGRESS_TRACKER_DURATION 2000

struct leaderboard_display_info
{
   struct lbd_cmd *current;
   unsigned width;
   bool natural_spacing;
};

struct challenge_display_info
{
   unsigned id;
   gfx_surface_t *image;
   char badge_name[16];
   uint8_t hold;      /* see CHEEVO_BADGE_HOLD_FRAMES */
};

/* The tracker is shared by every achievement with measured progress,
 * and a game that advances two of them at once has it change hands
 * every few frames. The badges it has shown are therefore kept, a few
 * of them, so that going back to one costs nothing. */
#define CHEEVO_PROGRESS_TRACKER_BADGES 4

struct progress_tracker_badge
{
   gfx_surface_t *image; /* the tracker's to free; NULL: entry unused */
   unsigned last_used;
   char badge_name[16];
};

struct progress_tracker_info
{
   gfx_surface_t *image; /* one of badges[].image, or NULL: draw the placeholder */
   struct lbd_cmd *current;
   struct lbd_cmd *next;
   retro_time_t show_until;
   /* An update whose badge is not here yet. What is on screen - the
    * previous progress, or nothing - stays as it is until the badge
    * arrives, so neither the placeholder nor a gap is ever drawn for
    * a badge that is a few frames away. */
   uint8_t hold;      /* see CHEEVO_BADGE_HOLD_FRAMES; non-zero: an update waits */
   unsigned badge_tick;
   struct progress_tracker_badge badges[CHEEVO_PROGRESS_TRACKER_BADGES];
};

/* A badge on disk reaches the widget a few frames after it is asked
 * for: decoded by a task, uploaded by the video thread, never waited
 * on. Drawing the placeholder icon for those frames reads as a
 * flicker, so a challenge indicator that has just asked for its badge
 * is not drawn until the badge arrives, and a progress update whose
 * badge is new is not applied until it does - for at most this many
 * frames, and not at all when the badge is not coming soon (it is
 * being downloaded, or failed to load): then the placeholder is drawn
 * at once, as before. */
#define CHEEVO_BADGE_HOLD_FRAMES 30

#define CHEEVO_LBOARD_FIRST_FIXED_CHAR 0x2C /* ,-./0123456789: */
#define CHEEVO_LBOARD_LAST_FIXED_CHAR 0x3A

/* TODO: rename; this file handles all achievement tracker information, not just leaderboards */
/* Every mutation of this widget's state arrives from the cheevos
 * thread as a whole command node on the lock-free MPSC stack below,
 * and the draw thread's iterate drains and applies them in arrival
 * order. From then on the arrays, the progress tracker and the two
 * flags are draw-thread-only plain state: the frame renders and the
 * visibility test reads with no lock, and the badge texture fetches,
 * unloads and font-width queries all run on the draw thread, where
 * those calls belong. */
enum lbd_cmd_kind
{
   LBD_CMD_SET_TRACKER = 0,
   LBD_CMD_CLEAR_TRACKERS,
   LBD_CMD_SET_CHALLENGE,
   LBD_CMD_CLEAR_CHALLENGES,
   LBD_CMD_SET_PROGRESS,
   LBD_CMD_SET_DISCONNECT,
   LBD_CMD_SET_LOADING
};

struct lbd_cmd
{
   mpsc_stack_node_t link;  /* first: the stack's, from push to drain */
   union { unsigned id; unsigned width; } data;
   uint8_t  slot;
   uint8_t  len;
   uint8_t  kind;           /* enum lbd_cmd_kind */
   bool     has_value;      /* SET_*: payload present; the two flag
                             * kinds: the flag's value */
   char     value[32];      /* tracker display / challenge badge /
                             * progress text */
   char     badge[16];      /* SET_PROGRESS: the badge name */
};

static mpsc_stack_t lbd_pending;

/* Producers claim a record until the owner finishes using it. A tracker
 * can retain both its visible caption and a replacement awaiting a badge. */
/* Keep the original burst capacity even with all scores on screen. */
static struct lbd_cmd lbd_slots[8 + CHEEVO_LBOARD_ARRAY_SIZE];
static retro_atomic_int_t lbd_busy[ARRAY_SIZE(lbd_slots)];

static struct lbd_cmd *lbd_acquire(void)
{
   unsigned i;
   struct lbd_cmd *cmd;
   for (i = 0; i < ARRAY_SIZE(lbd_slots); i++)
      if (!retro_atomic_load_relaxed_int(&lbd_busy[i]) &&
          retro_atomic_cas_int(&lbd_busy[i], 0, 1))
      {
         lbd_slots[i].slot = (uint8_t)i;
         return &lbd_slots[i];
      }
   cmd = (struct lbd_cmd*)malloc(sizeof(*cmd));
   if (cmd)
      cmd->slot = UINT8_MAX;
   return cmd;
}

static void lbd_release(struct lbd_cmd *cmd)
{
   if (!cmd)
      return;
   if (cmd->slot == UINT8_MAX)
      free(cmd);
   else
      retro_atomic_store_release_int(&lbd_busy[cmd->slot], 0);
}

static void lbd_hide_progress(struct progress_tracker_info *tracker)
{
   lbd_release(tracker->current);
   lbd_release(tracker->next);
   tracker->current = NULL;
   tracker->next = NULL;
   tracker->image = NULL;
   tracker->hold = 0;
   tracker->show_until = 0;
}

struct gfx_widget_leaderboard_display_state
{
   uint32_t metrics_generation;
   struct leaderboard_display_info tracker_info[CHEEVO_LBOARD_ARRAY_SIZE];
   /* Samples borrow the font metrics, never the producer queue or badges. */
   struct leaderboard_display_info sample_row;
   struct lbd_cmd sample_score, sample_progress;
   struct challenge_display_info challenge_info[CHEEVO_CHALLENGE_ARRAY_SIZE];
   struct progress_tracker_info progress_tracker;
   unsigned tracker_count;
   unsigned challenge_count;
   uint16_t char_width[CHEEVO_LBOARD_LAST_FIXED_CHAR - CHEEVO_LBOARD_FIRST_FIXED_CHAR + 1];
   uint16_t fixed_char_width;
   unsigned status_width[2];
   uint32_t status_generation;
   uint16_t loading;
   bool disconnected;
};

typedef struct gfx_widget_leaderboard_display_state gfx_widget_leaderboard_display_state_t;

static gfx_widget_leaderboard_display_state_t p_w_leaderboard_display_st;

static bool gfx_widget_leaderboard_display_init(
      gfx_display_t *p_disp,
      gfx_animation_t *p_anim,
      bool video_is_threaded, bool fullscreen)
{
   gfx_widget_leaderboard_display_state_t *state =
      &p_w_leaderboard_display_st;
   memset(state, 0, sizeof(*state));
   mpsc_stack_init(&lbd_pending);

   return true;
}

static void gfx_widgets_clear_leaderboard_displays_state(void)
{
   gfx_widget_leaderboard_display_state_t *state = &p_w_leaderboard_display_st;
   while (state->tracker_count)
      lbd_release(state->tracker_info[--state->tracker_count].current);
}

static void gfx_widget_leaderboard_display_drop_tracker_badges(
      gfx_widget_leaderboard_display_state_t *state)
{
   unsigned i;
   for (i = 0; i < CHEEVO_PROGRESS_TRACKER_BADGES; i++)
   {
      gfx_surface_free(state->progress_tracker.badges[i].image);
      state->progress_tracker.badges[i].image         = NULL;
      state->progress_tracker.badges[i].badge_name[0] = '\0';
   }
   for (i = 0; i < state->challenge_count; i++)
   {
      gfx_surface_free(state->challenge_info[i].image);
      state->challenge_info[i].image = NULL;
   }
   lbd_hide_progress(&state->progress_tracker);
}

static void gfx_widget_leaderboard_display_free(void)
{
   gfx_widget_leaderboard_display_state_t *state = &p_w_leaderboard_display_st;

   mpsc_stack_node_t *link = mpsc_stack_drain(&lbd_pending);
   while (link)
   {
      struct lbd_cmd *cmd = (struct lbd_cmd *)link;
      link = link->next;
      lbd_release(cmd);
   }
   gfx_widget_leaderboard_display_drop_tracker_badges(state);
   gfx_widgets_clear_leaderboard_displays_state();
   state->challenge_count = 0;
}

static void gfx_widget_leaderboard_display_context_destroy(void)
{
   gfx_widget_leaderboard_display_state_t *state = &p_w_leaderboard_display_st;
   gfx_widget_leaderboard_display_drop_tracker_badges(state);
   gfx_widgets_clear_leaderboard_displays_state();
   state->fixed_char_width = 0;
   state->sample_row.current = NULL;
   state->sample_row.width = 0;
   state->challenge_count = 0;
}

/* Ask for a badge the indicator does not have yet, and count its
 * hold down: to nothing when there is no point in waiting any more. */
static void gfx_widget_leaderboard_display_poll_badge(gfx_surface_t **image,
      uint8_t *hold, const char *badge_name, bool locked,
      bool download_if_missing)
{
   bool pending = false;
   *image = rcheevos_get_badge_texture_ex(badge_name, locked,
         download_if_missing, &pending);
   if (*image || !pending)
      *hold = 0;
   else if (*hold)
      (*hold)--;
}

static gfx_surface_t *gfx_widget_progress_tracker_find_badge(
      struct progress_tracker_info *tracker, const char *badge_name)
{
   unsigned i;
   for (i = 0; i < CHEEVO_PROGRESS_TRACKER_BADGES; i++)
   {
      struct progress_tracker_badge *entry = &tracker->badges[i];
      if (entry->image && string_is_equal(entry->badge_name, badge_name))
      {
         entry->last_used = ++tracker->badge_tick;
         return entry->image;
      }
   }
   return NULL;
}

/* @image is the tracker's from here on. The least recently shown
 * badge makes room, never the one on screen. */
static void gfx_widget_progress_tracker_keep_badge(
      struct progress_tracker_info *tracker, const char *badge_name,
      gfx_surface_t *image)
{
   unsigned i;
   struct progress_tracker_badge *victim = NULL;
   for (i = 0; i < CHEEVO_PROGRESS_TRACKER_BADGES; i++)
   {
      struct progress_tracker_badge *entry = &tracker->badges[i];
      if (!entry->image)
      {
         victim = entry;
         break;
      }
      if (entry->image == tracker->image)
         continue;
      if (!victim || entry->last_used < victim->last_used)
         victim = entry;
   }
   gfx_surface_free(victim->image);
   victim->image     = image;
   victim->last_used = ++tracker->badge_tick;
   strlcpy(victim->badge_name, badge_name, sizeof(victim->badge_name));
}

/* The waiting update goes on screen, with @image or the placeholder. */
static void gfx_widget_progress_tracker_commit(
      struct progress_tracker_info *tracker, gfx_surface_t *image,
      retro_time_t now)
{
   tracker->image      = image;
   lbd_release(tracker->current);
   tracker->current    = tracker->next;
   tracker->next       = NULL;
   tracker->hold       = 0;
   tracker->show_until = now + CHEEVO_PROGRESS_TRACKER_DURATION * 1000;
}

/* Ask for the badge of whichever the tracker is short of: the waiting
 * update's, else the one on screen with the placeholder. */
static void gfx_widget_progress_tracker_poll(
      struct progress_tracker_info *tracker, retro_time_t now,
      bool download_if_missing)
{
   gfx_surface_t *image = NULL;

   if (tracker->hold)
   {
      gfx_widget_leaderboard_display_poll_badge(&image, &tracker->hold,
            tracker->next->badge, true, download_if_missing);
      if (image)
         gfx_widget_progress_tracker_keep_badge(tracker,
               tracker->next->badge, image);
      if (!tracker->hold)
         gfx_widget_progress_tracker_commit(tracker, image, now);
   }
   else if (tracker->show_until && !tracker->image)
   {
      uint8_t hold = 0;
      gfx_widget_leaderboard_display_poll_badge(&image, &hold,
            tracker->current->badge, true, false);
      if (image)
      {
         gfx_widget_progress_tracker_keep_badge(tracker,
               tracker->current->badge, image);
         tracker->image = image;
      }
   }
}

static unsigned lbd_left(unsigned column, unsigned width, unsigned size, unsigned margin)
{
   if (width <= size)
      return 0;
   if (column == 1)
      return (width - size) / 2;
   margin = MIN(margin, width - size);
   return column == 0 ? margin : width - size - margin;
}

static unsigned lbd_row_y(unsigned *cursor, bool top, unsigned size, unsigned margin)
{
   unsigned y;
   if (!top)
   {
      *cursor = *cursor > size + margin ? *cursor - size - margin : 0;
      return *cursor;
   }
   y = *cursor + margin;
   *cursor = y + size;
   return y;
}

static void lbd_invalidate_metrics(gfx_widget_leaderboard_display_state_t *state)
{
   unsigned i;
   state->fixed_char_width = 0;
   state->sample_row.width = 0;
   state->sample_progress.data.width = UINT_MAX;
   for (i = 0; i < state->tracker_count; i++)
      state->tracker_info[i].width = 0;
   if (state->progress_tracker.current)
      state->progress_tracker.current->data.width = UINT_MAX;
}

static void lbd_measure_score(gfx_widget_leaderboard_display_state_t *state,
      struct leaderboard_display_info *row, const gfx_widget_font_data_t *font)
{
   const char *ptr = row->current->value;
   unsigned i;
   if (!state->fixed_char_width)
   {
      char glyph[2] = {0};
      for (i = 0; i < ARRAY_SIZE(state->char_width); i++)
      {
         int width;
         glyph[0] = (char)(CHEEVO_LBOARD_FIRST_FIXED_CHAR + i);
         width = font_driver_get_message_width(font->font, glyph, 1, 1);
         state->char_width[i] = (uint16_t)MAX(0, width);
         state->fixed_char_width = MAX(state->fixed_char_width, state->char_width[i]);
      }
   }
   row->width = CHEEVO_LBOARD_DISPLAY_PADDING * 2;
   row->natural_spacing = state->fixed_char_width != 0;
   while (*ptr)
   {
      const char c = *ptr++;
      unsigned advance = state->fixed_char_width;
      if (c < CHEEVO_LBOARD_FIRST_FIXED_CHAR || c > CHEEVO_LBOARD_LAST_FIXED_CHAR)
         row->natural_spacing = false;
      else
      {
         unsigned width = state->char_width[c - CHEEVO_LBOARD_FIRST_FIXED_CHAR];
         if (c < '0' || c > '9')
            advance = width;
         else if (width != advance)
            row->natural_spacing = false;
      }
      row->width += advance;
   }
}

static void gfx_widget_leaderboard_display_frame(void* data, void* userdata)
{
   gfx_widget_leaderboard_display_state_t *state = &p_w_leaderboard_display_st;

   const video_frame_info_t *video_info = (const video_frame_info_t*)data;
   bool preview = video_info->widget_tracker_preview;

   /* if there's nothing to display, just bail */
   if (!preview && state->tracker_count == 0 &&
       state->challenge_count == 0 &&
       state->progress_tracker.show_until == 0 &&
       state->progress_tracker.hold == 0 &&
       !state->loading &&
       !state->disconnected)
      return;


   {
      unsigned i, x;
      dispgfx_widget_t         *p_dispwidget = (dispgfx_widget_t*)userdata;
      gfx_display_t *p_disp                  = (gfx_display_t*)video_info->disp_userdata;
      const unsigned video_width             = VIDEO_SCALE_W(video_info->dims);
      const unsigned video_height            = VIDEO_SCALE_H(video_info->dims);
      const unsigned spacing                 = MIN(video_width, video_height) / 64;
      const unsigned widget_height           = p_dispwidget->gfx_widget_fonts.regular.line_height + (CHEEVO_LBOARD_DISPLAY_PADDING - 1) * 2;
      const unsigned anchor = video_info->widget_tracker_position;
      const unsigned column = anchor % 3;
      const bool top = anchor < 3;
      const uint32_t score_color = (video_info->widget_tracker_score_color << 8) | 255;
      const unsigned count = preview ? 1 : state->tracker_count;
      unsigned cursor = top ? (preview ? MAX(18u, video_height / 12) : 0) : video_height;
      unsigned y;
      char buffer[2] = "0";
      const char* ptr;
      float char_x, char_y;

      gfx_display_set_alpha(p_dispwidget->backdrop_orig, DEFAULT_BACKDROP);

      if (state->metrics_generation != p_dispwidget->gfx_widget_fonts.regular.metrics_generation)
      {
         state->metrics_generation = p_dispwidget->gfx_widget_fonts.regular.metrics_generation;
         lbd_invalidate_metrics(state);
      }

      if (preview && !state->sample_row.current)
      {
         state->sample_score.len = (uint8_t)strlcpy(state->sample_score.value,
               "01:23.45", sizeof(state->sample_score.value));
         state->sample_progress.len = (uint8_t)strlcpy(state->sample_progress.value,
               "7/10", sizeof(state->sample_progress.value));
         state->sample_progress.data.width = UINT_MAX;
         state->sample_row.current = &state->sample_score;
      }
      for (i = 0; i < count; ++i)
      {
         struct leaderboard_display_info *row = preview ? &state->sample_row : &state->tracker_info[i];
         unsigned widget_width;
         if (!row->width)
            lbd_measure_score(state, row, &p_dispwidget->gfx_widget_fonts.regular);
         widget_width = row->width;
         x = lbd_left(column, video_width, widget_width, spacing);
         y = lbd_row_y(&cursor, top, widget_height, spacing);

         /* Backdrop */
         gfx_display_draw_quad(
               p_disp,
               video_info->userdata,
               VIDEO_SCALE_PACK(video_width, video_height),
               (int)x, (int)y, VIDEO_SCALE_PACK(widget_width, widget_height),
               VIDEO_SCALE_PACK(video_width, video_height),
               p_dispwidget->backdrop_orig,
               NULL);

         /* Text */
         char_x = (float)(x + CHEEVO_LBOARD_DISPLAY_PADDING);
         char_y = (float)(y + widget_height - (CHEEVO_LBOARD_DISPLAY_PADDING - 1)
               - p_dispwidget->gfx_widget_fonts.regular.line_descender);

         ptr = row->current->value;
         /* Tabular digits already occupy the intended cells. Keep the
          * original per-glyph centering for proportional digits. */
         if (row->natural_spacing)
         {
            gfx_widgets_draw_text_len(&p_dispwidget->gfx_widget_fonts.regular,
                  ptr, row->current->len, char_x, char_y, video_info->dims,
                  score_color, TEXT_ALIGN_LEFT, true);
            continue;
         }
         while (*ptr)
         {
            float next_char_x = char_x + state->fixed_char_width;
            const char c = *ptr++;
            if (c >= CHEEVO_LBOARD_FIRST_FIXED_CHAR && c <= CHEEVO_LBOARD_LAST_FIXED_CHAR)
            {
               unsigned char_width = state->char_width[c - CHEEVO_LBOARD_FIRST_FIXED_CHAR];
               if (c >= '0' && c <= '9')
               {
                  float padding = (float)(state->fixed_char_width - char_width) / 2.0;
                  char_x += padding;
               }
               else
                  next_char_x = char_x + char_width;
            }

            buffer[0] = c;
            gfx_widgets_draw_text_len(&p_dispwidget->gfx_widget_fonts.regular,
                  buffer, 1, char_x, char_y,
                  VIDEO_SCALE_PACK(video_width, video_height),
                  score_color, TEXT_ALIGN_LEFT, true);

            char_x = next_char_x;
         }
      }

      if (!preview && state->challenge_count)
      {
         const unsigned widget_size = spacing * 4;

         const unsigned step = widget_size + spacing;
         const unsigned group = state->challenge_count * step - spacing;
         const unsigned left = lbd_left(column, video_width, group, spacing);
         y = lbd_row_y(&cursor, top, widget_size, spacing);

         for (i = 0; i < state->challenge_count; ++i)
         {
            unsigned index = column == 0 ? i : state->challenge_count - 1 - i;
            x = left + index * step;

            if (!state->challenge_info[i].image)
            {
               gfx_widget_leaderboard_display_poll_badge(
                     &state->challenge_info[i].image,
                     &state->challenge_info[i].hold,
                     state->challenge_info[i].badge_name, false, false);
               /* its place is kept, so its neighbours do not move */
               if (state->challenge_info[i].hold)
                  continue;
            }

            if (!state->challenge_info[i].image)
            {
               /* default icon */
               if (GFX_SURFACE_HANDLE(p_dispwidget->gfx_widgets_icons_textures[
                     MENU_WIDGETS_ICON_ACHIEVEMENT]))
               {
                  gfx_display_ctx_driver_t* dispctx = p_disp->dispctx;
                  gfx_display_blend_begin(dispctx, video_info->userdata);

                  gfx_widgets_draw_icon(
                        video_info->userdata,
                        p_disp,
                        VIDEO_SCALE_PACK(video_width, video_height),
                        VIDEO_SCALE_PACK(widget_size, widget_size),
                        GFX_SURFACE_HANDLE(p_dispwidget->gfx_widgets_icons_textures[
                              MENU_WIDGETS_ICON_ACHIEVEMENT]),
                        x,
                        y,
                        0.0f, /* rad */
                        1.0f, /* cos(rad)   = cos(0)  = 1.0f */
                        0.0f, /* sine(rad)  = sine(0) = 0.0f */
                        p_dispwidget->pure_white);

                  gfx_display_blend_end(dispctx, video_info->userdata);
               }
            }
            else
            {
               /* achievement badge */
               gfx_display_ctx_driver_t* dispctx = p_disp->dispctx;
               gfx_display_blend_begin(dispctx, video_info->userdata);

               gfx_widgets_draw_icon(
                     video_info->userdata,
                     p_disp,
                     VIDEO_SCALE_PACK(video_width, video_height),
                     VIDEO_SCALE_PACK(widget_size, widget_size),
                     GFX_SURFACE_HANDLE(state->challenge_info[i].image),
                     x,
                     y,
                     0.0f, /* rad */
                     1.0f, /* cos(rad)   = cos(0)  = 1.0f */
                     0.0f, /* sine(rad)  = sine(0) = 0.0f */
                     p_dispwidget->pure_white);

               gfx_display_blend_end(dispctx, video_info->userdata);
            }
         }
      }

      if (preview || state->progress_tracker.show_until
            || state->progress_tracker.hold)
      {
         retro_time_t now = video_info->frame_time;

         if (!preview)
            gfx_widget_progress_tracker_poll(&state->progress_tracker, now, false);

         if (!preview && !state->progress_tracker.show_until)
         {
            /* first update, its badge a few frames away: nothing yet */
         }
         else if (!preview && now >= state->progress_tracker.show_until
               /* not while an update waits: it restarts the clock */
               && !state->progress_tracker.hold)
         {
            /* A queued hide could overtake a new producer update. */
            lbd_hide_progress(&state->progress_tracker);
         }
         else
         {
            const unsigned image_size = spacing * 4;
            const unsigned tracker_height = image_size + spacing;
            struct lbd_cmd *current = preview ? &state->sample_progress : state->progress_tracker.current;
            unsigned tracker_width;
            if (current->data.width == UINT_MAX)
            {
               int width = font_driver_get_message_width(p_dispwidget->gfx_widget_fonts.regular.font,
                     current->value, current->len, 1);
               current->data.width = width > 0 ? (unsigned)width : 0;
            }
            tracker_width = current->data.width + image_size + spacing * 2;
            x = lbd_left(column, video_width, tracker_width, spacing);
            y = lbd_row_y(&cursor, top, tracker_height, spacing);

            /* Backdrop */
            gfx_display_draw_quad(
                  p_disp,
                  video_info->userdata,
                  VIDEO_SCALE_PACK(video_width, video_height),
                  (int)x, (int)y, VIDEO_SCALE_PACK(tracker_width,
                        tracker_height),
                  VIDEO_SCALE_PACK(video_width, video_height),
                  p_dispwidget->backdrop_orig,
                  NULL);

            x += spacing / 2;
            y += spacing / 2;

            if (preview || !state->progress_tracker.image)
            {
               /* default icon */
               if (GFX_SURFACE_HANDLE(p_dispwidget->gfx_widgets_icons_textures[
                     MENU_WIDGETS_ICON_ACHIEVEMENT]))
               {
                  gfx_display_ctx_driver_t* dispctx = p_disp->dispctx;
                  gfx_display_blend_begin(dispctx, video_info->userdata);

                  gfx_widgets_draw_icon(
                        video_info->userdata,
                        p_disp,
                        VIDEO_SCALE_PACK(video_width, video_height),
                        VIDEO_SCALE_PACK(image_size, image_size),
                        GFX_SURFACE_HANDLE(p_dispwidget->gfx_widgets_icons_textures[
                              MENU_WIDGETS_ICON_ACHIEVEMENT]),
                        x,
                        y,
                        0.0f, /* rad */
                        1.0f, /* cos(rad)   = cos(0)  = 1.0f */
                        0.0f, /* sine(rad)  = sine(0) = 0.0f */
                        p_dispwidget->pure_white);

                  gfx_display_blend_end(dispctx, video_info->userdata);
               }
            }
            else
            {
               /* achievement badge */
               gfx_display_ctx_driver_t* dispctx = p_disp->dispctx;
               gfx_display_blend_begin(dispctx, video_info->userdata);

               gfx_widgets_draw_icon(
                     video_info->userdata,
                     p_disp,
                     VIDEO_SCALE_PACK(video_width, video_height),
                     VIDEO_SCALE_PACK(image_size, image_size),
                     GFX_SURFACE_HANDLE(state->progress_tracker.image),
                     x,
                     y,
                     0.0f, /* rad */
                     1.0f, /* cos(rad)   = cos(0)  = 1.0f */
                     0.0f, /* sine(rad)  = sine(0) = 0.0f */
                     p_dispwidget->pure_white);

               gfx_display_blend_end(dispctx, video_info->userdata);
            }

            x += image_size + spacing;
            y = (float)y + image_size / 2 + p_dispwidget->gfx_widget_fonts.regular.line_height / 2 - p_dispwidget->gfx_widget_fonts.regular.line_descender;
            gfx_widgets_draw_text_len(&p_dispwidget->gfx_widget_fonts.regular,
                  current->value, current->len, x, y, video_info->dims,
                  (video_info->widget_tracker_progress_color << 8) | 255, TEXT_ALIGN_LEFT, true);
         }
      }

      if (!preview && (state->disconnected || state->loading))
      {
         static const char loading_text[][7] = { "RA ", "RA .", "RA ..", "RA ..." };
         const gfx_widget_font_data_t *font = &p_dispwidget->gfx_widget_fonts.msg_queue;
         unsigned index = state->disconnected ? 1 : 0;
         unsigned dots = state->loading ? (state->loading - 1) >> 5 : 0;
         const char *disconnected_text = index ? "! RA !" : loading_text[dots];
         unsigned disconnect_widget_width;
         const unsigned disconnect_widget_height =
            font->line_height + (CHEEVO_LBOARD_DISPLAY_PADDING - 1) * 2;

         if (state->status_generation != font->metrics_generation)
         {
            state->status_width[0] = state->status_width[1] = 0;
            state->status_generation = font->metrics_generation;
         }
         if (!state->status_width[index])
         {
            int width = font_driver_get_message_width(font->font,
                  index ? "! RA !" : loading_text[3], 6, 1);
            state->status_width[index] = MAX(width, 0) + CHEEVO_LBOARD_DISPLAY_PADDING * 2;
         }
         disconnect_widget_width = state->status_width[index];
         x = lbd_left(column, video_width, disconnect_widget_width, spacing);
         y = lbd_row_y(&cursor, top, disconnect_widget_height, spacing);

         if (state->loading)
            state->loading = (state->loading & 127) + 1;

         /* Backdrop */
         gfx_display_draw_quad(
            p_disp,
            video_info->userdata,
            VIDEO_SCALE_PACK(video_width, video_height),
            (int)x, (int)y, VIDEO_SCALE_PACK(disconnect_widget_width,
                  disconnect_widget_height),
            VIDEO_SCALE_PACK(video_width, video_height),
            p_dispwidget->backdrop_orig,
            NULL);

         /* Text */
         char_x = (float)(x + CHEEVO_LBOARD_DISPLAY_PADDING);
         char_y = (float)(y + disconnect_widget_height - (CHEEVO_LBOARD_DISPLAY_PADDING - 1)
            - p_dispwidget->gfx_widget_fonts.msg_queue.line_descender);

         gfx_widgets_draw_text_len(&p_dispwidget->gfx_widget_fonts.msg_queue,
            disconnected_text, index ? 6 : 3 + dots, char_x, char_y,
            VIDEO_SCALE_PACK(video_width, video_height),
            TEXT_COLOR_INFO, TEXT_ALIGN_LEFT, true);
      }
   }

}

static void lbd_push(uint8_t kind, unsigned id,
      const char *value, const char *badge, bool flag)
{
   struct lbd_cmd *cmd = lbd_acquire();
   if (!cmd)
      return;
   cmd->kind      = kind;
   cmd->data.id   = id;
   cmd->has_value = value ? true : flag;
   cmd->value[0]  = '\0';
   cmd->badge[0]  = '\0';
   if (value)
   {
      size_t capacity = kind == LBD_CMD_SET_TRACKER
            ? CHEEVO_LBOARD_SCORE_SIZE : sizeof(cmd->value);
      size_t len = strlcpy(cmd->value, value, capacity);
      cmd->len = (uint8_t)MIN(len, capacity - 1);
   }
   if (badge)
      strlcpy(cmd->badge, badge, sizeof(cmd->badge));
   mpsc_stack_push(&lbd_pending, &cmd->link);
}

/* The seven producers below run on the cheevos thread and touch only
 * the command stack; no widget-state lock is involved. */
void gfx_widgets_clear_leaderboard_displays(void)
{
   lbd_push(LBD_CMD_CLEAR_TRACKERS, 0, NULL, NULL, false);
}

/* Keep the command itself until replacement or removal. Width is
 * resolved only for the final update that reaches a frame. */
static void gfx_widgets_set_leaderboard_display_state(struct lbd_cmd *cmd)
{
   gfx_widget_leaderboard_display_state_t *state = &p_w_leaderboard_display_st;
   struct leaderboard_display_info *rows = state->tracker_info;
   unsigned i;
   for (i = 0; i < state->tracker_count; i++)
      if (rows[i].current->data.id == cmd->data.id)
         break;

   if (i < state->tracker_count)
   {
      lbd_release(rows[i].current);
      if (!cmd->has_value)
      {
         state->tracker_count--;
         if (i < state->tracker_count)
            memmove(&rows[i], &rows[i + 1], (state->tracker_count - i) * sizeof(*rows));
         lbd_release(cmd);
         return;
      }
   }
   else if (!cmd->has_value || i == ARRAY_SIZE(state->tracker_info))
   {
      lbd_release(cmd);
      return;
   }
   else
      state->tracker_count++;

   rows[i].current = cmd;
   rows[i].width = 0;
}

void gfx_widgets_set_leaderboard_display(unsigned id, const char* value)
{
   lbd_push(LBD_CMD_SET_TRACKER, id, value, NULL, false);
}

static void gfx_widgets_clear_challenge_displays_state(void)
{
   unsigned i;
   gfx_widget_leaderboard_display_state_t* state = &p_w_leaderboard_display_st;

   for (i = 0; i < state->challenge_count; i++)
   {
      gfx_surface_free(state->challenge_info[i].image);
      state->challenge_info[i].image = NULL;
   }
   state->challenge_count = 0;
}

void gfx_widgets_clear_challenge_displays(void)
{
   lbd_push(LBD_CMD_CLEAR_CHALLENGES, 0, NULL, NULL, false);
}

static void gfx_widgets_set_challenge_display_state(unsigned id, const char* badge)
{
   unsigned i;
   gfx_widget_leaderboard_display_state_t* state = &p_w_leaderboard_display_st;

   /* Draw-thread applier: the badge texture fetch runs here, on the
    * thread the video driver expects it from. */
   gfx_surface_t *old_badge = NULL;


   for (i = 0; i < state->challenge_count; ++i)
   {
      if (state->challenge_info[i].id == id)
         break;
   }

   if (i < CHEEVO_CHALLENGE_ARRAY_SIZE)
   {
      if (badge == NULL)
      {
         /* hide indicator */
         if (i < state->challenge_count)
         {
            old_badge = state->challenge_info[i].image;

            --state->challenge_count;
            if (i < state->challenge_count)
            {
               /* Multi-element downward shift - regions overlap,
                * so memcpy is undefined here */
               memmove(&state->challenge_info[i], &state->challenge_info[i + 1],
                  (state->challenge_count - i) * sizeof(state->challenge_info[i]));
            }

            state->challenge_info[state->challenge_count].image = NULL;
         }
      }
      else
      {
         /* show indicator */
         if (i == state->challenge_count)
         {
            /* new indicator, assign id */
            state->challenge_info[i].image = NULL;
            state->challenge_info[state->challenge_count++].id = id;
         }
         else if (state->challenge_info[i].image)
         {
            if (!string_is_equal(state->challenge_info[i].badge_name, badge))
            {
               /* existing indicator, different image. discard and replace */
               old_badge = state->challenge_info[i].image;
               state->challenge_info[i].image = NULL;
            }
         }

         if (!state->challenge_info[i].image)
         {
            strlcpy(state->challenge_info[i].badge_name, badge, sizeof(state->challenge_info[i].badge_name));
            state->challenge_info[i].hold = CHEEVO_BADGE_HOLD_FRAMES;
            gfx_widget_leaderboard_display_poll_badge(
                  &state->challenge_info[i].image,
                  &state->challenge_info[i].hold,
                  state->challenge_info[i].badge_name, false, true);
         }
      }
   }


   gfx_surface_free(old_badge);
}

void gfx_widgets_set_challenge_display(unsigned id, const char* badge)
{
   lbd_push(LBD_CMD_SET_CHALLENGE, id, badge, NULL, false);
}

/* Applier, draw thread: the badge fetch, the font width and the
 * texture unloads all belong to this thread. */
static void gfx_widget_set_achievement_progress_state(struct lbd_cmd *cmd)
{
   gfx_widget_leaderboard_display_state_t *state = &p_w_leaderboard_display_st;
   struct progress_tracker_info *tracker = &state->progress_tracker;
   const retro_time_t now = anim_widgets_get_ptr()->cur_time;
   gfx_surface_t *image = gfx_widget_progress_tracker_find_badge(tracker, cmd->badge);

   lbd_release(tracker->next);
   tracker->next = cmd;
   cmd->data.width = UINT_MAX;
   if (image)
      gfx_widget_progress_tracker_commit(tracker, image, now);
   else
   {
      tracker->hold = CHEEVO_BADGE_HOLD_FRAMES;
      gfx_widget_progress_tracker_poll(tracker, now, true);
   }
}

void gfx_widget_set_achievement_progress(const char* badge, const char* progress)
{
   lbd_push(LBD_CMD_SET_PROGRESS, 0, badge ? progress : NULL, badge, false);
}

static void gfx_widget_set_cheevos_disconnect_state(bool value)
{
   gfx_widget_leaderboard_display_state_t* state = &p_w_leaderboard_display_st;
   state->disconnected = value;
}

void gfx_widget_set_cheevos_disconnect(bool value)
{
   lbd_push(LBD_CMD_SET_DISCONNECT, 0, NULL, NULL, value);
}

static void gfx_widget_set_cheevos_set_loading_state(bool value)
{
   gfx_widget_leaderboard_display_state_t* state = &p_w_leaderboard_display_st;
   state->loading = value ? 1 : 0;
}

void gfx_widget_set_cheevos_set_loading(bool value)
{
   lbd_push(LBD_CMD_SET_LOADING, 0, NULL, NULL, value);
}


static void gfx_widget_leaderboard_display_iterate(void *user_data,
      unsigned dims, bool fullscreen,
      const char *dir_assets, char *font_path, bool is_threaded)
{
   mpsc_stack_node_t *link;
   if (mpsc_stack_empty(&lbd_pending))
      return;
   link = mpsc_stack_reverse(mpsc_stack_drain(&lbd_pending));

   while (link)
   {
      struct lbd_cmd *cmd = (struct lbd_cmd *)link;
      link = link->next;

      switch (cmd->kind)
      {
         case LBD_CMD_SET_TRACKER:
            gfx_widgets_set_leaderboard_display_state(cmd);
            continue; /* transferred or released */
         case LBD_CMD_CLEAR_TRACKERS:
            gfx_widgets_clear_leaderboard_displays_state();
            break;
         case LBD_CMD_SET_CHALLENGE:
            gfx_widgets_set_challenge_display_state(cmd->data.id,
                  cmd->has_value ? cmd->value : NULL);
            break;
         case LBD_CMD_CLEAR_CHALLENGES:
            gfx_widgets_clear_challenge_displays_state();
            break;
         case LBD_CMD_SET_PROGRESS:
            if (cmd->has_value)
            {
               gfx_widget_set_achievement_progress_state(cmd);
               continue; /* retained until replaced, hidden or expired */
            }
            lbd_hide_progress(&p_w_leaderboard_display_st.progress_tracker);
            break;
         case LBD_CMD_SET_DISCONNECT:
            gfx_widget_set_cheevos_disconnect_state(cmd->has_value);
            break;
         case LBD_CMD_SET_LOADING:
            gfx_widget_set_cheevos_set_loading_state(cmd->has_value);
            break;
      }
      lbd_release(cmd);
   }
}

static void gfx_widget_leaderboard_display_layout(void *data, bool is_threaded,
      const char *dir_assets, char *font_path)
{
   gfx_widget_leaderboard_display_state_t *state = &p_w_leaderboard_display_st;
   lbd_invalidate_metrics(state);
   state->status_width[0] = state->status_width[1] = 0;
}

static bool gfx_widget_leaderboard_display_visible(void)
{
   gfx_widget_leaderboard_display_state_t *state =
      &p_w_leaderboard_display_st;
   return state->tracker_count != 0
      || state->challenge_count != 0
      || state->progress_tracker.show_until != 0
      || state->progress_tracker.hold != 0
      || state->loading
      || state->disconnected;
}

const gfx_widget_t gfx_widget_leaderboard_display = {
   &gfx_widget_leaderboard_display_init,
   &gfx_widget_leaderboard_display_free,
   NULL, /* context_reset*/
   &gfx_widget_leaderboard_display_context_destroy,
   &gfx_widget_leaderboard_display_layout,
   &gfx_widget_leaderboard_display_iterate,
   &gfx_widget_leaderboard_display_frame,
   &gfx_widget_leaderboard_display_visible
};
