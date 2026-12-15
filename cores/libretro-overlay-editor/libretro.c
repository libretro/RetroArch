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

#define MAX_DIMENSION 960
#define FRAME_PIXELS (MAX_DIMENSION * MAX_DIMENSION)

static retro_environment_t environ_cb;
static retro_video_refresh_t video_cb;
static retro_input_poll_t input_poll_cb;
static retro_input_state_t input_state_cb;
static retro_log_printf_t log_cb;
static struct overlay_file overlay;
static uint32_t *frame_buf, *display_buf;
static unsigned current_layout, frame_width, frame_height;
static bool previous_left, previous_right;
static bool geometry_pending, message_pending;
enum input_owner { INPUT_NONE, INPUT_MOUSE, INPUT_POINTER };
static enum input_owner input_owner;
static bool previous_mouse, previous_pointer, pointer_blocked;
static int cursor_x, cursor_y;
static struct overlay_button *dragged_button;
static bool save_armed;
static char save_status[4096];

#ifdef RARCH_INTERNAL
/* The task owns file until it retires; the core holds a reference until
 * the result is consumed or an abandoned operation has finished. */
struct overlay_editor_io
{
   struct overlay_file file;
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

static void update_layout(bool notify);

static void overlay_editor_io_handler(retro_task_t *task)
{
   struct overlay_editor_io *io = (struct overlay_editor_io*)task->state;
   if (!task_is_on_main_thread() && task_queue_is_threaded()
         && !(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED))
      io->success = io->save
         ? overlay_save(&io->file, io->error, sizeof(io->error))
         : overlay_load(&io->file, io->path, io->error, sizeof(io->error));
   else
      snprintf(io->error, sizeof(io->error),
            "Overlay editor requires a threaded task queue.");
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void overlay_editor_io_release(struct overlay_editor_io *io)
{
   if (io && retro_atomic_fetch_sub_int(&io->refs, 1) == 1)
   {
      overlay_free(&io->file);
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
      overlay = io->file;
      memset(&io->file, 0, sizeof(io->file));
      overlay_editor_ready = true;
   }
   if (!io->success)
   {
      snprintf(save_status, sizeof(save_status), "%s",
            *io->error ? io->error : "Overlay editor operation failed.");
      log_cb(RETRO_LOG_ERROR, "%s\n", save_status);
   }
   else if (io->save)
   {
      snprintf(save_status, sizeof(save_status), "Overlay saved; backup created.");
      log_cb(RETRO_LOG_INFO, "%s\n", save_status);
   }
   else
   {
      frame_width = frame_height = 0;
      update_layout(true);
      overlay_editor_io_release(io);
      return;
   }
   message.msg = save_status;
   message.frames = 240;
   environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
   overlay_editor_io_release(io);
}

static void overlay_editor_io_cleanup(retro_task_t *task)
{
   struct overlay_editor_io *io = (struct overlay_editor_io*)task->state;
   if (!retro_atomic_cas_int(&io->state, OVERLAY_EDITOR_IO_ACTIVE,
            OVERLAY_EDITOR_IO_DONE))
   {
      overlay_free(&io->file);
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
      io->file = overlay;
      memset(&overlay, 0, sizeof(overlay));
   }
   task->state = io;
   task->handler = overlay_editor_io_handler;
   task->cleanup = overlay_editor_io_cleanup;
   task_set_flags(task, RETRO_TASK_FLG_DETACHABLE | RETRO_TASK_FLG_MUTE, true);
   if (!task_queue_push(task))
   {
      if (save)
         overlay = io->file;
      free(io->path);
      free(io);
      free(task);
      return false;
   }
   overlay_editor_pending = io;
   return true;
}
#endif

static void save_bounds(unsigned *left, unsigned *top, unsigned *right, unsigned *bottom)
{
   unsigned w = frame_width < 120 ? frame_width : 120;
   unsigned h = frame_height < 44 ? frame_height : 44;
   *left = (frame_width - w) / 2;
   *right = *left + w;
   *top = frame_height / 2 + frame_height / 10;
   if (*top > frame_height - h)
      *top = frame_height - h;
   *bottom = *top + h;
}

static bool cursor_on_save(void)
{
   unsigned left, top, right, bottom;
   save_bounds(&left, &top, &right, &bottom);
   return cursor_x >= (int)left && cursor_x < (int)right &&
      cursor_y >= (int)top && cursor_y < (int)bottom;
}

static void save_overlay(void)
{
#ifdef RARCH_INTERNAL
   if (!overlay_editor_queue_io(NULL, true))
   {
      struct retro_message message;
      snprintf(save_status, sizeof(save_status),
            "Cannot save: threaded task queue unavailable.");
      log_cb(RETRO_LOG_ERROR, "%s\n", save_status);
      message.msg = save_status;
      message.frames = 240;
      environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
   }
#else
   struct retro_message message;
   if (overlay_save(&overlay, save_status, sizeof(save_status)))
   {
      snprintf(save_status, sizeof(save_status), "Overlay saved; backup created.");
      log_cb(RETRO_LOG_INFO, "%s\n", save_status);
   }
   else
      log_cb(RETRO_LOG_ERROR, "Overlay save failed: %s\n", save_status);
   message.msg = save_status;
   message.frames = 240;
   environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
#endif
}

static int pointer_to_pixel(int value, unsigned size)
{
   if (value < -32767)
      value = -32767;
   return (int)(((int64_t)(value + 32767) * (size - 1) + 32767) / 65534);
}

static void fallback_log(enum retro_log_level level, const char *fmt, ...)
{
   va_list args;
   (void)level;
   va_start(args, fmt);
   vfprintf(stderr, fmt, args);
   va_end(args);
}

static void update_layout(bool notify)
{
   const struct overlay_layout *layout = &overlay.layouts[current_layout];
   unsigned old_width = frame_width, old_height = frame_height;
   if (layout->aspect >= 1)
   {
      frame_width = MAX_DIMENSION;
      frame_height = (unsigned)(MAX_DIMENSION / layout->aspect + 0.5);
      if (!frame_height)
         frame_height = 1;
   }
   else
   {
      frame_height = MAX_DIMENSION;
      frame_width = (unsigned)(MAX_DIMENSION * layout->aspect + 0.5);
      if (!frame_width)
         frame_width = 1;
   }
   if (old_width && old_height)
   {
      cursor_x = (int)((double)cursor_x * frame_width / old_width);
      cursor_y = (int)((double)cursor_y * frame_height / old_height);
   }
   else
   {
      cursor_x = (int)(frame_width / 2);
      cursor_y = (int)(frame_height / 2);
   }
   if (cursor_x >= (int)frame_width)
      cursor_x = (int)frame_width - 1;
   if (cursor_y >= (int)frame_height)
      cursor_y = (int)frame_height - 1;
   dragged_button = NULL;
   save_armed = false;
   overlay_render(layout, frame_buf, frame_width, frame_height);
   geometry_pending = true;
   message_pending = notify;
   log_cb(RETRO_LOG_INFO, "Overlay %u/%u: %s\n",
         current_layout + 1, overlay.count, layout->name);
}

void OVERLAY_EDITOR_CORE_PREFIX(retro_init)(void)
{
   frame_buf = (uint32_t*)malloc(FRAME_PIXELS * sizeof(*frame_buf));
   display_buf = (uint32_t*)malloc(FRAME_PIXELS * sizeof(*display_buf));
   if (!frame_buf || !display_buf)
      log_cb(RETRO_LOG_ERROR, "Failed to allocate video buffer.\n");
}

void OVERLAY_EDITOR_CORE_PREFIX(retro_deinit)(void)
{
#ifdef RARCH_INTERNAL
   overlay_editor_io_abandon();
   overlay_editor_ready = false;
#endif
   overlay_free(&overlay);
   free(frame_buf);
   free(display_buf);
   frame_buf = NULL;
   display_buf = NULL;
   dragged_button = NULL;
   save_armed = false;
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
   info->geometry.base_width = frame_width ? frame_width : MAX_DIMENSION;
   info->geometry.base_height = frame_height ? frame_height : 540;
   info->geometry.max_width = MAX_DIMENSION;
   info->geometry.max_height = MAX_DIMENSION;
   info->geometry.aspect_ratio = overlay.count
      ? (float)overlay.layouts[current_layout].aspect : 16.0f / 9.0f;
   info->timing.fps = 60.0;
   info->timing.sample_rate = 44100.0;
}

void OVERLAY_EDITOR_CORE_PREFIX(retro_set_environment)(retro_environment_t cb)
{
   struct retro_log_callback logging;
   environ_cb = cb;
   log_cb = fallback_log;
   if (cb(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &logging) && logging.log)
      log_cb = logging.log;
}

void OVERLAY_EDITOR_CORE_PREFIX(retro_set_video_refresh)(retro_video_refresh_t cb) { video_cb = cb; }
void OVERLAY_EDITOR_CORE_PREFIX(retro_set_audio_sample)(retro_audio_sample_t cb) { (void)cb; }
void OVERLAY_EDITOR_CORE_PREFIX(retro_set_audio_sample_batch)(retro_audio_sample_batch_t cb) { (void)cb; }
void OVERLAY_EDITOR_CORE_PREFIX(retro_set_input_poll)(retro_input_poll_t cb) { input_poll_cb = cb; }
void OVERLAY_EDITOR_CORE_PREFIX(retro_set_input_state)(retro_input_state_t cb) { input_state_cb = cb; }

void OVERLAY_EDITOR_CORE_PREFIX(retro_reset)(void)
{
   if (overlay.count)
   {
      current_layout = 0;
      update_layout(true);
   }
   previous_left = previous_right = false;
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
      video_cb(frame_buf, frame_width, frame_height,
            frame_width * sizeof(*frame_buf));
      return;
   }
#endif
   input_poll_cb();
   left = input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT) != 0;
   right = input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT) != 0;
   dx = input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_X);
   dy = input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_Y);
   mouse_down = input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_LEFT) != 0;
   pointer_down = input_state_cb(0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_PRESSED) != 0;
   second_pointer = input_state_cb(0, RETRO_DEVICE_POINTER, 1, RETRO_DEVICE_ID_POINTER_PRESSED) != 0;
   if (overlay.count && left && !previous_left)
   {
      current_layout = (current_layout + overlay.count - 1) % overlay.count;
      update_layout(true);
      layout_changed = true;
   }
   else if (overlay.count && right && !previous_right)
   {
      current_layout = (current_layout + 1) % overlay.count;
      update_layout(true);
      layout_changed = true;
   }
   previous_left = left;
   previous_right = right;
   old_x = cursor_x;
   old_y = cursor_y;
   if (second_pointer)
   {
      pointer_blocked = true;
      if (input_owner == INPUT_POINTER)
      {
         dragged_button = NULL;
         save_armed = false;
      }
   }
   else if (!pointer_down)
      pointer_blocked = false;

   if (input_owner == INPUT_MOUSE && !mouse_down)
   {
      released = true;
      input_owner = INPUT_NONE;
      dragged_button = NULL;
   }
   else if (input_owner == INPUT_POINTER && !pointer_down)
   {
      released = true;
      input_owner = INPUT_NONE;
      dragged_button = NULL;
   }
   if (input_owner == INPUT_NONE && !layout_changed)
   {
      if (mouse_down && !previous_mouse)
      {
         input_owner = INPUT_MOUSE;
         started = true;
      }
      else if (pointer_down && !previous_pointer && !pointer_blocked)
      {
         input_owner = INPUT_POINTER;
         started = true;
      }
   }
   if (input_owner == INPUT_POINTER && pointer_down && !pointer_blocked)
   {
      cursor_x = pointer_to_pixel(input_state_cb(0, RETRO_DEVICE_POINTER, 0,
               RETRO_DEVICE_ID_POINTER_X), frame_width);
      cursor_y = pointer_to_pixel(input_state_cb(0, RETRO_DEVICE_POINTER, 0,
               RETRO_DEVICE_ID_POINTER_Y), frame_height);
   }
   else if (input_owner != INPUT_POINTER)
   {
      cursor_x += dx;
      cursor_y += dy;
   }
   if (cursor_x < 0) cursor_x = 0;
   if (cursor_y < 0) cursor_y = 0;
   if (cursor_x >= (int)frame_width) cursor_x = (int)frame_width - 1;
   if (cursor_y >= (int)frame_height) cursor_y = (int)frame_height - 1;
   owner_down = (input_owner == INPUT_MOUSE && mouse_down) ||
      (input_owner == INPUT_POINTER && pointer_down && !pointer_blocked);
   if (released)
   {
      if (save_armed && !layout_changed && cursor_on_save())
         save_overlay();
      save_armed = false;
   }
#ifdef RARCH_INTERNAL
   if (overlay_editor_pending)
   {
      dragged_button = NULL;
      video_cb(frame_buf, frame_width, frame_height,
            frame_width * sizeof(*frame_buf));
      return;
   }
#endif
   if (started && owner_down)
   {
      save_armed = cursor_on_save();
      if (!save_armed)
         dragged_button = overlay_button_at(&overlay.layouts[current_layout],
               (cursor_x + 0.5) / frame_width, (cursor_y + 0.5) / frame_height);
   }
   else if (!layout_changed && owner_down && dragged_button &&
         (cursor_x != old_x || cursor_y != old_y))
   {
      struct overlay_layout *layout = &overlay.layouts[current_layout];
      dragged_button->x += (cursor_x - old_x) / ((double)frame_width * layout->width);
      dragged_button->y += (cursor_y - old_y) / ((double)frame_height * layout->height);
      dragged_button->modified = true;
      overlay_render(layout, frame_buf, frame_width, frame_height);
   }
   previous_mouse = mouse_down;
   previous_pointer = pointer_down;
   if (geometry_pending)
   {
      struct retro_game_geometry geometry;
      geometry.base_width = frame_width;
      geometry.base_height = frame_height;
      geometry.max_width = MAX_DIMENSION;
      geometry.max_height = MAX_DIMENSION;
      geometry.aspect_ratio = (float)overlay.layouts[current_layout].aspect;
      if (!environ_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &geometry))
         log_cb(RETRO_LOG_WARN, "Frontend does not support geometry changes.\n");
      geometry_pending = false;
   }
   if (message_pending)
   {
      struct retro_message message;
      message.msg = overlay.layouts[current_layout].name;
      message.frames = 180;
      environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
      message_pending = false;
   }
   memcpy(display_buf, frame_buf, (size_t)frame_width * frame_height * sizeof(*frame_buf));
   {
      unsigned left, top, right, bottom, x, y;
      save_bounds(&left, &top, &right, &bottom);
      for (y = top; y < bottom; y++)
         for (x = left; x < right; x++)
            display_buf[(size_t)y * frame_width + x] =
               (x == left || x + 1 == right || y == top || y + 1 == bottom)
               ? 0x00ffffff : 0x00204060;
      text_draw_centered_at(display_buf, frame_width, frame_height,
            top + (bottom - top) / 2, "SAVE");
   }
   {
      int x, y;
      for (y = -6; y <= 6; y++)
         for (x = -6; x <= 6; x++)
         {
            int px = cursor_x + x, py = cursor_y + y;
            if (px < 0 || py < 0 || px >= (int)frame_width || py >= (int)frame_height)
               continue;
            if ((abs(x) <= 1 && abs(y) <= 6) ||
                  (abs(y) <= 1 && abs(x) <= 6))
               display_buf[(size_t)py * frame_width + px] =
                  (x == 0 || y == 0) ? 0x00ffffff : 0;
         }
   }
   if (dragged_button && dragged_button->binding)
      text_draw_centered(display_buf, frame_width, frame_height, dragged_button->binding);
   video_cb(display_buf, frame_width, frame_height, frame_width * sizeof(*frame_buf));
}

bool OVERLAY_EDITOR_CORE_PREFIX(retro_load_game)(const struct retro_game_info *info)
{
   static const struct retro_input_descriptor desc[] = {
      { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "Previous layout" },
      { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "Next layout" },
      { 0 }
   };
   enum retro_pixel_format fmt = RETRO_PIXEL_FORMAT_XRGB8888;
   if (!frame_buf || !display_buf || !info || !info->path || !*info->path)
   {
      log_cb(RETRO_LOG_ERROR, "A CFG file path and video buffer are required.\n");
      return false;
   }
   if (!environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt))
   {
      log_cb(RETRO_LOG_ERROR, "XRGB8888 is not supported.\n");
      return false;
   }
   overlay_free(&overlay);
#ifdef RARCH_INTERNAL
   overlay_editor_io_abandon();
   if (overlay_editor_pending)
   {
      log_cb(RETRO_LOG_ERROR, "The previous overlay operation is still finishing.\n");
      return false;
   }
   overlay_editor_ready = false;
   frame_width = MAX_DIMENSION;
   frame_height = 540;
   memset(frame_buf, 0, (size_t)frame_width * frame_height * sizeof(*frame_buf));
   if (!overlay_editor_queue_io(info->path, false))
   {
      log_cb(RETRO_LOG_ERROR, "Cannot load overlay: threaded task queue unavailable.\n");
      return false;
   }
#else
   if (!overlay_load(&overlay, info->path, save_status, sizeof(save_status)))
   {
      log_cb(RETRO_LOG_ERROR, "Failed to load overlay: %s\n", save_status);
      return false;
   }
#endif
   environ_cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, (void*)desc);
   current_layout = 0;
   previous_left = previous_right = false;
   previous_mouse = previous_pointer = pointer_blocked = false;
   input_owner = INPUT_NONE;
#ifndef RARCH_INTERNAL
   frame_width = frame_height = 0;
   update_layout(true);
#endif
   return true;
}

void OVERLAY_EDITOR_CORE_PREFIX(retro_unload_game)(void)
{
#ifdef RARCH_INTERNAL
   overlay_editor_io_abandon();
   overlay_editor_ready = false;
#endif
   overlay_free(&overlay);
   dragged_button = NULL;
   save_armed = false;
   current_layout = frame_width = frame_height = 0;
   geometry_pending = message_pending = false;
   previous_mouse = previous_pointer = pointer_blocked = false;
   input_owner = INPUT_NONE;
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
