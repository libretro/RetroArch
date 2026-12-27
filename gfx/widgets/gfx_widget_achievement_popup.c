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

#include "../gfx_display.h"
#include "../gfx_widgets.h"

#include "../../cheevos/cheevos.h"
#include <queues/mpsc_stack.h>

#define CHEEVO_NOTIFICATION_DURATION      4000

#define CHEEVO_QUEUE_SIZE 8

static mpsc_stack_t gfx_widget_achievement_pending;
/* Set from any thread: the owner rereads the appearance settings */
static retro_atomic_int_t gfx_widget_achievement_appearance_dirty;

enum
{
   ANCHOR_LEFT = 0,
   ANCHOR_CENTER,
   ANCHOR_RIGHT
};

enum
{
   ANCHOR_TOP = 0,
   ANCHOR_BOTTOM
};

/* An unlock crossing from the cheevos thread to the draw thread:
 * the producer builds the whole node - its strings owned by the
 * node - and pushes it onto the lock-free MPSC stack below; the
 * draw thread's iterate drains the stack in arrival order into the
 * ring, which from then on is draw-thread-only state, plain
 * fields, no lock anywhere. Starting the slide-in animation happens
 * at drain time too, on the draw thread, which is the only thread
 * animation state may be touched from. */
struct cheevo_popup_msg
{
   mpsc_stack_node_t link; /* first: the stack's, from push to drain */
   gfx_surface_t *badge;
   size_t title_len;
   size_t subtitle_len;
   char *title;
   char *subtitle;
   char *badge_name;
};

/* Short unlocks can move from producer to ring without heap storage.
 * Long captions and bursts retain their full text in one allocation. */
struct achievement_slot
{
   struct cheevo_popup_msg msg;
   char text[256];
   retro_atomic_int_t busy;
};

static struct achievement_slot achievement_slots[2];

static struct cheevo_popup_msg *achievement_acquire(size_t bytes)
{
   struct cheevo_popup_msg *node;
   unsigned i;
   if (bytes <= sizeof(achievement_slots[0].text))
      for (i = 0; i < ARRAY_SIZE(achievement_slots); i++)
      {
         struct achievement_slot *slot = &achievement_slots[i];
         if (retro_atomic_cas_int(&slot->busy, 0, 1))
         {
            slot->msg.title = slot->text;
            return &slot->msg;
         }
      }
   if (bytes > (size_t)-1 - sizeof(*node))
      return NULL;
   node = (struct cheevo_popup_msg*)malloc(sizeof(*node) + bytes);
   if (node)
      node->title = (char*)(node + 1);
   return node;
}

static void achievement_release(struct cheevo_popup_msg *node)
{
   unsigned i;
   gfx_surface_free(node->badge);
   for (i = 0; i < ARRAY_SIZE(achievement_slots); i++)
      if (node == &achievement_slots[i].msg)
      {
         retro_atomic_store_release_int(&achievement_slots[i].busy, 0);
         return;
      }
   free(node);
}

struct gfx_widget_achievement_popup_state
{
   struct cheevo_popup_msg *queue[CHEEVO_QUEUE_SIZE];
   const dispgfx_widget_t* dispwidget_ptr;
   int queue_read_index;
   int queue_write_index;
   uint32_t title_color, name_color;
   unsigned width;         /* Width of popup (in pixels), set in _start (length of strings) */
   unsigned height;        /* Height of popup (in pixels), set in _start (4 x line height) */
   float timer;            /* For delay of CHEEVO_NOTIFICATION_DURATION before starting _fold */
   float unfold;           /* Progress of unfolding animation, changes in _unfold and _fold */
   float slide_h;          /* Progress of horizontal sliding animation, changes in _unfold and _fold (stay centered) */
   float slide_v;          /* Progress of vertical sliding animation, changes in _start and _dismiss (slide on/off screen) */

   /* Values copied from user config in _start to prevent accessing every _frame */
   float target_h;         /* Horizontal sliding target, 0.0 to 0.5, convert to screen-space before use */
   float target_v;         /* Vertical sliding target, 0.0 to 0.5, convert to screen-space before use */
   uint8_t anchor_h;       /* Horizontal anchor */
   uint8_t anchor_v;       /* Vertical anchor */
   bool advance_pending;
   bool padding_auto;      /* Should we use target h/v or grab pixel values from p_dispwidget? */
};

typedef struct gfx_widget_achievement_popup_state gfx_widget_achievement_popup_state_t;

static gfx_widget_achievement_popup_state_t p_w_achievement_popup_st;

/* Forward declarations */
static void gfx_widget_achievement_popup_start(
   gfx_widget_achievement_popup_state_t* state);
static void gfx_widget_achievement_popup_free_current(
   gfx_widget_achievement_popup_state_t* state);

static bool gfx_widget_achievement_popup_init(gfx_display_t* p_disp,
   gfx_animation_t* p_anim, bool video_is_threaded, bool fullscreen)
{
   gfx_widget_achievement_popup_state_t* state = &p_w_achievement_popup_st;
   memset(state, 0, sizeof(*state));
   state->dispwidget_ptr = (const dispgfx_widget_t*)
      dispwidget_get_ptr();

   state->queue_read_index = -1;
   mpsc_stack_init(&gfx_widget_achievement_pending);

   return true;
}

static void gfx_widget_achievement_popup_drain_free(void)
{
   mpsc_stack_node_t *link =
         mpsc_stack_drain(&gfx_widget_achievement_pending);
   while (link)
   {
      struct cheevo_popup_msg *node = (struct cheevo_popup_msg *)link;
      link = link->next;
      achievement_release(node);
   }
}

static void gfx_widget_achievement_popup_free_all(gfx_widget_achievement_popup_state_t* state)
{
   uintptr_t tag = (uintptr_t)&state->timer;
   gfx_animation_kill_widget_by_tag(&tag);
   tag = (uintptr_t)&state->unfold;
   gfx_animation_kill_widget_by_tag(&tag);
   state->advance_pending = false;
   gfx_widget_achievement_popup_drain_free();
   if (state->queue_read_index >= 0)
   {
      while (state->queue[state->queue_read_index])
         gfx_widget_achievement_popup_free_current(state);
   }
}

static void gfx_widget_achievement_popup_free(void)
{
   gfx_widget_achievement_popup_state_t* state = &p_w_achievement_popup_st;

   gfx_widget_achievement_popup_free_all(state);

   state->dispwidget_ptr = NULL;
}

static void gfx_widget_achievement_popup_context_destroy(void)
{
   gfx_widget_achievement_popup_state_t* state = &p_w_achievement_popup_st;

   gfx_widget_achievement_popup_free_all(state);
}

static void achievement_appearance(gfx_widget_achievement_popup_state_t *state,
      const settings_t *settings, unsigned anchor);

/* Draw-thread only. Neither the sample nor its clock enters the live queue. */
static const char unlock_sample_name[] = "First Steps";
static struct
{
   gfx_widget_achievement_popup_state_t state;
   const char *title;
   size_t length;
   const void *font;
   uint32_t generation;
   int width;
} unlock_sample;

static void achievement_preview(const video_frame_info_t *info,
      const dispgfx_widget_t *widgets)
{
   gfx_widget_achievement_popup_state_t *state = &unlock_sample.state;
   const gfx_widget_font_data_t *font = &widgets->gfx_widget_fonts.regular;
   const char *title = msg_hash_to_str(MSG_ACHIEVEMENT_UNLOCKED);
   uint32_t generation = font_driver_get_generation();
   if (unlock_sample.title != title || unlock_sample.font != font->font
         || unlock_sample.generation != generation)
   {
      int heading, name;
      unlock_sample.title = title;
      unlock_sample.length = strlen(title);
      unlock_sample.font = font->font;
      unlock_sample.generation = generation;
      heading = font_driver_get_message_width(font->font, title, unlock_sample.length, 1.0f);
      name = font_driver_get_message_width(font->font, unlock_sample_name,
            sizeof(unlock_sample_name) - 1, 1.0f);
      unlock_sample.width = MAX(0, MAX(heading, name));
   }
   state->width = unlock_sample.width + 2 * widgets->simple_widget_padding;
   state->height = font->line_height * 4.0f;
   state->unfold = state->slide_h = state->slide_v = 1.0f;
   achievement_appearance(state, config_get_ptr(), info->widget_unlock_preview - 1);
   state->title_color = (info->widget_unlock_title_color << 8) | 255;
   state->name_color = (info->widget_unlock_name_color << 8) | 255;
}

static void gfx_widget_achievement_popup_frame(void* data, void* userdata)
{
   gfx_widget_achievement_popup_state_t* state = &p_w_achievement_popup_st;

   const video_frame_info_t* video_info = (const video_frame_info_t*)data;
   struct cheevo_popup_msg *msg = NULL;
   if (video_info->widget_unlock_preview)
   {
      achievement_preview(video_info, (const dispgfx_widget_t*)userdata);
      state = &unlock_sample.state;
   }
   else if (state->queue_read_index < 0 ||
         !(msg = state->queue[state->queue_read_index]))
      return;

   {
      const unsigned video_width           = VIDEO_SCALE_W(video_info->dims);
      const unsigned video_height          = VIDEO_SCALE_H(video_info->dims);
      gfx_display_t* p_disp                = (gfx_display_t*)video_info->disp_userdata;
      gfx_display_ctx_driver_t* dispctx    = p_disp->dispctx;
      dispgfx_widget_t* p_dispwidget       = (dispgfx_widget_t*)userdata;

      unsigned screen_padding_x   = 0;
      unsigned screen_padding_y   = 0;
      int screen_pos_x            = 0;
      int screen_pos_y            = 0;
      /* Slight additional offset for title/subtitle while unfolding */
      int text_unfold_offset      = (int)((1.0f - state->unfold) * state->width * 0.5f);
      /* Whether gfx scissoring should occur, partially hiding popup */
      bool is_folding             = fabs(state->unfold - 1.0f) > 0.01;

      /* Calculate padding in screen space */
      if (state->padding_auto)
      {
         screen_padding_x = p_dispwidget->msg_queue_rect_start_x;
         screen_padding_y = screen_padding_x;
      }
      else
      {
         screen_padding_x = state->target_h * video_width;
         screen_padding_y = state->target_v * video_height;
      }

      if (!msg)
      {
         unsigned toolbar = MAX(18u, video_height / 12);
         if (video_width <= state->height || video_height < toolbar + state->height)
            return;
         state->width = MIN(state->width, video_width - state->height);
         screen_padding_x = MIN(screen_padding_x, video_width - state->height - state->width);
         if (state->anchor_v == ANCHOR_TOP)
            screen_padding_y = MIN(MAX(screen_padding_y, toolbar), video_height - state->height);
         else
            screen_padding_y = MIN(screen_padding_y, video_height - toolbar - state->height);
      }

      /* Initial horizontal position, then apply animated offset */
      switch (state->anchor_h)
      {
         case ANCHOR_LEFT:
            screen_pos_x = screen_padding_x;
            break;
         case ANCHOR_CENTER:
            screen_pos_x = (video_width - state->height) * 0.5;
            screen_pos_x -= (state->width / 2.0f) * state->slide_h;
            break;
         case ANCHOR_RIGHT:
            screen_pos_x = video_width - state->height - screen_padding_x;
            screen_pos_x -= state->width * state->slide_h;
            break;
      }

      /* Initial vertical position (off-screen), then apply animated offset */
      switch (state->anchor_v)
      {
         case ANCHOR_TOP:
            screen_pos_y  = -(state->height);
            screen_pos_y += (screen_padding_y + state->height) * state->slide_v;
            break;
         case ANCHOR_BOTTOM:
            screen_pos_y  = video_height;
            screen_pos_y -= (screen_padding_y + state->height) * state->slide_v;
            break;
      }

      gfx_display_set_alpha(p_dispwidget->backdrop_orig, DEFAULT_BACKDROP);

      /* Badge wasn't ready. See if it's become available */
      if (msg && !msg->badge &&
         msg->badge_name)
      {
         msg->badge =
            rcheevos_get_badge_texture(msg->badge_name, false, false);
      }

      /* Default Badge */
      if (!msg || !msg->badge)
      {
         /* Backdrop */
         gfx_display_draw_quad(
            p_disp,
            video_info->userdata,
            VIDEO_SCALE_PACK(video_width, video_height),
            screen_pos_x,
            screen_pos_y,
            VIDEO_SCALE_PACK(state->height, state->height),
            VIDEO_SCALE_PACK(video_width, video_height),
            p_dispwidget->backdrop_orig,
            NULL);

         /* Icon */
         if (GFX_SURFACE_HANDLE(p_dispwidget->gfx_widgets_icons_textures[MENU_WIDGETS_ICON_ACHIEVEMENT]))
         {
            gfx_display_blend_begin(dispctx, video_info->userdata);

            gfx_widgets_draw_icon(
               video_info->userdata,
               p_disp,
               VIDEO_SCALE_PACK(video_width, video_height),
               VIDEO_SCALE_PACK(state->height, state->height),
               GFX_SURFACE_HANDLE(p_dispwidget->gfx_widgets_icons_textures[
                  MENU_WIDGETS_ICON_ACHIEVEMENT]),
               screen_pos_x,
               screen_pos_y,
               0.0f, /* rad */
               1.0f, /* cos(rad)   = cos(0)  = 1.0f */
               0.0f, /* sine(rad)  = sine(0) = 0.0f */
               p_dispwidget->pure_white);

            gfx_display_blend_end(dispctx, video_info->userdata);
         }
      }
      /* Badge */
      else
      {
         /* Backdrop */
         gfx_display_draw_quad(
            p_disp,
            video_info->userdata,
            VIDEO_SCALE_PACK(video_width, video_height),
            screen_pos_x,
            screen_pos_y,
            VIDEO_SCALE_PACK(state->height, state->height),
            VIDEO_SCALE_PACK(video_width, video_height),
            p_dispwidget->backdrop_orig,
            NULL);

         gfx_display_blend_begin(dispctx, video_info->userdata);

         gfx_widgets_draw_icon(
            video_info->userdata,
            p_disp,
            VIDEO_SCALE_PACK(video_width, video_height),
            VIDEO_SCALE_PACK(state->height, state->height),
            GFX_SURFACE_HANDLE(msg->badge),
            screen_pos_x,
            screen_pos_y,
            0.0f, /* rad */
            1.0f, /* cos(rad)   = cos(0)  = 1.0f */
            0.0f, /* sine(rad)  = sine(0) = 0.0f */
            p_dispwidget->pure_white);

         gfx_display_blend_end(dispctx, video_info->userdata);
      }

      if (is_folding)
      {
         gfx_display_scissor_begin(
            p_disp,
            video_info->userdata,
            VIDEO_SCALE_PACK(video_width, video_height),
            screen_pos_x + state->height,
            screen_pos_y,
            VIDEO_SCALE_PACK(
                  (unsigned)((float)(state->width) * state->unfold),
                  state->height));
      }

      /* Backdrop */
      gfx_display_draw_quad(
         p_disp,
         video_info->userdata,
         VIDEO_SCALE_PACK(video_width, video_height),
         screen_pos_x + state->height,
         screen_pos_y,
         VIDEO_SCALE_PACK(state->width, state->height),
         VIDEO_SCALE_PACK(video_width, video_height),
         p_dispwidget->backdrop_orig,
         NULL);

      /* Title */
      gfx_widgets_draw_text_len(
         &p_dispwidget->gfx_widget_fonts.regular,
         msg ? msg->title : unlock_sample.title,
         msg ? msg->title_len : unlock_sample.length,
         screen_pos_x + (int)(state->height + p_dispwidget->simple_widget_padding)
         - text_unfold_offset,
         screen_pos_y
         + p_dispwidget->gfx_widget_fonts.regular.line_height
         + p_dispwidget->gfx_widget_fonts.regular.line_ascender,
         VIDEO_SCALE_PACK(video_width, video_height),
         state->title_color,
         TEXT_ALIGN_LEFT,
         true);

      /* Subtitle */

      /* TODO: is a ticker necessary ? */
      gfx_widgets_draw_text_len(
         &p_dispwidget->gfx_widget_fonts.regular,
         msg ? msg->subtitle : unlock_sample_name,
         msg ? msg->subtitle_len : sizeof(unlock_sample_name) - 1,
         screen_pos_x + (int)(state->height + p_dispwidget->simple_widget_padding)
         - text_unfold_offset,
         screen_pos_y + state->height
         - p_dispwidget->gfx_widget_fonts.regular.line_height
         - p_dispwidget->gfx_widget_fonts.regular.line_descender,
         VIDEO_SCALE_PACK(video_width, video_height),
         state->name_color,
         TEXT_ALIGN_LEFT,
         true);

      if (is_folding)
      {
         gfx_widgets_flush_text(VIDEO_SCALE_PACK(video_width, video_height),
            &p_dispwidget->gfx_widget_fonts.regular);

         if (dispctx && dispctx->scissor_end)
            dispctx->scissor_end(video_info->userdata,
               gfx_display_output_dims(p_disp,
                  VIDEO_SCALE_PACK(video_width, video_height)));
      }
   }

}

static void gfx_widget_achievement_popup_free_current(
   gfx_widget_achievement_popup_state_t* state)
{
   achievement_release(state->queue[state->queue_read_index]);
   state->queue[state->queue_read_index] = NULL;
   state->queue_read_index = (state->queue_read_index + 1) % ARRAY_SIZE(state->queue);
}

static void gfx_widget_achievement_popup_next(void* userdata)
{
   gfx_widget_achievement_popup_state_t* state = &p_w_achievement_popup_st;

   if (state->queue_read_index >= 0)
   {
      if (state->queue[state->queue_read_index])
         gfx_widget_achievement_popup_free_current(state);

      /* start the next popup (if present) */
      if (state->queue[state->queue_read_index])
         gfx_widget_achievement_popup_start(state);
   }

}

static void gfx_widget_achievement_popup_dismiss(void* userdata)
{
   gfx_animation_ctx_entry_t entry;
   gfx_widget_achievement_popup_state_t* state = &p_w_achievement_popup_st;

   /* Slide off-screen */
   entry.cb             = gfx_widget_achievement_popup_next;
   entry.duration       = MSG_QUEUE_ANIMATION_DURATION;
   entry.easing_enum    = EASING_OUT_QUAD;
   entry.subject        = &state->slide_v;
   entry.tag            = (uintptr_t)&state->unfold;
   entry.target_value   = 0.0f;
   entry.userdata       = NULL;

   /* Defer a rejected dismissal to avoid recursively starting every
    * queued popup when animation storage is exhausted. */
   if (!gfx_animation_push_widget(&entry))
      state->advance_pending = true;
}

static void gfx_widget_achievement_popup_fold(void* userdata)
{
   gfx_animation_ctx_entry_t anim_fold;
   gfx_animation_ctx_entry_t anim_slide;
   gfx_widget_achievement_popup_state_t* state = &p_w_achievement_popup_st;

   /* Fold */
   anim_fold.cb           = gfx_widget_achievement_popup_dismiss;
   anim_fold.duration     = MSG_QUEUE_ANIMATION_DURATION;
   anim_fold.easing_enum  = EASING_OUT_QUAD;
   anim_fold.subject      = &state->unfold;
   anim_fold.tag          = (uintptr_t)&state->unfold;
   anim_fold.target_value = 0.0f;
   anim_fold.userdata     = NULL;

   if (!gfx_animation_push_widget(&anim_fold))
   {
      state->unfold = state->slide_h = 0.0f;
      gfx_widget_achievement_popup_dismiss(NULL);
      return;
   }

   /* Slide horizontal (if required) */
   if (state->anchor_h != ANCHOR_LEFT)
   {
      anim_slide.cb           = NULL;
      anim_slide.duration     = MSG_QUEUE_ANIMATION_DURATION;
      anim_slide.easing_enum  = EASING_OUT_QUAD;
      anim_slide.subject      = &state->slide_h;
      anim_slide.tag          = (uintptr_t)&state->unfold;
      anim_slide.target_value = 0.0f;
      anim_slide.userdata     = NULL;

      if (!gfx_animation_push_widget(&anim_slide))
         state->slide_h = anim_slide.target_value;
   }
}

static void gfx_widget_achievement_popup_unfold(void* userdata)
{
   gfx_timer_ctx_entry_t timer;
   gfx_animation_ctx_entry_t anim_unfold;
   gfx_animation_ctx_entry_t anim_slide;
   gfx_widget_achievement_popup_state_t* state = &p_w_achievement_popup_st;

   /* Unfold */
   anim_unfold.cb           = NULL;
   anim_unfold.duration     = MSG_QUEUE_ANIMATION_DURATION;
   anim_unfold.easing_enum  = EASING_OUT_QUAD;
   anim_unfold.subject      = &state->unfold;
   anim_unfold.tag          = (uintptr_t)&state->unfold;
   anim_unfold.target_value = 1.0f;
   anim_unfold.userdata     = NULL;

   if (!gfx_animation_push_widget(&anim_unfold))
      state->unfold = 1.0f;

   /* Slide horizontal (if required) */
   if (state->anchor_h != ANCHOR_LEFT)
   {
      anim_slide.cb           = NULL;
      anim_slide.duration     = MSG_QUEUE_ANIMATION_DURATION;
      anim_slide.easing_enum  = EASING_OUT_QUAD;
      anim_slide.subject      = &state->slide_h;
      anim_slide.tag          = (uintptr_t)&state->unfold;
      anim_slide.target_value = 1.0f;
      anim_slide.userdata     = NULL;

      if (!gfx_animation_push_widget(&anim_slide))
         state->slide_h = anim_slide.target_value;
   }

   /* Wait before folding */
   timer.cb       = gfx_widget_achievement_popup_fold;
   timer.duration = MSG_QUEUE_ANIMATION_DURATION + CHEEVO_NOTIFICATION_DURATION;
   timer.userdata = NULL;

   if (!gfx_animation_timer_start_widget(&state->timer, &timer))
   {
      gfx_animation_kill_widget_by_tag(&anim_unfold.tag);
      state->advance_pending = true;
   }
}

static void achievement_appearance(gfx_widget_achievement_popup_state_t *state,
      const settings_t *settings, unsigned anchor)
{
   const float target_h = settings->floats.cheevos_appearance_padding_h;
   const float target_v = settings->floats.cheevos_appearance_padding_v;
   const bool autopadding = settings->bools.cheevos_appearance_padding_auto;

   state->target_h = target_h;
   state->target_v = target_v;
   state->padding_auto = autopadding;

   if (anchor == CHEEVOS_APPEARANCE_ANCHOR_TOPCENTER ||
      anchor == CHEEVOS_APPEARANCE_ANCHOR_BOTTOMCENTER)
      state->anchor_h = ANCHOR_CENTER;
   else if (anchor == CHEEVOS_APPEARANCE_ANCHOR_TOPRIGHT ||
      anchor == CHEEVOS_APPEARANCE_ANCHOR_BOTTOMRIGHT)
      state->anchor_h = ANCHOR_RIGHT;
   else
      state->anchor_h = ANCHOR_LEFT;

   if (anchor == CHEEVOS_APPEARANCE_ANCHOR_BOTTOMLEFT ||
      anchor == CHEEVOS_APPEARANCE_ANCHOR_BOTTOMCENTER ||
      anchor == CHEEVOS_APPEARANCE_ANCHOR_BOTTOMRIGHT)
      state->anchor_v = ANCHOR_BOTTOM;
   else
      state->anchor_v = ANCHOR_TOP;
}

static void gfx_widgets_update_cheevos_appearance_state(void)
{
   const settings_t *settings = config_get_ptr();
   gfx_widget_achievement_popup_state_t *state = &p_w_achievement_popup_st;
   achievement_appearance(state, settings, settings->uints.cheevos_appearance_anchor);
   state->title_color = (settings->uints.widget_unlock_title_color << 8) | 255;
   state->name_color = (settings->uints.widget_unlock_name_color << 8) | 255;
}

void gfx_widgets_update_cheevos_appearance(void)
{
   retro_atomic_store_release_int(
         &gfx_widget_achievement_appearance_dirty, 1);
}

static void gfx_widget_achievement_popup_start(
   gfx_widget_achievement_popup_state_t* state)
{
   gfx_animation_ctx_entry_t anim_slide;
   const dispgfx_widget_t* p_dispwidget = (const dispgfx_widget_t*)
      state->dispwidget_ptr;

   const struct cheevo_popup_msg *msg = state->queue[state->queue_read_index];
   int title_width = font_driver_get_message_width(
         p_dispwidget->gfx_widget_fonts.regular.font, msg->title, msg->title_len, 1.0f);
   int subtitle_width = font_driver_get_message_width(
         p_dispwidget->gfx_widget_fonts.regular.font, msg->subtitle, msg->subtitle_len, 1.0f);
   state->height = p_dispwidget->gfx_widget_fonts.regular.line_height * 4.0f;
   state->width = MAX(0, MAX(title_width, subtitle_width));
   state->width += p_dispwidget->simple_widget_padding * 2;
   state->unfold = 0.0f;
   state->slide_h = 0.0f;
   state->slide_v = 0.0f;

   /* Store settings to prevent lookup every _frame */
   retro_atomic_store_relaxed_int(
         &gfx_widget_achievement_appearance_dirty, 0);
   gfx_widgets_update_cheevos_appearance_state();

   /* Slide vertical onto screen */
   anim_slide.cb = gfx_widget_achievement_popup_unfold;
   anim_slide.duration = MSG_QUEUE_ANIMATION_DURATION;
   anim_slide.easing_enum = EASING_OUT_QUAD;
   anim_slide.subject = &state->slide_v;
   anim_slide.tag = (uintptr_t)&state->unfold;
   anim_slide.target_value = 1.0f;
   anim_slide.userdata = NULL;

   if (!gfx_animation_push_widget(&anim_slide))
   {
      state->slide_v = 1.0f;
      gfx_widget_achievement_popup_unfold(NULL);
   }
}

static void gfx_widgets_push_achievement_state(const char* title, const char* subtitle, const char* badge)
{
   struct cheevo_popup_msg *node;

   gfx_surface_t *badge_s;
   size_t title_size, subtitle_size, badge_size;
   if (!title || !subtitle || !badge)
      return;
   title_size = strlen(title) + 1;
   subtitle_size = strlen(subtitle) + 1;
   if (title_size > (size_t)-1 - subtitle_size)
      return;
   badge_s = rcheevos_get_badge_texture(badge, false, true);
   badge_size = badge_s ? 0 : strlen(badge) + 1;
   if (badge_size > (size_t)-1 - title_size - subtitle_size ||
         !(node = achievement_acquire(title_size + subtitle_size + badge_size)))
   {
      gfx_surface_free(badge_s);
      return;
   }
   node->title_len = title_size - 1;
   node->subtitle_len = subtitle_size - 1;
   node->subtitle = node->title + title_size;
   node->badge = badge_s;
   node->badge_name = badge_size ? node->subtitle + subtitle_size : NULL;
   memcpy(node->title, title, title_size);
   memcpy(node->subtitle, subtitle, subtitle_size);
   if (badge_size)
      memcpy(node->badge_name, badge, badge_size);

   mpsc_stack_push(&gfx_widget_achievement_pending, &node->link);
}

/* No widget-state lock around the push: it touches only the popup's
 * own MPSC stack, and everything ring- or animation-shaped happens
 * at drain time in the iterate, on the draw thread. */
void gfx_widgets_push_achievement(const char* title, const char* subtitle, const char* badge)
{
   gfx_widgets_push_achievement_state(title, subtitle, badge);
}

/* Draw-thread drain: arrival order, ring append, and the slide-in
 * start for a ring that was empty - the one thread animation state
 * may be touched from. */
static void gfx_widget_achievement_popup_iterate(void *user_data,
      unsigned dims, bool fullscreen,
      const char *dir_assets, char *font_path, bool is_threaded)
{
   gfx_widget_achievement_popup_state_t *state = &p_w_achievement_popup_st;
   mpsc_stack_node_t *link =
         mpsc_stack_reverse(mpsc_stack_drain(&gfx_widget_achievement_pending));

   if (state->advance_pending)
   {
      state->advance_pending = false;
      gfx_widget_achievement_popup_next(NULL);
   }

   if (     retro_atomic_load_relaxed_int(
               &gfx_widget_achievement_appearance_dirty)
         && retro_atomic_cas_int(
               &gfx_widget_achievement_appearance_dirty, 1, 0))
      gfx_widgets_update_cheevos_appearance_state();

   while (link)
   {
      struct cheevo_popup_msg *node = (struct cheevo_popup_msg *)link;
      bool start_notification;
      link = link->next;
      if (state->queue_read_index < 0)
         state->queue_read_index = 0;
      if (state->queue[state->queue_write_index])
      {
         achievement_release(node);
         continue;
      }
      start_notification = state->queue_read_index == state->queue_write_index;
      state->queue[state->queue_write_index] = node;
      state->queue_write_index =
            (state->queue_write_index + 1) % ARRAY_SIZE(state->queue);

      if (start_notification)
         gfx_widget_achievement_popup_start(state);
   }
}

static bool gfx_widget_achievement_popup_visible(void)
{
   gfx_widget_achievement_popup_state_t *state = &p_w_achievement_popup_st;
   return state->queue_read_index >= 0
      && state->queue[state->queue_read_index];
}

const gfx_widget_t gfx_widget_achievement_popup = {
   &gfx_widget_achievement_popup_init,
   &gfx_widget_achievement_popup_free,
   NULL, /* context_reset*/
   &gfx_widget_achievement_popup_context_destroy,
   NULL, /* layout */
   &gfx_widget_achievement_popup_iterate,
   &gfx_widget_achievement_popup_frame,
   &gfx_widget_achievement_popup_visible
};
