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
#include <encodings/utf.h>
#include <string/stdstring.h>
#include <queues/mpsc_stack.h>

#include "../gfx_widgets.h"
#include "../gfx_animation.h"
#include "../gfx_display.h"

#define GENERIC_MESSAGE_FADE_DURATION MSG_QUEUE_ANIMATION_DURATION

/* A change from any thread, applied by the widgets' owner in
 * iterate() */
enum generic_message_cmd_kind
{
   GENERIC_MESSAGE_CMD_SET = 0,
   GENERIC_MESSAGE_CMD_FIXED,
   GENERIC_MESSAGE_CMD_PROGRESS
};

struct generic_message_cmd
{
   mpsc_stack_node_t link;  /* first: the stack's, from push to drain */
   unsigned duration;
   uint8_t  kind;           /* enum generic_message_cmd_kind */
   size_t   len;
};

/* Only fixed messages carry decoration. The owned text (message,
 * progress label or shader name) follows the appropriate header. */
struct generic_message_fixed_cmd
{
   struct generic_message_cmd base;
   char prefix[64];
   char suffix[8];
   char slot[32];
};

/* Widget state */

enum gfx_widget_generic_message_status
{
   GFX_WIDGET_GENERIC_MESSAGE_IDLE = 0,
   GFX_WIDGET_GENERIC_MESSAGE_SLIDE_IN,
   GFX_WIDGET_GENERIC_MESSAGE_FADE_IN,
   GFX_WIDGET_GENERIC_MESSAGE_WAIT,
   GFX_WIDGET_GENERIC_MESSAGE_FADE_OUT
};

struct gfx_widget_generic_message_state
{
   unsigned bg_min_width;
   unsigned bg_width;
   unsigned bg_height;
   unsigned frame_width;
   unsigned text_padding;
   unsigned text_color;

   unsigned message_duration;

   float timer;   /* float alignment */

   float bg_x;
   float bg_y_start;
   float bg_y_end;
   float text_x;
   float text_y_start;
   float text_y_end;

   float alpha;

   float bg_color[16];
   float frame_color[16];

   size_t message_len;

   enum gfx_widget_generic_message_status status;

   char message[512];
   char progress[32];
   /* Own the last fixed command for progress updates and relayout. */
   struct generic_message_fixed_cmd *fixed;
   uint8_t progress_len;
   bool message_updated;
};

typedef struct gfx_widget_generic_message_state gfx_widget_generic_message_state_t;

static gfx_widget_generic_message_state_t p_w_generic_message_st = {

   0,                                  /* bg_min_width */
   0,                                  /* bg_width */
   0,                                  /* bg_height */
   0,                                  /* frame_width */
   0,                                  /* text_padding */
   TEXT_COLOR_INFO,                    /* text_color */

   0,                                  /* message_duration */

   0.0f,                               /* timer */

   0.0f,                               /* bg_x */
   0.0f,                               /* bg_y_start */
   0.0f,                               /* bg_y_end */
   0.0f,                               /* text_x */
   0.0f,                               /* text_y_start */
   0.0f,                               /* text_y_end */

   0.0f,                               /* alpha */

   COLOR_HEX_TO_FLOAT(BG_COLOR_DEFAULT, 1.0f), /* bg_color */
   COLOR_HEX_TO_FLOAT(BG_COLOR_DEFAULT, 0.0f), /* frame_color */
  
   0,                                  /* message_len */

   GFX_WIDGET_GENERIC_MESSAGE_IDLE,    /* status */

   {'\0'},                             /* message */
   {'\0'},                             /* progress */
   NULL,                               /* fixed */
   0,                                  /* progress_len */
   false                               /* message_updated */
};

/* Utilities */

static void gfx_widget_generic_message_reset(bool cancel_pending)
{
   gfx_widget_generic_message_state_t *state = &p_w_generic_message_st;
   uintptr_t alpha_tag                       = (uintptr_t)&state->alpha;
   uintptr_t timer_tag                       = (uintptr_t)&state->timer;

   /* Kill any existing timers/animations */
   gfx_animation_kill_widget_by_tag(&timer_tag);
   gfx_animation_kill_widget_by_tag(&alpha_tag);

   /* Reset status */
   state->status             = GFX_WIDGET_GENERIC_MESSAGE_IDLE;
   if (cancel_pending)
      state->message_updated = false;
}

/* Keep the prefix in place while fitting the name. Truncate the
 * name and then the suffix at the same byte boundary as strlcat. */
static void gfx_widget_generic_message_build_fixed(
      gfx_widget_generic_message_state_t *state,
      size_t offset, const char *name, const char *end, size_t suffix_len)
{
   size_t room = sizeof(state->message) - offset - 1;
   size_t len  = end - name;
   if (len > room)
      len = room;
   memcpy(state->message + offset, name, len);
   offset += len;
   room   -= len;
   if (suffix_len > room)
      suffix_len = room;
   memcpy(state->message + offset, state->fixed->suffix, suffix_len);
   state->message_len = offset + suffix_len;
   state->message[state->message_len] = '\0';
}

/* Fixed layout: constant box, left-aligned message and a reserved
 * label slot, so the text stays put between shader messages. The
 * name is cut from the left until the message fits. */
static void gfx_widget_generic_message_layout_fixed(
      gfx_widget_generic_message_state_t *state,
      dispgfx_widget_t *p_dispwidget)
{
   const char *name = (const char*)(state->fixed + 1);
   const char *end = name + state->fixed->base.len;
   size_t suffix_len = strlen(state->fixed->suffix);
   size_t offset = strlen(state->fixed->prefix);
   unsigned area;
   int text_width;
   unsigned slot_width                    = 0;
   gfx_widget_font_data_t *font_msg_queue = &p_dispwidget->gfx_widget_fonts.msg_queue;
   unsigned last_video_width              = VIDEO_SCALE_W(p_dispwidget->last_video_dims);

   if (*state->fixed->slot)
   {
      int width = font_driver_get_message_width(font_msg_queue->font,
            state->fixed->slot, strlen(state->fixed->slot), 1.0f);
      if (width > 0)
         slot_width      = (unsigned)width + state->text_padding;
   }

   state->bg_width       = state->bg_min_width;
   if (!state->bg_width || state->bg_width > last_video_width)
      state->bg_width    = last_video_width;
   state->bg_x           = ((float)last_video_width
         - (float)state->bg_width) * 0.5f;
   state->text_x         = state->bg_x + (float)state->text_padding;

   area                  = state->bg_width - (state->text_padding * 2);
   area                  = (area > slot_width) ? area - slot_width : 0;

   memcpy(state->message, state->fixed->prefix, offset);
   gfx_widget_generic_message_build_fixed(state, offset, name,
         end, suffix_len);
   text_width = font_driver_get_message_width(font_msg_queue->font,
         state->message, state->message_len, 1.0f);

   /* Past the widest fit the leading characters go. Binary searched,
    * so a long path costs a handful of width measurements rather
    * than one per character of it. */
   if (text_width > (int)area && *name)
   {
      size_t lo = 1;
      size_t hi = utf8len(name);
      size_t built = 0;

      /* The 64-byte prefix and ellipsis always fit the 512-byte line. */
      memcpy(state->message + offset, "...", 3);
      offset += 3;
      while (lo < hi)
      {
         built = lo + ((hi - lo) >> 1);
         gfx_widget_generic_message_build_fixed(state, offset,
               utf8skip(name, built), end, suffix_len);
         if (font_driver_get_message_width(font_msg_queue->font,
                  state->message, state->message_len, 1.0f) <= (int)area)
            hi = built;
         else
            lo = built + 1;
      }

      if (built != lo)
         gfx_widget_generic_message_build_fixed(state, offset,
               utf8skip(name, lo), end, suffix_len);
   }
}

/* Callbacks */

static void gfx_widget_generic_message_fade_out_cb(void *userdata)
{
   gfx_widget_generic_message_reset(false);
}

static void gfx_widget_generic_message_wait_cb(void *userdata)
{
   gfx_widget_generic_message_state_t *state = (gfx_widget_generic_message_state_t*)userdata;
   uintptr_t alpha_tag                       = (uintptr_t)&state->alpha;
   gfx_animation_ctx_entry_t animation_entry;

   /* Trigger fade out */
   state->alpha                 = 1.0f;
   animation_entry.easing_enum  = EASING_OUT_QUAD;
   animation_entry.tag          = alpha_tag;
   animation_entry.duration     = GENERIC_MESSAGE_FADE_DURATION;
   animation_entry.target_value = 0.0f;
   animation_entry.subject      = &state->alpha;
   animation_entry.cb           = gfx_widget_generic_message_fade_out_cb;
   animation_entry.userdata     = NULL;

   gfx_animation_push_widget(&animation_entry);
   state->status = GFX_WIDGET_GENERIC_MESSAGE_FADE_OUT;
}

static void gfx_widget_generic_message_slide_in_cb(void *userdata)
{
   gfx_widget_generic_message_state_t *state = (gfx_widget_generic_message_state_t*)userdata;
   gfx_timer_ctx_entry_t timer;

   /* Start wait timer */
   state->alpha   = 1.0f;
   timer.duration = state->message_duration;
   timer.cb       = gfx_widget_generic_message_wait_cb;
   timer.userdata = state;

   gfx_animation_timer_start_widget(&state->timer, &timer);
   state->status = GFX_WIDGET_GENERIC_MESSAGE_WAIT;
}

/* Widget interface */
static void gfx_widget_set_generic_message_state(
      const char *msg, size_t len, unsigned duration)
{
   dispgfx_widget_t *p_dispwidget            = dispwidget_get_ptr();
   gfx_widget_generic_message_state_t *state = &p_w_generic_message_st;
   unsigned last_video_width                 = VIDEO_SCALE_W(p_dispwidget->last_video_dims);
   int text_width                            = 0;
   gfx_widget_font_data_t *font_msg_queue    = &p_dispwidget->gfx_widget_fonts.msg_queue;

   /* Ensure we have a valid message string */
   if (!msg || !*msg)
      return;

   /* Cache message parameters */
   memcpy(state->message, msg, len + 1);
   state->message_len      = len;
   state->message_duration = duration;
   state->progress[0]      = '\0';
   state->progress_len     = 0;
   free(state->fixed);
   state->fixed            = NULL;

   /* Get background width */
   text_width         = font_driver_get_message_width(
         font_msg_queue->font, state->message,
         state->message_len, 1.0f);
   if (text_width < 0)
      text_width      = 0;
   state->bg_width    = (state->text_padding * 2) + (unsigned)text_width;

   if (state->bg_width < state->bg_min_width)
      state->bg_width = state->bg_min_width;
   if (state->bg_width > last_video_width)
      state->bg_width = last_video_width;

   /* Update x draw positions */
   state->bg_x        = ((float)last_video_width 
         - (float)state->bg_width) * 0.5f;
   state->text_x      = ((float)last_video_width 
         - (float)text_width) * 0.5f;
   if (state->text_x < (float)state->text_padding)
      state->text_x   = (float)state->text_padding;

   /* If a 'slide in' animation is already in
    * progress, no further action is required;
    * just let animation continue with the updated
    * message text */
   if (state->status == GFX_WIDGET_GENERIC_MESSAGE_SLIDE_IN)
      return;

   /* Signal that message has been updated
    * > Note that we have to defer the triggering
    *   of any animation changes until the next
    *   call of gfx_widget_generic_message_iterate().
    *   This is because cores will often send messages
    *   during initialisation - i.e. during processes
    *   that take a non-trivial amount of time. In these
    *   cases, updating the animation state here would
    *   result in the following:
    *   - Core starts initialisation/load content
    *   - Message is set, animation is triggered
    *   - Core finishes initialisation/load content,
    *     taking multiple 100's of ms
    *   - On next runloop iterate, animation status
    *     is checked - but because initialisation
    *     took so long, the animation duration has
    *     already elapsed
    *   - Animation 'finishes' immediately, and the
    *     user never sees it... */
   state->message_updated = true;
}

static mpsc_stack_t generic_message_pending;

static struct generic_message_cmd *generic_message_cmd_new(uint8_t kind,
      unsigned duration, const char *text, size_t capacity)
{
   size_t header = kind == GENERIC_MESSAGE_CMD_FIXED
         ? sizeof(struct generic_message_fixed_cmd)
         : sizeof(struct generic_message_cmd);
   size_t len = text ? strlen(text) : 0;
   struct generic_message_cmd *cmd;
   char *dst;

   if (len >= capacity)
      len = capacity - 1;
   cmd = (struct generic_message_cmd*)malloc(header + len + 1);
   if (!cmd)
      return NULL;
   cmd->kind     = kind;
   cmd->duration = duration;
   cmd->len      = len;
   dst           = (char*)cmd + header;
   if (len)
      memcpy(dst, text, len);
   dst[len] = '\0';
   return cmd;
}

void gfx_widget_set_generic_message(
      const char *msg, unsigned duration)
{
   struct generic_message_cmd *cmd;
   if (!msg || !*msg)
      return;
   cmd = generic_message_cmd_new(GENERIC_MESSAGE_CMD_SET, duration,
         msg, sizeof(p_w_generic_message_st.message));
   if (cmd)
      mpsc_stack_push(&generic_message_pending, &cmd->link);
}

static void gfx_widget_set_generic_message_fixed_state(
      struct generic_message_fixed_cmd *cmd)
{
   gfx_widget_generic_message_state_t *state = &p_w_generic_message_st;

   free(state->fixed);
   state->fixed            = cmd;
   state->message_duration = cmd->base.duration;
   state->progress[0]      = '\0';
   state->progress_len     = 0;

   gfx_widget_generic_message_layout_fixed(state, dispwidget_get_ptr());

   /* Same deferred animation handling as gfx_widget_set_generic_message() */
   if (state->status != GFX_WIDGET_GENERIC_MESSAGE_SLIDE_IN)
      state->message_updated = true;
}

void gfx_widget_set_generic_message_fixed(const char *prefix,
      const char *name, const char *suffix, const char *slot,
      unsigned duration)
{
   struct generic_message_fixed_cmd *cmd;

   if (!prefix || !*prefix)
      return;
   cmd = (struct generic_message_fixed_cmd*)generic_message_cmd_new(
         GENERIC_MESSAGE_CMD_FIXED, duration, name,
         PATH_MAX_LENGTH);
   if (!cmd)
      return;
   strlcpy(cmd->prefix, prefix, sizeof(cmd->prefix));
   strlcpy(cmd->suffix, suffix ? suffix : "", sizeof(cmd->suffix));
   strlcpy(cmd->slot, slot ? slot : "", sizeof(cmd->slot));
   mpsc_stack_push(&generic_message_pending, &cmd->base.link);
}

static void gfx_widget_set_generic_message_progress_state(
      const char *label, size_t len)
{
   gfx_widget_generic_message_state_t *state = &p_w_generic_message_st;

   /* Only a message that reserved a slot takes a label */
   if (state->fixed && *state->fixed->slot)
   {
      memcpy(state->progress, label, len + 1);
      state->progress_len = (uint8_t)len;

      /* Restart the wait timer so the box stays up while loading;
       * a pending slide-in picks up the change by itself */
      if (state->status != GFX_WIDGET_GENERIC_MESSAGE_SLIDE_IN)
         state->message_updated = true;
   }
}

void gfx_widget_set_generic_message_progress(const char *label)
{
   struct generic_message_cmd *cmd = generic_message_cmd_new(
         GENERIC_MESSAGE_CMD_PROGRESS, 0, label,
         sizeof(p_w_generic_message_st.progress));
   if (cmd)
      mpsc_stack_push(&generic_message_pending, &cmd->link);
}

static void gfx_widget_generic_message_apply_pending(void)
{
   mpsc_stack_node_t *link =
         mpsc_stack_reverse(mpsc_stack_drain(&generic_message_pending));

   while (link)
   {
      struct generic_message_cmd *cmd = (struct generic_message_cmd*)link;
      link                            = link->next;
      switch (cmd->kind)
      {
         case GENERIC_MESSAGE_CMD_SET:
            gfx_widget_set_generic_message_state((const char*)(cmd + 1),
                  cmd->len, cmd->duration);
            break;
         case GENERIC_MESSAGE_CMD_FIXED:
            gfx_widget_set_generic_message_fixed_state(
                  (struct generic_message_fixed_cmd*)cmd);
            continue; /* Ownership passed to the widget. */
         case GENERIC_MESSAGE_CMD_PROGRESS:
            gfx_widget_set_generic_message_progress_state(
                  (const char*)(cmd + 1), cmd->len);
            break;
      }
      free(cmd);
   }
}

/* Widget layout() */

static void gfx_widget_generic_message_layout(
      void *data,
      bool is_threaded, const char *dir_assets, char *font_path)
{
   dispgfx_widget_t *p_dispwidget            = (dispgfx_widget_t*)data;
   gfx_widget_generic_message_state_t *state = &p_w_generic_message_st;

   unsigned last_video_width                 = VIDEO_SCALE_W(p_dispwidget->last_video_dims);
   unsigned last_video_height                = VIDEO_SCALE_H(p_dispwidget->last_video_dims);
   unsigned divider_width                    = p_dispwidget->divider_width_1px;
   unsigned widget_padding                   = 0;
   int text_width                            = 0;
   const float base_aspect                   = 4.0f / 3.0f;
   float widget_margin                       = 0.0f;
   gfx_widget_font_data_t *font_msg_queue    = &p_dispwidget->gfx_widget_fonts.msg_queue;

   /* Set padding values */
   state->text_padding = (unsigned)(((float)font_msg_queue->line_height * (2.0f / 3.0f)) + 0.5f);
   widget_padding      = state->text_padding * 2;

   /* Set frame width */
   state->frame_width  = divider_width * 2;

   /* Set minimum background width
    * > Widget nominally occupies the full width
    *   of a 4:3 region at the centre of the screen,
    *   minus padding (it may expand if the text is
    *   too long to fit within these bounds) */
   widget_margin          = (float)last_video_width -
         (base_aspect * (float)last_video_height);
   if (widget_margin < 0.0f)
      widget_margin       = 0.0f;

   state->bg_min_width    = last_video_width - (unsigned)widget_margin -
         ((widget_padding + state->frame_width) * 2);
   if (state->bg_min_width > last_video_width)
      state->bg_min_width = last_video_width;

   /* Set background width */
   state->bg_width     = state->text_padding * 2;

   if (*state->message)
   {
      text_width       = font_driver_get_message_width(
            font_msg_queue->font, state->message,
            state->message_len, 1.0f);
      if (text_width < 0)
         text_width       = 0;

      state->bg_width += (unsigned)text_width;
   }

   if (state->bg_width < state->bg_min_width)
      state->bg_width     = state->bg_min_width;
   if (state->bg_width > last_video_width)
      state->bg_width     = last_video_width;

   /* Set background height */
   state->bg_height    = font_msg_queue->line_height * 2;

   /* Set background draw positions */
   state->bg_x         = ((float)last_video_width - (float)state->bg_width) * 0.5f;
   state->bg_y_start   = (float)last_video_height + (float)state->frame_width;
   state->bg_y_end     = (float)last_video_height - (float)state->bg_height;

   /* Set text draw positions
    * > Text is drawn at the horizontal centre
    *   of the screen - unless it is too long to
    *   fit within the bounds of the window, in
    *   which case we shift it to the right such
    *   that the start of the string can be seen */
   state->text_x          = ((float)last_video_width 
         - (float)text_width) * 0.5f;
   if (state->text_x < (float)state->text_padding)
      state->text_x       = (float)state->text_padding;
   state->text_y_start    = state->bg_y_start + 
      ((float)state->bg_height * 0.5f) +
      (float)font_msg_queue->line_centre_offset;
   state->text_y_end      = state->bg_y_end + 
      ((float)state->bg_height * 0.5f) +
      (float)font_msg_queue->line_centre_offset;

   if (state->fixed)
      gfx_widget_generic_message_layout_fixed(state, p_dispwidget);
}

/* Widget iterate() */

static void gfx_widget_generic_message_iterate(void *user_data,
      unsigned dims, bool fullscreen,
      const char *dir_assets, char *font_path,
      bool is_threaded)
{
   gfx_widget_generic_message_state_t *state = &p_w_generic_message_st;

   gfx_widget_generic_message_apply_pending();

   if (state->message_updated)
   {
      enum gfx_widget_generic_message_status current_status = state->status;
      uintptr_t alpha_tag                                   = (uintptr_t)&state->alpha;
      gfx_animation_ctx_entry_t animation_entry;

      /* In all cases, reset any existing animation */
      gfx_widget_generic_message_reset(false);

      /* If an animation was already in progress,
       * have to continue from the last active
       * animation phase */
      switch (current_status)
      {
         case GFX_WIDGET_GENERIC_MESSAGE_IDLE:
            /* Trigger 'slide in' animation */
            state->alpha                 = 0.0f;
            animation_entry.easing_enum  = EASING_OUT_QUAD;
            animation_entry.tag          = alpha_tag;
            animation_entry.duration     = GENERIC_MESSAGE_FADE_DURATION;
            animation_entry.target_value = 1.0f;
            animation_entry.subject      = &state->alpha;
            animation_entry.cb           = gfx_widget_generic_message_slide_in_cb;
            animation_entry.userdata     = state;

            gfx_animation_push_widget(&animation_entry);
            state->status = GFX_WIDGET_GENERIC_MESSAGE_SLIDE_IN;
            break;
         case GFX_WIDGET_GENERIC_MESSAGE_FADE_IN:
         case GFX_WIDGET_GENERIC_MESSAGE_FADE_OUT:
            {
               /* If we are fading in or out, start
                * a new fade in animation (transitioning
                * from the current alpha value to 1.0) */
               unsigned fade_duration = (unsigned)(((1.0f - state->alpha) *
                     (float)GENERIC_MESSAGE_FADE_DURATION) + 0.5f);
               if (fade_duration > GENERIC_MESSAGE_FADE_DURATION)
                  fade_duration = GENERIC_MESSAGE_FADE_DURATION;

               /* > If current and final alpha values are the
                *   same, or fade duration is zero, skip
                *   straight to the wait phase */
               if ((state->alpha >= 1.0f) || (fade_duration < 1))
                  gfx_widget_generic_message_slide_in_cb(state);
               else
               {
                  animation_entry.easing_enum  = EASING_OUT_QUAD;
                  animation_entry.tag          = alpha_tag;
                  animation_entry.duration     = fade_duration;
                  animation_entry.target_value = 1.0f;
                  animation_entry.subject      = &state->alpha;
                  /* Note that 'slide in' and 'fade in' share
                   * the same callback */
                  animation_entry.cb           = gfx_widget_generic_message_slide_in_cb;
                  animation_entry.userdata     = state;

                  gfx_animation_push_widget(&animation_entry);
                  state->status = GFX_WIDGET_GENERIC_MESSAGE_FADE_IN;
               }
            }
            break;
         case GFX_WIDGET_GENERIC_MESSAGE_WAIT:
            /* If we are currently waiting, just
             * 'reset' the wait timer */
            gfx_widget_generic_message_slide_in_cb(state);
            break;
         default:
            /* The only remaining case is
             * GFX_WIDGET_GENERIC_MESSAGE_SLIDE_IN,
             * which can never happen (state->message_updated
             * will be false if it is, so this code will
             * not be invoked). If we reach this point, an
             * unknown error has occurred. We have already
             * reset any existing animation, so no further
             * action is required */
            break;
      }

      state->message_updated = false;
   }
}

/* Widget frame() */

static void gfx_widget_generic_message_frame(void *data, void *user_data)
{
   gfx_widget_generic_message_state_t *state = &p_w_generic_message_st;

   if (state->status != GFX_WIDGET_GENERIC_MESSAGE_IDLE)
   {
      unsigned text_color;
      float widget_alpha, bg_y, text_y;
      video_frame_info_t *video_info         = (video_frame_info_t*)data;
      dispgfx_widget_t *p_dispwidget         = (dispgfx_widget_t*)user_data;

      unsigned video_width                   = VIDEO_SCALE_W(video_info->dims);
      unsigned video_height                  = VIDEO_SCALE_H(video_info->dims);
      void *userdata                         = video_info->userdata;
      gfx_display_t *p_disp                  = (gfx_display_t*)video_info->disp_userdata;
      gfx_widget_font_data_t *font_msg_queue = &p_dispwidget->gfx_widget_fonts.msg_queue;
      size_t msg_queue_size                  = p_dispwidget->current_msgs_size;

      /* Determine status-dependent opacity/position
       * values */
      switch (state->status)
      {
         case GFX_WIDGET_GENERIC_MESSAGE_SLIDE_IN:
            widget_alpha = state->alpha;
            /* Use 'alpha' to determine the draw offset
             * > Saves having to trigger two animations */
            bg_y         = state->bg_y_start + (state->alpha *
                  (state->bg_y_end - state->bg_y_start));
            text_y       = state->text_y_start + (state->alpha *
                  (state->text_y_end - state->text_y_start));
            break;
         case GFX_WIDGET_GENERIC_MESSAGE_FADE_IN:
         case GFX_WIDGET_GENERIC_MESSAGE_FADE_OUT:
            widget_alpha = state->alpha;
            bg_y         = state->bg_y_end;
            text_y       = state->text_y_end;
            break;
         case GFX_WIDGET_GENERIC_MESSAGE_WAIT:
            widget_alpha = 1.0f;
            bg_y         = state->bg_y_end;
            text_y       = state->text_y_end;
            break;
         default:
            widget_alpha = 0.0f;
            bg_y         = state->bg_y_start;
            text_y       = state->text_y_start;
            break;
      }

      /* Draw widget */
      if (widget_alpha > 0.0f)
      {
         /* Set opacity */
         gfx_display_set_alpha(state->bg_color, widget_alpha);
         gfx_display_set_alpha(state->frame_color, widget_alpha);
         text_color = COLOR_TEXT_ALPHA(state->text_color,
               (unsigned)(widget_alpha * 255.0f));

         /* Background */
         gfx_display_draw_quad(
               p_disp,
               userdata,
               VIDEO_SCALE_PACK(video_width, video_height),
               state->bg_x,
               bg_y,
               VIDEO_SCALE_PACK(state->bg_width, state->bg_height),
               VIDEO_SCALE_PACK(video_width, video_height),
               state->bg_color,
               NULL);

         /* Frame */

         /* > Top */
         gfx_display_draw_quad(
               p_disp,
               userdata,
               VIDEO_SCALE_PACK(video_width, video_height),
               state->bg_x - (float)state->frame_width,
               bg_y - (float)state->frame_width,
               VIDEO_SCALE_PACK(state->bg_width + (state->frame_width * 2),
                     state->frame_width),
               VIDEO_SCALE_PACK(video_width, video_height),
               state->frame_color,
               NULL);

         /* > Left */
         gfx_display_draw_quad(
               p_disp,
               userdata,
               VIDEO_SCALE_PACK(video_width, video_height),
               state->bg_x - (float)state->frame_width,
               bg_y,
               VIDEO_SCALE_PACK(state->frame_width, state->bg_height),
               VIDEO_SCALE_PACK(video_width, video_height),
               state->frame_color,
               NULL);

         /* > Right */
         gfx_display_draw_quad(
               p_disp,
               userdata,
               VIDEO_SCALE_PACK(video_width, video_height),
               state->bg_x + (float)state->bg_width,
               bg_y,
               VIDEO_SCALE_PACK(state->frame_width, state->bg_height),
               VIDEO_SCALE_PACK(video_width, video_height),
               state->frame_color,
               NULL);

         /* Message */
         gfx_widgets_draw_text_len(
               font_msg_queue,
               state->message, state->message_len,
               state->text_x,
               text_y,
               VIDEO_SCALE_PACK(video_width, video_height),
               text_color,
               TEXT_ALIGN_LEFT,
               true);

         if (state->progress_len)
            gfx_widgets_draw_text_len(
                  font_msg_queue,
                  state->progress, state->progress_len,
                  state->bg_x + (float)state->bg_width
                        - (float)state->text_padding,
                  text_y,
                  VIDEO_SCALE_PACK(video_width, video_height),
                  COLOR_TEXT_ALPHA(state->text_color,
                        (unsigned)(widget_alpha * 128.0f)),
                  TEXT_ALIGN_RIGHT,
                  true);

         /* If the message queue is active, must flush the
          * text here to avoid overlaps */
         if (msg_queue_size > 0)
            gfx_widgets_flush_text(VIDEO_SCALE_PACK(video_width, video_height),
                  font_msg_queue);
      }
   }
}

/* Widget free() */

static void gfx_widget_generic_message_free(void)
{
   mpsc_stack_node_t *link = mpsc_stack_drain(&generic_message_pending);
   while (link)
   {
      mpsc_stack_node_t *next = link->next;
      free(link);
      link                    = next;
   }
   gfx_widget_generic_message_reset(true);
   free(p_w_generic_message_st.fixed);
   p_w_generic_message_st.fixed = NULL;
}

/* Widget definition */

static bool gfx_widget_generic_message_visible(void)
{
   gfx_widget_generic_message_state_t *state = &p_w_generic_message_st;
   return state->status != GFX_WIDGET_GENERIC_MESSAGE_IDLE;
}

const gfx_widget_t gfx_widget_generic_message = {
   NULL, /* init */
   gfx_widget_generic_message_free,
   NULL, /* context_reset*/
   NULL, /* context_destroy */
   gfx_widget_generic_message_layout,
   gfx_widget_generic_message_iterate,
   gfx_widget_generic_message_frame,
   gfx_widget_generic_message_visible
};
