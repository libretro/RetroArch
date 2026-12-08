/* Shared save.c harness entry points. The includer can interpose hooks
 * while compiling the implementation, then supply its own core and VFS. */
#ifndef SAVE_IO_STUBS_H
#define SAVE_IO_STUBS_H

#include <stdarg.h>

#include "../../../save.c"

#ifdef filestream_atomic_in_place
#undef filestream_atomic_in_place
bool filestream_atomic_in_place(const char *path);
#endif
#ifdef filestream_write_file_atomic_synced
#undef filestream_write_file_atomic_synced
bool filestream_write_file_atomic_synced(const char *path, const void *data,
      int64_t size);
#endif

static runloop_state_t runloop_st;
static video_driver_state_t video_st;

static void save_io_log(char level, const char *fmt, va_list args);

void RARCH_LOG(const char *fmt, ...)
{
   va_list args;
   va_start(args, fmt);
   save_io_log('I', fmt, args);
   va_end(args);
}

void RARCH_WARN(const char *fmt, ...)
{
   va_list args;
   va_start(args, fmt);
   save_io_log('W', fmt, args);
   va_end(args);
}

void RARCH_ERR(const char *fmt, ...)
{
   va_list args;
   va_start(args, fmt);
   save_io_log('E', fmt, args);
   va_end(args);
}

runloop_state_t *runloop_state_get_ptr(void)
{
   return &runloop_st;
}

video_driver_state_t *video_state_get_ptr(void)
{
   return &video_st;
}

static void ran(double fps)
{
   runloop_st.core_frames++;
   video_st.av_info.timing.fps = fps;
   event_save_items_ran();
}

/* As task_save.c's */
bool content_finish_tmp(const char *path, bool ok, bool sync)
{
   int  ret;
   char tmp_path[PATH_MAX_LENGTH];
   if (!filestream_atomic_temp_name(tmp_path, sizeof(tmp_path), path))
      return (sync
            ? filestream_finish_atomic_synced(path, ok)
            : filestream_finish_atomic(path, ok)) == 0;
   ret = sync
      ? filestream_finish_atomic_synced(path, ok)
      : filestream_finish_atomic_temp(path, tmp_path, ok);
   if (ret == 1 && path_is_valid(path))
      filestream_delete(tmp_path);
   return ret == 0;
}

#endif
