#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libretro.h"
#include "overlay.h"
#include "text.h"

#ifdef RARCH_INTERNAL
#include <queues/task_queue.h>
#include "../internal_cores.h"
#define OVERLAY_EDITOR_CORE_PREFIX(s) libretro_overlay_editor_##s
#else
#define OVERLAY_EDITOR_CORE_PREFIX(s) s
#endif

#define OVERLAY_EDITOR_MAX_DIMENSION 960
#define OVERLAY_EDITOR_FRAME_PIXELS (OVERLAY_EDITOR_MAX_DIMENSION * OVERLAY_EDITOR_MAX_DIMENSION)

static retro_environment_t overlay_editor_environ_cb;
static retro_video_refresh_t overlay_editor_video_cb;
static retro_input_poll_t overlay_editor_input_poll_cb;
static retro_input_state_t overlay_editor_input_state_cb;
static retro_log_printf_t overlay_editor_log_cb;
static struct overlay_editor_file overlay_editor_file;
static uint32_t *overlay_editor_frame_buf, *overlay_editor_display_buf;
static unsigned overlay_editor_current_layout, overlay_editor_frame_width, overlay_editor_frame_height;
static bool overlay_editor_previous_left, overlay_editor_previous_right;
static bool overlay_editor_geometry_pending, overlay_editor_message_pending;
enum overlay_editor_input_owner { OVERLAY_EDITOR_INPUT_NONE, OVERLAY_EDITOR_INPUT_MOUSE, OVERLAY_EDITOR_INPUT_POINTER };
static enum overlay_editor_input_owner overlay_editor_input_owner;
static bool overlay_editor_previous_mouse, overlay_editor_previous_pointer, overlay_editor_pointer_blocked;
static int overlay_editor_cursor_x, overlay_editor_cursor_y;
static struct overlay_editor_button *overlay_editor_dragged_button;
static bool overlay_editor_save_armed;
static char overlay_editor_save_status[4096];

#ifdef RARCH_INTERNAL
/* The task owns file until it retires; the core holds a reference until
 * the result is consumed or an abandoned operation has finished. */
struct overlay_editor_io
{
   struct overlay_editor_file file;
   char *path;
   char error[4096];
   retro_atomic_int_t refs;
   retro_atomic_int_t state;
   bool save;
   bool success;
};

static struct overlay_editor_io *overlay_editor_pending;
static bool overlay_editor_ready;

enum overlay_editor_io_state
{
   OVERLAY_EDITOR_IO_ACTIVE,
   OVERLAY_EDITOR_IO_ABANDONED,
   OVERLAY_EDITOR_IO_DONE,
   OVERLAY_EDITOR_IO_DISCARDED
};

static void overlay_editor_update_layout(bool notify);

static void overlay_editor_io_handler(retro_task_t *task)
{
   struct overlay_editor_io *io = (struct overlay_editor_io*)task->state;
   if (!task_is_on_main_thread() && task_queue_is_threaded()
         && !(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED))
      io->success = io->save
         ? overlay_editor_save(&io->file, io->error, sizeof(io->error))
         : overlay_editor_load(&io->file, io->path, io->error, sizeof(io->error));
   else
      snprintf(io->error, sizeof(io->error),
            "Overlay editor requires a threaded task queue.");
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void overlay_editor_io_release(struct overlay_editor_io *io)
{
   if (io && retro_atomic_fetch_sub_int(&io->refs, 1) == 1)
   {
      overlay_editor_file_free(&io->file);
      free(io->path);
      free(io);
   }
}

static void overlay_editor_io_finish(void)
{
   struct overlay_editor_io *io = overlay_editor_pending;
   struct retro_message message;
   if (!io || retro_atomic_load_acquire_int(&io->state)
         != OVERLAY_EDITOR_IO_DONE)
      return;
   overlay_editor_pending = NULL;
   if (io->save || io->success)
   {
      overlay_editor_file = io->file;
      memset(&io->file, 0, sizeof(io->file));
      overlay_editor_ready = true;
   }
   if (!io->success)
   {
      snprintf(overlay_editor_save_status, sizeof(overlay_editor_save_status), "%s",
            *io->error ? io->error : "Overlay editor operation failed.");
      overlay_editor_log_cb(RETRO_LOG_ERROR, "%s\n", overlay_editor_save_status);
   }
   else if (io->save)
   {
      snprintf(overlay_editor_save_status, sizeof(overlay_editor_save_status), "Overlay saved; backup created.");
      overlay_editor_log_cb(RETRO_LOG_INFO, "%s\n", overlay_editor_save_status);
   }
   else
   {
      overlay_editor_frame_width = overlay_editor_frame_height = 0;
      overlay_editor_update_layout(true);
      overlay_editor_io_release(io);
      return;
   }
   message.msg = overlay_editor_save_status;
   message.frames = 240;
   overlay_editor_environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
   overlay_editor_io_release(io);
}

static void overlay_editor_io_cleanup(retro_task_t *task)
{
   struct overlay_editor_io *io = (struct overlay_editor_io*)task->state;
   if (!retro_atomic_cas_int(&io->state, OVERLAY_EDITOR_IO_ACTIVE,
            OVERLAY_EDITOR_IO_DONE))
   {
      overlay_editor_file_free(&io->file);
      memset(&io->file, 0, sizeof(io->file));
      free(io->path);
      io->path = NULL;
      retro_atomic_store_release_int(&io->state, OVERLAY_EDITOR_IO_DISCARDED);
   }
   overlay_editor_io_release(io);
}

static void overlay_editor_io_abandon(void)
{
   struct overlay_editor_io *io = overlay_editor_pending;
   int state;
   if (!io)
      return;
   state = retro_atomic_load_acquire_int(&io->state);
   if (state == OVERLAY_EDITOR_IO_ACTIVE
         && retro_atomic_cas_int(&io->state, OVERLAY_EDITOR_IO_ACTIVE,
            OVERLAY_EDITOR_IO_ABANDONED))
      return;
   state = retro_atomic_load_acquire_int(&io->state);
   if (state == OVERLAY_EDITOR_IO_DONE || state == OVERLAY_EDITOR_IO_DISCARDED)
   {
      overlay_editor_pending = NULL;
      overlay_editor_io_release(io);
   }
}

static bool overlay_editor_queue_io(const char *path, bool save)
{
   struct overlay_editor_io *io;
   retro_task_t *task;
   if (!task_queue_is_threaded()
         || !(io = (struct overlay_editor_io*)calloc(1, sizeof(*io))))
      return false;
   if (!save)
   {
      size_t len = strlen(path) + 1;
      io->path = (char*)malloc(len);
      if (!io->path)
      {
         free(io);
         return false;
      }
      memcpy(io->path, path, len);
   }
   task = task_init();
   if (!task)
   {
      free(io->path);
      free(io);
      return false;
   }
   io->save = save;
   retro_atomic_store_relaxed_int(&io->refs, 2);
   retro_atomic_store_relaxed_int(&io->state, OVERLAY_EDITOR_IO_ACTIVE);
   if (save)
   {
      io->file = overlay_editor_file;
      memset(&overlay_editor_file, 0, sizeof(overlay_editor_file));
   }
   task->state = io;
   task->handler = overlay_editor_io_handler;
   task->cleanup = overlay_editor_io_cleanup;
   task_set_flags(task, RETRO_TASK_FLG_DETACHABLE | RETRO_TASK_FLG_MUTE, true);
   if (!task_queue_push(task))
   {
      if (save)
         overlay_editor_file = io->file;
      free(io->path);
      free(io);
      free(task);
      return false;
   }
   overlay_editor_pending = io;
   return true;
}
#endif

static void overlay_editor_save_bounds(unsigned *left, unsigned *top, unsigned *right, unsigned *bottom)
{
   unsigned w = overlay_editor_frame_width < 120 ? overlay_editor_frame_width : 120;
   unsigned h = overlay_editor_frame_height < 44 ? overlay_editor_frame_height : 44;
   *left = (overlay_editor_frame_width - w) / 2;
   *right = *left + w;
   *top = overlay_editor_frame_height / 2 + overlay_editor_frame_height / 10;
   if (*top > overlay_editor_frame_height - h)
      *top = overlay_editor_frame_height - h;
   *bottom = *top + h;
}

static bool overlay_editor_cursor_on_save(void)
{
   unsigned left, top, right, bottom;
   overlay_editor_save_bounds(&left, &top, &right, &bottom);
   return overlay_editor_cursor_x >= (int)left && overlay_editor_cursor_x < (int)right &&
      overlay_editor_cursor_y >= (int)top && overlay_editor_cursor_y < (int)bottom;
}

static void overlay_editor_save_overlay(void)
{
#ifdef RARCH_INTERNAL
   if (!overlay_editor_queue_io(NULL, true))
   {
      struct retro_message message;
      snprintf(overlay_editor_save_status, sizeof(overlay_editor_save_status),
            "Cannot save: threaded task queue unavailable.");
      overlay_editor_log_cb(RETRO_LOG_ERROR, "%s\n", overlay_editor_save_status);
      message.msg = overlay_editor_save_status;
      message.frames = 240;
      overlay_editor_environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
   }
#else
   struct retro_message message;
   if (overlay_editor_save(&overlay_editor_file, overlay_editor_save_status, sizeof(overlay_editor_save_status)))
   {
      snprintf(overlay_editor_save_status, sizeof(overlay_editor_save_status), "Overlay saved; backup created.");
      overlay_editor_log_cb(RETRO_LOG_INFO, "%s\n", overlay_editor_save_status);
   }
   else
      overlay_editor_log_cb(RETRO_LOG_ERROR, "Overlay save failed: %s\n", overlay_editor_save_status);
   message.msg = overlay_editor_save_status;
   message.frames = 240;
   overlay_editor_environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
#endif
}

static int overlay_editor_pointer_to_pixel(int value, unsigned size)
{
   if (value < -32767)
      value = -32767;
   return (int)(((int64_t)(value + 32767) * (size - 1) + 32767) / 65534);
}

static void overlay_editor_fallback_log(enum retro_log_level level, const char *fmt, ...)
{
   va_list args;
   (void)level;
   va_start(args, fmt);
   vfprintf(stderr, fmt, args);
   va_end(args);
}

static void overlay_editor_update_layout(bool notify)
{
   const struct overlay_editor_layout *layout = &overlay_editor_file.layouts[overlay_editor_current_layout];
   unsigned old_width = overlay_editor_frame_width, old_height = overlay_editor_frame_height;
   if (layout->aspect >= 1)
   {
      overlay_editor_frame_width = OVERLAY_EDITOR_MAX_DIMENSION;
      overlay_editor_frame_height = (unsigned)(OVERLAY_EDITOR_MAX_DIMENSION / layout->aspect + 0.5);
      if (!overlay_editor_frame_height)
         overlay_editor_frame_height = 1;
   }
   else
   {
      overlay_editor_frame_height = OVERLAY_EDITOR_MAX_DIMENSION;
      overlay_editor_frame_width = (unsigned)(OVERLAY_EDITOR_MAX_DIMENSION * layout->aspect + 0.5);
      if (!overlay_editor_frame_width)
         overlay_editor_frame_width = 1;
   }
   if (old_width && old_height)
   {
      overlay_editor_cursor_x = (int)((double)overlay_editor_cursor_x * overlay_editor_frame_width / old_width);
      overlay_editor_cursor_y = (int)((double)overlay_editor_cursor_y * overlay_editor_frame_height / old_height);
   }
   else
   {
      overlay_editor_cursor_x = (int)(overlay_editor_frame_width / 2);
      overlay_editor_cursor_y = (int)(overlay_editor_frame_height / 2);
   }
   if (overlay_editor_cursor_x >= (int)overlay_editor_frame_width)
      overlay_editor_cursor_x = (int)overlay_editor_frame_width - 1;
   if (overlay_editor_cursor_y >= (int)overlay_editor_frame_height)
      overlay_editor_cursor_y = (int)overlay_editor_frame_height - 1;
   overlay_editor_dragged_button = NULL;
   overlay_editor_save_armed = false;
   overlay_editor_render(layout, overlay_editor_frame_buf, overlay_editor_frame_width, overlay_editor_frame_height);
   overlay_editor_geometry_pending = true;
   overlay_editor_message_pending = notify;
   overlay_editor_log_cb(RETRO_LOG_INFO, "Overlay %u/%u: %s\n",
         overlay_editor_current_layout + 1, overlay_editor_file.count, layout->name);
}

void OVERLAY_EDITOR_CORE_PREFIX(retro_init)(void)
{
   overlay_editor_frame_buf = (uint32_t*)malloc(OVERLAY_EDITOR_FRAME_PIXELS * sizeof(*overlay_editor_frame_buf));
   overlay_editor_display_buf = (uint32_t*)malloc(OVERLAY_EDITOR_FRAME_PIXELS * sizeof(*overlay_editor_display_buf));
   if (!overlay_editor_frame_buf || !overlay_editor_display_buf)
      overlay_editor_log_cb(RETRO_LOG_ERROR, "Failed to allocate video buffer.\n");
}

void OVERLAY_EDITOR_CORE_PREFIX(retro_deinit)(void)
{
#ifdef RARCH_INTERNAL
   overlay_editor_io_abandon();
   overlay_editor_ready = false;
#endif
   overlay_editor_file_free(&overlay_editor_file);
   free(overlay_editor_frame_buf);
   free(overlay_editor_display_buf);
   overlay_editor_frame_buf = NULL;
   overlay_editor_display_buf = NULL;
   overlay_editor_dragged_button = NULL;
   overlay_editor_save_armed = false;
}

unsigned OVERLAY_EDITOR_CORE_PREFIX(retro_api_version)(void) { return RETRO_API_VERSION; }

void OVERLAY_EDITOR_CORE_PREFIX(retro_set_controller_port_device)(unsigned port, unsigned device)
{
   (void)port;
   (void)device;
}

#ifndef GIT_VERSION
#define GIT_VERSION ""
#endif

void OVERLAY_EDITOR_CORE_PREFIX(retro_get_system_info)(struct retro_system_info *info)
{
   memset(info, 0, sizeof(*info));
   info->library_name = "overlay-editor";
   info->library_version = "0.1" GIT_VERSION;
   info->need_fullpath = true;
   info->valid_extensions = "cfg";
}

void OVERLAY_EDITOR_CORE_PREFIX(retro_get_system_av_info)(struct retro_system_av_info *info)
{
   memset(info, 0, sizeof(*info));
   info->geometry.base_width = overlay_editor_frame_width ? overlay_editor_frame_width : OVERLAY_EDITOR_MAX_DIMENSION;
   info->geometry.base_height = overlay_editor_frame_height ? overlay_editor_frame_height : 540;
   info->geometry.max_width = OVERLAY_EDITOR_MAX_DIMENSION;
   info->geometry.max_height = OVERLAY_EDITOR_MAX_DIMENSION;
   info->geometry.aspect_ratio = overlay_editor_file.count
      ? (float)overlay_editor_file.layouts[overlay_editor_current_layout].aspect : 16.0f / 9.0f;
   info->timing.fps = 60.0;
   info->timing.sample_rate = 44100.0;
}

void OVERLAY_EDITOR_CORE_PREFIX(retro_set_environment)(retro_environment_t cb)
{
   struct retro_log_callback logging;
   overlay_editor_environ_cb = cb;
   overlay_editor_log_cb = overlay_editor_fallback_log;
   if (cb(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &logging) && logging.log)
      overlay_editor_log_cb = logging.log;
}

void OVERLAY_EDITOR_CORE_PREFIX(retro_set_video_refresh)(retro_video_refresh_t cb) { overlay_editor_video_cb = cb; }
void OVERLAY_EDITOR_CORE_PREFIX(retro_set_audio_sample)(retro_audio_sample_t cb) { (void)cb; }
void OVERLAY_EDITOR_CORE_PREFIX(retro_set_audio_sample_batch)(retro_audio_sample_batch_t cb) { (void)cb; }
void OVERLAY_EDITOR_CORE_PREFIX(retro_set_input_poll)(retro_input_poll_t cb) { overlay_editor_input_poll_cb = cb; }
void OVERLAY_EDITOR_CORE_PREFIX(retro_set_input_state)(retro_input_state_t cb) { overlay_editor_input_state_cb = cb; }

void OVERLAY_EDITOR_CORE_PREFIX(retro_reset)(void)
{
   if (overlay_editor_file.count)
   {
      overlay_editor_current_layout = 0;
      overlay_editor_update_layout(true);
   }
   overlay_editor_previous_left = overlay_editor_previous_right = false;
}

void OVERLAY_EDITOR_CORE_PREFIX(retro_run)(void)
{
   bool left, right, mouse_down, pointer_down, second_pointer;
   bool layout_changed = false, started = false, owner_down, released = false;
   int old_x, old_y, dx, dy;
#ifdef RARCH_INTERNAL
   overlay_editor_io_finish();
   if (overlay_editor_pending || !overlay_editor_ready)
   {
      overlay_editor_video_cb(overlay_editor_frame_buf, overlay_editor_frame_width, overlay_editor_frame_height,
            overlay_editor_frame_width * sizeof(*overlay_editor_frame_buf));
      return;
   }
#endif
   overlay_editor_input_poll_cb();
   left = overlay_editor_input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT) != 0;
   right = overlay_editor_input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT) != 0;
   dx = overlay_editor_input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_X);
   dy = overlay_editor_input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_Y);
   mouse_down = overlay_editor_input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_LEFT) != 0;
   pointer_down = overlay_editor_input_state_cb(0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_PRESSED) != 0;
   second_pointer = overlay_editor_input_state_cb(0, RETRO_DEVICE_POINTER, 1, RETRO_DEVICE_ID_POINTER_PRESSED) != 0;
   if (overlay_editor_file.count && left && !overlay_editor_previous_left)
   {
      overlay_editor_current_layout = (overlay_editor_current_layout + overlay_editor_file.count - 1) % overlay_editor_file.count;
      overlay_editor_update_layout(true);
      layout_changed = true;
   }
   else if (overlay_editor_file.count && right && !overlay_editor_previous_right)
   {
      overlay_editor_current_layout = (overlay_editor_current_layout + 1) % overlay_editor_file.count;
      overlay_editor_update_layout(true);
      layout_changed = true;
   }
   overlay_editor_previous_left = left;
   overlay_editor_previous_right = right;
   old_x = overlay_editor_cursor_x;
   old_y = overlay_editor_cursor_y;
   if (second_pointer)
   {
      overlay_editor_pointer_blocked = true;
      if (overlay_editor_input_owner == OVERLAY_EDITOR_INPUT_POINTER)
      {
         overlay_editor_dragged_button = NULL;
         overlay_editor_save_armed = false;
      }
   }
   else if (!pointer_down)
      overlay_editor_pointer_blocked = false;

   if (overlay_editor_input_owner == OVERLAY_EDITOR_INPUT_MOUSE && !mouse_down)
   {
      released = true;
      overlay_editor_input_owner = OVERLAY_EDITOR_INPUT_NONE;
      overlay_editor_dragged_button = NULL;
   }
   else if (overlay_editor_input_owner == OVERLAY_EDITOR_INPUT_POINTER && !pointer_down)
   {
      released = true;
      overlay_editor_input_owner = OVERLAY_EDITOR_INPUT_NONE;
      overlay_editor_dragged_button = NULL;
   }
   if (overlay_editor_input_owner == OVERLAY_EDITOR_INPUT_NONE && !layout_changed)
   {
      if (mouse_down && !overlay_editor_previous_mouse)
      {
         overlay_editor_input_owner = OVERLAY_EDITOR_INPUT_MOUSE;
         started = true;
      }
      else if (pointer_down && !overlay_editor_previous_pointer && !overlay_editor_pointer_blocked)
      {
         overlay_editor_input_owner = OVERLAY_EDITOR_INPUT_POINTER;
         started = true;
      }
   }
   if (overlay_editor_input_owner == OVERLAY_EDITOR_INPUT_POINTER && pointer_down && !overlay_editor_pointer_blocked)
   {
      overlay_editor_cursor_x = overlay_editor_pointer_to_pixel(overlay_editor_input_state_cb(0, RETRO_DEVICE_POINTER, 0,
               RETRO_DEVICE_ID_POINTER_X), overlay_editor_frame_width);
      overlay_editor_cursor_y = overlay_editor_pointer_to_pixel(overlay_editor_input_state_cb(0, RETRO_DEVICE_POINTER, 0,
               RETRO_DEVICE_ID_POINTER_Y), overlay_editor_frame_height);
   }
   else if (overlay_editor_input_owner != OVERLAY_EDITOR_INPUT_POINTER)
   {
      overlay_editor_cursor_x += dx;
      overlay_editor_cursor_y += dy;
   }
   if (overlay_editor_cursor_x < 0) overlay_editor_cursor_x = 0;
   if (overlay_editor_cursor_y < 0) overlay_editor_cursor_y = 0;
   if (overlay_editor_cursor_x >= (int)overlay_editor_frame_width) overlay_editor_cursor_x = (int)overlay_editor_frame_width - 1;
   if (overlay_editor_cursor_y >= (int)overlay_editor_frame_height) overlay_editor_cursor_y = (int)overlay_editor_frame_height - 1;
   owner_down = (overlay_editor_input_owner == OVERLAY_EDITOR_INPUT_MOUSE && mouse_down) ||
      (overlay_editor_input_owner == OVERLAY_EDITOR_INPUT_POINTER && pointer_down && !overlay_editor_pointer_blocked);
   if (released)
   {
      if (overlay_editor_save_armed && !layout_changed && overlay_editor_cursor_on_save())
         overlay_editor_save_overlay();
      overlay_editor_save_armed = false;
   }
#ifdef RARCH_INTERNAL
   if (overlay_editor_pending)
   {
      overlay_editor_dragged_button = NULL;
      overlay_editor_video_cb(overlay_editor_frame_buf, overlay_editor_frame_width, overlay_editor_frame_height,
            overlay_editor_frame_width * sizeof(*overlay_editor_frame_buf));
      return;
   }
#endif
   if (started && owner_down)
   {
      overlay_editor_save_armed = overlay_editor_cursor_on_save();
      if (!overlay_editor_save_armed)
         overlay_editor_dragged_button = overlay_editor_button_at(&overlay_editor_file.layouts[overlay_editor_current_layout],
               (overlay_editor_cursor_x + 0.5) / overlay_editor_frame_width, (overlay_editor_cursor_y + 0.5) / overlay_editor_frame_height);
   }
   else if (!layout_changed && owner_down && overlay_editor_dragged_button &&
         (overlay_editor_cursor_x != old_x || overlay_editor_cursor_y != old_y))
   {
      struct overlay_editor_layout *layout = &overlay_editor_file.layouts[overlay_editor_current_layout];
      overlay_editor_dragged_button->x += (overlay_editor_cursor_x - old_x) / ((double)overlay_editor_frame_width * layout->width);
      overlay_editor_dragged_button->y += (overlay_editor_cursor_y - old_y) / ((double)overlay_editor_frame_height * layout->height);
      overlay_editor_dragged_button->modified = true;
      overlay_editor_render(layout, overlay_editor_frame_buf, overlay_editor_frame_width, overlay_editor_frame_height);
   }
   overlay_editor_previous_mouse = mouse_down;
   overlay_editor_previous_pointer = pointer_down;
   if (overlay_editor_geometry_pending)
   {
      struct retro_game_geometry geometry;
      geometry.base_width = overlay_editor_frame_width;
      geometry.base_height = overlay_editor_frame_height;
      geometry.max_width = OVERLAY_EDITOR_MAX_DIMENSION;
      geometry.max_height = OVERLAY_EDITOR_MAX_DIMENSION;
      geometry.aspect_ratio = (float)overlay_editor_file.layouts[overlay_editor_current_layout].aspect;
      if (!overlay_editor_environ_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &geometry))
         overlay_editor_log_cb(RETRO_LOG_WARN, "Frontend does not support geometry changes.\n");
      overlay_editor_geometry_pending = false;
   }
   if (overlay_editor_message_pending)
   {
      struct retro_message message;
      message.msg = overlay_editor_file.layouts[overlay_editor_current_layout].name;
      message.frames = 180;
      overlay_editor_environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
      overlay_editor_message_pending = false;
   }
   memcpy(overlay_editor_display_buf, overlay_editor_frame_buf, (size_t)overlay_editor_frame_width * overlay_editor_frame_height * sizeof(*overlay_editor_frame_buf));
   {
      unsigned left, top, right, bottom, x, y;
      overlay_editor_save_bounds(&left, &top, &right, &bottom);
      for (y = top; y < bottom; y++)
         for (x = left; x < right; x++)
            overlay_editor_display_buf[(size_t)y * overlay_editor_frame_width + x] =
               (x == left || x + 1 == right || y == top || y + 1 == bottom)
               ? 0x00ffffff : 0x00204060;
      overlay_editor_text_draw_centered_at(overlay_editor_display_buf, overlay_editor_frame_width, overlay_editor_frame_height,
            top + (bottom - top) / 2, "SAVE");
   }
   {
      int x, y;
      for (y = -6; y <= 6; y++)
         for (x = -6; x <= 6; x++)
         {
            int px = overlay_editor_cursor_x + x, py = overlay_editor_cursor_y + y;
            if (px < 0 || py < 0 || px >= (int)overlay_editor_frame_width || py >= (int)overlay_editor_frame_height)
               continue;
            if ((abs(x) <= 1 && abs(y) <= 6) ||
                  (abs(y) <= 1 && abs(x) <= 6))
               overlay_editor_display_buf[(size_t)py * overlay_editor_frame_width + px] =
                  (x == 0 || y == 0) ? 0x00ffffff : 0;
         }
   }
   if (overlay_editor_dragged_button && overlay_editor_dragged_button->binding)
      overlay_editor_text_draw_centered(overlay_editor_display_buf, overlay_editor_frame_width, overlay_editor_frame_height, overlay_editor_dragged_button->binding);
   overlay_editor_video_cb(overlay_editor_display_buf, overlay_editor_frame_width, overlay_editor_frame_height, overlay_editor_frame_width * sizeof(*overlay_editor_frame_buf));
}

bool OVERLAY_EDITOR_CORE_PREFIX(retro_load_game)(const struct retro_game_info *info)
{
   static const struct retro_input_descriptor desc[] = {
      { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "Previous layout" },
      { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "Next layout" },
      { 0 }
   };
   enum retro_pixel_format fmt = RETRO_PIXEL_FORMAT_XRGB8888;
   if (!overlay_editor_frame_buf || !overlay_editor_display_buf || !info || !info->path || !*info->path)
   {
      overlay_editor_log_cb(RETRO_LOG_ERROR, "A CFG file path and video buffer are required.\n");
      return false;
   }
   if (!overlay_editor_environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt))
   {
      overlay_editor_log_cb(RETRO_LOG_ERROR, "XRGB8888 is not supported.\n");
      return false;
   }
   overlay_editor_file_free(&overlay_editor_file);
#ifdef RARCH_INTERNAL
   overlay_editor_io_abandon();
   if (overlay_editor_pending)
   {
      overlay_editor_log_cb(RETRO_LOG_ERROR, "The previous overlay operation is still finishing.\n");
      return false;
   }
   overlay_editor_ready = false;
   overlay_editor_frame_width = OVERLAY_EDITOR_MAX_DIMENSION;
   overlay_editor_frame_height = 540;
   memset(overlay_editor_frame_buf, 0, (size_t)overlay_editor_frame_width * overlay_editor_frame_height * sizeof(*overlay_editor_frame_buf));
   if (!overlay_editor_queue_io(info->path, false))
   {
      overlay_editor_log_cb(RETRO_LOG_ERROR, "Cannot load overlay: threaded task queue unavailable.\n");
      return false;
   }
#else
   if (!overlay_editor_load(&overlay_editor_file, info->path, overlay_editor_save_status, sizeof(overlay_editor_save_status)))
   {
      overlay_editor_log_cb(RETRO_LOG_ERROR, "Failed to load overlay: %s\n", overlay_editor_save_status);
      return false;
   }
#endif
   overlay_editor_environ_cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, (void*)desc);
   overlay_editor_current_layout = 0;
   overlay_editor_previous_left = overlay_editor_previous_right = false;
   overlay_editor_previous_mouse = overlay_editor_previous_pointer = overlay_editor_pointer_blocked = false;
   overlay_editor_input_owner = OVERLAY_EDITOR_INPUT_NONE;
#ifndef RARCH_INTERNAL
   overlay_editor_frame_width = overlay_editor_frame_height = 0;
   overlay_editor_update_layout(true);
#endif
   return true;
}

void OVERLAY_EDITOR_CORE_PREFIX(retro_unload_game)(void)
{
#ifdef RARCH_INTERNAL
   overlay_editor_io_abandon();
   overlay_editor_ready = false;
#endif
   overlay_editor_file_free(&overlay_editor_file);
   overlay_editor_dragged_button = NULL;
   overlay_editor_save_armed = false;
   overlay_editor_current_layout = overlay_editor_frame_width = overlay_editor_frame_height = 0;
   overlay_editor_geometry_pending = overlay_editor_message_pending = false;
   overlay_editor_previous_mouse = overlay_editor_previous_pointer = overlay_editor_pointer_blocked = false;
   overlay_editor_input_owner = OVERLAY_EDITOR_INPUT_NONE;
}

unsigned OVERLAY_EDITOR_CORE_PREFIX(retro_get_region)(void) { return RETRO_REGION_NTSC; }
bool OVERLAY_EDITOR_CORE_PREFIX(retro_load_game_special)(unsigned type, const struct retro_game_info *info, size_t num)
{ (void)type; (void)info; (void)num; return false; }
size_t OVERLAY_EDITOR_CORE_PREFIX(retro_serialize_size)(void) { return 0; }
bool OVERLAY_EDITOR_CORE_PREFIX(retro_serialize)(void *data, size_t size) { (void)data; (void)size; return false; }
bool OVERLAY_EDITOR_CORE_PREFIX(retro_unserialize)(const void *data, size_t size) { (void)data; (void)size; return false; }
void *OVERLAY_EDITOR_CORE_PREFIX(retro_get_memory_data)(unsigned id) { (void)id; return NULL; }
size_t OVERLAY_EDITOR_CORE_PREFIX(retro_get_memory_size)(unsigned id) { (void)id; return 0; }
void OVERLAY_EDITOR_CORE_PREFIX(retro_cheat_reset)(void) {}
void OVERLAY_EDITOR_CORE_PREFIX(retro_cheat_set)(unsigned index, bool enabled, const char *code)
{ (void)index; (void)enabled; (void)code; }
