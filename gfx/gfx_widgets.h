/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2018      - natinusala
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

#ifndef _GFX_WIDGETS_H
#define _GFX_WIDGETS_H

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif

#include <string.h>
#include <retro_common_api.h>
#include <retro_atomic.h>
#include <queues/mpsc_stack.h>
#include <formats/image.h>
#include <queues/task_queue.h>
#include <queues/message_queue.h>

#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#endif

#include "gfx_animation.h"
#include "gfx_display.h"
#include "gfx_surface.h"

#define DEFAULT_BACKDROP               0.75f

#define MSG_QUEUE_PENDING_MAX          32
#if (MSG_QUEUE_PENDING_MAX & (MSG_QUEUE_PENDING_MAX - 1))
#error "MSG_QUEUE_PENDING_MAX must be a power of two: the ring indexes by mask"
#endif
#define MSG_QUEUE_ONSCREEN_MAX         4

#define MSG_QUEUE_ANIMATION_DURATION   330
#define TASK_FINISHED_DURATION         3000
#define HOURGLASS_INTERVAL             5000
#define HOURGLASS_DURATION             1000

#define TEXT_COLOR_INFO   0xEEEEEEFF
#define TEXT_COLOR_FAINT  0x888888FF

#define BG_COLOR_BLACK    0x000000
#define BG_COLOR_WHITE    0xFFFFFF
#define BG_COLOR_DEFAULT  0x161616
#define BG_COLOR_PROGRESS 0x323232
#define BG_COLOR_MARGIN   0xBBBBBB

#define ICON_COLOR_RED    0xD82020
#define ICON_COLOR_GREEN  0x20D820
#define ICON_COLOR_BLUE   0x208BD8
#define ICON_COLOR_YELLOW 0xD8BA20

RETRO_BEGIN_DECLS

enum gfx_widgets_icon
{
   MENU_WIDGETS_ICON_PAUSED = 0,
   MENU_WIDGETS_ICON_FAST_FORWARD,
   MENU_WIDGETS_ICON_REWIND,
   MENU_WIDGETS_ICON_SLOW_MOTION,

   MENU_WIDGETS_ICON_HOURGLASS,
   MENU_WIDGETS_ICON_CHECK,
   MENU_WIDGETS_ICON_ADD,
   MENU_WIDGETS_ICON_EXIT,

   MENU_WIDGETS_ICON_INFO,

   MENU_WIDGETS_ICON_ACHIEVEMENT,

   /* Volume has its own text fallback and never gates queue layout. */
   MENU_WIDGETS_ICON_QUEUE_END,
   MENU_WIDGETS_ICON_VOLUME_MED = MENU_WIDGETS_ICON_QUEUE_END,
   MENU_WIDGETS_ICON_VOLUME_MAX,
   MENU_WIDGETS_ICON_VOLUME_MIN,
   MENU_WIDGETS_ICON_VOLUME_MUTE,
   MENU_WIDGETS_ICON_QUEUE_UP,
   MENU_WIDGETS_ICON_QUEUE_DOWN,
   MENU_WIDGETS_ICON_QUEUE_PLAYING,
   MENU_WIDGETS_ICON_QUEUE_PAUSED,
   MENU_WIDGETS_ICON_QUEUE_LIST,

   MENU_WIDGETS_ICON_LAST
};

enum notification_show_screenshot_duration
{
   NOTIFICATION_SHOW_SCREENSHOT_DURATION_NORMAL = 0,
   NOTIFICATION_SHOW_SCREENSHOT_DURATION_FAST,
   NOTIFICATION_SHOW_SCREENSHOT_DURATION_VERY_FAST,
   NOTIFICATION_SHOW_SCREENSHOT_DURATION_INSTANT,
   NOTIFICATION_SHOW_SCREENSHOT_DURATION_LAST
};

enum notification_show_screenshot_flash
{
   NOTIFICATION_SHOW_SCREENSHOT_FLASH_NORMAL = 0,
   NOTIFICATION_SHOW_SCREENSHOT_FLASH_FAST,
   NOTIFICATION_SHOW_SCREENSHOT_FLASH_OFF,
   NOTIFICATION_SHOW_SCREENSHOT_FLASH_LAST
};

enum cheevos_appearance_anchor
{
   CHEEVOS_APPEARANCE_ANCHOR_TOPLEFT = 0,
   CHEEVOS_APPEARANCE_ANCHOR_TOPCENTER,
   CHEEVOS_APPEARANCE_ANCHOR_TOPRIGHT,
   CHEEVOS_APPEARANCE_ANCHOR_BOTTOMLEFT,
   CHEEVOS_APPEARANCE_ANCHOR_BOTTOMCENTER,
   CHEEVOS_APPEARANCE_ANCHOR_BOTTOMRIGHT,
   CHEEVOS_APPEARANCE_ANCHOR_LAST
};

enum disp_widget_flags_enum
{
   DISPWIDG_FLAG_TASK_FINISHED             = (1 << 0),
   DISPWIDG_FLAG_TASK_ERROR                = (1 << 1),
   DISPWIDG_FLAG_TASK_CANCELLED            = (1 << 2),
   DISPWIDG_FLAG_EXPIRATION_TIMER_STARTED  = (1 << 3),
   /* Is it currently doing the fade out animation ? */
   DISPWIDG_FLAG_DYING                     = (1 << 4),
   /* Has the timer expired ? if so, should be set to dying */
   DISPWIDG_FLAG_EXPIRED                   = (1 << 5),
   /* Color style */
   DISPWIDG_FLAG_POSITIVE                  = (1 << 6),
   DISPWIDG_FLAG_NEGATIVE                  = (1 << 7),
   DISPWIDG_FLAG_CATEGORY_WARNING          = (1 << 8),
   DISPWIDG_FLAG_CATEGORY_ERROR            = (1 << 9),
   DISPWIDG_FLAG_CATEGORY_SUCCESS          = (1 << 10),
   /* Size */
   DISPWIDG_FLAG_SMALL                     = (1 << 11),
   /* Was this widget spawned by a task? Sticky for the lifetime of
    * the widget; unlike task_key, which is cleared when the widget is
    * cut loose from its task while still on screen. */
   DISPWIDG_FLAG_TASK                      = (1 << 12),
   DISPWIDG_FLAG_POOLED                    = (1 << 13)
};

/* There can only be one message animation at a time to
 * avoid confusing users */
enum dispgfx_widget_flags
{
   DISPGFX_WIDGET_FLAG_MSG_QUEUE_HAS_ICONS = (1 << 0),
   DISPGFX_WIDGET_FLAG_MOVING              = (1 << 2),
   DISPGFX_WIDGET_FLAG_INITED              = (1 << 3)
};

/* This structure holds all objects + metadata
 * corresponding to a particular font */
typedef struct
{
   font_data_t *font;
   video_font_raster_block_t raster_block; /* ptr alignment */
   size_t usage_count;
   unsigned glyph_width;
   float line_height;
   float line_ascender;
   float line_descender;
   float line_centre_offset;
   /* font_driver generation the values above were computed at. A font
    * rebuilt underneath - a language switch picks a different face -
    * moves the generation and they are worked out again. */
   uint32_t metrics_generation;
} gfx_widget_font_data_t;

void gfx_widgets_font_sync(gfx_widget_font_data_t *font_data);

/* Font data */
typedef struct
{
   gfx_widget_font_data_t regular;
   gfx_widget_font_data_t bold;
   gfx_widget_font_data_t msg_queue;
} gfx_widget_fonts_t;

typedef struct disp_widget_msg
{
   /* Plain text follows the struct in the same allocation. Tasks
    * own separate strings for the current and incoming titles. */
   char *msg;
   char *msg_new;
   /* What a task's updates find this widget by: the value the task
    * carries in frontend_userdata. Never a pointer to the task. */
   uintptr_t task_key;

   uint32_t task_ident;
   uint32_t seq;   /* arrival order, across plain and task messages */
   size_t   msg_len;
   /* Plain messages use a measured height. Task messages may
    * instead have a second title sliding into view. */
   union
   {
      unsigned text_height;
      size_t msg_new_len;
   } layout;
   unsigned duration;
   unsigned width;

   float msg_transition_animation;
   float offset_y;
   float alpha;
   float unfold;
   float hourglass_rotation;
   float hourglass_timer; /* float alignment */
   float expiration_timer; /* float alignment */

   uint16_t flags;
   int8_t task_progress;
   bool alternative_look;
} disp_widget_msg_t;

typedef struct
{
   const char *text;
   size_t len;
   int width;
} gfx_widget_indicator_label_t;

typedef struct dispgfx_widget
{
#ifdef HAVE_THREADS
   /* The video singleton's stable address, captured at
    * gfx_widgets_init on the main thread before the draw worker
    * exists: the worker's step reaches ra-video state through this,
    * never through the getter. */
   void *video_st;
   /* Under the threaded video wrapper the worker owns the widgets:
    * it applies their commands, lays them out from the fonts the main
    * thread hands it, animates and draws them
    * (gfx_widgets_worker_step()). Set by the main thread at init, and
    * cleared at deinit before the frames that saw it are waited out. */
   retro_atomic_int_t worker;
#endif
   /* Messages pushed but not yet on screen: a ring of pointers with
    * one producer and one consumer, so it takes no lock.  The
    * producer is the main thread - every gfx_widgets_msg_queue_push()
    * caller is main-thread code (runloop_msg_queue_push() defers
    * off-main callers before it gets here, and the task queue's
    * progress push runs from its main-thread gather) - and the
    * consumer is the thread that owns the widgets: the threaded video
    * worker when it draws them, the main thread otherwise.  The
    * producer owns msg_queue_tail and the consumer msg_queue_head;
    * both are free-running counts, indexed modulo
    * MSG_QUEUE_PENDING_MAX (a power of two), published with a release
    * store and read across with an acquire load, the retro_spsc
    * pairing.  Full is tail - head == MSG_QUEUE_PENDING_MAX. */
   disp_widget_msg_t* msg_queue[MSG_QUEUE_PENDING_MAX];
   retro_atomic_int_t msg_queue_head;
   retro_atomic_int_t msg_queue_tail;
   /* Task updates on their way to the widgets' owner: the main thread
    * pushes, the owner takes the lot once a frame. */
   mpsc_stack_t task_cmds;
   retro_atomic_int_t task_cmds_count;
   /* The owner's: task widgets waiting for room on screen. */
   disp_widget_msg_t* task_pending[MSG_QUEUE_PENDING_MAX];
   unsigned task_pending_size;
   /* The main thread's: stamps messages in the order they are pushed,
    * and the last key handed to a task. */
   uint32_t msg_seq;
   uintptr_t task_key_last;
   disp_widget_msg_t* current_msgs[MSG_QUEUE_ONSCREEN_MAX];
   gfx_widget_fonts_t gfx_widget_fonts; /* ptr alignment */

#ifdef HAVE_TRANSLATE
   gfx_surface_t *ai_service_overlay_texture;
#endif
   gfx_surface_t *gfx_widgets_icons_textures[
   MENU_WIDGETS_ICON_LAST];
   gfx_widget_indicator_label_t indicator_labels[MENU_WIDGETS_ICON_SLOW_MOTION + 1];
   gfx_widget_indicator_label_t remote_labels[5];
   uintptr_t gfx_widgets_generic_tag;

   size_t current_msgs_size;

#ifdef HAVE_TRANSLATE
   /* ai_service_overlay_state moved out of this struct: the video
    * thread advances 2 -> 3 in gfx_widgets_frame() while the main
    * thread drives every other transition, so it needs release/acquire
    * rather than a plain int.  Kept out of the struct so the atomic
    * type is not exposed in this header. */
#endif

   /* Both axes in one word, VIDEO_SCALE_PACK's layout. */
   unsigned last_video_dims;
   unsigned msg_queue_kill;
   /* Count of messages bound to a task in current_msgs */
   unsigned msg_queue_tasks_count;

   unsigned simple_widget_padding;
   unsigned simple_widget_height;

   /* Used for both generic and libretro messages */
   unsigned msg_queue_height;
   unsigned msg_queue_padding;
   unsigned msg_queue_spacing;
   unsigned msg_queue_rect_start_x;
   unsigned msg_queue_position;
   uint32_t msg_queue_text_color;
   gfx_widget_indicator_label_t task_error_label;
   gfx_widget_indicator_label_t queue_preview[4];
   unsigned msg_queue_internal_icon_size;
   unsigned msg_queue_icon_size_x;
   unsigned msg_queue_icon_size_y;
   unsigned msg_queue_icon_offset_y;
   unsigned msg_queue_scissor_start_x;
   unsigned msg_queue_default_rect_width;
   unsigned msg_queue_regular_text_start;
   unsigned msg_queue_task_text_start_x;
   unsigned divider_width_1px;

   float last_scale_factor;
   float backdrop_orig[16];
   float msg_queue_bg[16];
   float pure_white[16];

   uint8_t flags;
   /* Kept next to 'flags' rather than at the end of the struct.  It is
    * read once or twice per frame from the video and runloop paths
    * (gfx/video_driver.c, runloop.c) while nothing else near the tail
    * is touched, so at the end it cost a cache line of its own that
    * carried a single byte; here it shares the line 'flags' already
    * pulls in every frame for gfx_widgets_frame().  It lands in
    * padding that existed anyway ahead of the status text, so this
    * costs nothing: sizeof(dispgfx_widget_t) drops by 8, because the
    * byte and its trailing pad at the end of the struct are
    * reclaimed.  Its address is taken as an opaque animation tag in
    * retroarch.c -- only uniqueness matters there, not the value. */
   bool active;
   /* Whether the widgets survive a driver reinit. Not in 'flags':
    * the main thread sets it while the video thread is writing
    * there. */
   bool persisting;

   char gfx_widgets_status_text[NAME_MAX_LENGTH];
   /* Cached strlen of gfx_widgets_status_text, written by the
    * producer in video_driver.c.  Lets the per-frame widget render
    * skip a strlen on a string that can be up to NAME_MAX_LENGTH
    * (256) bytes long when statistics or core status messages are
    * active.  Zero means the buffer is empty. */
   size_t gfx_widgets_status_text_len;
   int status_preview_width[3];
   int status_text_width; /* Positive while text and regular font match */
   char assets_pkg_dir[DIR_MAX_LENGTH];
   char xmb_path[PATH_MAX_LENGTH];                /* TODO/FIXME - decouple from XMB */
   char ozone_path[PATH_MAX_LENGTH];              /* TODO/FIXME - decouple from Ozone */
   char ozone_regular_font_path[PATH_MAX_LENGTH]; /* TODO/FIXME - decouple from Ozone */
   char ozone_bold_font_path[PATH_MAX_LENGTH];    /* TODO/FIXME - decouple from Ozone */

   /* The notification font path the widget fonts are built from.
    * gfx_widgets_iterate() watches it alongside last_scale_factor and
    * rebuilds them in place when it moves. */
   char last_font_path[PATH_MAX_LENGTH];

   char monochrome_png_path[PATH_MAX_LENGTH];
   char gfx_widgets_path[PATH_MAX_LENGTH];

   /* The menu state the frame being iterated was built with. A widget
    * that wants to know whether the menu is open reads this rather
    * than the menu's own flags: those are a read-modify-write on the
    * main thread, and an iterate runs on the thread that draws. */
   uint16_t frame_menu_st_flags;
} dispgfx_widget_t;

/* A widget */
/* TODO/FIXME: cleanup all unused parameters */
struct gfx_widget
{
   /* called when the widgets system is initialized
    * -> initialize the widget here */
   bool (*init)(gfx_display_t *p_disp,
         gfx_animation_t *p_anim,
         bool video_is_threaded, bool fullscreen);

   /* called when the widgets system is freed
    * -> free the widget here */
   void (*free)(void);

   /* called when the graphics context is reset
    * -> (re)load the textures here */
   void (*context_reset)(bool is_threaded,
      unsigned dims, bool fullscreen,
      const char *dir_assets, char *font_path,
      char* menu_png_path,
      char* widgets_png_path);

   /* called when the graphics context is destroyed
    * -> release the textures here */
   void (*context_destroy)(void);

   /* called when the window resolution changes
    * -> (re)layout the widget here */
   void (*layout)(void *data,
         bool is_threaded, const char *dir_assets, char *font_path);

   /* called every frame on the main thread
    * -> update the widget logic here */
   void (*iterate)(void *user_data,
      unsigned dims, bool fullscreen,
      const char *dir_assets, char *font_path,
      bool is_threaded);

   /* called every frame
    * (on the video thread if threaded video is on)
    * -- data is a video_frame_info_t
    * -- userdata is a dispgfx_widget_t
    * -> draw the widget here */
   void (*frame)(void* data, void *userdata);

   /* called to check if the widget is currently
    * drawing anything on screen
    * -> return true if the widget is active */
   bool (*visible)(void);
};

float gfx_widgets_get_thumbnail_scale_factor(
      unsigned dst_dims, unsigned image_dims);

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
      float *color);

/* @dims: the output size, both axes in one word,
 * VIDEO_SCALE_PACK's layout. */
/* Draw a non-null string with a known byte count, excluding the NUL. */
void gfx_widgets_draw_text_len(gfx_widget_font_data_t *font,
      const char *text, size_t len, float x, float y, unsigned dims,
      uint32_t color, enum text_alignment align, bool draw_outside);

void gfx_widgets_draw_text(
      gfx_widget_font_data_t* font_data,
      const char *text,
      float x, float y,
      unsigned dims,
      uint32_t color,
      enum text_alignment text_align,
      bool draw_outside);

void gfx_widgets_flush_text(
      unsigned video_dims,
      gfx_widget_font_data_t* font_data);

typedef struct gfx_widget gfx_widget_t;

bool gfx_widgets_init(
      void *data_disp,
      void *data_anim,
      void *settings_data,
      uintptr_t widgets_active_ptr,
      bool video_is_threaded,
      unsigned dims, bool fullscreen,
      const char *dir_assets, char *font_path);

void gfx_widgets_deinit(bool widgets_persisting);

#ifdef HAVE_THREADS
/* A full deinit that does not wait for a frame drawing the widgets:
 * the main thread tears them down once the video thread is past it,
 * from gfx_widgets_poll_teardown() */
void gfx_widgets_deinit_async(void);

/* Main thread, once a frame while the widgets are off: runs a teardown
 * handed off by gfx_widgets_deinit_async() once it may. True when an
 * init it put off is due again. */
bool gfx_widgets_poll_teardown(void);
#endif

/* Reloads the widgets' icons and fonts from the assets directory, for
 * when the files there have changed under a running video driver. */
void gfx_widgets_reload_assets(void);

/* Main thread: move an existing widget to a task with no frontend data. */
void gfx_widgets_task_transfer(retro_task_t *from, retro_task_t *to);

/* Release storage for a detached plain notification with no active timers. */
void gfx_widgets_msg_release(disp_widget_msg_t *msg);

/* Copy a NUL-terminated message with its known byte count excluding
 * the terminator. Pass zero to measure after checking queue space. */
void gfx_widgets_push_notification(const char *msg, size_t len,
      unsigned duration, enum message_queue_category category);

void gfx_widgets_msg_queue_push(retro_task_t *task, const char *msg,
      unsigned duration, enum message_queue_category category);

/* Editor-only samples. A zero level represents the muted widget. */
typedef struct gfx_volume_sample
{
   const char *label;
   float level;
} gfx_volume_sample_t;

extern const gfx_volume_sample_t gfx_volume_samples[8];

void gfx_widget_volume_update_and_show(float new_volume,
      bool mute);

void gfx_widgets_iterate(
      void *data_disp,
      void *settings_data,
      unsigned dims, bool fullscreen,
      const char *dir_assets, char *font_path,
      bool is_threaded);

void gfx_widget_screenshot_taken(void *data,
      const char *shotname, const char *filename);

void gfx_widget_state_slot_show(void *data,
      const char *shotname, const char *filename);

/* AI Service functions */
#ifdef HAVE_TRANSLATE
bool gfx_widgets_ai_service_overlay_load(
      char* buffer, unsigned buffer_len,
      enum image_type_enum image_type, bool replace);

void gfx_widgets_ai_service_overlay_unload(void);

/* AI service overlay handshake.  0 idle, 1 texture loaded, 2 awaiting a
 * frame, 3 drawn once.  Only the 2 -> 3 step runs on the video thread;
 * every other transition is main.  Acquire/release so the texture
 * published before a transition is visible to the observer. */
int  gfx_widgets_ai_service_overlay_get_state(void);
void gfx_widgets_ai_service_overlay_set_state(int state);
#endif

#ifdef HAVE_CHEEVOS
void gfx_widgets_update_cheevos_appearance(void);
void gfx_widgets_push_achievement(const char *title, const char* subtitle, const char *badge);
void gfx_widgets_set_leaderboard_display(unsigned id, const char* value);
void gfx_widgets_clear_leaderboard_displays(void);
void gfx_widgets_set_challenge_display(unsigned id, const char* badge);
void gfx_widgets_clear_challenge_displays(void);
void gfx_widget_set_achievement_progress(const char* badge, const char* progress);
void gfx_widget_set_cheevos_disconnect(bool visible);
void gfx_widget_set_cheevos_set_loading(bool visible);
#endif

/* TODO/FIXME/WARNING: Not thread safe! */
void gfx_widget_set_generic_message(
      const char *message, unsigned duration);
void gfx_widget_set_generic_message_fixed(const char *prefix,
      const char *name, const char *suffix, const char *slot,
      unsigned duration);
void gfx_widget_set_generic_message_progress(const char *label);
void gfx_widget_set_libretro_message(
      const char *message, unsigned duration);
void gfx_widget_set_progress_message(
      const char *message, unsigned duration,
      unsigned priority, int8_t progress);
bool gfx_widget_start_load_content_animation(void);

/* Percentage shown after the content name while the content is still
 * being read, or -1 for none. */
void gfx_widget_set_load_content_progress(int8_t progress);

/* All the functions below should be called in
 * the video driver - once they are all added, set
 * enable_menu_widgets to true for that driver */

void gfx_widgets_frame(void *data);

/* The idle logo: @texture centred at a quarter of the frame's shorter
 * side. @data is the frame's video_frame_info_t. */
void gfx_widgets_draw_idle_logo(void *data, uintptr_t texture);

/* Both panel destinations hold NAME_MAX_LENGTH bytes. Keep the
 * stored count alongside the text, including on smaller targets. */
static INLINE size_t gfx_widgets_status_length(size_t len)
{
   return len < NAME_MAX_LENGTH ? len : NAME_MAX_LENGTH - 1;
}

static INLINE size_t gfx_widgets_copy_status(char *dst,
      const char *src, size_t len)
{
   len = gfx_widgets_status_length(len);
   memcpy(dst, src, len);
   dst[len] = '\0';
   return len;
}

/* Keep the persistent panel copy and its measurement across frames. */
static INLINE void gfx_widgets_update_status(dispgfx_widget_t *widgets,
      const char *text, size_t len)
{
   len = gfx_widgets_status_length(len);
   if (len == widgets->gfx_widgets_status_text_len
         && !memcmp(widgets->gfx_widgets_status_text, text, len))
      return;

   widgets->gfx_widgets_status_text_len = gfx_widgets_copy_status(
         widgets->gfx_widgets_status_text, text, len);
   widgets->status_text_width = 0;
}

#ifdef HAVE_THREADS
/* Threaded video worker, before the driver's frame: what the runloop
 * does for the widgets without the wrapper, less the layout. */
void gfx_widgets_worker_step(void *data,
      const char *status_text, size_t status_text_len);

/* Main thread, under the wrapper: hands the on-screen panels' text to
 * the frame about to be pushed, for gfx_widgets_worker_step().
 * The caller may reuse the borrowed text immediately. */
void gfx_widgets_status_text_to_frame(void *data, const char *status_text,
      size_t len);

/* The main thread's part of gfx_widgets_iterate() while the worker
 * runs the rest: what a relayout on the worker asks of it. */
void gfx_widgets_iterate_main(void);
#endif

/* dims at display_aspect, same height: what the widgets lay out at
 * at a super resolution; dims when display_aspect is 0 or dims is
 * less than twice that wide */
unsigned gfx_widgets_layout_dims(unsigned dims, float display_aspect);

/* The scale the widgets lay out at, from the settings, for @dims */
float gfx_widgets_scale_factor(void *data_disp, void *settings_data,
      unsigned dims, bool fullscreen);

bool gfx_widgets_visible(void *data);

bool gfx_widgets_ready(void);

dispgfx_widget_t *dispwidget_get_ptr(void);

extern const gfx_widget_t gfx_widget_screenshot;
extern const gfx_widget_t gfx_widget_volume;
extern const gfx_widget_t gfx_widget_generic_message;
extern const gfx_widget_t gfx_widget_libretro_message;
extern const gfx_widget_t gfx_widget_progress_message;
extern const gfx_widget_t gfx_widget_load_content_animation;
extern const gfx_widget_t gfx_widget_camera_pip;

/* Main thread, once a frame: the camera's picture-in-picture over
 * running content, fed while the settings ask for it and a widget pass
 * is drawn - the widgets' own (@widgets_active), or one the video
 * driver draws for the picture alone - stopped otherwise. */
void gfx_widget_camera_pip_update(bool widgets_active);
/* Whether the picture is up: any thread */
bool gfx_widget_camera_pip_showing(void);
/* Main thread: the picture and its camera gone, before the video
 * driver its texture belongs to. */
void gfx_widget_camera_pip_stop(void);

#ifdef HAVE_NETWORKING
extern const gfx_widget_t gfx_widget_netplay_chat;
extern const gfx_widget_t gfx_widget_netplay_ping;
#endif

#ifdef HAVE_CHEEVOS
extern const gfx_widget_t gfx_widget_achievement_popup;
extern const gfx_widget_t gfx_widget_leaderboard_display;
#endif

RETRO_END_DECLS

#endif
