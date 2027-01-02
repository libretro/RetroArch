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

#include <retro_atomic.h>
#include <retro_miscellaneous.h>
#include <retro_inline.h>

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif

#include <encodings/utf.h>
#include <file/file_path.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>
#include <retro_math.h>
#include <features/features_cpu.h>

#include <compat/strl.h>

#include "gfx_display.h"
#include "gfx_widgets.h"
#include "gfx_media_title.h"
#include "../input/remote_retropad_bar.h"
#include "font_driver.h"
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
#include "common/win32_common.h"
#endif
#ifdef HAVE_THREADS
#include "video_thread_wrapper.h"
#endif

#ifdef HAVE_MENU
#include "../menu/menu_defines.h"
#include "../menu/menu_driver.h"
#ifdef HAVE_OZONE
#include "../menu/menu_media_controls.h"
#endif
#endif

#include "../configuration.h"
#include "../file_path_special.h"
#include "../msg_hash.h"

#include "../tasks/task_content.h"
#include "../tasks/tasks_internal.h"
#include "gfx_surface.h"
#include "gfx_monochrome.h"
#include "widget_monochrome.inc"

#define BASE_FONT_SIZE      32.0f
#define MSG_QUEUE_FONT_SIZE 20.0f

static dispgfx_widget_t dispwidget_st = {0};

/* Owned by the widget thread, including during context teardown. */
static struct gfx_mono_work *widget_icon_work;
static uint16_t widget_icon_side[MENU_WIDGETS_ICON_LAST];
static unsigned widget_icon_target;
static unsigned widget_icon_next = MENU_WIDGETS_ICON_LAST;

static const char *const gfx_widgets_icons_names[MENU_WIDGETS_ICON_LAST] = {
   "menu_pause.png",
   "menu_frameskip.png",
   "menu_rewind.png",
   "resume.png",

   "menu_hourglass.png",
   "menu_check.png",
   "menu_add.png",
   "menu_exit.png",

   "menu_info.png",

   "menu_achievements.png",

   "menu_volume_med.png",
   "menu_volume_max.png",
   "menu_volume_min.png",
   "menu_volume_mute.png",
   "queue_up.png",
   "queue_down.png",
   "queue_playing.png",
   "queue_paused.png",
   "queue_list.png"
};

static void gfx_widgets_upgrade_icon(dispgfx_widget_t *p_dispwidget);

static unsigned gfx_widgets_icon_side(unsigned dims)
{
   unsigned edge = MIN(VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims));
   return !edge ? 0 : edge > 900 ? GFX_MONO_SIDE : edge > 480 ? 128 : 64;
}

/* Set by gfx_widgets_reload_assets() on the thread that asks; taken by
 * the next layout pass on the thread that drives the widgets, which
 * rebuilds every font even where path and size are unchanged - the
 * file behind the path is what changed. */
static retro_atomic_int_t widget_fonts_reload = RETRO_ATOMIC_INT_INITIALIZER(0);
static bool               widget_fonts_force  = false;

#ifdef HAVE_THREADS
/* Set by gfx_widgets_reload_assets(); taken by the worker's next step,
 * which reloads the icons on its own thread */
static retro_atomic_int_t widget_assets_reload = RETRO_ATOMIC_INT_INITIALIZER(0);
/* Set by the worker when it has laid the widgets out again; taken by
 * the main thread, whose frame time counter a relayout resets */
static retro_atomic_int_t widget_relayout_done = RETRO_ATOMIC_INT_INITIALIZER(0);
/* A teardown gfx_widgets_deinit_async() handed off: run on the main
 * thread once the video thread has passed a fence queued behind the
 * frame in flight. Main thread only, but the fence. */
static bool               widget_teardown_due;
static bool               widget_fence_posted;
static bool               widget_init_retry;
static retro_atomic_int_t widget_fence;
#endif

/* Recompute the layout variables that depend on whether widget icons
 * are loaded.  Called from gfx_widgets_layout() during context_reset,
 * and again from the async icon load callback when icons arrive. */
static void gfx_widgets_update_icon_layout(dispgfx_widget_t *p_dispwidget)
{
   bool has_icons = !!(p_dispwidget->flags & DISPGFX_WIDGET_FLAG_MSG_QUEUE_HAS_ICONS);

   if (has_icons)
   {
      p_dispwidget->msg_queue_icon_size_y         = p_dispwidget->msg_queue_height;
      p_dispwidget->msg_queue_icon_size_x         = p_dispwidget->msg_queue_icon_size_y;
   }
   else
   {
      p_dispwidget->msg_queue_icon_size_x         = p_dispwidget->msg_queue_height / 4.0f;
      p_dispwidget->msg_queue_icon_size_y         = p_dispwidget->msg_queue_icon_size_x;
   }

   p_dispwidget->msg_queue_internal_icon_size     = p_dispwidget->msg_queue_icon_size_y;
   p_dispwidget->msg_queue_icon_offset_y          = (p_dispwidget->msg_queue_icon_size_y - p_dispwidget->msg_queue_height) / 2;
   p_dispwidget->msg_queue_scissor_start_x        = p_dispwidget->msg_queue_spacing + p_dispwidget->msg_queue_icon_size_x - (p_dispwidget->msg_queue_icon_size_x * 0.28928571428f);

   p_dispwidget->msg_queue_regular_text_start     = p_dispwidget->msg_queue_rect_start_x + p_dispwidget->msg_queue_icon_size_x + (p_dispwidget->simple_widget_padding / 2.5f);
   p_dispwidget->msg_queue_task_text_start_x      = p_dispwidget->msg_queue_rect_start_x + (p_dispwidget->msg_queue_height / 2.0f) + (p_dispwidget->simple_widget_padding / 2.0f);

   if (!GFX_SURFACE_HANDLE(p_dispwidget->gfx_widgets_icons_textures[MENU_WIDGETS_ICON_HOURGLASS]))
   {
      unsigned inset = p_dispwidget->gfx_widget_fonts.msg_queue.glyph_width * 2;
      /* A missing font can leave a glyph estimate but no line height. */
      p_dispwidget->msg_queue_task_text_start_x -=
            MIN(inset, p_dispwidget->msg_queue_task_text_start_x);
   }

   p_dispwidget->msg_queue_default_rect_width     = VIDEO_SCALE_W(p_dispwidget->last_video_dims)
         - p_dispwidget->msg_queue_regular_text_start - (2 * p_dispwidget->simple_widget_padding);
}

static void gfx_widgets_font_compute_metrics(
      gfx_widget_font_data_t *font_data);

/* Widgets list */
static const gfx_widget_t* const widgets[] = {
#ifdef HAVE_NETWORKING
   &gfx_widget_netplay_chat,
   &gfx_widget_netplay_ping,
#endif
#ifdef HAVE_SCREENSHOTS
   &gfx_widget_screenshot,
#endif
   &gfx_widget_volume,
#ifdef HAVE_CHEEVOS
   &gfx_widget_achievement_popup,
   &gfx_widget_leaderboard_display,
#endif
   &gfx_widget_generic_message,
   &gfx_widget_libretro_message,
   &gfx_widget_progress_message,
   &gfx_widget_load_content_animation,
   &gfx_widget_camera_pip
};

static void msg_widget_msg_transition_animation_done(void *userdata)
{
   disp_widget_msg_t *msg = (disp_widget_msg_t*)userdata;

   if (msg->msg)
      free(msg->msg);
   msg->msg = NULL;

   if (msg->msg_new)
   {
      msg->msg     = msg->msg_new;
      msg->msg_len = msg->layout.msg_new_len;
      msg->msg_new = NULL;
   }

   msg->msg_transition_animation = 0.0f;
}

/* The pending ring: one producer (the main thread), one consumer (the
 * widgets' owner), release/acquire on the two cursors, no lock.  Each
 * side reads its own cursor relaxed and the other's with an acquire
 * load, which is what carries the slot pointer across. */
static bool gfx_widgets_pending_space(dispgfx_widget_t *widgets, int *tail)
{
   int head;
   *tail = retro_atomic_load_relaxed_int(&widgets->msg_queue_tail);
   head  = retro_atomic_load_acquire_int(&widgets->msg_queue_head);
   return *tail - head < MSG_QUEUE_PENDING_MAX;
}

static void gfx_widgets_pending_publish(dispgfx_widget_t *widgets,
      int tail, disp_widget_msg_t *msg)
{
   widgets->msg_queue[(unsigned)tail & (MSG_QUEUE_PENDING_MAX - 1)] = msg;
   retro_atomic_store_release_int(&widgets->msg_queue_tail, tail + 1);
}

static disp_widget_msg_t *gfx_widgets_pending_pop(dispgfx_widget_t *p_dispwidget)
{
   disp_widget_msg_t *msg_widget;
   int head = retro_atomic_load_relaxed_int(&p_dispwidget->msg_queue_head);
   int tail = retro_atomic_load_acquire_int(&p_dispwidget->msg_queue_tail);
   if (head == tail)
      return NULL;
   msg_widget = p_dispwidget->msg_queue[
         (unsigned)head & (MSG_QUEUE_PENDING_MAX - 1)];
   retro_atomic_store_release_int(&p_dispwidget->msg_queue_head, head + 1);
   return msg_widget;
}

static disp_widget_msg_t *gfx_widgets_pending_peek(dispgfx_widget_t *p_dispwidget)
{
   int head = retro_atomic_load_relaxed_int(&p_dispwidget->msg_queue_head);
   int tail = retro_atomic_load_acquire_int(&p_dispwidget->msg_queue_tail);
   if (head == tail)
      return NULL;
   return p_dispwidget->msg_queue[(unsigned)head & (MSG_QUEUE_PENDING_MAX - 1)];
}

/* A task's update on its way to the widgets' owner. The main thread
 * never touches a task's widget: it sends what the task looks like
 * now, and the owner finds the widget by the key the task carries in
 * frontend_userdata - a number, handed on when one task passes its
 * widget to another, and safe to hold after the widget or the task is
 * gone. */
typedef struct gfx_widgets_task_cmd
{
   mpsc_stack_node_t link;  /* first: the stack's, from push to drain */
   char     *title;
   char     *error;
   uintptr_t key;
   uint32_t  ident;
   uint32_t  seq;
   unsigned  duration;
   uint8_t   category;
   uint8_t   task_flags;
   uint8_t   style;
   int8_t    progress;
   bool      rebind;      /* a transfer: the new owner and nothing else */
   bool      heap_owned;
   uint16_t  title_len;
} gfx_widgets_task_cmd_t;

static INLINE size_t gfx_widgets_task_title_len(const gfx_widgets_task_cmd_t *cmd)
{
   return cmd->title_len == UINT16_MAX ? strlen(cmd->title) : cmd->title_len;
}

/* Progress is sent every frame and may be dropped past this many
 * updates in flight; a finished task's last update never is. */
#define TASK_CMDS_SOFT_MAX 64

static bool gfx_widgets_task_cmds_backlogged(dispgfx_widget_t *widgets)
{
   return retro_atomic_load_acquire_int(&widgets->task_cmds_count)
         >= TASK_CMDS_SOFT_MAX;
}

/* Only the main thread reserves commands, including transfers. The
 * owner counts each command through its last access, even after drain.
 * Only a zero count lets us reuse slots: a partial drain says nothing
 * about which slots are still in use. */
static gfx_widgets_task_cmd_t gfx_widgets_task_slots[8];
/* Loaned only to the first outstanding command. Its lifetime ends
 * at the same count decrement as the command slot's. */
static char gfx_widgets_completion_title[128];

static gfx_widgets_task_cmd_t *gfx_widgets_task_cmd_alloc(
      dispgfx_widget_t *widgets)
{
   static unsigned used;
   gfx_widgets_task_cmd_t *cmd;
   if (!retro_atomic_fetch_add_int(&widgets->task_cmds_count, 1))
      used = 0;
   if (used < ARRAY_SIZE(gfx_widgets_task_slots))
      return &gfx_widgets_task_slots[used++];

   cmd = (gfx_widgets_task_cmd_t*)malloc(sizeof(*cmd));
   if (cmd)
      cmd->heap_owned = true;
   else
      retro_atomic_fetch_sub_int(&widgets->task_cmds_count, 1);
   return cmd;
}

#define TASK_CMD_NEXT(cmd) ((gfx_widgets_task_cmd_t*)(cmd)->link.next)

/* Everything sent since the last call, oldest first. */
static gfx_widgets_task_cmd_t *gfx_widgets_task_cmds_take(
      dispgfx_widget_t *p_dispwidget)
{
   if (mpsc_stack_empty(&p_dispwidget->task_cmds))
      return NULL;
   return (gfx_widgets_task_cmd_t*)mpsc_stack_reverse(
         mpsc_stack_drain(&p_dispwidget->task_cmds));
}

static void gfx_widgets_task_cmd_free(dispgfx_widget_t *p_dispwidget,
      gfx_widgets_task_cmd_t *cmd)
{
   if (cmd->title != gfx_widgets_completion_title)
      free(cmd->title);
   free(cmd->error);
   if (cmd->heap_owned)
      free(cmd);
   retro_atomic_fetch_sub_int(&p_dispwidget->task_cmds_count, 1);
}

/* Bumped by the widgets' owner whenever it loses what a task last
 * sent it - a task widget freed, an update dropped or discarded - so
 * the main thread sends the task's title again (see
 * gfx_widgets_msg_queue_push()). Static, not in dispgfx_widget_t: it
 * must not return to a value a task recorded when the widgets are
 * cleared for a reinit. */
static retro_atomic_int_t gfx_widgets_task_text_epoch;

static void gfx_widgets_task_text_lost(void)
{
   retro_atomic_fetch_add_int(&gfx_widgets_task_text_epoch, 1);
}

static void gfx_widgets_task_cmds_discard(dispgfx_widget_t *p_dispwidget)
{
   gfx_widgets_task_cmd_t *cmd = gfx_widgets_task_cmds_take(p_dispwidget);
   if (cmd)
      gfx_widgets_task_text_lost();
   while (cmd)
   {
      gfx_widgets_task_cmd_t *next = TASK_CMD_NEXT(cmd);
      gfx_widgets_task_cmd_free(p_dispwidget, cmd);
      cmd                          = next;
   }
}

/* Task widgets not yet on screen were never animated or counted: an
 * update to one that is still waiting changes its text and starts
 * nothing (gfx_widgets_task_cmd_apply()), so there is no animation
 * left pointing into what is freed here. */
static void gfx_widgets_task_pending_discard(dispgfx_widget_t *p_dispwidget)
{
   unsigned i;
   if (p_dispwidget->task_pending_size)
      gfx_widgets_task_text_lost();
   for (i = 0; i < p_dispwidget->task_pending_size; i++)
   {
      disp_widget_msg_t *msg_widget = p_dispwidget->task_pending[i];
      free(msg_widget->msg);
      free(msg_widget->msg_new);
      free(msg_widget);
   }
   p_dispwidget->task_pending_size = 0;
}

/* The next message to go on screen: the older of the plain ring's
 * head and the first waiting task widget. */
static disp_widget_msg_t *gfx_widgets_pending_next(dispgfx_widget_t *p_dispwidget)
{
   disp_widget_msg_t *plain = gfx_widgets_pending_peek(p_dispwidget);
   if (     p_dispwidget->task_pending_size
         && (!plain || (int32_t)(p_dispwidget->task_pending[0]->seq
                  - plain->seq) < 0))
   {
      unsigned i;
      disp_widget_msg_t *msg_widget = p_dispwidget->task_pending[0];
      p_dispwidget->task_pending_size--;
      for (i = 0; i < p_dispwidget->task_pending_size; i++)
         p_dispwidget->task_pending[i] = p_dispwidget->task_pending[i + 1];
      return msg_widget;
   }
   return gfx_widgets_pending_pop(p_dispwidget);
}

/* With word_wrap's two-line limit only the first break can be
 * inserted. An existing newline consumes that break. */
static char *gfx_widgets_wrap_space(char *text, unsigned columns)
{
   char *space = NULL;
   unsigned count = 0;
   while (*text && *text != '\n')
   {
      if (*text == ' ')
         space = text;
      if (++count >= columns)
      {
         if (space)
            return space;
         count = 0;
      }
      text += (unsigned char)*text < 0x80 ? 1 : utf8skip(text, 1) - text;
   }
   return NULL;
}

/* Width, wrap and height of a plain message, from the font the widgets
 * draw with, on the thread that owns it: the consumer of the message
 * queue (gfx_widgets_iterate_frame()), not whoever pushed it. Task
 * messages are measured where the owner applies their updates. */
static void gfx_widgets_msg_measure(dispgfx_widget_t *p_dispwidget,
      disp_widget_msg_t *msg_widget)
{
   size_t len = msg_widget->msg_len;
   /* Compute rect width, wrap if necessary */
   /* Single line text > two lines text > two lines
    * text with expanded width */
   unsigned rect_width                 = p_dispwidget->msg_queue_default_rect_width;
   unsigned text_width                 = font_driver_get_message_width(
         p_dispwidget->gfx_widget_fonts.msg_queue.font,
         msg_widget->msg,
         len,
         1.0f);
   msg_widget->layout.text_height             = p_dispwidget->gfx_widget_fonts.msg_queue.line_height;
   if (text_width > rect_width)
   {
      char *space;
      char *last_break;

      /* If the second line is too short, the widget may
       * look unappealing - ensure that second line is at
       * least 25% of the total width */
      if ((text_width - (text_width >> 2)) < rect_width)
         rect_width = text_width - (text_width >> 2);

      space = gfx_widgets_wrap_space(msg_widget->msg,
            (unsigned)((len * rect_width) / text_width));
      last_break = strrchr(msg_widget->msg, '\n');
      if (!last_break)
         last_break = space;

      /* Measure the original prefix before replacing the space, as
       * font drivers may stop measuring at the first newline. */
      if (last_break)
      {
         size_t offset = last_break - msg_widget->msg;
         len = MAX(offset, len - offset);

         text_width            = font_driver_get_message_width(
            p_dispwidget->gfx_widget_fonts.msg_queue.font,
            msg_widget->msg, len, 1.0f);

         rect_width            = text_width;
         msg_widget->flags    &= ~DISPWIDG_FLAG_SMALL;
      }

      if (space)
         *space = '\n';
      msg_widget->layout.text_height *= 2;
   }
   else
   {
      rect_width = text_width;
      if (strchr(msg_widget->msg, '\n'))
      {
         msg_widget->flags &= ~DISPWIDG_FLAG_SMALL;
         msg_widget->layout.text_height *= 2;
      }
   }

   msg_widget->width = rect_width + (p_dispwidget->simple_widget_padding / 2);
}

/* A widget can be passed between tasks - a download hands its widget
 * to the decompress task it spawns - and the per-task lifecycle flags
 * are sticky, so without re-keying they would describe the previous
 * owner: the widget would start dying on the strength of a task that
 * is no longer the one driving it. task->ident is unique per task, so
 * a mismatch is an exact test for "different owner". EXPIRED is left
 * alone: a widget already on its way out stays on its way out. */
static void gfx_widgets_task_rebind(disp_widget_msg_t *msg_widget,
      uint32_t ident)
{
   if (msg_widget->task_ident != ident)
   {
      if (msg_widget->flags & DISPWIDG_FLAG_EXPIRATION_TIMER_STARTED)
      {
         uintptr_t _tag     = (uintptr_t)&msg_widget->expiration_timer;
         gfx_animation_kill_widget_by_tag(&_tag);
         msg_widget->flags &= ~DISPWIDG_FLAG_EXPIRATION_TIMER_STARTED;
      }

      msg_widget->flags    &= ~(DISPWIDG_FLAG_TASK_FINISHED
                              | DISPWIDG_FLAG_TASK_ERROR
                              | DISPWIDG_FLAG_TASK_CANCELLED);
      msg_widget->task_ident = ident;
   }
   msg_widget->flags    |= DISPWIDG_FLAG_TASK;
}

void gfx_widgets_task_transfer(retro_task_t *from, retro_task_t *to)
{
   dispgfx_widget_t *p_dispwidget = &dispwidget_st;
   uintptr_t key                  = (uintptr_t)from->frontend_userdata;
   gfx_widgets_task_cmd_t *cmd;

   to->frontend_userdata   = from->frontend_userdata;
   from->frontend_userdata = NULL;
   /* The owner re-keys the widget on its next frame. Should this not
    * get through, the new task's first update re-keys it instead. */
   if (     !key
         || gfx_widgets_task_cmds_backlogged(p_dispwidget)
         || !(cmd = gfx_widgets_task_cmd_alloc(p_dispwidget)))
      return;
   /* A transfer carries no text, but cleanup always releases both. */
   cmd->title  = NULL;
   cmd->error  = NULL;
   cmd->key    = key;
   cmd->ident  = to->ident;
   cmd->rebind = true;
   mpsc_stack_push(&p_dispwidget->task_cmds, &cmd->link);
}

/* The task's widget, and whether it is still waiting to go on screen */
static disp_widget_msg_t *gfx_widgets_task_widget_find(
      dispgfx_widget_t *p_dispwidget, uintptr_t key, bool *waiting)
{
   size_t i;
   *waiting = false;
   for (i = 0; i < p_dispwidget->current_msgs_size; i++)
   {
      disp_widget_msg_t *msg_widget = p_dispwidget->current_msgs[i];
      if (msg_widget && msg_widget->task_key == key)
         return msg_widget;
   }
   *waiting = true;
   for (i = 0; i < p_dispwidget->task_pending_size; i++)
      if (p_dispwidget->task_pending[i]->task_key == key)
         return p_dispwidget->task_pending[i];
   return NULL;
}

/* On the widgets' owner: bring the task's widget up to date, or make
 * it one. Takes the update's strings. */
static void gfx_widgets_task_cmd_apply(dispgfx_widget_t *p_dispwidget,
      gfx_widgets_task_cmd_t *cmd)
{
   bool waiting                  = false;
   disp_widget_msg_t *msg_widget =
      gfx_widgets_task_widget_find(p_dispwidget, cmd->key, &waiting);

   if (msg_widget)
      gfx_widgets_task_rebind(msg_widget, cmd->ident);
   if (cmd->rebind)
      return;

   /* Usually the owner already has this title. If the widget went
    * away or changed, give it an independent copy before releasing
    * the command. No widget or animation may retain the loan. */
   if (cmd->title == gfx_widgets_completion_title)
   {
      if (msg_widget && string_is_equal(cmd->title, msg_widget->msg_new
               ? msg_widget->msg_new : msg_widget->msg))
         cmd->title = NULL;
      else if (!(cmd->title = strdup(gfx_widgets_completion_title)))
         gfx_widgets_task_text_lost();
   }

   if (!msg_widget)
   {
      char **text = (cmd->error && *cmd->error) ? &cmd->error : &cmd->title;

      /* A task with no title, or a muted one - whose only update is
       * its retirement, for a widget it may have had - spawns nothing,
       * and with no room to wait in the next update tries again */
      if (     !cmd->title
            || (cmd->task_flags & RETRO_TASK_FLG_MUTE))
         return;
      /* The title is spent unused: the next update carries it again */
      if (     p_dispwidget->task_pending_size
               >= ARRAY_SIZE(p_dispwidget->task_pending)
            || !(msg_widget = (disp_widget_msg_t*)calloc(1, sizeof(*msg_widget))))
      {
         gfx_widgets_task_text_lost();
         return;
      }

      /* Take the snapshot text. Leave msg_new empty until a title
       * transition needs a second string. */
      msg_widget->msg_len          = text == &cmd->title
            ? gfx_widgets_task_title_len(cmd) : strlen(*text);
      msg_widget->msg              = *text;
      *text                        = NULL;
      msg_widget->duration         = cmd->duration;
      msg_widget->alpha            = 1.0f;
      msg_widget->alternative_look =
         (cmd->task_flags & RETRO_TASK_FLG_ALTERNATIVE_LOOK) != 0;
      msg_widget->task_key         = cmd->key;
      msg_widget->task_ident       = cmd->ident;
      msg_widget->task_progress    = cmd->progress;
      msg_widget->seq              = cmd->seq;
      /* Default to small single line size and grow when necessary */
      msg_widget->flags            = DISPWIDG_FLAG_SMALL | DISPWIDG_FLAG_TASK;

      if (cmd->category == MESSAGE_QUEUE_CATEGORY_WARNING)
         msg_widget->flags        |= DISPWIDG_FLAG_CATEGORY_WARNING;
      else if (cmd->category == MESSAGE_QUEUE_CATEGORY_ERROR)
         msg_widget->flags        |= DISPWIDG_FLAG_CATEGORY_ERROR;
      else if (cmd->category == MESSAGE_QUEUE_CATEGORY_SUCCESS)
         msg_widget->flags        |= DISPWIDG_FLAG_CATEGORY_SUCCESS;

      if (text == &cmd->error)
         msg_widget->flags        |= DISPWIDG_FLAG_TASK_ERROR;
      if (cmd->task_flags & RETRO_TASK_FLG_CANCELLED)
         msg_widget->flags        |= DISPWIDG_FLAG_TASK_CANCELLED;
      if (cmd->task_flags & RETRO_TASK_FLG_FINISHED)
         msg_widget->flags        |= DISPWIDG_FLAG_TASK_FINISHED;

      if (cmd->style == TASK_STYLE_POSITIVE)
         msg_widget->flags        |= DISPWIDG_FLAG_POSITIVE;
      else if (cmd->style == TASK_STYLE_NEGATIVE)
         msg_widget->flags        |= DISPWIDG_FLAG_NEGATIVE;

      msg_widget->width            = font_driver_get_message_width(
            p_dispwidget->gfx_widget_fonts.msg_queue.font,
            msg_widget->msg, msg_widget->msg_len, 1.0f) +
            p_dispwidget->simple_widget_padding / 2;

      /* Use big size only when needed */
      if (strchr(msg_widget->msg, '\n'))
         msg_widget->flags &= ~DISPWIDG_FLAG_SMALL;

      p_dispwidget->task_pending[p_dispwidget->task_pending_size++] = msg_widget;
      return;
   }

   /* Update task info */
   if (msg_widget->flags & DISPWIDG_FLAG_EXPIRATION_TIMER_STARTED)
   {
      uintptr_t _tag     = (uintptr_t)&msg_widget->expiration_timer;
      gfx_animation_kill_widget_by_tag(&_tag);
      msg_widget->flags &= ~DISPWIDG_FLAG_EXPIRATION_TIMER_STARTED;
   }

   if (cmd->title &&
         !string_is_equal(cmd->title, msg_widget->msg_new
            ? msg_widget->msg_new : msg_widget->msg))
   {
      uintptr_t title_tag = (uintptr_t)&msg_widget->msg_transition_animation;
      size_t _len = gfx_widgets_task_title_len(cmd);
      unsigned new_width;
      const char *new_title;
      bool animate = !msg_widget->alternative_look && !waiting;

      if (msg_widget->msg_new)
      {
         /* A replacement can return to the title still on screen.
          * Resolve that once here so drawing only tests the pointer. */
         gfx_animation_kill_widget_by_tag(&title_tag);
         free(msg_widget->msg_new);
         if (animate && string_is_equal(cmd->title, msg_widget->msg))
            animate = false;
      }

      new_title   = msg_widget->msg_new      = cmd->title;
      cmd->title                             = NULL;

      new_width   = font_driver_get_message_width(
            p_dispwidget->gfx_widget_fonts.msg_queue.font,
            new_title,
            _len,
            1.0f);

      msg_widget->layout.msg_new_len         = _len;
      msg_widget->msg_transition_animation   = 0;

      /* The old title slides out and the new one in - for a widget
       * that is on screen. One still waiting is not drawn: it takes
       * the new title as it is. An animation started for it would
       * also outlive it when the waiting widgets are discarded (a
       * video driver restart), and write to it once freed. */
      if (animate)
      {
         gfx_animation_ctx_entry_t entry;

         entry.easing_enum    = EASING_OUT_QUAD;
         entry.tag            = title_tag;
         entry.duration       = MSG_QUEUE_ANIMATION_DURATION;
         entry.target_value   = p_dispwidget->msg_queue_height / 2.0f;
         entry.subject        = &msg_widget->msg_transition_animation;
         entry.cb             = msg_widget_msg_transition_animation_done;
         entry.userdata       = msg_widget;

         animate = gfx_animation_push_widget(&entry);
      }
      if (!animate)
         msg_widget_msg_transition_animation_done(msg_widget);

      msg_widget->width = new_width;
   }

   if (cmd->error && *cmd->error)
      msg_widget->flags               |= DISPWIDG_FLAG_TASK_ERROR;
   if (cmd->task_flags & RETRO_TASK_FLG_CANCELLED)
      msg_widget->flags               |= DISPWIDG_FLAG_TASK_CANCELLED;
   if (cmd->task_flags & RETRO_TASK_FLG_FINISHED)
      msg_widget->flags               |= DISPWIDG_FLAG_TASK_FINISHED;
   msg_widget->task_progress     = cmd->progress;
}

/* On the widgets' owner, once a frame: the updates sent since the
 * last one, in the order they were sent. */
static void gfx_widgets_task_cmds_apply(dispgfx_widget_t *p_dispwidget)
{
   gfx_widgets_task_cmd_t *cmd = gfx_widgets_task_cmds_take(p_dispwidget);
   while (cmd)
   {
      gfx_widgets_task_cmd_t *next = TASK_CMD_NEXT(cmd);
      gfx_widgets_task_cmd_apply(p_dispwidget, cmd);
      gfx_widgets_task_cmd_free(p_dispwidget, cmd);
      cmd                          = next;
   }
}

/* One visible stack plus one waiting stack. A slot remains owned until
 * the consumer has detached all timers, even after leaving the ring. */
struct gfx_notification_slot
{
   disp_widget_msg_t widget;
   char text[256];
   retro_atomic_int_t busy;
};

static struct gfx_notification_slot notification_slots[2 * MSG_QUEUE_ONSCREEN_MAX];

static disp_widget_msg_t *gfx_notification_alloc(size_t len)
{
   disp_widget_msg_t *widget;
   if (len < sizeof(notification_slots[0].text))
   {
      unsigned i;
      for (i = 0; i < ARRAY_SIZE(notification_slots); i++)
      {
         struct gfx_notification_slot *slot = &notification_slots[i];
         /* Only the ring producer claims slots. The ring's release
          * publishes the claim and payload together to the consumer. */
         if (retro_atomic_load_acquire_int(&slot->busy))
            continue;
         retro_atomic_store_relaxed_int(&slot->busy, 1);
         widget = &slot->widget;
         memset(widget, 0, sizeof(*widget));
         widget->msg = slot->text;
         widget->flags = DISPWIDG_FLAG_POOLED;
         return widget;
      }
   }
   if (len >= (size_t)-1 - sizeof(*widget))
      return NULL;
   widget = (disp_widget_msg_t*)malloc(sizeof(*widget) + len + 1);
   if (widget)
   {
      memset(widget, 0, sizeof(*widget));
      widget->msg = (char*)(widget + 1);
   }
   return widget;
}

void gfx_widgets_push_notification(const char *msg, size_t len,
      unsigned duration, enum message_queue_category category)
{
   dispgfx_widget_t *p_dispwidget = &dispwidget_st;
   disp_widget_msg_t *msg_widget;
   int tail;

   /* Only this producer advances tail. A free slot stays available
    * while we build the message, so reject overflow before copying. */
   if (!gfx_widgets_pending_space(p_dispwidget, &tail))
      return;

   if (!len && *msg)
      len = strlen(msg);
   if (!(msg_widget = gfx_notification_alloc(len)))
      return;

   msg_widget->msg_len = len;
   memcpy(msg_widget->msg, msg, len);
   msg_widget->msg[len] = '\0';
   msg_widget->duration = duration;
   msg_widget->alpha    = 1.0f;
   msg_widget->seq      = p_dispwidget->msg_seq;
   /* Default to small single line size and grow when necessary */
   msg_widget->flags   |= DISPWIDG_FLAG_SMALL;

   if (category == MESSAGE_QUEUE_CATEGORY_WARNING)
      msg_widget->flags |= DISPWIDG_FLAG_CATEGORY_WARNING;
   else if (category == MESSAGE_QUEUE_CATEGORY_ERROR)
      msg_widget->flags |= DISPWIDG_FLAG_CATEGORY_ERROR;
   else if (category == MESSAGE_QUEUE_CATEGORY_SUCCESS)
      msg_widget->flags |= DISPWIDG_FLAG_CATEGORY_SUCCESS;

   gfx_widgets_pending_publish(p_dispwidget, tail, msg_widget);
   p_dispwidget->msg_seq++;
}

/* The last update cannot retry lost text. Reuse it only on the
 * widget owner, after earlier commands have been applied. A widget
 * showing an error can have different text from the task title. */
static bool gfx_widgets_task_can_finish_without_text(
      dispgfx_widget_t *widgets, uintptr_t key, const retro_task_t *task,
      unsigned text_gen)
{
#ifdef HAVE_THREADS
   bool waiting;
   disp_widget_msg_t *widget;
   if (!widgets->video_st
         || ((video_driver_state_t*)widgets->video_st)->thread_wrapper_active
         || retro_atomic_load_acquire_int(&widgets->task_cmds_count)
         /* Recheck after acquiring FINISHED: the handler may have
          * published its last title or error since the first read. */
         || task_get_text_gen(task) != text_gen)
      return false;
   widget = gfx_widgets_task_widget_find(widgets, key, &waiting);
   return widget && widget->task_ident == task->ident
         && !(widget->flags & (DISPWIDG_FLAG_TASK_ERROR
                            | DISPWIDG_FLAG_TASK_CANCELLED
                            | DISPWIDG_FLAG_TASK_FINISHED
                            | DISPWIDG_FLAG_EXPIRED | DISPWIDG_FLAG_DYING));
#else
   (void)widgets;
   (void)key;
   (void)task;
   (void)text_gen;
   return false;
#endif
}

void gfx_widgets_msg_queue_push(retro_task_t *task, const char *msg,
      unsigned duration, enum message_queue_category category)
{
   dispgfx_widget_t *p_dispwidget = &dispwidget_st;

   if (!task)
   {
      gfx_widgets_push_notification(msg, 0, duration, category);
      return;
   }

   /* The queue sends empty completion notices even for muted tasks.
    * Only an attached widget needs retirement. A NULL message still
    * requests a direct update from the task snapshot. */
   if (msg && !*msg && !task->frontend_userdata)
      return;

   {
      task_progress_snapshot_t snapshot;
      gfx_widgets_task_cmd_t *cmd;
      uintptr_t key       = (uintptr_t)task->frontend_userdata;
      /* Read before the snapshot: see task_get_text_gen() */
      unsigned text_gen   = task_get_text_gen(task);
      unsigned epoch      = (unsigned)retro_atomic_load_acquire_int(
            &gfx_widgets_task_text_epoch);
      /* The owner still has the text this key last carried: nothing
       * of it was lost since, the task changed none of it, and the key
       * is the one it went under, not a widget handed on to this task */
      bool text_shown     = key
            && task->frontend_shown_key      == key
            && task->frontend_shown_text_gen == text_gen
            && task->frontend_shown_epoch    == epoch;
      bool text_copied    = false;
      bool buffer_title   = false;
      unsigned state;

      if (text_shown)
      {
         /* Progress only, as most frames of a running task are: the
          * strings are not copied, and an update that changes nothing
          * is not sent. Always send the final flags. */
         snapshot.title    = NULL;
         snapshot.error    = NULL;
         snapshot.flags    = task_get_flags(task);
         snapshot.progress = task_get_progress(task);
         if (snapshot.flags & RETRO_TASK_FLG_FINISHED)
         {
            text_shown = gfx_widgets_task_can_finish_without_text(
                  p_dispwidget, key, task, text_gen);
            /* Only the main thread pushes. No other producer can
             * claim the first slot between this load and allocation. */
            buffer_title = !text_shown && !retro_atomic_load_acquire_int(
                  &p_dispwidget->task_cmds_count);
         }
      }
      /* Progress is retried next frame. Avoid taking an owned snapshot
       * just to discard it. A final update must always get through. */
      else if (gfx_widgets_task_cmds_backlogged(p_dispwidget)
            && !(task_get_flags(task) & RETRO_TASK_FLG_FINISHED))
         return;

      /* Terminal flags are published even if copying a string fails;
       * the text then counts as not sent */
      if (buffer_title)
         text_copied = task_get_progress_snapshot_buffered(task, &snapshot,
               gfx_widgets_completion_title, sizeof(gfx_widgets_completion_title));
      else if (!text_shown)
         text_copied = task_get_progress_snapshot(task, &snapshot);

      /* progress, flags, style and category: all a cmd carries besides
       * the text, packed */
      state = (unsigned)(uint8_t)snapshot.progress
            | ((unsigned)snapshot.flags        <<  8)
            | ((unsigned)(uint8_t)task->style  << 16)
            | ((unsigned)(uint8_t)category     << 24);
      /* The progress-only path checks capacity after suppressing
       * unchanged updates, without another load on idle frames. */
      if (text_shown && !(snapshot.flags & RETRO_TASK_FLG_FINISHED)
            && (task->frontend_shown_state == state
               || gfx_widgets_task_cmds_backlogged(p_dispwidget)))
         return;

      if (     (!key && (!snapshot.title
                  || (snapshot.flags & RETRO_TASK_FLG_MUTE)))
            || !(cmd = gfx_widgets_task_cmd_alloc(p_dispwidget)))
      {
         if (snapshot.title != gfx_widgets_completion_title)
            free(snapshot.title);
         free(snapshot.error);
         return;
      }

      /* A key of its own, never a task's again: a task that handed
       * its widget on and pushes once more must not reach it. */
      if (!key)
      {
         if (!++p_dispwidget->task_key_last)
            p_dispwidget->task_key_last = 1;
         key                     = p_dispwidget->task_key_last;
         task->frontend_userdata = (void*)key;
      }
      cmd->rebind     = false;
      cmd->title      = snapshot.title;
      cmd->title_len  = snapshot.title ? snapshot.title_len : 0;
      cmd->error      = snapshot.error;
      cmd->key        = key;
      cmd->ident      = task->ident;
      cmd->seq        = p_dispwidget->msg_seq++;
      cmd->duration   = duration;
      cmd->category   = (uint8_t)category;
      cmd->task_flags = snapshot.flags;
      cmd->style      = (uint8_t)task->style;
      cmd->progress   = snapshot.progress;
      mpsc_stack_push(&p_dispwidget->task_cmds, &cmd->link);

      /* What the owner now has of the task */
      task->frontend_shown_state = state;
      if (!text_shown)
      {
         task->frontend_shown_key      = text_copied ? key : 0;
         task->frontend_shown_text_gen = text_gen;
         task->frontend_shown_epoch    = epoch;
      }
   }
}

static void gfx_widgets_move_end(void *userdata)
{
   dispgfx_widget_t *p_dispwidget   = &dispwidget_st;

   p_dispwidget->flags         &= ~DISPGFX_WIDGET_FLAG_MOVING;
}

static void gfx_widgets_msg_queue_expired(void *userdata)
{
   disp_widget_msg_t *msg = (disp_widget_msg_t *)userdata;

   if (msg && !(msg->flags & DISPWIDG_FLAG_EXPIRED))
      msg->flags  |= DISPWIDG_FLAG_EXPIRED;
}

static float gfx_widgets_queue_step(const dispgfx_widget_t *widgets,
      bool msg_is_small)
{
   return widgets->msg_queue_height / (msg_is_small ? 4.0f : 2.0f)
         + widgets->msg_queue_spacing * (msg_is_small ? 1.0f : 2.0f)
         + floorf(widgets->divider_width_1px);
}

static void gfx_widgets_msg_queue_move(dispgfx_widget_t *p_dispwidget)
{
   int i;
   float y = 0;
   bool size_small = false;
   bool moving = false;

   for (i = (int)(p_dispwidget->current_msgs_size - 1); i >= 0; i--)
   {
      disp_widget_msg_t* msg = p_dispwidget->current_msgs[i];

      if (!msg || (msg->flags & DISPWIDG_FLAG_DYING))
         continue;

      size_small             = (   (msg->flags & DISPWIDG_FLAG_TASK)
                                || (msg->flags & DISPWIDG_FLAG_SMALL));

      if (y == 0)
         y += (p_dispwidget->msg_queue_padding * 4.0f);

      y += gfx_widgets_queue_step(p_dispwidget, size_small);

      if (msg->offset_y != ceilf(y))
      {
         gfx_animation_ctx_entry_t entry;

         /* All moves have the same duration. Only an accepted tween
          * can own completion, and the first row may already be in place. */
         entry.cb             = moving ? NULL : gfx_widgets_move_end;
         entry.duration       = MSG_QUEUE_ANIMATION_DURATION;
         entry.easing_enum    = EASING_OUT_QUAD;
         entry.subject        = &msg->offset_y;
         entry.tag            = (uintptr_t)msg;
         entry.target_value   = ceilf(y);
         entry.userdata       = msg;

         if (gfx_animation_push_widget(&entry))
            moving = true;
         else
            msg->offset_y = entry.target_value;
      }
   }
   if (moving)
      p_dispwidget->flags |= DISPGFX_WIDGET_FLAG_MOVING;
}

void gfx_widgets_msg_release(disp_widget_msg_t *msg)
{
   if (msg->flags & DISPWIDG_FLAG_POOLED)
   {
      struct gfx_notification_slot *slot = (struct gfx_notification_slot*)msg;
      retro_atomic_store_release_int(&slot->busy, 0);
   }
   else
      free(msg);
}

static void gfx_widgets_msg_queue_free(
      dispgfx_widget_t *p_dispwidget,
      disp_widget_msg_t *msg)
{
   uintptr_t tag = (uintptr_t)msg;
   uintptr_t hourglass_timer_tag = (uintptr_t)&msg->hourglass_timer;
   uintptr_t title_tag = (uintptr_t)&msg->msg_transition_animation;

   /* Update tasks count. Keyed off the sticky flag rather than
    * task_key, which is cleared when a widget is cut loose. */
   if (msg->flags & DISPWIDG_FLAG_TASK)
   {
      if (p_dispwidget->msg_queue_tasks_count > 0)
         p_dispwidget->msg_queue_tasks_count--;
      if (msg->task_key)
         gfx_widgets_task_text_lost();
   }

   /* Kill all animations */
   gfx_animation_kill_widget_by_tag(&title_tag);
   gfx_animation_kill_widget_by_tag(&hourglass_timer_tag);
   gfx_animation_kill_widget_by_tag(&tag);

   /* Kill all timers */
   if (msg->flags & DISPWIDG_FLAG_EXPIRATION_TIMER_STARTED)
   {
      uintptr_t _tag = (uintptr_t)&msg->expiration_timer;
      gfx_animation_kill_widget_by_tag(&_tag);
   }

   /* Only task titles have independent storage. */
   if (msg->flags & DISPWIDG_FLAG_TASK)
   {
      free(msg->msg);
      free(msg->msg_new);
   }

   p_dispwidget->flags &= ~DISPGFX_WIDGET_FLAG_MOVING;
}

/* Cleanup also accepts caller-owned widgets. Only the queue owns the
 * storage of its entries and may recycle it after detaching callbacks. */
static void gfx_widgets_msg_queue_destroy(dispgfx_widget_t *p_dispwidget,
      disp_widget_msg_t *msg)
{
   gfx_widgets_msg_queue_free(p_dispwidget, msg);
   gfx_widgets_msg_release(msg);
}

static void gfx_widgets_msg_queue_kill_end(void *userdata)
{
   disp_widget_msg_t* msg;
   dispgfx_widget_t *p_dispwidget   = &dispwidget_st;

   if ((msg = p_dispwidget->current_msgs[p_dispwidget->msg_queue_kill]))
   {
      int i;
      /* Remove it from the list */
      for (i = p_dispwidget->msg_queue_kill; i < (int)(p_dispwidget->current_msgs_size - 1); i++)
         p_dispwidget->current_msgs[i] = p_dispwidget->current_msgs[i + 1];

      p_dispwidget->current_msgs_size--;
      p_dispwidget->current_msgs[p_dispwidget->current_msgs_size] = NULL;

      /* clean up the item */
      gfx_widgets_msg_queue_destroy(p_dispwidget, msg);
   }

}

static void gfx_widgets_msg_queue_kill(
      dispgfx_widget_t *p_dispwidget,
      unsigned idx)
{
   gfx_animation_ctx_entry_t entry;
   disp_widget_msg_t *msg = p_dispwidget->current_msgs[idx];

   if (!msg)
      return;

   p_dispwidget->flags         |= DISPGFX_WIDGET_FLAG_MOVING;
   msg->flags                  |= DISPWIDG_FLAG_DYING;

   p_dispwidget->msg_queue_kill = idx;

   /* Drop down */
   entry.cb                     = NULL;
   entry.duration               = MSG_QUEUE_ANIMATION_DURATION;
   entry.easing_enum            = EASING_OUT_QUAD;
   entry.tag                    = (uintptr_t)msg;
   entry.userdata               = NULL;
   entry.subject                = &msg->offset_y;
   entry.target_value           = msg->offset_y -
      p_dispwidget->msg_queue_height / 4;

   gfx_animation_push_widget(&entry);

   /* Fade out */
   entry.cb                     = gfx_widgets_msg_queue_kill_end;
   entry.subject                = &msg->alpha;
   entry.target_value           = 0.0f;

   if (!gfx_animation_push_widget(&entry))
      gfx_widgets_msg_queue_kill_end(NULL);

   /* Move all messages back to their correct position */
   if (p_dispwidget->current_msgs_size != 0)
      gfx_widgets_msg_queue_move(p_dispwidget);
}

void gfx_widgets_draw_icon(
      void *userdata,
      void *data_disp,
      unsigned video_dims,
      unsigned icon_dims,
      uintptr_t texture,
      float x, float y,
      float radians,
      float cosine,
      float sine,
      float *color)
{
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   unsigned icon_height  = VIDEO_SCALE_H(icon_dims);
   gfx_display_ctx_draw_t draw;
   struct video_coords coords;
   math_matrix_4x4 mymat;
   bool rotate;
   gfx_display_t            *p_disp  = (gfx_display_t*)data_disp;
   gfx_display_ctx_driver_t *dispctx = p_disp->dispctx;

   if (!texture)
      return;
   /* Every draw below goes through dispctx; without one there is
    * nothing to render (the context is torn down around a video
    * driver reinit while widget frames may still be submitted). */
   if (!dispctx)
      return;

   /* Borrow the driver matrix for this draw when no rotation is
    * needed. Preserve the zero matrix fallback for missing MVPs. */
   rotate = !dispctx->handles_transform && (cosine != 1.0f || sine != 0.0f);
   draw.matrix_data = NULL;
   if (!dispctx->handles_transform && !rotate && dispctx->get_default_mvp)
      draw.matrix_data = dispctx->get_default_mvp(userdata);

   if (!draw.matrix_data)
   {
      memset(&mymat, 0, sizeof(mymat));
      if (rotate)
         gfx_display_rotate_z(p_disp, &mymat, cosine, sine, userdata);
      draw.matrix_data = &mymat;
   }

   coords.vertices      = 4;
   coords.vertex        = NULL;
   coords.tex_coord     = NULL;
   coords.lut_tex_coord = NULL;
   coords.color         = color;

   draw.pos             = VIDEO_POS_PACK(VIDEO_PX(x),
         VIDEO_PX(video_height - y - icon_height));
   draw.dims            = icon_dims;
   draw.scale_factor    = 1.0f;
   draw.rotation        = radians;
   draw.coords          = &coords;
   draw.texture         = texture;
   draw.pipeline_id     = 0;
   draw.effect          = NULL;

   if (VIDEO_SCALE_H(draw.dims) > 0 && VIDEO_SCALE_W(draw.dims) > 0)
      gfx_display_draw(dispctx, &draw, userdata,
            video_dims);
}

void gfx_widgets_draw_text(
      gfx_widget_font_data_t* font_data,
      const char *text,
      float x, float y,
      unsigned dims,
      uint32_t color,
      enum text_alignment text_align,
      bool draw_outside)
{
   if (!font_data || !text || !*text)
      return;

   gfx_display_draw_text(
         font_data->font,
         text,
         x, y,
         dims,
         color,
         text_align,
         1.0f,
         false,
         0.0f,
         draw_outside);

   font_data->usage_count++;
}

void gfx_widgets_flush_text(
      unsigned video_dims,
      gfx_widget_font_data_t* font_data)
{
   /* Flushing is slow - only do it if font
    * has actually been used */
   if (!font_data)
      return;

   /* A rebuilt font has different metrics; pick them up before
    * anything is drawn with the old ones. Done here rather than only
    * when there is something to flush, so a widget that drew nothing
    * this frame still lays out correctly on the next. */
   gfx_widgets_font_sync(font_data);

   if (font_data->usage_count == 0)
      return;

   if (font_data->font && font_data->font->renderer && font_data->font->renderer->flush)
      font_data->font->renderer->flush(
            gfx_display_output_dims(disp_get_ptr(), video_dims),
            font_data->font->renderer_data);
   font_data->raster_block.carr.coords.vertices = 0;
   font_data->usage_count                       = 0;
}

float gfx_widgets_get_thumbnail_scale_factor(
      unsigned dst_dims, unsigned image_dims)
{
   float dst_ratio;
   float image_ratio;
   float dst_width    = (float)VIDEO_SCALE_W(dst_dims);
   float dst_height   = (float)VIDEO_SCALE_H(dst_dims);
   float image_width  = (float)VIDEO_SCALE_W(image_dims);
   float image_height = (float)VIDEO_SCALE_H(image_dims);

   if (   dst_height   == 0.0f || image_height == 0.0f
       || dst_width    == 0.0f || image_width  == 0.0f)
      return 1.0f;

   dst_ratio      = dst_width   / dst_height;
   image_ratio    = image_width / image_height;

   if (dst_ratio > image_ratio)
      return (dst_height / image_height);
   return (dst_width / image_width);
}

static void gfx_widgets_start_msg_expiration_timer(
      disp_widget_msg_t *msg_widget, unsigned duration)
{
   gfx_timer_ctx_entry_t timer;

   timer.cb       = gfx_widgets_msg_queue_expired;
   timer.duration = duration;
   timer.userdata = msg_widget;

   if (!gfx_animation_timer_start_widget(&msg_widget->expiration_timer, &timer))
      msg_widget->flags |= DISPWIDG_FLAG_EXPIRED;

   msg_widget->flags                   |=
      DISPWIDG_FLAG_EXPIRATION_TIMER_STARTED;
}

static void gfx_widgets_hourglass_tick(void *userdata);

static void gfx_widgets_hourglass_end(void *userdata)
{
   gfx_timer_ctx_entry_t timer;
   disp_widget_msg_t *msg  = (disp_widget_msg_t*)userdata;

   msg->hourglass_rotation = 0.0f;

   timer.cb                = gfx_widgets_hourglass_tick;
   timer.duration          = HOURGLASS_INTERVAL;
   timer.userdata          = msg;

   gfx_animation_timer_start_widget(&msg->hourglass_timer, &timer);
}

static void gfx_widgets_hourglass_tick(void *userdata)
{
   gfx_animation_ctx_entry_t entry;
   disp_widget_msg_t *msg = (disp_widget_msg_t*)userdata;
   uintptr_t          tag = (uintptr_t)msg;

   entry.easing_enum      = EASING_OUT_QUAD;
   entry.tag              = tag;
   entry.duration         = HOURGLASS_DURATION;
   entry.target_value     = -(2 * M_PI);
   entry.subject          = &msg->hourglass_rotation;
   entry.cb               = gfx_widgets_hourglass_end;
   entry.userdata         = msg;

   gfx_animation_push_widget(&entry);
}

static void gfx_widgets_font_init(
      gfx_display_t *p_disp,
      dispgfx_widget_t *p_dispwidget,
      gfx_widget_font_data_t *font_data,
      bool is_threaded, char *font_path, float font_size)
{
   float scaled_size             = font_size * p_dispwidget->last_scale_factor;

   /* Limit minimum font size to keep it readable.
    * Before the match test below, so it compares the size that would
    * actually be built. */
   if (scaled_size < 9)
      scaled_size = 9;

   /* Nothing to do if this is already the font that was asked for.
    * gfx_widgets_layout() runs on any video dimension change, but the
    * size here derives from last_scale_factor alone, so a resize at
    * an unchanged scale asks for the six fonts already loaded.
    *
    * usage_count is still cleared: it counts draws against the font
    * since the last layout pass, and the callers below expect a
    * layout to have reset it whether or not a rebuild happened. */
   if (     !widget_fonts_force
         && font_driver_matches(font_data->font, font_path, scaled_size))
   {
      font_data->usage_count     = 0;
      return;
   }

   /* Get approximate glyph width */
   font_data->glyph_width        = scaled_size * (3.0f / 4.0f);

   /* Create font.
    *
    * Built before the old one is released, and the old one retired
    * rather than freed: gfx_widgets_layout() reaches here from
    * gfx_widgets_iterate(), which runs before the video driver's
    * frame function, so freeing the atlas outright can pull it out
    * from under a command list that still references it. */
   {
      font_data_t *old_font         = font_data->font;

      font_data->font               = gfx_display_font_file(p_disp,
            font_path, scaled_size, is_threaded);

      if (!font_data->font)
         font_data->font            = old_font;
      else if (old_font)
         font_driver_free_deferred(old_font);
   }

   /* Get font metadata. gfx_display_font_file() can fail, and there is
    * no implicit font to fall back on any more, so the approximate
    * glyph width set above has to stand on its own. */
   if (font_data->font)
      gfx_widgets_font_compute_metrics(font_data);

   font_data->usage_count        = 0;
}

/* Recompute the derived metrics if the font has been rebuilt since
 * they were last worked out. Cheap when nothing has changed. The menu
 * drivers get this from font_flush() via font_driver_sync_impl(), but
 * widgets keep their own font struct and flush directly. */
/* Work the derived metrics out. Unconditional: callers that know the
 * font is new must not be turned away by the generation check, since
 * a fresh font_data_t and a fresh font_driver both start at
 * generation 0 and would compare equal. */
static void gfx_widgets_font_compute_metrics(
      gfx_widget_font_data_t *font_data)
{
   int glyph_width;

   if (!font_data || !font_data->font)
      return;

   font_data->metrics_generation = font_driver_get_generation();

   {
      glyph_width                = font_driver_get_message_width(
            font_data->font, "a", 1, 1.0f);
      if (glyph_width > 0)
         font_data->glyph_width  = (float)glyph_width;

      font_data->line_height        = (float)(int)roundf(font_data->font->metrics.height);
      font_data->line_ascender      = (float)(int)roundf(font_data->font->metrics.ascender);
      font_data->line_descender     = (float)(int)roundf(font_data->font->metrics.descender);
      font_data->line_centre_offset = roundf((font_data->font->metrics.ascender
            - font_data->font->metrics.descender) * 0.5f);
   }
}

void gfx_widgets_font_sync(gfx_widget_font_data_t *font_data)
{
   if (!font_data || !font_data->font)
      return;
   /* Nothing has been rebuilt since these were worked out. */
   if (font_data->metrics_generation == font_driver_get_generation())
      return;

   gfx_widgets_font_compute_metrics(font_data);
}

static void gfx_widgets_layout(
      gfx_display_t *p_disp,
      dispgfx_widget_t *p_dispwidget,
      bool is_threaded, const char *dir_assets, char *font_path)
{
   size_t i;

   /* Recorded here rather than at the call sites, so context reset
    * and the in-place rebuild cannot disagree on what is loaded. */
   memset(p_dispwidget->status_preview_width, 0,
         sizeof(p_dispwidget->status_preview_width));
   p_dispwidget->status_text_width = 0;
   p_dispwidget->task_error_label.width = 0;
   memset(p_dispwidget->queue_preview, 0, sizeof(p_dispwidget->queue_preview));
   memset(p_dispwidget->remote_labels, 0, sizeof(p_dispwidget->remote_labels));
   memset(p_dispwidget->indicator_labels, 0, sizeof(p_dispwidget->indicator_labels));
   strlcpy(p_dispwidget->last_font_path, font_path ? font_path : "",
         sizeof(p_dispwidget->last_font_path));

   /* Initialise fonts */
   if (!font_path || !*font_path)
   {
      char font_file[PATH_MAX_LENGTH];
      /* Create regular font */
      gfx_widgets_font_init(p_disp, p_dispwidget,
            &p_dispwidget->gfx_widget_fonts.regular,
            is_threaded, p_dispwidget->ozone_regular_font_path, BASE_FONT_SIZE);
      /* Create bold font */
      gfx_widgets_font_init(p_disp, p_dispwidget,
            &p_dispwidget->gfx_widget_fonts.bold,
            is_threaded, p_dispwidget->ozone_bold_font_path, BASE_FONT_SIZE);

      /* Create msg_queue font */
      {
         const char *lang_font = font_driver_language_font_file();

         if (lang_font)
            fill_pathname_join_special(font_file,
                  p_dispwidget->assets_pkg_dir, lang_font, sizeof(font_file));
         else
            strlcpy(font_file, p_dispwidget->ozone_regular_font_path,
                  sizeof(font_file));
      }
      gfx_widgets_font_init(p_disp, p_dispwidget,
            &p_dispwidget->gfx_widget_fonts.msg_queue,
            is_threaded, font_file, MSG_QUEUE_FONT_SIZE);

      /* Only the message-queue font follows the language; the regular
       * and bold ones are always the ozone faces. Marking it lets a
       * language change rebuild it in place. */
      font_driver_set_language_font(
            p_dispwidget->gfx_widget_fonts.msg_queue.font,
            p_dispwidget->assets_pkg_dir,
            p_dispwidget->ozone_regular_font_path);
   }
   else
   {
      /* Load fonts from user-supplied path */
      gfx_widgets_font_init(p_disp, p_dispwidget,
            &p_dispwidget->gfx_widget_fonts.regular,
            is_threaded, font_path, BASE_FONT_SIZE);
      gfx_widgets_font_init(p_disp, p_dispwidget,
            &p_dispwidget->gfx_widget_fonts.bold,
            is_threaded, font_path, BASE_FONT_SIZE);
      gfx_widgets_font_init(p_disp, p_dispwidget,
            &p_dispwidget->gfx_widget_fonts.msg_queue,
            is_threaded, font_path, MSG_QUEUE_FONT_SIZE);
   }

   /* Calculate dimensions */
   p_dispwidget->simple_widget_padding            = p_dispwidget->gfx_widget_fonts.regular.line_height * (2.0f / 3.0f) + 0.5f;
   p_dispwidget->simple_widget_height             = p_dispwidget->gfx_widget_fonts.regular.line_height + p_dispwidget->simple_widget_padding;

   p_dispwidget->msg_queue_height                 = p_dispwidget->gfx_widget_fonts.msg_queue.line_height * 2.4f * (BASE_FONT_SIZE / MSG_QUEUE_FONT_SIZE);
   p_dispwidget->msg_queue_padding                = (unsigned)(((float)p_dispwidget->gfx_widget_fonts.msg_queue.line_height * (2.0f / 3.0f)) + 0.5f);
   p_dispwidget->msg_queue_spacing                = p_dispwidget->msg_queue_height / 4.0f;
   p_dispwidget->msg_queue_rect_start_x           = ceil(p_dispwidget->msg_queue_padding - (p_dispwidget->simple_widget_padding * 0.10f));

   gfx_widgets_update_icon_layout(p_dispwidget);

   p_dispwidget->divider_width_1px                = 1;
   if (p_dispwidget->last_scale_factor > 1.0f)
      p_dispwidget->divider_width_1px             = (unsigned)(p_dispwidget->last_scale_factor + 0.5f);

   for (i = 0; i < ARRAY_SIZE(widgets); i++)
   {
      const gfx_widget_t* widget = widgets[i];

      if (widget->layout)
         widget->layout(p_dispwidget,
               is_threaded, dir_assets, font_path);
   }
}

unsigned gfx_widgets_layout_dims(unsigned dims, float display_aspect)
{
   unsigned width  = VIDEO_SCALE_W(dims);
   unsigned height = VIDEO_SCALE_H(dims);
   unsigned layout_width;
   if (display_aspect <= 0.0f || !height)
      return dims;
   layout_width    = (unsigned)(height * display_aspect + 0.5f);
   /* Native modes, panels and other windows are left as they are */
   if (layout_width * 2 > width)
      return dims;
   return VIDEO_SCALE_PACK(layout_width, height);
}

/* The scale the widgets lay out at, from the settings: worked out on
 * the main thread, and carried to the threaded video worker in the
 * frame (video_frame_info_t.widget_scale_factor) */
float gfx_widgets_scale_factor(void *data_disp, void *settings_data,
      unsigned dims, bool fullscreen)
{
   gfx_display_t *p_disp            = (gfx_display_t*)data_disp;
   /* c.f. https://gcc.gnu.org/bugzilla/show_bug.cgi?id=323
    * On some platforms (e.g. 32-bit x86 without SSE),
    * GCC can produce inconsistent floating point results
    * depending upon optimisation level. This can break
    * floating point variable comparisons. A workaround is
    * to declare the affected variable as 'volatile', which
    * disables optimisations and removes excess precision
    * (https://gcc.gnu.org/bugzilla/show_bug.cgi?id=323#c87) */
   volatile float scale_factor      = 0.0f;
   scale_factor = gfx_display_get_dpi_scale(p_disp,
         settings_data, dims, fullscreen, true);
   return scale_factor;
}

/* Relayout when the screen, the scale factor or the notification font
 * changes, on the thread that owns the widgets, which builds their
 * fonts too. The font is watched here rather than from a settings
 * callback because the rebuild needs the video driver up and the
 * thread that drives it, which is what runs once a frame here. */
static INLINE bool gfx_widgets_update_layout(
      gfx_display_t *p_disp, float scale_factor,
      unsigned dims, const char *dir_assets, char *font_path,
      bool is_threaded)
{
   dispgfx_widget_t *p_dispwidget   = &dispwidget_st;
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
   /* Keep live resizing out of font atlas construction. */
   if (p_dispwidget->last_scale_factor > 0.0f && win32_message_modal_active())
      scale_factor = p_dispwidget->last_scale_factor;
#endif


   if ((scale_factor != p_dispwidget->last_scale_factor) ||
       (dims         != p_dispwidget->last_video_dims) ||
       !string_is_equal(p_dispwidget->last_font_path,
             font_path ? font_path : "") ||
       retro_atomic_load_acquire_int(&widget_fonts_reload))
   {
      p_dispwidget->last_scale_factor = scale_factor;
      if (dims != p_dispwidget->last_video_dims)
      {
         unsigned side = gfx_widgets_icon_side(dims);
         /* Retarget unfinished uploads in either direction. Already large
          * enough icons are skipped by the upload pass. */
         if (!widget_icon_work || side != widget_icon_target)
         {
            widget_icon_target = side;
            widget_icon_next   = 0;
         }
      }
      p_dispwidget->last_video_dims   = dims;
      widget_fonts_force              = retro_atomic_cas_int(
            &widget_fonts_reload, 1, 0);

      /* Note: We don't need a full context reset here
       * > Just rescale layout */
      gfx_widgets_layout(p_disp, p_dispwidget,
            is_threaded, dir_assets, font_path);
      widget_fonts_force              = false;
      return true;
   }
   /* A stable layout leaves room for one upload. */
   if (widget_icon_next < MENU_WIDGETS_ICON_LAST)
      gfx_widgets_upgrade_icon(p_dispwidget);
   return false;
}

/* Once a frame: the widgets' own iterate() and the message queue. On
 * the threaded video worker when it draws the widgets. */
static INLINE void gfx_widgets_iterate_frame(
      unsigned dims, bool fullscreen,
      const char *dir_assets, char *font_path,
      bool is_threaded)
{
   size_t i;
   dispgfx_widget_t *p_dispwidget   = &dispwidget_st;

   for (i = 0; i < ARRAY_SIZE(widgets); i++)
   {
      const gfx_widget_t* widget = widgets[i];

      if (widget->iterate)
         widget->iterate(p_dispwidget,
               dims, fullscreen,
               dir_assets, font_path, is_threaded);
   }

   /* Messages queue */

   gfx_widgets_task_cmds_apply(p_dispwidget);

   /* Consume one message if available.  current_msgs[] and the MOVING
    * flag belong to this thread, the one that owns the widgets.  The
    * pending ring is shared with its producer and popped without a
    * lock; a push that lands just after the pop is taken on the next
    * frame. */
   if (    !(p_dispwidget->flags & DISPGFX_WIDGET_FLAG_MOVING)
         && (p_dispwidget->current_msgs_size < ARRAY_SIZE(p_dispwidget->current_msgs)))
   {
      disp_widget_msg_t *msg_widget = gfx_widgets_pending_next(p_dispwidget);

      if (msg_widget)
      {
         /* Plain messages arrive unmeasured; this thread owns the font */
         if (!(msg_widget->flags & DISPWIDG_FLAG_TASK) && !msg_widget->width)
            gfx_widgets_msg_measure(p_dispwidget, msg_widget);

         /* Task messages always appear from the bottom of the screen, append it */
         if (   p_dispwidget->msg_queue_tasks_count == 0
             || (msg_widget->flags & DISPWIDG_FLAG_TASK))
            p_dispwidget->current_msgs[p_dispwidget->current_msgs_size] = msg_widget;
         /* Regular messages are always above tasks, make room and insert it */
         else
         {
            unsigned idx = (unsigned)(p_dispwidget->current_msgs_size -
               p_dispwidget->msg_queue_tasks_count);
            for (i = p_dispwidget->current_msgs_size; i > idx; i--)
               p_dispwidget->current_msgs[i] = p_dispwidget->current_msgs[i - 1];
            p_dispwidget->current_msgs[idx] = msg_widget;
         }

         p_dispwidget->current_msgs_size++;

         /* Start expiration timer if not associated to a task */
         if (!(msg_widget->flags & DISPWIDG_FLAG_TASK))
         {
            if (!(msg_widget->flags & DISPWIDG_FLAG_EXPIRATION_TIMER_STARTED))
               gfx_widgets_start_msg_expiration_timer(
                  msg_widget, MSG_QUEUE_ANIMATION_DURATION * 2
                  + msg_widget->duration);
         }
         /* Else, start hourglass animation timer */
         else
         {
            p_dispwidget->msg_queue_tasks_count++;
            gfx_widgets_hourglass_end(msg_widget);
         }

         if (p_dispwidget->current_msgs_size != 0)
            gfx_widgets_msg_queue_move(p_dispwidget);
      }
   }

   /* Kill first expired message */
   /* Start expiration timer of dead tasks */
   for (i = 0; i < p_dispwidget->current_msgs_size; i++)
   {
      disp_widget_msg_t *msg_widget = p_dispwidget->current_msgs[i];

      if (!msg_widget)
         continue;

      if (      (msg_widget->flags & DISPWIDG_FLAG_TASK)
            &&   ((msg_widget->flags & DISPWIDG_FLAG_TASK_FINISHED)
               || (msg_widget->flags & DISPWIDG_FLAG_TASK_CANCELLED)))
         if (!(msg_widget->flags & DISPWIDG_FLAG_EXPIRATION_TIMER_STARTED))
            gfx_widgets_start_msg_expiration_timer(msg_widget, TASK_FINISHED_DURATION);

      if (      (msg_widget->flags   & DISPWIDG_FLAG_EXPIRED)
            && !(p_dispwidget->flags & DISPGFX_WIDGET_FLAG_MOVING))
      {
         gfx_widgets_msg_queue_kill(p_dispwidget,
               (unsigned)i);
         break;
      }
   }
}

void gfx_widgets_iterate(
      void *data_disp,
      void *settings_data,
      unsigned dims, bool fullscreen,
      const char *dir_assets, char *font_path,
      bool is_threaded)
{
   dims = gfx_widgets_layout_dims(dims, video_driver_ui_display_aspect());
   /* A relayout resets the frame time counter */
   if (gfx_widgets_update_layout((gfx_display_t*)data_disp,
            gfx_widgets_scale_factor(data_disp, settings_data, dims,
               fullscreen),
            dims, dir_assets, font_path, is_threaded))
      video_driver_monitor_reset();
   gfx_widgets_iterate_frame(dims, fullscreen,
         dir_assets, font_path, is_threaded);
}

#ifdef HAVE_THREADS
void gfx_widgets_iterate_main(void)
{
   if (     retro_atomic_load_relaxed_int(&widget_relayout_done)
         && retro_atomic_cas_int(&widget_relayout_done, 1, 0))
      video_driver_monitor_reset();
}
#endif

void gfx_widgets_draw_text_len(gfx_widget_font_data_t *font,
      const char *text, size_t len, float x, float y, unsigned dims,
      uint32_t color, enum text_alignment align, bool draw_outside)
{
   if (!len)
      return;
   gfx_display_draw_text_len(font->font, text, len, x, y, dims,
         color, align, 1.0f, false, 0.0f, draw_outside);
   font->usage_count++;
}

struct gfx_indicator_row
{
   int cursor;
   int edge_y;
   int bar_left, bar_right;
   unsigned rgb;
   bool left, bottom;
};

/* Translations live in immutable tables. A language change selects
 * a different entry, and font rebuilds clear the cached metrics. */
static INLINE void gfx_widgets_measure_label(gfx_widget_indicator_label_t *label,
      const char *txt, gfx_widget_font_data_t *font)
{
   if (label->text != txt || label->width <= 0)
   {
      label->text  = txt;
      label->len   = strlen(txt);
      label->width = font_driver_get_message_width(font->font,
            txt, label->len, 1.0f);
   }
}

static void gfx_widgets_draw_indicator(
      dispgfx_widget_t *p_dispwidget,
      gfx_display_t *p_disp, gfx_display_ctx_driver_t *dispctx,
      void *userdata, unsigned video_dims, struct gfx_indicator_row *row,
      enum gfx_widgets_icon id, enum msg_hash_enums msg)
{
   uintptr_t icon = GFX_SURFACE_HANDLE(p_dispwidget->gfx_widgets_icons_textures[id]);
   gfx_widget_indicator_label_t *label = &p_dispwidget->indicator_labels[id];
   int height = p_dispwidget->simple_widget_height;
   int x, y, width;

   if (icon)
      width = height = height * 2;
   else
   {
      const char *txt = msg_hash_to_str(msg);
      gfx_widgets_measure_label(label, txt, &p_dispwidget->gfx_widget_fonts.regular);
      width = label->width + p_dispwidget->simple_widget_padding * 2;
   }

   x = row->left ? row->cursor : row->cursor - width;
   row->cursor += row->left ? width : -width;
   y = row->bottom ? row->edge_y - height : row->edge_y;
   if (row->bar_right > row->bar_left && x < row->bar_right && x + width > row->bar_left)
      y += row->bottom ? -(int)p_dispwidget->simple_widget_height
                       : (int)p_dispwidget->simple_widget_height;

   gfx_display_set_alpha(p_dispwidget->backdrop_orig, DEFAULT_BACKDROP);
   gfx_display_draw_quad(p_disp, userdata, video_dims, x, y,
         VIDEO_SCALE_PACK(width, height), video_dims, p_dispwidget->backdrop_orig, NULL);
   if (icon)
   {
      float *color = p_dispwidget->pure_white;
      float tint[16];
      if (row->rgb != 0xffffff)
      {
         unsigned i;
         for (i = 0; i < 16; i += 4)
         {
            tint[i]     = HEX_R(row->rgb);
            tint[i + 1] = HEX_G(row->rgb);
            tint[i + 2] = HEX_B(row->rgb);
            tint[i + 3] = 1.0f;
         }
         color = tint;
      }
      gfx_display_blend_begin(dispctx, userdata);
      gfx_widgets_draw_icon(userdata, p_disp, video_dims, VIDEO_SCALE_PACK(width, height),
            icon, x, y, 0.0f, 1.0f, 0.0f, color);
      gfx_display_blend_end(dispctx, userdata);
   }
   else
      gfx_widgets_draw_text_len(&p_dispwidget->gfx_widget_fonts.regular,
            label->text, label->len, x + p_dispwidget->simple_widget_padding,
            y + height / 2.0f + p_dispwidget->gfx_widget_fonts.regular.line_centre_offset,
            video_dims, (row->rgb << 8) | 255, TEXT_ALIGN_LEFT, false);
}

static float msg_queue_bar[16]   = COLOR_HEX_TO_FLOAT(BG_COLOR_MARGIN, 1.0f);
static float msg_queue_red[16]   = COLOR_HEX_TO_FLOAT(ICON_COLOR_RED, 1.0f);
static float msg_queue_green[16] = COLOR_HEX_TO_FLOAT(ICON_COLOR_GREEN, 1.0f);

/* Solid tints are shared across messages. Keep fading draws local so
 * one notification cannot change another's opacity. */
static INLINE float *gfx_widgets_msg_tint(float *base, float alpha,
      float *scratch)
{
   if (alpha == 1.0f)
      return base;

   memcpy(scratch, base, 16 * sizeof(float));
   gfx_display_set_alpha(scratch, alpha);
   return scratch;
}

/* Translate a compact row as one unit. Retain the original inset and
 * fall back to left alignment when a long title fills the viewport. */
static INLINE unsigned gfx_widgets_queue_shift(const dispgfx_widget_t *widgets,
      unsigned viewport, unsigned width)
{
   unsigned margins;
   if (widgets->msg_queue_position <= RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_LEFT)
      return 0;
   margins = widgets->msg_queue_rect_start_x * 2;
   if (viewport <= width || viewport - width <= margins)
      return 0;
   viewport -= width + margins;
   return widgets->msg_queue_position == RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM
         ? viewport / 2 : viewport;
}

static void gfx_widgets_draw_task_msg(
      dispgfx_widget_t *p_dispwidget,
      gfx_display_t *p_disp,
      gfx_display_ctx_driver_t *dispctx,
      disp_widget_msg_t *msg,
      void *userdata,
      unsigned video_dims,
      unsigned alt_slot)
{
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   static float msg_queue_task_progress[16] = COLOR_HEX_TO_FLOAT(BG_COLOR_PROGRESS, 1.0f);
   /* Quads consume the tint immediately or copy it into the vertex batch. */
   float faded[16];

   unsigned msg_queue_height         = p_dispwidget->msg_queue_height;
   unsigned text_color;

   unsigned rect_margin;
   unsigned shift = 0;
   unsigned rect_x;
   unsigned rect_y;
   unsigned rect_width;
   unsigned rect_height;
   float text_y_base;

   float *msg_queue_current_background;

   /* Fixed-size rows avoid formatting and pointer relocations. */
   static const char percentages[][5] = {
      "0%", "1%", "2%", "3%", "4%", "5%", "6%", "7%", "8%", "9%",
      "10%", "11%", "12%", "13%", "14%", "15%", "16%", "17%", "18%", "19%",
      "20%", "21%", "22%", "23%", "24%", "25%", "26%", "27%", "28%", "29%",
      "30%", "31%", "32%", "33%", "34%", "35%", "36%", "37%", "38%", "39%",
      "40%", "41%", "42%", "43%", "44%", "45%", "46%", "47%", "48%", "49%",
      "50%", "51%", "52%", "53%", "54%", "55%", "56%", "57%", "58%", "59%",
      "60%", "61%", "62%", "63%", "64%", "65%", "66%", "67%", "68%", "69%",
      "70%", "71%", "72%", "73%", "74%", "75%", "76%", "77%", "78%", "79%",
      "80%", "81%", "82%", "83%", "84%", "85%", "86%", "87%", "88%", "89%",
      "90%", "91%", "92%", "93%", "94%", "95%", "96%", "97%", "98%", "99%",
      "100%"
   };
   const char *label = NULL;
   bool draw_msg_new = msg->msg_new != NULL;
   bool msg_alternative = msg->alternative_look;
   bool finished = (msg->flags & DISPWIDG_FLAG_TASK_FINISHED) != 0;
   unsigned progress = (unsigned)msg->task_progress;
   bool show_progress = !finished && progress < ARRAY_SIZE(percentages);
   size_t label_len = 0;
   unsigned label_space = 0;
   unsigned glyph_width = p_dispwidget->gfx_widget_fonts.msg_queue.glyph_width;

   if (show_progress)
   {
      label = percentages[progress];
      label_len = progress < 10 ? 2 : progress < 100 ? 3 : 4;
      label_space = glyph_width * ((unsigned)label_len + 2);
   }
   else if (finished && (msg->flags & DISPWIDG_FLAG_TASK_ERROR))
   {
      gfx_widget_indicator_label_t *error = &p_dispwidget->task_error_label;
      label = msg_hash_to_str(MSG_ERROR);
      gfx_widgets_measure_label(error, label, &p_dispwidget->gfx_widget_fonts.msg_queue);
      label_len = error->len;
      /* Reserve a gap and a right inset even for proportional fonts. */
      label_space = error->width > 0 ? (unsigned)error->width + 2 * glyph_width
            : glyph_width * ((unsigned)label_len + 2);
   }

   if (msg_alternative)
      rect_width = video_width;
   else
   {
      rect_width = p_dispwidget->simple_widget_padding + msg->width
            + p_dispwidget->msg_queue_icon_size_x / 2
            + label_space;
   }
   text_color             = COLOR_TEXT_ALPHA(p_dispwidget->msg_queue_text_color, (unsigned)(msg->alpha * 255.0f));

   /* Rect */
   if (finished && msg_alternative)
      msg_queue_current_background = msg_queue_task_progress;
   else
      msg_queue_current_background = p_dispwidget->msg_queue_bg;

   if (msg_alternative)
      msg_queue_height = msg_queue_height + (msg_queue_height >> 1);

   rect_x      = p_dispwidget->msg_queue_rect_start_x;
   rect_y      = video_height - msg->offset_y;
   rect_height = msg_queue_height / 2;
   rect_margin = p_dispwidget->simple_widget_padding * 0.15f;

   if (msg_alternative)
   {
      rect_x      = 0;
      rect_y      = video_height - (rect_height * (int)(alt_slot + 1));
      rect_margin = 0;
   }
   else
   {
      shift = gfx_widgets_queue_shift(p_dispwidget, video_width, rect_width + rect_margin);
      rect_x += shift;
   }

   if (rect_margin)
   {
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_dims,
            rect_x, rect_y,
            VIDEO_SCALE_PACK(rect_margin, rect_height),
            video_dims,
            gfx_widgets_msg_tint(msg_queue_bar, msg->alpha, faded),
            NULL
            );
   }

   /* A solid, full progress bar covers the entire background. During
    * a fade both layers still contribute to the blended result. */
   if (!show_progress || progress != 100 || msg->alpha != 1.0f)
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_dims,
            rect_x + rect_margin, rect_y,
            VIDEO_SCALE_PACK(rect_width, rect_height),
            video_dims,
            gfx_widgets_msg_tint(msg_queue_current_background, msg->alpha, faded),
            NULL
            );

   /* Progress bar */
   if (show_progress && progress)
   {
      unsigned bar_width = progress == 100 ? rect_width : rect_width * progress / 100;

      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_dims,
            rect_x + rect_margin, rect_y,
            VIDEO_SCALE_PACK(bar_width, rect_height),
            video_dims,
            gfx_widgets_msg_tint(msg_queue_task_progress, msg->alpha, faded),
            NULL
            );
   }

   /* Resolve the icon before doing any blend, rotation or tint work. */
   if (dispctx)
   {
      int texture = MENU_WIDGETS_ICON_CHECK;
      float *color = msg_queue_green;
      uintptr_t handle;

      if (!finished)
      {
         texture = MENU_WIDGETS_ICON_HOURGLASS;
         color = msg_queue_bar;
      }
      else if (msg->flags & DISPWIDG_FLAG_POSITIVE)
         texture = MENU_WIDGETS_ICON_ADD;
      else if (msg->flags & (DISPWIDG_FLAG_NEGATIVE | DISPWIDG_FLAG_TASK_ERROR))
      {
         texture = MENU_WIDGETS_ICON_EXIT;
         color = msg_queue_red;
      }

      handle = GFX_SURFACE_HANDLE(p_dispwidget->gfx_widgets_icons_textures[texture]);
      if (handle)
      {
         float radians = finished ? 0.0f : msg->hourglass_rotation;
         float cosine = 1.0f;
         float sine = 0.0f;
         float alpha = msg_alternative ? msg->alpha * 0.5f : msg->alpha;
         if (radians != 0.0f)
         {
            cosine = cosf(radians);
            sine = sinf(radians);
         }
         gfx_display_blend_begin(dispctx, userdata);
         gfx_widgets_draw_icon(
               userdata,
               p_disp,
               video_dims,
               VIDEO_SCALE_PACK(msg_queue_height / 2.5f, msg_queue_height / 2.5f),
               handle,
               rect_x + (msg_queue_height / 12.0f) + (msg_queue_height / MSG_QUEUE_FONT_SIZE),
               rect_y + (msg_queue_height / MSG_QUEUE_FONT_SIZE),
               radians,
               cosine,
               sine,
               gfx_widgets_msg_tint(color, alpha, faded));
         gfx_display_blend_end(dispctx, userdata);
      }
   }

   /* Text */
   text_y_base = rect_y
      + (msg_queue_height / 4.25f)
      + p_dispwidget->gfx_widget_fonts.msg_queue.line_centre_offset;

   if (draw_msg_new)
   {
      gfx_widgets_flush_text(video_dims,
            &p_dispwidget->gfx_widget_fonts.msg_queue);

      gfx_display_scissor_begin(p_disp,
            userdata,
            video_dims,
            rect_x, rect_y, VIDEO_SCALE_PACK(rect_width, rect_height));

      gfx_widgets_draw_text_len(&p_dispwidget->gfx_widget_fonts.msg_queue,
            msg->msg_new, msg->layout.msg_new_len,
            p_dispwidget->msg_queue_task_text_start_x + shift,
            text_y_base - msg_queue_height / 2.0f + msg->msg_transition_animation,
            video_dims,
            text_color,
            TEXT_ALIGN_LEFT,
            true);
   }

   gfx_widgets_draw_text_len(&p_dispwidget->gfx_widget_fonts.msg_queue,
         msg->msg, msg->msg_len,
         p_dispwidget->msg_queue_task_text_start_x + shift,
         text_y_base + msg->msg_transition_animation,
         video_dims,
         text_color,
         TEXT_ALIGN_LEFT,
         true);

   if (draw_msg_new)
   {
      gfx_widgets_flush_text(video_dims,
            &p_dispwidget->gfx_widget_fonts.msg_queue);
      if (dispctx && dispctx->scissor_end)
         dispctx->scissor_end(userdata,
               gfx_display_output_dims(p_disp, video_dims));
   }

   if (label)
   {
      text_color = COLOR_TEXT_ALPHA(p_dispwidget->msg_queue_text_color, (unsigned)(msg->alpha * 128));
      gfx_widgets_draw_text_len(&p_dispwidget->gfx_widget_fonts.msg_queue,
         label, label_len,
         rect_x + rect_width - (msg_alternative ? glyph_width * 3 : glyph_width),
         text_y_base,
         video_dims,
         text_color,
         TEXT_ALIGN_RIGHT,
         true);
   }
}

static void gfx_widgets_draw_regular_msg(
      dispgfx_widget_t *p_dispwidget,
      gfx_display_t *p_disp,
      gfx_display_ctx_driver_t *dispctx,
      disp_widget_msg_t *msg,
      void *userdata,
      unsigned video_dims)
{
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   float faded[16];
   float text_y_base;
   unsigned shift;
   unsigned rect_width;
   unsigned rect_height;
   unsigned rect_margin;
   unsigned text_color;


   /* Background */
   rect_width  = p_dispwidget->simple_widget_padding + msg->width + p_dispwidget->msg_queue_icon_size_x;
   rect_height = p_dispwidget->msg_queue_height;
   rect_margin = p_dispwidget->simple_widget_padding * 0.15f;

   if (msg->flags & DISPWIDG_FLAG_SMALL)
   {
      rect_width  = p_dispwidget->simple_widget_padding + msg->width + p_dispwidget->msg_queue_icon_size_x / 2;
      rect_height = p_dispwidget->msg_queue_height / 2;
   }

   shift = gfx_widgets_queue_shift(p_dispwidget, VIDEO_SCALE_W(video_dims), rect_width);
   gfx_display_draw_quad(
         p_disp,
         userdata,
         video_dims,
         shift + p_dispwidget->msg_queue_rect_start_x + rect_margin,
         video_height - msg->offset_y,
         VIDEO_SCALE_PACK(rect_width - rect_margin, rect_height),
         video_dims,
         gfx_widgets_msg_tint(p_dispwidget->msg_queue_bg, msg->alpha, faded),
         NULL
         );

   gfx_display_draw_quad(
         p_disp,
         userdata,
         video_dims,
         shift + p_dispwidget->msg_queue_rect_start_x,
         video_height - msg->offset_y,
         VIDEO_SCALE_PACK(rect_margin, rect_height),
         video_dims,
         gfx_widgets_msg_tint(msg_queue_bar, msg->alpha, faded),
         NULL
         );

   /* Text */
   text_color = COLOR_TEXT_ALPHA(p_dispwidget->msg_queue_text_color, (unsigned)(msg->alpha*255.0f));

   if (msg->flags & DISPWIDG_FLAG_SMALL)
      text_y_base = video_height
         - msg->offset_y
         + p_dispwidget->msg_queue_height / 4.25f
         + p_dispwidget->gfx_widget_fonts.msg_queue.line_centre_offset;
   else
      text_y_base = video_height
         - msg->offset_y
         + (rect_height - msg->layout.text_height) / 2.0f
         + p_dispwidget->gfx_widget_fonts.msg_queue.line_ascender;

   gfx_widgets_draw_text_len(&p_dispwidget->gfx_widget_fonts.msg_queue,
      msg->msg, msg->msg_len,
      (msg->flags & DISPWIDG_FLAG_SMALL)
         ? shift + p_dispwidget->msg_queue_task_text_start_x
         : shift + p_dispwidget->msg_queue_regular_text_start,
      text_y_base,
      video_dims,
      text_color,
      TEXT_ALIGN_LEFT,
      true);

   /* Icon */
   if (dispctx && (p_dispwidget->flags & DISPGFX_WIDGET_FLAG_MSG_QUEUE_HAS_ICONS)
         && GFX_SURFACE_HANDLE(p_dispwidget->gfx_widgets_icons_textures[MENU_WIDGETS_ICON_INFO]))
   {
      static float msg_queue_info_blue[16]   = COLOR_HEX_TO_FLOAT(ICON_COLOR_BLUE, 1.0f);
      static float msg_queue_info_yellow[16] = COLOR_HEX_TO_FLOAT(ICON_COLOR_YELLOW, 1.0f);
      float *msg_queue_info;
      float icon_size = p_dispwidget->msg_queue_icon_size_x / ((msg->flags & DISPWIDG_FLAG_SMALL) ? 2 : 1);
      /* For warnings and errors, flip the 'i' upside down so it becomes '!' */
      bool invert_y = (msg->flags & (  DISPWIDG_FLAG_CATEGORY_WARNING
                                     | DISPWIDG_FLAG_CATEGORY_ERROR)) != 0;
      float radians = (invert_y ? M_PI : 0.0f);

      /* Tint icon yellow for warnings, red for errors,
       * green for success, and blue for info */
      if (msg->flags & DISPWIDG_FLAG_CATEGORY_WARNING)
         msg_queue_info = msg_queue_info_yellow;
      else if (msg->flags & DISPWIDG_FLAG_CATEGORY_ERROR)
         msg_queue_info = msg_queue_red;
      else if (msg->flags & DISPWIDG_FLAG_CATEGORY_SUCCESS)
         msg_queue_info = msg_queue_green;
      else
         msg_queue_info = msg_queue_info_blue;

      gfx_display_blend_begin(dispctx, userdata);

      gfx_widgets_draw_icon(
            userdata,
            p_disp,
            video_dims,
            VIDEO_SCALE_PACK(icon_size, icon_size),
            GFX_SURFACE_HANDLE(p_dispwidget->gfx_widgets_icons_textures[MENU_WIDGETS_ICON_INFO]),
            shift + p_dispwidget->msg_queue_rect_start_x
                  + (p_dispwidget->msg_queue_height / 10.0f),
            video_height - msg->offset_y - p_dispwidget->msg_queue_icon_offset_y,
            radians,
            invert_y ? -1.0f : 1.0f,
            0.0f,
            gfx_widgets_msg_tint(msg_queue_info, msg->alpha, faded));

      gfx_display_blend_end(dispctx, userdata);
   }
}

/* Borrow static labels for synchronous draws only. No queue entries,
 * task objects, timers or title copies are created by the editor. */
static void gfx_widgets_queue_preview(dispgfx_widget_t *widgets,
      gfx_display_t *disp, gfx_display_ctx_driver_t *ctx,
      void *userdata, unsigned dims, unsigned count)
{
   static const enum msg_hash_enums labels[] = {
      MSG_DOWNLOADING, MSG_WIDGET_PREVIEW, MSG_SCREENSHOT_SAVED, MSG_SAVED_STATE_TO_SLOT_AUTO
   };
   disp_widget_msg_t sample = {0};
   gfx_widget_font_data_t *font = &widgets->gfx_widget_fonts.msg_queue;
   unsigned i;
   sample.alpha = 1.0f;
   sample.task_progress = 50;
   sample.offset_y = widgets->msg_queue_padding * 4.0f;
   for (i = 0; i < count; i++)
   {
      unsigned index = count == 1 ? 1 : i;
      gfx_widget_indicator_label_t *label = &widgets->queue_preview[index];
      const char *text = msg_hash_to_str(labels[index]);
      sample.offset_y += gfx_widgets_queue_step(widgets, index == 0);
      if (sample.offset_y > VIDEO_SCALE_H(dims))
         break;
      if (label->text != text)
      {
         label->text = text;
         label->len = strlen(text);
         label->width = font_driver_get_message_width(font->font, text, label->len, 1.0f);
      }
      sample.msg = (char*)text;
      sample.msg_len = label->len;
      sample.width = label->width + widgets->simple_widget_padding / 2;
      if (!index)
      {
         sample.flags = DISPWIDG_FLAG_TASK;
         gfx_widgets_draw_task_msg(widgets, disp, ctx, &sample, userdata, dims, 0);
      }
      else
      {
         sample.flags = 0;
         sample.layout.text_height = font->line_height;
         gfx_widgets_draw_regular_msg(widgets, disp, ctx, &sample, userdata, dims);
      }
   }
}

bool gfx_widgets_visible(void *data)
{
   size_t i;
   video_frame_info_t *video_info = (video_frame_info_t*)data;
   dispgfx_widget_t *p_dispwidget = (dispgfx_widget_t*)video_info->widgets_userdata;
   bool fps_show                  = video_info->fps_show;
   bool framecount_show           = video_info->framecount_show;
   bool memory_show               = video_info->memory_show;
   bool core_status_msg_show      = video_info->core_status_msg_show;
   bool time_show                 = video_info->time_show;
   uint32_t video_flags           = video_info->video_st_flags;
   bool widgets_is_paused         = (video_flags & VIDEO_FLAG_WIDGETS_PAUSED) != 0;
   bool widgets_is_fastmotion     = (video_flags & VIDEO_FLAG_WIDGETS_FASTMOTION) != 0;
   bool widgets_is_slowmotion     = (video_flags & VIDEO_FLAG_WIDGETS_SLOWMOTION) != 0;
   bool widgets_is_rewinding      = (video_flags & VIDEO_FLAG_WIDGETS_REWINDING) != 0;
   bool notifications_hidden      = video_info->notifications_hidden || video_info->msg_queue_delay;

   if (!video_info->widgets_active)
      return false;
#ifdef HAVE_THREADS
   if (     !retro_atomic_load_acquire_int(&p_dispwidget->worker)
         && p_dispwidget->video_st
         && ((video_driver_state_t*)p_dispwidget->video_st)->thread_wrapper_active)
      return false;
#endif

#ifdef HAVE_MENU
   if ((video_info->menu_st_flags & MENU_ST_FLAG_SCREENSAVER_ACTIVE))
      return false;
#endif

#if defined(HAVE_MENU) && defined(HAVE_OZONE)
   if (ozone_game_media_showing())
      return true;
#endif
   if (video_info->remote_pad_bar)
      return true;
   if (notifications_hidden)
      return false;
   if (video_info->widget_volume_preview || video_info->widget_core_message_placing
         || video_info->widget_playback_placing
         || video_info->widget_status_placing || video_info->widget_stats_placing
         || video_info->widget_tracker_preview
         || video_info->widget_unlock_preview
         || video_info->widget_shot_placing
         || video_info->widget_notification_placing || video_info->widget_load_placing)
      return true;

#ifdef HAVE_TRANSLATE
   if (gfx_widgets_ai_service_overlay_get_state() > 0)
      return true;
#endif

   if (     fps_show
         || framecount_show
         || memory_show
         || core_status_msg_show
         || time_show)
      return true;

   if (     widgets_is_paused
         || widgets_is_fastmotion
         || widgets_is_slowmotion
         || widgets_is_rewinding)
      return true;

   for (i = 0; i < ARRAY_SIZE(widgets); i++)
   {
      const gfx_widget_t* widget = widgets[i];
      if (widget->visible && widget->visible())
         return true;
   }

   if (p_dispwidget->current_msgs_size)
      return true;

   return false;
}

static void gfx_widgets_remote_pad(video_frame_info_t *info,
      gfx_display_t *disp, dispgfx_widget_t *widgets)
{
   gfx_widget_font_data_t *font = &widgets->gfx_widget_fonts.regular;
   unsigned state = info->remote_pad_bar;
   unsigned status = state & REMOTE_BAR_STATUS_MASK;
   unsigned focus = state >> REMOTE_BAR_FOCUS_SHIFT;
   bool open = (state & REMOTE_BAR_OPEN) != 0;
   struct remote_bar_rect r = remote_bar_bounds(VIDEO_SCALE_W(info->dims),
         VIDEO_SCALE_H(info->dims), open);
   static float dark[16] = COLOR_HEX_TO_FLOAT(0x101923, 0.94f);
   static float selected[16] = COLOR_HEX_TO_FLOAT(0x245e86, 1.0f);
   static float green[16] = COLOR_HEX_TO_FLOAT(0x46dfab, 1.0f);
   static float amber[16] = COLOR_HEX_TO_FLOAT(0xffbf55, 1.0f);
   static float red[16] = COLOR_HEX_TO_FLOAT(0xff6868, 1.0f);
   unsigned i;
   int line = r.h / 12 + 1;
   int width = open ? 5 * r.w : r.w;
   if (r.h < 4)
      return;
   gfx_display_draw_quad(disp, info->userdata, info->dims, r.x, r.y,
         VIDEO_SCALE_PACK(width, r.h), info->dims, dark, NULL);
   if (open && focus)
      gfx_display_draw_quad(disp, info->userdata, info->dims,
            r.x + (focus - 1) * r.w, r.y, VIDEO_SCALE_PACK(r.w, r.h),
            info->dims, selected, NULL);
   gfx_display_draw_quad(disp, info->userdata, info->dims, r.x, r.y + r.h - line,
         VIDEO_SCALE_PACK(width, line), info->dims,
         status == REMOTE_BAR_CONNECTED ? green :
         status == REMOTE_BAR_LOST ? red : amber, NULL);
   if (!open)
   {
      static float white[16] = COLOR_HEX_TO_FLOAT(0xe4efff, 1.0f);
      int dot = r.h / 6 + 1;
      for (i = 0; i < 3; i++)
         gfx_display_draw_quad(disp, info->userdata, info->dims,
               r.x + (r.w - dot) / 2 + ((int)i - 1) * dot * 2,
               r.y + (r.h - line - dot) / 2, VIDEO_SCALE_PACK(dot, dot),
               info->dims, white, NULL);
      return;
   }
   for (i = 0; i < ARRAY_SIZE(widgets->remote_labels); i++)
   {
      gfx_widget_indicator_label_t *metrics = &widgets->remote_labels[i];
      const char *label = i == 0 ? "<" : i == 1 ? ">" :
            msg_hash_to_str(i == 2 ? MENU_ENUM_LABEL_VALUE_AUTO :
                  i == 3 ? MSG_REMOTE_PAD_EDIT : MSG_REMOTE_PAD_EXIT);
      float scale;
      gfx_widgets_measure_label(metrics, label, font);
      scale = metrics->width > r.w * 0.88f ? r.w * 0.88f / metrics->width : 1.0f;
      if (font->line_height * scale > r.h * 0.65f)
         scale = r.h * 0.65f / font->line_height;
      gfx_display_draw_text_len(font->font, label, metrics->len,
            r.x + (i + 0.5f) * r.w, r.y + (r.h - line) * 0.5f
            + font->line_centre_offset * scale, info->dims,
            0xffffffff, TEXT_ALIGN_CENTER, scale, false, 0.0f, true);
      font->usage_count++;
   }
}

#if defined(HAVE_MENU) && defined(HAVE_OZONE)
/* Keep minutes compact below one hour, including fractional seconds. */
static const char *gfx_widgets_track_time(char *buf, size_t size,
      int64_t us, int64_t duration)
{
   menu_media_controls_time(buf, size, us, duration);
   if (buf[0] == '0' && buf[1] == ':')
      return buf + (buf[2] == '0' ? 3 : 2);
   return buf;
}

/* Shorten long UTF-8 filenames in bounded steps on narrow insets. */
static size_t gfx_widgets_track_fit(gfx_widget_font_data_t *font,
      const char **name, unsigned room, char *buf, size_t capacity)
{
   size_t len = strlen(*name);
   size_t low = 0, high, size;
   if (font_driver_get_message_width(font->font, *name, len, 1.0f) <= (int)room)
      return len;
   high = MIN(len, capacity);
   while (low < high)
   {
      size_t mid = low + (high - low + 1) / 2;
      size = gfx_media_title_copy(buf, mid, *name, len);
      if (font_driver_get_message_width(font->font, buf, size, 1.0f) <= (int)room)
         low = mid;
      else
         high = mid - 1;
   }
   size = gfx_media_title_copy(buf, low, *name, len);
   *name = buf;
   return size;
}

static bool gfx_widgets_player_icon(video_frame_info_t *info,
      enum gfx_widgets_icon id, unsigned x, unsigned y, unsigned side, float *color)
{
   gfx_display_t *disp = (gfx_display_t*)info->disp_userdata;
   uintptr_t icon = GFX_SURFACE_HANDLE(dispwidget_st.gfx_widgets_icons_textures[id]);
   if (!icon)
      return false;
   gfx_display_blend_begin(disp->dispctx, info->userdata);
   gfx_widgets_draw_icon(info->userdata, disp, info->dims,
         VIDEO_SCALE_PACK(side, side), icon, x, y, 0.0f, 1.0f, 0.0f, color);
   gfx_display_blend_end(disp->dispctx, info->userdata);
   return true;
}

static void gfx_widgets_music_caption(video_frame_info_t *info,
      gfx_widget_font_data_t *font, const menu_music_caption_t *track)
{
   static float shade[16] = {
      0,0,0,0.82f, 0,0,0,0.82f, 0,0,0,0.82f, 0,0,0,0.82f
   };
   static float progress[16] = {
      0.15f,0.8f,0.65f,1, 0.15f,0.8f,0.65f,1,
      0.15f,0.8f,0.65f,1, 0.15f,0.8f,0.65f,1
   };
   gfx_display_t *disp = (gfx_display_t*)info->disp_userdata;
   unsigned w = VIDEO_SCALE_W(track->dims), h = VIDEO_SCALE_H(track->dims);
   unsigned line = (unsigned)font->line_height, pad = line / 3;
   unsigned band = line + 2 * pad, bar = MAX(2U, line / 9);
   unsigned bottom = track->y + h, x = track->x;
   unsigned vw = VIDEO_SCALE_W(info->dims), vh = VIDEO_SCALE_H(info->dims);
   bool inset = w < vw && h < vh;
   bool detached = inset && track->focused;
   unsigned first = track->selected && *track->above ? 0 : 1;
   unsigned end = track->selected && *track->below ? 3 : 2;
   unsigned y = 0, height = (end - first) * band;
   /* In a split the two control rows overlay the movie. Keep at least
    * two thirds of the pane clear, even when the display is portrait. */
   bool hints = track->focused && !track->selected
         && (inset ? vh >= 2 * band : h >= 6 * band);
   char stamp[24];
   unsigned room, clock_width, baseline;
   unsigned pause_width = track->paused ? line : 0;
   char time[40], clipped[192];
   unsigned title_x, level_width = 0;
#ifdef HAVE_AUDIOMIXER
   char level[12];
   unsigned speaker = 0;
#endif
   const char *title = track->title;
   size_t len;
   if (!font->font || !line)
      return;
   if (detached && hints)
      height += band;
   if (track->selected || detached)
   {
      unsigned right = track->x + w;
      /* Keep the queue legible even when the inset is very small. */
      if (vh < height || vw < line * 6)
         return;
      w = MIN(vw, MAX(w, line * 9));
      x = MIN(track->x, vw - w);
      y = MIN(vh - height, bottom > height ? bottom - height : 0);
      /* A split spans one axis. Keep its queue in the media pane.
       * For PiP, open toward the centre and keep the movie visible. */
      if (inset)
      {
         /* Keep the queue steady while scrolling. Give long titles up
          * to half the screen without growing beyond the free space. */
         unsigned preferred = MAX(w, MIN(vw / 2, line * 21));
         if (right + pad + w <= vw)
         {
            x = right + pad;
            w = MIN(preferred, vw - x);
         }
         else if (track->x >= w + pad)
         {
            w = MIN(preferred, track->x - pad);
            x = track->x - w - pad;
         }
         else if (bottom + pad + height <= vh)
            y = bottom + pad;
         else if (track->y >= height + pad)
            y = track->y - height - pad;
      }
      bottom = y + height;
   }
   if (track->selected)
   {
      unsigned cursor = track->selected - 1;
      unsigned i;
      snprintf(time, sizeof(time), "%u/%u", track->selected, track->count);
      clock_width = font_driver_get_message_width(font->font, time, strlen(time), 1.0f);
      gfx_display_draw_quad(disp, info->userdata, info->dims, x, y,
            VIDEO_SCALE_PACK(w, height), info->dims, shade, NULL);
      gfx_display_draw_quad(disp, info->userdata, info->dims, x, y + (1 - first) * band,
            VIDEO_SCALE_PACK(bar, band), info->dims, progress, NULL);
      for (i = first; i < end; i++)
      {
         const char *name = i == 0 ? track->above : i == 1 ? track->title : track->below;
         unsigned left = x + pad;
         baseline = y + (i - first) * band + band / 2 + (int)font->line_centre_offset;
         room = w - 2 * pad;
         if (i == 1 && clock_width + pad < room)
         {
            room -= clock_width + pad;
            gfx_widgets_draw_text(font, time, x + w - pad, baseline, info->dims,
                  0xffffffff, TEXT_ALIGN_RIGHT, true);
            /* Point toward the current track only when its playback
             * marker is outside the visible rows. */
            if (track->playing && line >= 8 && room > 3 * line
                  && (track->playing < cursor + first
                     || track->playing >= cursor + end))
            {
               bool up = track->playing < track->selected;
               if (!gfx_widgets_player_icon(info,
                        up ? MENU_WIDGETS_ICON_QUEUE_UP : MENU_WIDGETS_ICON_QUEUE_DOWN,
                        left + room - line, y + (i - first) * band + pad, line, progress))
                  gfx_widgets_draw_text(font, up ? "^" : "v", left + room - line / 2,
                        baseline, info->dims, 0x40ffdaff, TEXT_ALIGN_CENTER, true);
               room -= line + pad;
               /* Keep the direction alone when the localized button
                * name would crowd the filename. */
               if (room > 7 * line)
               {
                  const char *key = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_START);
                  int width = font_driver_get_message_width(font->font, key, strlen(key), 1.0f);
                  if (width > 0 && (unsigned)width + pad <= room - 7 * line)
                  {
                     gfx_widgets_draw_text(font, key, left + room, baseline, info->dims,
                           0x40ffdaff, TEXT_ALIGN_RIGHT, true);
                     room -= (unsigned)width + pad;
                  }
               }
            }
         }
         /* The cursor can move independently of the current track. */
         if (line >= 8 && track->playing == cursor + i
               && room > 3 * line)
         {
            if (!gfx_widgets_player_icon(info,
                     track->paused ? MENU_WIDGETS_ICON_QUEUE_PAUSED : MENU_WIDGETS_ICON_QUEUE_PLAYING,
                     left, y + (i - first) * band + pad, line, progress))
               gfx_widgets_draw_text(font, track->paused ? "II" : ">", left + line / 2,
                     baseline, info->dims, 0x40ffdaff, TEXT_ALIGN_CENTER, true);
            left += line + pad;
            room -= line + pad;
         }
         len = gfx_widgets_track_fit(font, &name, room, clipped, sizeof(clipped));
         if (len)
            gfx_widgets_draw_text_len(font, name, len, left, baseline, info->dims,
                  i == 1 ? 0x40ffdaff : 0xccccccff, TEXT_ALIGN_LEFT, true);
      }
      return;
   }
   if ((!detached && h < 3 * band) || w < 6 * line)
      return;
   strlcpy(time, gfx_widgets_track_time(stamp, sizeof(stamp),
            track->position_us, track->duration_us), sizeof(time));
   clock_width = font_driver_get_message_width(font->font, time, strlen(time), 1.0f);
   if (clock_width + pause_width + 3 * pad >= w)
      return;
   room = w - clock_width - pause_width - 3 * pad;
   title_x = x + pad;
#ifdef HAVE_AUDIOMIXER
   /* Clip only the filename. Leave the percentage intact at narrow widths. */
   if (track->focused)
   {
      int width;
      snprintf(level, sizeof(level), "%u%%", track->volume);
      width = font_driver_get_message_width(font->font, level, strlen(level), 1.0f);
      if (width > 0 && (unsigned)width + pad < room)
      {
         level_width = (unsigned)width + pad;
         room -= level_width;
         if (room >= band + 3 * line)
         {
            speaker = band;
            room -= speaker;
         }
      }
   }
#endif
   /* Reserve space for the title before adding the optional duration. */
   if (track->focused && track->duration_us > 0 && room > 5 * line)
   {
      size_t used = strlen(time);
      int n = snprintf(time + used, sizeof(time) - used, " / %s",
            gfx_widgets_track_time(stamp, sizeof(stamp), track->duration_us, track->duration_us));
      int width = n > 0 && (size_t)n < sizeof(time) - used
            ? font_driver_get_message_width(font->font, time, used + n, 1.0f) : 0;
      if (width > (int)clock_width && (unsigned)width - clock_width <= room - 5 * line)
      {
         room -= (unsigned)width - clock_width;
         clock_width = (unsigned)width;
      }
      else
         time[used] = 0;
   }
   len = gfx_widgets_track_fit(font, &title, room, clipped, sizeof(clipped));
   if (!len && !level_width)
      return;
   if (hints)
   {
      unsigned i;
      bool drawn = false;
      y = bottom - 2 * band;
      baseline = y + band / 2 + (int)font->line_centre_offset;
      room = w - 2 * pad;
      /* Prioritize transport when both localized hints cannot fit. */
      for (i = 0; i < (track->has_queue ? 2U : 1U); i++)
      {
         char hint[128];
         char key = i ? 'Y' : (info->input_menu_swap_ok_cancel_buttons ? 'B' : 'A');
         enum msg_hash_enums label = i ? MSG_OZONE_PLAYBACK_QUEUE
               : (track->paused ? MENU_ENUM_LABEL_VALUE_MEDIA_TIP_PLAY
                  : MENU_ENUM_LABEL_VALUE_MEDIA_TIP_PAUSE);
         int n = snprintf(hint, sizeof(hint), "%c  %s", key, msg_hash_to_str(label));
         int width = n > 0 && (size_t)n < sizeof(hint)
               ? font_driver_get_message_width(font->font, hint, n, 1.0f) : 0;
         if (width <= 0 || (unsigned)width > room)
         {
            /* Keep the queue shortcut beside the transport hint even
             * when the translated queue label is too wide. */
            if (i && drawn && room > line + pad)
            {
               int key_width = font_driver_get_message_width(font->font, "Y", 1, 1.0f);
               unsigned icon_x = x + w - pad - line;
               if (key_width > 0 && (unsigned)key_width <= room - line - pad
                     && gfx_widgets_player_icon(info, MENU_WIDGETS_ICON_QUEUE_LIST,
                        icon_x, y + pad, line, progress))
                  gfx_widgets_draw_text(font, "Y", icon_x - pad, baseline,
                        info->dims, 0x40ffdaff, TEXT_ALIGN_RIGHT, true);
            }
            continue;
         }
         if (!drawn)
            gfx_display_draw_quad(disp, info->userdata, info->dims, x, y,
                  VIDEO_SCALE_PACK(w, band), info->dims, shade, NULL);
         gfx_widgets_draw_text(font, hint, i ? x + w - pad : x + pad, baseline,
               info->dims, 0x40ffdaff, i ? TEXT_ALIGN_RIGHT : TEXT_ALIGN_LEFT, true);
         drawn = true;
         room -= MIN(room, (unsigned)width + line);
      }
   }
   gfx_display_draw_quad(disp, info->userdata, info->dims, x, bottom - band,
         VIDEO_SCALE_PACK(w, band), info->dims, shade, NULL);
   if (track->duration_us > 0 && bottom >= bar)
   {
      static float remaining[16] = COLOR_HEX_TO_FLOAT(0xffffff, 0.22f);
      unsigned fill = track->position_us <= 0 ? 0
            : (unsigned)(w * MIN(1.0, (double)track->position_us / track->duration_us));
      if (fill < w)
         gfx_display_draw_quad(disp, info->userdata, info->dims, x + fill, bottom - bar,
               VIDEO_SCALE_PACK(w - fill, bar), info->dims, remaining, NULL);
      if (fill)
         gfx_display_draw_quad(disp, info->userdata, info->dims, x, bottom - bar,
               VIDEO_SCALE_PACK(fill, bar), info->dims, progress, NULL);
   }
   baseline = bottom - band / 2 + (int)font->line_centre_offset;
#ifdef HAVE_AUDIOMIXER
   if (level_width)
   {
      if (speaker)
      {
         enum gfx_widgets_icon id = !track->volume ? MENU_WIDGETS_ICON_VOLUME_MUTE
               : track->volume <= 33 ? MENU_WIDGETS_ICON_VOLUME_MIN
               : track->volume <= 66 ? MENU_WIDGETS_ICON_VOLUME_MED
               : MENU_WIDGETS_ICON_VOLUME_MAX;
         if (!gfx_widgets_player_icon(info, id, x, bottom - band, speaker, progress))
            speaker = 0;
      }
      gfx_widgets_draw_text(font, level, x + pad + speaker, baseline,
            info->dims, 0xffffffff, TEXT_ALIGN_LEFT, true);
      title_x = x + pad + speaker + level_width;
   }
#endif
   if (len)
      gfx_widgets_draw_text_len(font, title, len, title_x, baseline,
            info->dims, 0xffffffff, TEXT_ALIGN_LEFT, true);
   if (track->paused)
   {
      unsigned icon_x = x + w - pad - clock_width - pause_width;
      if (!gfx_widgets_player_icon(info, MENU_WIDGETS_ICON_QUEUE_PAUSED,
               icon_x, bottom - band + pad, line, progress))
         gfx_widgets_draw_text(font, "II", icon_x + line / 2, baseline,
               info->dims, 0x40ffdaff, TEXT_ALIGN_CENTER, true);
   }
   gfx_widgets_draw_text(font, time, x + w - pad, baseline, info->dims,
         0xffffffff, TEXT_ALIGN_RIGHT, true);
}
#endif

static void gfx_widgets_frame_state(void *data)
{
   size_t i;
   video_frame_info_t *video_info   = (video_frame_info_t*)data;
   gfx_display_t            *p_disp = (gfx_display_t*)video_info->disp_userdata;
   gfx_display_ctx_driver_t *dispctx= p_disp->dispctx;
   video_driver_state_t *video_st   = video_state_get_ptr();
   dispgfx_widget_t *p_dispwidget   = (dispgfx_widget_t*)video_info->widgets_userdata;
   bool fps_show                    = video_info->fps_show;
   bool framecount_show             = video_info->framecount_show;
   bool memory_show                 = video_info->memory_show;
   bool core_status_msg_show        = video_info->core_status_msg_show;
   bool time_show                   = video_info->time_show;
   bool onscreen_panels             = fps_show || framecount_show || memory_show || core_status_msg_show || time_show;
   int status_left = 0, status_right = 0;
   void *userdata                   = video_info->userdata;
   unsigned output_dims             = video_info->dims;
#if defined(HAVE_MENU) && defined(HAVE_OZONE)
   menu_music_caption_t track = {0};
#endif
   unsigned layout_dims             = gfx_widgets_layout_dims(output_dims,
         video_info->widget_display_aspect);
   unsigned video_width             = VIDEO_SCALE_W(layout_dims);
   uint32_t video_flags             = video_info->video_st_flags;
   bool widgets_is_paused           = (video_flags & VIDEO_FLAG_WIDGETS_PAUSED) != 0;
   bool widgets_is_fastmotion       = (video_flags & VIDEO_FLAG_WIDGETS_FASTMOTION) != 0;
   bool widgets_is_slowmotion       = (video_flags & VIDEO_FLAG_WIDGETS_SLOWMOTION) != 0;
   bool widgets_is_rewinding        = (video_flags & VIDEO_FLAG_WIDGETS_REWINDING) != 0;
#ifdef HAVE_MENU
   bool menu_screensaver_active     = (video_info->menu_st_flags & MENU_ST_FLAG_SCREENSAVER_ACTIVE) != 0;
#endif
   bool notifications_hidden        = video_info->notifications_hidden || video_info->msg_queue_delay;

   /* Second-pass icon layout: when async widget icons finish loading,
    * detect the transition and recompute icon-dependent layout.
    * Wait until all queue icons are loaded before flipping the flag —
    * the layout function checks individual textures (e.g. hourglass)
    * so partial loads produce wrong text offsets. */
   if (!(p_dispwidget->flags & DISPGFX_WIDGET_FLAG_MSG_QUEUE_HAS_ICONS))
   {
      size_t _i;
      bool all_loaded = true;
      for (_i = 0; _i < MENU_WIDGETS_ICON_QUEUE_END; _i++)
      {
         if (!GFX_SURFACE_HANDLE(p_dispwidget->gfx_widgets_icons_textures[_i]))
         {
            all_loaded = false;
            break;
         }
      }
      if (all_loaded)
      {
         p_dispwidget->flags |= DISPGFX_WIDGET_FLAG_MSG_QUEUE_HAS_ICONS;
         gfx_widgets_update_icon_layout(p_dispwidget);
      }
   }

#ifdef HAVE_MENU
   /* If menu screensaver is active, draw nothing */
   if (menu_screensaver_active)
      return;
#endif
   if (notifications_hidden && !video_info->remote_pad_bar
#if defined(HAVE_MENU) && defined(HAVE_OZONE)
         && !ozone_game_media_showing()
#endif
      )
      return;

   if (video_st->current_video && video_st->current_video->set_viewport)
      video_st->current_video->set_viewport(
            video_st->data, output_dims, true, false);

#if defined(HAVE_MENU) && defined(HAVE_OZONE)
   ozone_game_media_draw(video_info, &track);
#endif
   /* Laid out at layout_dims, stretched across the output */
   if (layout_dims != output_dims)
   {
      video_info->dims = layout_dims;
      gfx_display_set_output_dims(p_disp, output_dims);
   }

   /* Font setup */
   font_driver_bind_block(p_dispwidget->gfx_widget_fonts.regular.font,
         &p_dispwidget->gfx_widget_fonts.regular.raster_block);
   font_driver_bind_block(p_dispwidget->gfx_widget_fonts.bold.font,
         &p_dispwidget->gfx_widget_fonts.bold.raster_block);
   font_driver_bind_block(p_dispwidget->gfx_widget_fonts.msg_queue.font,
         &p_dispwidget->gfx_widget_fonts.msg_queue.raster_block);

   p_dispwidget->gfx_widget_fonts.regular.raster_block.carr.coords.vertices   = 0;
   p_dispwidget->gfx_widget_fonts.regular.usage_count                         = 0;
   p_dispwidget->gfx_widget_fonts.bold.raster_block.carr.coords.vertices      = 0;
   p_dispwidget->gfx_widget_fonts.bold.usage_count                            = 0;
   p_dispwidget->gfx_widget_fonts.msg_queue.raster_block.carr.coords.vertices = 0;
   p_dispwidget->gfx_widget_fonts.msg_queue.usage_count                       = 0;

#if defined(HAVE_MENU) && defined(HAVE_OZONE)
   if (track.title)
   {
      if (layout_dims != output_dims)
      {
         unsigned out = VIDEO_SCALE_W(output_dims);
         track.x = track.x * video_width / out;
         track.dims = VIDEO_SCALE_PACK(VIDEO_SCALE_W(track.dims) * video_width / out,
               VIDEO_SCALE_H(track.dims));
      }
      gfx_widgets_music_caption(video_info, &p_dispwidget->gfx_widget_fonts.regular, &track);
   }
#endif
   if (notifications_hidden)
      goto remote_controls;

#ifdef HAVE_TRANSLATE
   /* AI Service overlay */
   if (gfx_widgets_ai_service_overlay_get_state() > 0)
   {
      video_viewport_t content_vp;
      int overlay_x             = 0;
      int overlay_y             = 0;
      unsigned overlay_width    = video_width;
      unsigned overlay_height   = VIDEO_SCALE_H(video_info->dims);
      float outline_color[16] = {
      0.00, 1.00, 0.00, 1.00,
      0.00, 1.00, 0.00, 1.00,
      0.00, 1.00, 0.00, 1.00,
      0.00, 1.00, 0.00, 1.00,
      };

      if (video_driver_get_viewport_info(&content_vp) && VIDEO_SCALE_W(content_vp.dims) && VIDEO_SCALE_H(content_vp.dims))
      {
         overlay_x      = VIDEO_POS_X(content_vp.pos) * (int)video_width
            / (int)VIDEO_SCALE_W(output_dims);
         overlay_y      = VIDEO_POS_Y(content_vp.pos);
         overlay_width  = VIDEO_SCALE_W(content_vp.dims) * video_width
            / VIDEO_SCALE_W(output_dims);
         overlay_height = VIDEO_SCALE_H(content_vp.dims);
      }

      if (GFX_SURFACE_HANDLE(p_dispwidget->ai_service_overlay_texture))
      {
         gfx_display_blend_begin(dispctx, userdata);
         gfx_widgets_draw_icon(
               userdata,
               p_disp,
               video_info->dims,
               VIDEO_SCALE_PACK(overlay_width, overlay_height),
               GFX_SURFACE_HANDLE(p_dispwidget->ai_service_overlay_texture),
               overlay_x,
               overlay_y,
               0.0f, /* rad                         */
               1.0f, /* cos(rad)   = cos(0)  = 1.0f */
               0.0f, /* sine(rad)  = sine(0) = 0.0f */
               p_dispwidget->pure_white
               );
         gfx_display_blend_end(dispctx, userdata);
      }

      /* top line */
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_info->dims,
            overlay_x, overlay_y,
            VIDEO_SCALE_PACK(overlay_width, p_dispwidget->divider_width_1px),
            video_info->dims,
            outline_color,
            NULL
            );
      /* bottom line */
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_info->dims,
            overlay_x,
            overlay_y + overlay_height - p_dispwidget->divider_width_1px,
            VIDEO_SCALE_PACK(overlay_width, p_dispwidget->divider_width_1px),
            video_info->dims,
            outline_color,
            NULL
            );
      /* left line */
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_info->dims,
            overlay_x,
            overlay_y,
            VIDEO_SCALE_PACK(p_dispwidget->divider_width_1px, overlay_height),
            video_info->dims,
            outline_color,
            NULL
            );
      /* right line */
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_info->dims,
            overlay_x + overlay_width - p_dispwidget->divider_width_1px,
            overlay_y,
            VIDEO_SCALE_PACK(p_dispwidget->divider_width_1px, overlay_height),
            video_info->dims,
            outline_color,
            NULL
            );
      if (gfx_widgets_ai_service_overlay_get_state() == 2)
          gfx_widgets_ai_service_overlay_set_state(3);
   }
#endif

   /* On-Screen Panels (FPS, framecount, memory, core status message, time) */
   if (video_info->widget_stats_placing)
   {
      static const struct { const char *text; size_t len; } lines[] = {
         { "Video: 1920 x 1080", sizeof("Video: 1920 x 1080") - 1 },
         { "FPS: 60.00", sizeof("FPS: 60.00") - 1 },
         { "Audio: 48000 Hz", sizeof("Audio: 48000 Hz") - 1 }
      };
      unsigned i, anchor = video_info->widget_stats_position;
      unsigned rgb = video_info->widget_stats_color;
      int x = anchor == 2 ? video_width / 2 : anchor == 3 ? video_width - 4 : 4;
      int y = VIDEO_SCALE_H(layout_dims) / 8;
      for (i = 0; i < ARRAY_SIZE(lines); i++)
      {
         y += p_dispwidget->gfx_widget_fonts.regular.line_height;
         gfx_widgets_draw_text_len(&p_dispwidget->gfx_widget_fonts.regular,
               lines[i].text, lines[i].len, x, y, video_info->dims,
               (rgb << 8) | 255, anchor == 2 ? TEXT_ALIGN_CENTER :
               anchor == 3 ? TEXT_ALIGN_RIGHT : TEXT_ALIGN_LEFT, true);
      }
   }
   else if (onscreen_panels || video_info->widget_status_placing)
   {
      const char *txt;
      size_t      txt_len;
      int         txt_width;
      int         total_width;
      int         status_txt_x;
      int         left, top;
      int         anchor = video_info->widget_status_position;
      int         room_y = (int)VIDEO_SCALE_H(layout_dims) - p_dispwidget->simple_widget_height;
      bool        preview = video_info->widget_status_placing;
      int        *cached_width = &p_dispwidget->status_text_width;

      if (preview)
      {
#define STATUS_FPS "FPS:  60.00"
#define STATUS_MEM "MEM: 128.00/4096.00MB"
         static const struct { const char *text; size_t len; } samples[] = {
            { STATUS_FPS " || " STATUS_MEM, sizeof(STATUS_FPS " || " STATUS_MEM) - 1 },
            { STATUS_FPS, sizeof(STATUS_FPS) - 1 },
            { STATUS_MEM, sizeof(STATUS_MEM) - 1 }
         };
#undef STATUS_FPS
#undef STATUS_MEM
         unsigned sample = video_info->widget_preview_sample % ARRAY_SIZE(samples);
         txt = samples[sample].text;
         txt_len = samples[sample].len;
         cached_width = &p_dispwidget->status_preview_width[sample];
      }
      else if (!*p_dispwidget->gfx_widgets_status_text)
      {
         /* Rare fallback when no panel content is set this frame. */
         txt     = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NOT_AVAILABLE);
         txt_len = strlen(txt);
      }
      else
      {
         /* Length was cached by the producer in video_driver.c —
          * no per-frame strlen on a string that can be up to 256
          * bytes long. */
         txt     = p_dispwidget->gfx_widgets_status_text;
         txt_len = p_dispwidget->gfx_widgets_status_text_len;
      }

      txt_width = *cached_width;
      if (txt_width <= 0)
      {
         txt_width = font_driver_get_message_width(
               p_dispwidget->gfx_widget_fonts.regular.font,
               txt, txt_len, 1.0f);
         /* The translated fallback may change independently. */
         if (preview || txt == p_dispwidget->gfx_widgets_status_text)
            *cached_width = txt_width;
      }
      total_width  = txt_width
         + p_dispwidget->simple_widget_padding * 2;

      left = (int)video_width - total_width;
      if (anchor == 1 || anchor == 4 || anchor == 6)
         left = 0;
      else if (anchor == 2 || anchor == 7)
         left /= 2;
      top = anchor >= 6 ? room_y : anchor >= 4 ? room_y / 2 : 0;
      if (preview && !top)
         top = VIDEO_SCALE_H(layout_dims) / 8;
      /* Each icon or translated label tests its own footprint against
       * the bar, including centered bars on narrow screens. */
      if (top == (video_info->widget_playback_position >= 6 ? room_y : 0))
      {
         status_left = left;
         status_right = left + total_width;
      }
      status_txt_x = left + p_dispwidget->simple_widget_padding;
      /* Ensure that left hand side of text does
       * not bleed off the edge of the screen */
      if (status_txt_x < 0)
         status_txt_x      = 0;

      gfx_display_set_alpha(p_dispwidget->backdrop_orig, DEFAULT_BACKDROP);

      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_info->dims,
            left, top,
            VIDEO_SCALE_PACK(total_width, p_dispwidget->simple_widget_height),
            video_info->dims,
            p_dispwidget->backdrop_orig,
            NULL
            );

      gfx_widgets_draw_text_len(&p_dispwidget->gfx_widget_fonts.regular,
            txt, txt_len,
            status_txt_x,
            top + p_dispwidget->simple_widget_height / 2.0f
            + p_dispwidget->gfx_widget_fonts.regular.line_centre_offset,
            video_info->dims, (video_info->widget_status_color << 8) | 255,
            TEXT_ALIGN_LEFT, true);
   }

   /* Preview one mode without changing the runloop playback flags. */
   if (video_info->widget_playback_placing)
   {
      unsigned sample = video_info->widget_preview_sample & 3;
      widgets_is_paused     = sample == 0;
      widgets_is_fastmotion = sample == 1;
      widgets_is_rewinding  = sample == 2;
      widgets_is_slowmotion = sample == 3;
   }
   if (widgets_is_paused || widgets_is_fastmotion || widgets_is_rewinding || widgets_is_slowmotion)
   {
      struct gfx_indicator_row row;
      unsigned corner = video_info->widget_playback_position;
      row.left      = corner == 1 || corner == 6;
      row.bottom    = corner >= 6;
      row.cursor    = row.left ? 0 : (int)video_width;
      row.edge_y    = row.bottom ? VIDEO_SCALE_H(layout_dims)
                    : video_info->widget_playback_placing ? VIDEO_SCALE_H(layout_dims) / 8 : 0;
      row.rgb       = video_info->widget_playback_color;
      row.bar_left  = status_left;
      row.bar_right = status_right;
      if (widgets_is_paused)
         gfx_widgets_draw_indicator(p_dispwidget, p_disp, dispctx, userdata,
               video_info->dims, &row, MENU_WIDGETS_ICON_PAUSED, MSG_PAUSED);
      if (widgets_is_fastmotion)
         gfx_widgets_draw_indicator(p_dispwidget, p_disp, dispctx, userdata,
               video_info->dims, &row, MENU_WIDGETS_ICON_FAST_FORWARD, MSG_FAST_FORWARD);
      if (widgets_is_rewinding)
         gfx_widgets_draw_indicator(p_dispwidget, p_disp, dispctx, userdata,
               video_info->dims, &row, MENU_WIDGETS_ICON_REWIND, MSG_REWINDING);
      if (widgets_is_slowmotion)
         gfx_widgets_draw_indicator(p_dispwidget, p_disp, dispctx, userdata,
               video_info->dims, &row, MENU_WIDGETS_ICON_SLOW_MOTION, MSG_SLOW_MOTION);
   }

   for (i = 0; i < ARRAY_SIZE(widgets); i++)
   {
      const gfx_widget_t* widget = widgets[i];

      if (widget->frame)
         widget->frame(data, p_dispwidget);
   }

   /* Draw all messages */
   if (p_dispwidget->current_msgs_size || video_info->widget_notification_placing)
   {
      p_dispwidget->msg_queue_position = video_info->widget_notification_position;
      p_dispwidget->msg_queue_text_color = video_info->widget_notification_color << 8;
   }
   if (video_info->widget_notification_placing)
      gfx_widgets_queue_preview(p_dispwidget, p_disp, dispctx, userdata,
            video_info->dims, 1 + (video_info->widget_preview_sample & 3));
   else if (p_dispwidget->current_msgs_size)
   {
      unsigned alt_slot = 0;

      for (i = 0; i < p_dispwidget->current_msgs_size; i++)
      {
         disp_widget_msg_t* msg = p_dispwidget->current_msgs[i];

         if (!msg)
            continue;

         if (msg->flags & DISPWIDG_FLAG_TASK)
            gfx_widgets_draw_task_msg(
               p_dispwidget,
               p_disp,
               dispctx,
               msg, userdata,
               video_info->dims,
               msg->alternative_look ? alt_slot++ : 0);
         else
            gfx_widgets_draw_regular_msg(
               p_dispwidget,
               p_disp,
               dispctx,
               msg, userdata,
               video_info->dims);
      }

   }

remote_controls:
   if (video_info->remote_pad_bar)
      gfx_widgets_remote_pad(video_info, p_disp, p_dispwidget);

   /* Ensure all text is flushed */
   gfx_widgets_flush_text(video_info->dims,
         &p_dispwidget->gfx_widget_fonts.regular);
   gfx_widgets_flush_text(video_info->dims,
         &p_dispwidget->gfx_widget_fonts.bold);
   gfx_widgets_flush_text(video_info->dims,
         &p_dispwidget->gfx_widget_fonts.msg_queue);

   /* Unbind fonts */
   font_driver_bind_block(p_dispwidget->gfx_widget_fonts.regular.font, NULL);
   font_driver_bind_block(p_dispwidget->gfx_widget_fonts.bold.font, NULL);
   font_driver_bind_block(p_dispwidget->gfx_widget_fonts.msg_queue.font, NULL);

   video_info->dims = output_dims;
   gfx_display_set_output_dims(p_disp, 0);

   if (video_st->current_video && video_st->current_video->set_viewport)
      video_st->current_video->set_viewport(
            video_st->data, output_dims, false, true);
}

/* The camera's picture alone, the widgets off: across the whole output,
 * as the widgets are drawn */
static void gfx_widgets_frame_camera_pip(video_frame_info_t *video_info)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   bool viewport                  = video_st->current_video
      && video_st->current_video->set_viewport;
   if (viewport)
      video_st->current_video->set_viewport(
            video_st->data, video_info->dims, true, false);
#if defined(HAVE_MENU) && defined(HAVE_OZONE)
   ozone_game_media_draw(video_info, NULL);
#endif
   gfx_widget_camera_pip.frame(video_info, NULL);
   gfx_display_flush_batch(disp_get_ptr());
   if (viewport)
      video_st->current_video->set_viewport(
            video_st->data, video_info->dims, false, true);
}

void gfx_widgets_frame(void *data)
{
#ifdef HAVE_THREADS
   dispgfx_widget_t *p_dispwidget = &dispwidget_st;
#endif

   /* The widgets off: the camera's picture is all this pass draws */
   if (((video_frame_info_t*)data)->camera_pip_only)
   {
      gfx_widgets_frame_camera_pip((video_frame_info_t*)data);
      return;
   }

#ifdef HAVE_THREADS
   /* A frame the wrapper already had queued still says the widgets
    * are active. Once gfx_widgets_deinit() has taken the worker away
    * from them - the frames that saw it waited out, or fenced, before
    * the teardown - the fonts are not there to draw with; the frame's
    * own flag is the main thread's word from before that. */
   if (     !retro_atomic_load_acquire_int(&p_dispwidget->worker)
         && p_dispwidget->video_st
         && ((video_driver_state_t*)p_dispwidget->video_st)->thread_wrapper_active)
      return;
#endif
#ifdef HAVE_MENU
   if (menu_driver_media_startup_token())
      return;
#endif
   gfx_widgets_frame_state(data);

   /* Nothing gathered may still be waiting when the frame is over */
   gfx_display_flush_batch(disp_get_ptr());
}

void gfx_widgets_draw_idle_logo(void *data, uintptr_t texture)
{
   /* The logo can draw independently of widget initialization. */
   static float white[16] = COLOR_HEX_TO_FLOAT(BG_COLOR_WHITE, 1.0f);
   unsigned side;
   video_frame_info_t *video_info = (video_frame_info_t*)data;
   gfx_display_t *p_disp          = (gfx_display_t*)video_info->disp_userdata;
   void *userdata                 = video_info->userdata;
   unsigned width                 = VIDEO_SCALE_W(video_info->dims);
   unsigned height                = VIDEO_SCALE_H(video_info->dims);

   if (!texture || !p_disp || !p_disp->dispctx)
      return;
   side = ((width < height) ? width : height) / 4;
   if (!side)
      return;
   gfx_display_blend_begin(p_disp->dispctx, userdata);
   gfx_widgets_draw_icon(userdata, p_disp, video_info->dims,
         VIDEO_SCALE_PACK(side, side), texture,
         (float)(width - side) / 2.0f, (float)(height - side) / 2.0f,
         0.0f, 1.0f, 0.0f, white);
   gfx_display_blend_end(p_disp->dispctx, userdata);
   /* Nothing gathered may still be waiting when the logo is done */
   gfx_display_flush_batch(p_disp);
}

static void gfx_widgets_free(dispgfx_widget_t *p_dispwidget)
{
   size_t i;

   p_dispwidget->flags     &= ~DISPGFX_WIDGET_FLAG_INITED;

   for (i = 0; i < ARRAY_SIZE(widgets); i++)
   {
      const gfx_widget_t* widget = widgets[i];

      if (widget->free)
         widget->free();
   }

   /* Kill all running animations */
   gfx_animation_kill_widget_by_tag(
         &p_dispwidget->gfx_widgets_generic_tag);

   /* Purge everything still pending */
   for (;;)
   {
      disp_widget_msg_t *msg_widget = gfx_widgets_pending_pop(p_dispwidget);
      if (!msg_widget)
         break;

      gfx_widgets_msg_queue_destroy(p_dispwidget, msg_widget);
   }
   gfx_widgets_task_cmds_discard(p_dispwidget);
   gfx_widgets_task_pending_discard(p_dispwidget);

   /* Purge everything from the list */

   p_dispwidget->current_msgs_size = 0;
   for (i = 0; i < ARRAY_SIZE(p_dispwidget->current_msgs); i++)
   {
      disp_widget_msg_t *msg = p_dispwidget->current_msgs[i];
      if (!msg)
         continue;

      gfx_widgets_msg_queue_destroy(p_dispwidget, msg);
      p_dispwidget->current_msgs[i] = NULL;
   }

   p_dispwidget->msg_queue_tasks_count = 0;

   /* Font */
   video_coord_array_free(
         &p_dispwidget->gfx_widget_fonts.regular.raster_block.carr);
   video_coord_array_free(
         &p_dispwidget->gfx_widget_fonts.bold.raster_block.carr);
   video_coord_array_free(
         &p_dispwidget->gfx_widget_fonts.msg_queue.raster_block.carr);
}

static unsigned gfx_widgets_submit_mono(gfx_surface_t *surface, const char *name,
      unsigned side, bool rgba)
{
   size_t j;
   if (!widget_icon_work)
      return 0;
   for (j = 0; j < ARRAY_SIZE(widget_mono_icons); j++)
      if (string_is_equal(name, widget_mono_name(j)))
      {
         struct texture_image img = {0};
         unsigned drawn = gfx_mono_outline_size(widget_icon_work,
               widget_mono_points + widget_mono_icons[j].start,
               widget_mono_icons[j].count, side);
         if (!drawn)
            return 0;
         img.width = img.height = drawn;
         img.pixels = widget_icon_work->pixels;
         img.supports_rgba = rgba;
         return gfx_surface_submit_image_now_borrowed(surface, &img) ? drawn : 0;
      }
   return 0;
}

static void gfx_widgets_upgrade_icon(dispgfx_widget_t *p_dispwidget)
{
   while (widget_icon_next < MENU_WIDGETS_ICON_LAST)
   {
      unsigned i = widget_icon_next++;
      gfx_surface_t *surface = p_dispwidget->gfx_widgets_icons_textures[i];
      unsigned drawn;
      if (!surface || widget_icon_side[i] >= widget_icon_target)
         continue;
      if (!widget_icon_work)
      {
         widget_icon_work = (struct gfx_mono_work*)malloc(sizeof(*widget_icon_work));
         if (!widget_icon_work)
         {
            widget_icon_next = MENU_WIDGETS_ICON_LAST;
            return;
         }
      }
      /* A declined upload keeps its old size until another resize. */
      drawn = gfx_widgets_submit_mono(surface, gfx_widgets_icons_names[i],
            widget_icon_target, gfx_surface_wants_rgba());
      if (drawn)
         widget_icon_side[i] = (uint16_t)drawn;
      break;
   }
   if (widget_icon_next == MENU_WIDGETS_ICON_LAST && widget_icon_work)
   {
      free(widget_icon_work);
      widget_icon_work = NULL;
   }
}

static void gfx_widgets_load_icons(dispgfx_widget_t *p_dispwidget, unsigned dims)
{
   bool rgba = gfx_surface_wants_rgba();
   size_t i;
   p_dispwidget->flags &= ~DISPGFX_WIDGET_FLAG_MSG_QUEUE_HAS_ICONS;
   widget_icon_next = MENU_WIDGETS_ICON_LAST;
   widget_icon_target = gfx_widgets_icon_side(dims);
   if (!widget_icon_target)
      widget_icon_target = GFX_MONO_SIDE;
   if (!widget_icon_work)
      widget_icon_work = (struct gfx_mono_work*)malloc(sizeof(*widget_icon_work));
   for (i = 0; i < MENU_WIDGETS_ICON_LAST; i++)
   {
      gfx_surface_t *surface = gfx_surface_still(
            &p_dispwidget->gfx_widgets_icons_textures[i], gfx_display_texture_filter());
      widget_icon_side[i] = surface ? (uint16_t)gfx_widgets_submit_mono(
            surface, gfx_widgets_icons_names[i], widget_icon_target, rgba) : 0;
      if (surface && !widget_icon_side[i])
      {
         char path[PATH_MAX_LENGTH];
         fill_pathname_join_special(path, p_dispwidget->monochrome_png_path,
               gfx_widgets_icons_names[i], sizeof(path));
         gfx_surface_submit_path(surface, path, rgba);
      }
   }
   free(widget_icon_work);
   widget_icon_work = NULL;
}

/* @layout: lay out here; otherwise the threaded video worker does, and
 * builds the fonts, on its first step */
static void gfx_widgets_context_reset(
      dispgfx_widget_t *p_dispwidget,
      gfx_display_t *p_disp,
      settings_t *settings,
      bool is_threaded, bool layout,
      unsigned dims, bool fullscreen,
      const char *dir_assets, char *font_path)
{
   size_t i;

   gfx_widgets_load_icons(p_dispwidget, dims);

   for (i = 0; i < ARRAY_SIZE(widgets); i++)
   {
      const gfx_widget_t* widget = widgets[i];

      if (widget->context_reset)
         widget->context_reset(is_threaded, dims,
               fullscreen, dir_assets, font_path,
               p_dispwidget->monochrome_png_path,
               p_dispwidget->gfx_widgets_path);
   }

   /* Update scaling/dimensions */
   p_dispwidget->last_video_dims      = dims;
   if (!layout)
   {
      p_dispwidget->last_scale_factor = 0.0f;
      return;
   }
   p_dispwidget->last_scale_factor = gfx_widgets_scale_factor(p_disp,
         settings, dims, fullscreen);

   gfx_widgets_layout(p_disp, p_dispwidget,
         is_threaded, dir_assets, font_path);
   video_driver_monitor_reset();
}

/* Reload shared icons on the drawing thread. Leave live widget state
 * (popups, badges, screenshots and volume timers) intact. */
void gfx_widgets_reload_assets(void)
{
   dispgfx_widget_t *p_dispwidget = &dispwidget_st;

   if (     !p_dispwidget->active
         || !(p_dispwidget->flags & DISPGFX_WIDGET_FLAG_INITED))
      return;

#ifdef HAVE_THREADS
   if (retro_atomic_load_relaxed_int(&p_dispwidget->worker))
      retro_atomic_store_release_int(&widget_assets_reload, 1);
   else
#endif
      gfx_widgets_load_icons(p_dispwidget, p_dispwidget->last_video_dims);

   /* Fonts are rebuilt by the next layout pass, on the thread that
    * drives the widgets, which retires the old ones */
   retro_atomic_store_release_int(&widget_fonts_reload, 1);
}

bool gfx_widgets_init(
      void *data_disp,
      void *data_anim,
      void *settings_data,
      uintptr_t widgets_active_ptr,
      bool video_is_threaded,
      unsigned dims, bool fullscreen,
      const char *dir_assets, char *font_path)
{
   size_t i;
   bool worker                                 = false;
   dispgfx_widget_t *p_dispwidget              = &dispwidget_st;
   gfx_display_t *p_disp                       = (gfx_display_t*)data_disp;
   gfx_animation_t *p_anim                     = (gfx_animation_t*)data_anim;
   settings_t *settings                        = (settings_t*)settings_data;

#ifdef HAVE_THREADS
   /* Not over the teardown still waiting for the frame in flight:
    * again once it has run (gfx_widgets_poll_teardown()) */
   gfx_widgets_poll_teardown();
   if (widget_teardown_due)
   {
      widget_init_retry = true;
      return false;
   }
#endif
   p_dispwidget->divider_width_1px             = 1;
   p_dispwidget->gfx_widgets_generic_tag       = (uintptr_t)widgets_active_ptr;

   if (!gfx_display_init_first_driver(p_disp, video_is_threaded))
      goto error;
   gfx_display_set_alpha(p_dispwidget->backdrop_orig, 0.75f);
   /* Shared opaque icon tint. Fading draws use their own colours. */
   for (i = 0; i < 16; i++)
      p_dispwidget->pure_white[i] = 1.00f;

   for (i = 0; i < 16; i += 4)
   {
      p_dispwidget->msg_queue_bg[i]     = HEX_R(BG_COLOR_DEFAULT);
      p_dispwidget->msg_queue_bg[i + 1] = HEX_G(BG_COLOR_DEFAULT);
      p_dispwidget->msg_queue_bg[i + 2] = HEX_B(BG_COLOR_DEFAULT);
      p_dispwidget->msg_queue_bg[i + 3] = 1.0f;
   }

   if (!(p_dispwidget->flags & DISPGFX_WIDGET_FLAG_INITED))
   {
      char theme_path[PATH_MAX_LENGTH];

      for (i = 0; i < ARRAY_SIZE(widgets); i++)
      {
         const gfx_widget_t* widget = widgets[i];

         if (widget->init)
            widget->init(p_disp, p_anim, video_is_threaded, fullscreen);
      }

      retro_atomic_int_init(&p_dispwidget->msg_queue_head, 0);
      retro_atomic_int_init(&p_dispwidget->msg_queue_tail, 0);
      gfx_widgets_task_cmds_discard(p_dispwidget);
      p_dispwidget->task_pending_size = 0;

      memset(&p_dispwidget->current_msgs[0], 0, sizeof(p_dispwidget->current_msgs));
      p_dispwidget->current_msgs_size = 0;


      fill_pathname_join_special(
            p_dispwidget->gfx_widgets_path,
            dir_assets,
            "menu_widgets",
            sizeof(p_dispwidget->gfx_widgets_path)
            );
      fill_pathname_join_special(
            p_dispwidget->xmb_path,
            dir_assets,
            "xmb",
            sizeof(p_dispwidget->xmb_path)
            );
      /* Base path */
      fill_pathname_join_special(p_dispwidget->ozone_path,
            dir_assets,
            "ozone",
            sizeof(p_dispwidget->ozone_path));
      fill_pathname_join_special(p_dispwidget->ozone_regular_font_path,
            p_dispwidget->ozone_path, "regular.ttf",
            sizeof(p_dispwidget->ozone_regular_font_path));
      fill_pathname_join_special(p_dispwidget->ozone_bold_font_path,
            p_dispwidget->ozone_path, "bold.ttf",
            sizeof(p_dispwidget->ozone_bold_font_path));
      fill_pathname_join_special(
            theme_path,
            p_dispwidget->xmb_path,
            "monochrome",
            sizeof(theme_path)
            );
      fill_pathname_join_special(
            p_dispwidget->monochrome_png_path,
            theme_path,
            "png",
            sizeof(p_dispwidget->monochrome_png_path)
            );
      fill_pathname_join_special(p_dispwidget->assets_pkg_dir,
            settings->paths.directory_assets, "pkg",
            sizeof(p_dispwidget->assets_pkg_dir));

      p_dispwidget->flags |= DISPGFX_WIDGET_FLAG_INITED;
   }

#ifdef HAVE_THREADS
   /* Under the threaded video wrapper the worker that draws the
    * widgets also lays them out, building their fonts on its thread,
    * and animates them */
   p_dispwidget->video_st = video_state_get_ptr();
   worker                 = ((video_driver_state_t*)
         p_dispwidget->video_st)->thread_wrapper_active;
#endif

   gfx_widgets_context_reset(
         p_dispwidget,
         p_disp,
         settings,
         video_is_threaded, !worker,
         dims, fullscreen,
         dir_assets, font_path);

#ifdef HAVE_THREADS
   gfx_animation_widgets_own(worker);
   retro_atomic_store_release_int(&p_dispwidget->worker, worker ? 1 : 0);
#endif

   return true;

error:
   gfx_widgets_free(p_dispwidget);
   return false;
}

static void gfx_widgets_font_free(gfx_widget_font_data_t *font_data)
{
   if (font_data->font)
      font_driver_free(font_data->font);

   font_data->font        = NULL;
   font_data->usage_count = 0;
}

#ifdef HAVE_THREADS
/* The video thread's fonts, handed back to it to free on its frames */
static void gfx_widgets_font_retire(gfx_widget_font_data_t *font_data)
{
   font_driver_free_deferred(font_data->font);
   font_data->font        = NULL;
   font_data->usage_count = 0;
}
#endif

static void gfx_widgets_context_destroy(dispgfx_widget_t *p_dispwidget)
{
   size_t i;
   free(widget_icon_work);
   widget_icon_work = NULL;
   widget_icon_next = MENU_WIDGETS_ICON_LAST;

   for (i = 0; i < ARRAY_SIZE(widgets); i++)
   {
      const gfx_widget_t* widget = widgets[i];

      if (widget->context_destroy)
         widget->context_destroy();
   }

   /* TODO: Dismiss onscreen notifications that have been freed */

   /* Textures */
   for (i = 0; i < MENU_WIDGETS_ICON_LAST; i++)
   {
      gfx_surface_free(p_dispwidget->gfx_widgets_icons_textures[i]);
      p_dispwidget->gfx_widgets_icons_textures[i] = NULL;
   }

   /* Fonts */
   gfx_widgets_font_free(&p_dispwidget->gfx_widget_fonts.regular);
   gfx_widgets_font_free(&p_dispwidget->gfx_widget_fonts.bold);
   gfx_widgets_font_free(&p_dispwidget->gfx_widget_fonts.msg_queue);
}

/* Cuts every notification widget loose from its task.
 *
 * Must run before p_dispwidget->active goes false and progress pushes
 * stop reaching us. Display widgets persist across driver reinits by
 * default (dispgfx_widget_t.persisting), and a task that finishes
 * while we are inactive is never seen to: its widget would wait for an
 * update that cannot come.
 *
 * Widgets cut loose from a task not seen to finish are marked expired,
 * so they do not linger next to the fresh widget the task spawns on
 * its first push after reinit. */
static void gfx_widgets_detach_tasks(dispgfx_widget_t *p_dispwidget)
{
   size_t i;

   /* Task updates not applied yet are discarded: nobody will apply
    * them. The pending ring holds only plain messages, which wait for
    * the next owner or for gfx_widgets_free(). */
   gfx_widgets_task_cmds_discard(p_dispwidget);
   gfx_widgets_task_pending_discard(p_dispwidget);

   for (i = 0; i < p_dispwidget->current_msgs_size; i++)
   {
      disp_widget_msg_t *msg = p_dispwidget->current_msgs[i];

      if (!msg || !msg->task_key)
         continue;

      if (!(msg->flags & DISPWIDG_FLAG_TASK_FINISHED))
         msg->flags |= DISPWIDG_FLAG_EXPIRED;

      msg->task_key = 0;
      gfx_widgets_task_text_lost();
   }
}

/* Main thread, with no frame drawing the widgets. @worker: they were
 * the video thread's, and its fonts go back to it to free on its own
 * frames. Then back to the main list: the tweens of widgets that
 * persist carry on under whichever video comes up next, and freeing
 * kills the rest where the widget code looks for them. */
static void gfx_widgets_teardown(dispgfx_widget_t *p_dispwidget,
      bool widgets_persisting, bool worker)
{
#ifdef HAVE_THREADS
   if (worker)
   {
      gfx_widgets_font_retire(&p_dispwidget->gfx_widget_fonts.regular);
      gfx_widgets_font_retire(&p_dispwidget->gfx_widget_fonts.bold);
      gfx_widgets_font_retire(&p_dispwidget->gfx_widget_fonts.msg_queue);
   }
   gfx_animation_widgets_own(false);
#else
   (void)worker;
#endif

   gfx_widgets_detach_tasks(p_dispwidget);

   gfx_widgets_context_destroy(p_dispwidget);

   if (!widgets_persisting)
      gfx_widgets_free(p_dispwidget);
}

#ifdef HAVE_THREADS

static uintptr_t gfx_widgets_fence(void *data)
{
   (void)data;
   retro_atomic_store_release_int(&widget_fence, 1);
   return 0;
}

bool gfx_widgets_poll_teardown(void)
{
   if (widget_teardown_due)
   {
      /* No wrapper: nothing draws them. A full queue: next frame. */
      if (     !widget_fence_posted
            &&  video_driver_thread_wrapper_active())
         widget_fence_posted = video_thread_run_queued(
               gfx_widgets_fence, NULL);
      if (     widget_fence_posted
            && !retro_atomic_load_acquire_int(&widget_fence))
         return false;
      if (!widget_fence_posted && video_driver_thread_wrapper_active())
         return false;
      widget_teardown_due = false;
      widget_fence_posted = false;
      gfx_widgets_teardown(&dispwidget_st, false, true);
   }
   if (!widget_init_retry)
      return false;
   widget_init_retry = false;
   return true;
}

void gfx_widgets_deinit_async(void)
{
   dispgfx_widget_t *p_dispwidget = &dispwidget_st;

   if (     widget_teardown_due
         || !retro_atomic_load_relaxed_int(&p_dispwidget->worker))
   {
      gfx_widgets_deinit(false);
      return;
   }
   /* Frames after the store draw no widgets; the one in flight may */
   retro_atomic_store_release_int(&p_dispwidget->worker, 0);
   retro_atomic_store_release_int(&widget_fence, 0);
   widget_teardown_due = true;
   widget_fence_posted = false;
   gfx_widgets_poll_teardown();
}
#endif

void gfx_widgets_deinit(bool widgets_persisting)
{
   dispgfx_widget_t *p_dispwidget = &dispwidget_st;
   bool worker                    = false;

#ifdef HAVE_THREADS
   /* The caller has waited out the frame in flight: a handed off
    * teardown runs now, and was the full one */
   if (widget_teardown_due)
   {
      widget_teardown_due = false;
      widget_fence_posted = false;
      gfx_widgets_teardown(p_dispwidget, false, true);
      return;
   }
   /* Every frame after the store sees the worker gone
    * (gfx_widgets_frame()) and draws no widgets */
   worker = retro_atomic_load_relaxed_int(&p_dispwidget->worker) != 0;
   if (worker)
      retro_atomic_store_release_int(&p_dispwidget->worker, 0);
#endif

   gfx_widgets_teardown(p_dispwidget, widgets_persisting, worker);
}

#ifdef HAVE_TRANSLATE
static retro_atomic_int_t ai_service_overlay_state
   = RETRO_ATOMIC_INT_INITIALIZER(0);

int gfx_widgets_ai_service_overlay_get_state(void)
{
   return (int)retro_atomic_load_acquire_int(&ai_service_overlay_state);
}

void gfx_widgets_ai_service_overlay_set_state(int state)
{
   retro_atomic_store_release_int(&ai_service_overlay_state, state);
}

bool gfx_widgets_ai_service_overlay_load(
      char* buffer, unsigned buffer_len,
      enum image_type_enum image_type, bool replace)
{
   dispgfx_widget_t *p_dispwidget   = &dispwidget_st;
   int state = gfx_widgets_ai_service_overlay_get_state();
   if (!state || (state == 1 && replace))
   {
      gfx_surface_t *s = p_dispwidget->ai_service_overlay_texture;
      /* An older queued upload must not land over its replacement. */
      if (s && s->inflight)
         gfx_widgets_ai_service_overlay_unload();
      s = gfx_surface_still(
            &p_dispwidget->ai_service_overlay_texture,
            gfx_display_texture_filter());
      if (!gfx_surface_submit_buffer(s, image_type, buffer, buffer_len,
               gfx_surface_wants_rgba()))
      {
         gfx_surface_free(s);
         p_dispwidget->ai_service_overlay_texture = NULL;
         gfx_widgets_ai_service_overlay_set_state(0);
         return false;
      }
      gfx_widgets_ai_service_overlay_set_state(1);
   }
   return true;
}

void gfx_widgets_ai_service_overlay_unload(void)
{
   dispgfx_widget_t *p_dispwidget   = &dispwidget_st;
   if (gfx_widgets_ai_service_overlay_get_state() == 1)
   {
      gfx_surface_free(p_dispwidget->ai_service_overlay_texture);
      p_dispwidget->ai_service_overlay_texture = NULL;
      gfx_widgets_ai_service_overlay_set_state(0);
   }
}
#endif

#ifdef HAVE_THREADS
void gfx_widgets_status_text_to_frame(void *data, const char *status_text,
      size_t len)
{
   video_frame_info_t *video_info = (video_frame_info_t*)data;

   if (  (   video_info->fps_show
          || video_info->framecount_show
          || video_info->memory_show
          || video_info->core_status_msg_show
          || video_info->time_show
         )
#ifdef HAVE_MENU
       && !((video_info->menu_st_flags & MENU_ST_FLAG_SCREENSAVER_ACTIVE))
#endif
       && !video_info->notifications_hidden
       && *status_text)
      video_thread_status_text(status_text, len);
}

void gfx_widgets_worker_step(void *data,
      const char *status_text, size_t status_text_len)
{
   video_frame_info_t *video_info = (video_frame_info_t*)data;
   dispgfx_widget_t *p_dispwidget = &dispwidget_st;
   unsigned widget_dims;

   if (!retro_atomic_load_acquire_int(&p_dispwidget->worker))
      return;

   /* At the notifications' window's size: one eye's for per-eye UI */
   widget_dims = gfx_widgets_layout_dims(
         video_frame_ui_layer_dims(video_info,
            VIDEO_WINDOW_UI_NOTIFICATIONS),
         video_info->widget_display_aspect);

   if (gfx_widgets_update_layout(disp_get_ptr(),
            video_info->widget_scale_factor, widget_dims,
            video_info->widget_dir_assets,
            (char*)video_info->widget_path_font, true))
      retro_atomic_store_release_int(&widget_relayout_done, 1);
   if (     retro_atomic_load_relaxed_int(&widget_assets_reload)
         && retro_atomic_cas_int(&widget_assets_reload, 1, 0))
      gfx_widgets_load_icons(p_dispwidget, p_dispwidget->last_video_dims);

   /* The panels' text, carried with the frame */
   if (status_text_len)
      gfx_widgets_update_status(p_dispwidget, status_text, status_text_len);
   /* What the frame carried, not what the setting says now: this runs
    * on the video thread under the threaded wrapper. */
   gfx_animation_update_widgets(video_info->frame_time,
         video_info->menu_ticker_speed,
         widget_dims);
   /* What the frame carried, not the settings the main thread writes:
    * this runs on the video thread under the threaded wrapper. */
   p_dispwidget->frame_menu_st_flags = (uint16_t)video_info->menu_st_flags;
   gfx_widgets_iterate_frame(
         widget_dims, video_info->fullscreen,
         video_info->widget_dir_assets,
         (char*)video_info->widget_path_font,
         true);
}
#endif

dispgfx_widget_t *dispwidget_get_ptr(void)
{
   return &dispwidget_st;
}

bool gfx_widgets_ready(void)
{
#ifdef HAVE_GFX_WIDGETS
   return dispwidget_st.active;
#else
   return false;
#endif
}
