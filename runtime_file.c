/* Copyright  (C) 2010-2019 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (runtime_file.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>

#include <file/file_path.h>
#include <retro_miscellaneous.h>
#include <streams/file_stream.h>
#include <formats/rjson.h>
#include <string/stdstring.h>
#include <encodings/utf.h>
#include <time/rtime.h>

#include "file_path_special.h"
#include "paths.h"
#include "runloop.h"
#include "core_info.h"
#include "verbosity.h"
#include "msg_hash.h"

#if defined(HAVE_MENU)
#include "menu/menu_driver.h"
#endif

#include "runtime_file.h"
#include <compat/strl.h>

/* JSON Stuff... */

/* Each value is copied out of the parser's buffer into its slot here,
 * so a read allocates nothing beyond the file itself; a value too long
 * for its slot can only be malformed and reads back as invalid. */
#define RTL_JSON_VALUE_SIZE 32

/* Before the path of the log, in a file put aside for it */
#define RTL_JSON_LOG ",\n  \"log\": \""

typedef struct
{
   char *current_entry_val;
   char runtime_string[RTL_JSON_VALUE_SIZE];
   char last_played_string[RTL_JSON_VALUE_SIZE];
   char play_count[RTL_JSON_VALUE_SIZE];
   char state_slot[RTL_JSON_VALUE_SIZE];
} RtlJSONContext;

static bool RtlJSONObjectMemberHandler(void *ctx, const char *s, size_t len)
{
   RtlJSONContext *p_ctx = (RtlJSONContext*)ctx;
   /* Something went wrong */
   if (p_ctx->current_entry_val)
      return false;
   switch (len)
   {
      case 7:
         if (memcmp(s, "runtime", 7) == 0)
            p_ctx->current_entry_val = p_ctx->runtime_string;
         break;
      case 10:
         if (memcmp(s, "play_count", 10) == 0)
            p_ctx->current_entry_val = p_ctx->play_count;
         else if (memcmp(s, "state_slot", 10) == 0)
            p_ctx->current_entry_val = p_ctx->state_slot;
         break;
      case 11:
         if (memcmp(s, "last_played", 11) == 0)
            p_ctx->current_entry_val = p_ctx->last_played_string;
         break;
      /* Ignore unknown members */
   }
   return true;
}

static bool RtlJSONStringHandler(void *ctx, const char *s, size_t len)
{
   RtlJSONContext *p_ctx = (RtlJSONContext*)ctx;

   if (p_ctx->current_entry_val && len && s)
   {
      if (len < RTL_JSON_VALUE_SIZE)
      {
         memcpy(p_ctx->current_entry_val, s, len);
         p_ctx->current_entry_val[len] = '\0';
      }
      else
      {
         p_ctx->current_entry_val[0] = 'x';
         p_ctx->current_entry_val[1] = '\0';
      }
   }

   /* Ignore unknown members */
   p_ctx->current_entry_val = NULL;

   return true;
}

/* Initialisation */

static bool runtime_log_parse_unsigned(const char *str, unsigned *out)
{
   const char *number = str;
   char *end = NULL;
   unsigned long value;
   while (isspace((unsigned char)*number))
      number++;
   errno = 0;
   value = strtoul(str, &end, 10);
   if (end == str || *end || errno == ERANGE || value > UINT_MAX
         || (*number == '-' && value != 0))
      return false;
   *out = (unsigned)value;
   return true;
}

/* Numbers with one of @separators after each but the last, which ends the
 * string or stands before @last. @out is left alone unless all are there. */
static bool runtime_log_parse_numbers(const char *str,
      const char *separators, char last, unsigned *out)
{
   unsigned numbers[6];
   size_t i;
   size_t count = strlen(separators) + 1;

   for (i = 0; i < count; i++)
   {
      char *end  = NULL;
      numbers[i] = (unsigned)strtoul(str, &end, 10);
      if (     end == str
            || (  (i + 1 < count) ? *end != separators[i]
                  : (*end && *end != last)))
         return false;
      str        = end + 1;
   }
   memcpy(out, numbers, count * sizeof(*out));
   return true;
}

/* Parses log file referenced by runtime_log->path.
 * Does nothing if log file does not exist. What can be read of a damaged
 * one is kept: the next save writes over it. */
static void runtime_log_read_file(runtime_log_t *runtime_log)
{
   rjson_t* parser;
   unsigned runtime[3]         = {0};
   unsigned last_played[6]     = {0};
   unsigned play_count         = 0;
   unsigned state_slot         = UINT_MAX;

   RtlJSONContext context      = {0};
   uint8_t *file_buf           = NULL;
   int64_t file_len            = 0;

   /* Read the whole log in one operation: these files are a few
    * hundred bytes and always parsed in full, so a single
    * open/size/read/close beats a pre-open stat plus the chunked
    * callback path (which itself sizes the stream with an extra
    * fstat).  A missing log - the first-run case - is silent, as
    * it always was; the stat runs only when there is a failure to
    * classify. */
   if (path_is_unanswered(runtime_log->path))
   {
      RARCH_ERR("[Runtime] Not read, its share does not answer: \"%s\".\n", runtime_log->path);
      runtime_log->unread = true;
      return;
   }
   if (!filestream_read_file(runtime_log->path,
         (void**)&file_buf, &file_len))
   {
      /* One on a share that does not answer may hold hours of play */
      if (path_presence_soon(runtime_log->path) != 0)
      {
         RARCH_ERR("[Runtime] Failed to open runtime log file: \"%s\".\n", runtime_log->path);
         runtime_log->unread = true;
      }
      return;
   }

   /* Initialise JSON parser */
   if (!(parser = rjson_open_lent(file_buf, (size_t)file_len)))
   {
      RARCH_ERR("[Runtime] Failed to create JSON parser.\n");
      runtime_log->unread = true;
      goto end;
   }

   /* Configure parser */
   rjson_set_options(parser, RJSON_OPTION_ALLOW_UTF8BOM);

   /* Read file */
   if (rjson_parse(parser, &context,
         RtlJSONObjectMemberHandler,
         RtlJSONStringHandler,
         NULL,                   /* unused number handler */
         NULL, NULL, NULL, NULL, /* unused object/array handlers */
         NULL, NULL)             /* unused boolean/null handlers */
         != RJSON_DONE)
   {
      if (rjson_get_source_context_len(parser))
      {
         RARCH_ERR("[Runtime] Error parsing chunk of runtime log file: %s\n---snip---\n%.*s\n---snip---\n",
               runtime_log->path,
               rjson_get_source_context_len(parser),
               rjson_get_source_context_buf(parser));
      }
      RARCH_ERR("[Runtime] Error parsing runtime log file: \"%s\".\n", runtime_log->path);
      RARCH_ERR("[Runtime] Error: Invalid JSON at line %d, column %d - %s.\n",
            (int)rjson_get_source_line(parser),
            (int)rjson_get_source_column(parser),
            (*rjson_get_error(parser) ? rjson_get_error(parser) : "format error"));
   }

   /* Free parser */
   rjson_free(parser);

   /* Process string values read from JSON file */

   if (     *context.runtime_string
         && !runtime_log_parse_numbers(context.runtime_string, "::", '\n',
               runtime))
      RARCH_ERR("[Runtime] Invalid \"runtime\" entry detected: \"%s\".\n", runtime_log->path);
   else
   {
      runtime_log->runtime.hours      = runtime[0];
      runtime_log->runtime.minutes    = runtime[1];
      runtime_log->runtime.seconds    = runtime[2];
   }

   if (     *context.last_played_string
         && !runtime_log_parse_numbers(context.last_played_string, "-- ::", ' ',
               last_played))
      RARCH_ERR("[Runtime] Invalid \"last played\" entry detected: \"%s\".\n", runtime_log->path);
   else
   {
      runtime_log->last_played.year   = last_played[0];
      runtime_log->last_played.month  = last_played[1];
      runtime_log->last_played.day    = last_played[2];
      runtime_log->last_played.hour   = last_played[3];
      runtime_log->last_played.minute = last_played[4];
      runtime_log->last_played.second = last_played[5];
   }

   if (     *context.play_count
         && !runtime_log_parse_unsigned(context.play_count, &play_count))
      RARCH_ERR("[Runtime] Invalid \"play count\" entry detected: \"%s\".\n", runtime_log->path);
   else
      runtime_log->play_count         = play_count;

   if (     *context.state_slot
         && !runtime_log_parse_unsigned(context.state_slot, &state_slot))
      RARCH_ERR("[Runtime] Invalid \"state slot\" entry detected: \"%s\".\n", runtime_log->path);
   else
      runtime_log->state_slot         = state_slot;

end:
   /* Release file contents */
   free(file_buf);
}

/* Convert from hours, minutes, seconds to microseconds */
static retro_time_t runtime_log_convert_hms2usec(unsigned hours,
      unsigned minutes, unsigned seconds)
{
   return (   (retro_time_t)hours   * 60 * 60 * 1000000)
           + ((retro_time_t)minutes * 60      * 1000000)
           + ((retro_time_t)seconds           * 1000000);
}

/* The local file for what the log at @path, on a share, could not be
 * given */
static bool runtime_log_aside_path(char *s, size_t len, const char *path)
{
   return fill_pathname_local_note(s, len, path_get(RARCH_PATH_CONFIG),
         "runtime_unsaved", path, FILE_PATH_RUNTIME_EXTENSION);
}

/* What was put aside for the log at @path, or NULL */
static runtime_log_t *runtime_log_aside_read(const char *path)
{
   runtime_log_t *aside = (runtime_log_t*)calloc(1, sizeof(*aside));
   if (!aside)
      return NULL;
   aside->state_slot    = UINT_MAX;
   if (runtime_log_aside_path(aside->path, sizeof(aside->path), path))
      runtime_log_read_file(aside);
   if (aside->play_count || runtime_log_has_runtime(aside))
      return aside;
   free(aside);
   return NULL;
}

/* Adds @aside to @runtime_log, and takes the later of the two for when
 * it was last played. */
static void runtime_log_add(runtime_log_t *runtime_log,
      const runtime_log_t *aside)
{
   const rtl_last_played_t *a = &aside->last_played;
   const rtl_last_played_t *b = &runtime_log->last_played;
   unsigned from[6], to[6];
   unsigned i;

   runtime_log_add_runtime_usec(runtime_log, runtime_log_convert_hms2usec(
            aside->runtime.hours, aside->runtime.minutes,
            aside->runtime.seconds));
   runtime_log->play_count   += aside->play_count;

   from[0] = a->year;  from[1] = a->month;  from[2] = a->day;
   from[3] = a->hour;  from[4] = a->minute; from[5] = a->second;
   to[0]   = b->year;  to[1]   = b->month;  to[2]   = b->day;
   to[3]   = b->hour;  to[4]   = b->minute; to[5]   = b->second;
   for (i = 0; i < 5 && from[i] == to[i]; i++);
   if (from[i] > to[i])
   {
      runtime_log->last_played   = *a;
      if (aside->state_slot != UINT_MAX)
         runtime_log->state_slot = aside->state_slot;
   }
}

/* A log on a share, just read, with what was put aside for it */
static void runtime_log_take_aside(runtime_log_t *runtime_log)
{
   runtime_log_t *aside = runtime_log_aside_read(runtime_log->path);
   if (!aside)
      return;
   /* The share did take it, and only its answer was lost */
   if (!memcmp(&aside->last_played, &runtime_log->last_played,
            sizeof(aside->last_played)))
      filestream_delete(aside->path);
   else
   {
      runtime_log_add(runtime_log, aside);
      runtime_log->aside = true;
   }
   free(aside);
}

static bool runtime_path_in_dir(const char *path,
      const char *dir, size_t len)
{
#ifdef _WIN32
   for (; len; len--, path++, dir++)
      if (     TOLOWER(*path) != TOLOWER(*dir)
            && !(PATH_CHAR_IS_SLASH(*path) && PATH_CHAR_IS_SLASH(*dir)))
         return false;
   return true;
#else
   return string_starts_with_size(path, dir, len);
#endif
}

/* Initialise runtime log, loading current parameters
 * if log file exists. Returned object must be free()'d.
 * Returns NULL if core_path is invalid, or content_path
 * is invalid and core does not support contentless
 * operation */
runtime_log_t *runtime_log_init(
      const char *content_path,
      const char *core_path,
      const char *dir_runtime_log,
      const char *dir_playlist,
      bool log_per_core)
{
   char core_id[NAME_MAX_LENGTH];
   size_t _len, room;
   const char *core_name      = NULL;
   const char *content_name   = NULL;
   char *content_dir          = NULL;
   size_t root_len            = 0;
   bool supports_no_game      = false;
   core_info_t *core_info     = NULL;
   runtime_log_t *runtime_log = NULL;
   settings_t *settings       = config_get_ptr();
   bool subfolder             = log_per_core
         ? settings->bools.content_runtime_log_subfolder
         : settings->bools.content_runtime_log_aggregate_subfolder;
   /* Content folders sort within the aggregate subfolder, which no
    * per-core log's core folder can share */
   bool sort_by_content       = !log_per_core && subfolder
         && content_path && *content_path
         && settings->bools.content_runtime_log_aggregate_sort_by_content;

   if (     (!dir_runtime_log || !*dir_runtime_log)
         && (!dir_playlist || !*dir_playlist))
   {
      RARCH_ERR("[Runtime] Runtime log directory is undefined - cannot save"
            " runtime log files.\n");
      return NULL;
   }

   if (     (!core_path || !*core_path)
         || string_is_equal(core_path, "builtin")
         || string_is_equal(core_path, "DETECT"))
      return NULL;

   /* Get core info:
    * - Need to know if core supports contentless operation
    * - Need core name in order to generate file path when
    *   per-core logging is enabled
    * Note: An annoyance - core name is required even when
    * we are performing aggregate logging, since content
    * name is sometimes dependent upon core
    * (e.g. see TyrQuake below)
    * The name is borrowed from the info list. */
   if (core_info_find(core_path, &core_info))
   {
      supports_no_game = (core_info->flags & CORE_INFO_FLAG_SUPPORTS_NO_GAME);
      core_name        = core_info->core_name;
   }

   /* A core without an info file, or whose info names no core,
    * goes by its file id. Every reader derives the same name from
    * the same core path. */
   if (!core_name || !*core_name)
   {
      if (!core_info_get_file_id(path_basename_nocompression(core_path),
               core_id, sizeof(core_id)))
         return NULL;
      core_name = core_id;
   }

   /* Get content name */
   if (!content_path || !*content_path)
   {
      /* If core supports contentless operation and
       * no content is provided, 'content' is simply
       * the name of the core itself */
      if (!supports_no_game)
         return NULL;
      content_name = core_name;
   }
   /* NOTE: TyrQuake requires a specific hack, since all
    * content has the same name: its directory names it */
   else if (   string_is_equal(core_name, "TyrQuake")
            || string_is_equal(core_name, "tyrquake_libretro"))
   {
      const char *last_slash = find_last_slash(content_path);
      if (     !last_slash
            || !(content_dir = strldup(content_path,
                  last_slash + 1 - content_path)))
         return NULL;
      content_name = path_basename(content_dir);
   }
   else
      content_name = path_basename(content_path);

   if (!(runtime_log = (runtime_log_t*)malloc(sizeof(*runtime_log))))
   {
      free(content_dir);
      return NULL;
   }

   /* Build the path in the log that keeps it.
    * If 'custom' runtime log path is undefined,
    * use default 'playlists/logs' directory...
    * Note: the log directory is not created here - reading an
    * existing log does not need it to exist, and this function
    * runs on read-only paths that never write one (playlist
    * sublabels init a log per entry).  runtime_log_save()
    * creates it when a log is actually written, so the read
    * paths no longer pay a stat (plus a possible mkdir) per
    * call. */
   if (!dir_runtime_log || !*dir_runtime_log)
      fill_pathname_join(runtime_log->path, dir_playlist, "logs",
            sizeof(runtime_log->path));
   else
      strlcpy(runtime_log->path, dir_runtime_log,
            sizeof(runtime_log->path));

   if (subfolder)
      fill_pathname_join(runtime_log->path, runtime_log->path,
            log_per_core ? "per-core" : "aggregate",
            sizeof(runtime_log->path));

   if (sort_by_content)
   {
      const char *delim  = path_get_archive_delim(content_path);
      char *content_file = strldup(content_path, (delim
            ? (size_t)(delim - content_path) : strlen(content_path)) + 1);
      const char *start  = settings->paths.directory_menu_content;
      char *slash        = NULL;
      char *name;

      root_len           = fill_pathname_slash(runtime_log->path,
            sizeof(runtime_log->path));
      name               = runtime_log->path + root_len;
      room               = sizeof(runtime_log->path) - root_len;

      _len               = strlen(start);
      if (_len && PATH_CHAR_IS_SLASH(start[_len - 1]))
         _len--;

      if (     settings->bools.content_runtime_log_aggregate_sort_by_content_subfolders
            && *start
            && runtime_path_in_dir(content_file, start, _len)
            && PATH_CHAR_IS_SLASH(content_file[_len]))
      {
         strlcpy(name, content_file + _len + 1, room);
         if ((slash = find_last_slash(name)))
            *slash = '\0';
      }

      if (!slash)
         fill_pathname_parent_dir_name(name, content_file, room);

#ifdef _WIN32
      if (path_is_share(runtime_log->path))
         string_replace_all_chars(name, '\\', '/');
#endif

      if (     (_len = strlen(name))
            && name[_len - 1] == ':'
            && string_starts_with_size(content_file, name, _len))
         *name = '\0';
      free(content_file);
   }

   if (log_per_core)
      fill_pathname_join(runtime_log->path, runtime_log->path, core_name,
            sizeof(runtime_log->path));

   _len = fill_pathname_slash(runtime_log->path, sizeof(runtime_log->path));
   room = sizeof(runtime_log->path) - _len;
   /* No file name longer than file systems take */
   if (room > NAME_MAX_LENGTH)
      room = NAME_MAX_LENGTH;
   fill_pathname(runtime_log->path + _len, content_name,
         FILE_PATH_RUNTIME_EXTENSION, room);
   free(content_dir);

   if (     sort_by_content
         && settings->bools.content_runtime_log_aggregate_sort_by_content_subfolders
         && settings->bools.content_runtime_log_aggregate_sort_by_content_parent_lookup
         && !path_is_unanswered(runtime_log->path)
         && !path_is_valid(runtime_log->path))
   {
      char *slash;
      bool found     = false;
      char *own_path = strdup(runtime_log->path);

      runtime_log->path[_len - 1] = '\0';
      while (     !found
               && (slash = find_last_slash(runtime_log->path))
               && (size_t)(slash - runtime_log->path) > root_len)
      {
         strlcpy(slash + 1, own_path + _len,
               sizeof(runtime_log->path) - (slash + 1 - runtime_log->path));
         if (!(found = !path_is_unanswered(runtime_log->path)
                  && path_is_valid(runtime_log->path)))
            *slash = '\0';
      }
      if (!found)
         strlcpy(runtime_log->path, own_path, sizeof(runtime_log->path));
      free(own_path);
   }

   /* > Populate default values */
   runtime_log->runtime.hours      = 0;
   runtime_log->runtime.minutes    = 0;
   runtime_log->runtime.seconds    = 0;

   runtime_log->last_played.year   = 0;
   runtime_log->last_played.month  = 0;
   runtime_log->last_played.day    = 0;
   runtime_log->last_played.hour   = 0;
   runtime_log->last_played.minute = 0;
   runtime_log->last_played.second = 0;

   runtime_log->play_count         = 0;

   runtime_log->state_slot         = UINT_MAX;

   runtime_log->unread             = false;
   runtime_log->aside              = false;

   /* Load existing log file, if it exists (a missing file is
    * handled - silently - inside) */
   runtime_log_read_file(runtime_log);
   runtime_log->file_runtime       = runtime_log->runtime;
   runtime_log->file_play_count    = runtime_log->play_count;
   if (!runtime_log->unread && path_is_share(runtime_log->path))
      runtime_log_take_aside(runtime_log);

   return runtime_log;
}

/* Setters */

/* Adds specified microseconds value to current runtime */
void runtime_log_add_runtime_usec(
      runtime_log_t *runtime_log, retro_time_t usec)
{
   retro_time_t usec_old;

   if (!runtime_log)
      return;

   usec_old = runtime_log_convert_hms2usec(
         runtime_log->runtime.hours,
         runtime_log->runtime.minutes,
         runtime_log->runtime.seconds);

   runtime_log_convert_usec2hms(usec_old + usec,
         &runtime_log->runtime.hours,
         &runtime_log->runtime.minutes,
         &runtime_log->runtime.seconds);
}

/* Sets last played entry to specified value */
void runtime_log_set_last_played(runtime_log_t *runtime_log,
      unsigned year, unsigned month, unsigned day,
      unsigned hour, unsigned minute, unsigned second)
{
   if (!runtime_log)
      return;

   /* This function should never be needed, so just
    * perform dumb value assignment (i.e. no validation
    * using mktime()) */
   runtime_log->last_played.year   = year;
   runtime_log->last_played.month  = month;
   runtime_log->last_played.day    = day;
   runtime_log->last_played.hour   = hour;
   runtime_log->last_played.minute = minute;
   runtime_log->last_played.second = second;
}

/* Sets last played entry to current date/time */
void runtime_log_set_last_played_now(runtime_log_t *runtime_log)
{
   time_t current_time;
   struct tm time_info;

   if (!runtime_log)
      return;

   /* Get current time */
   time(&current_time);
   rtime_localtime(&current_time, &time_info);

   /* Extract values */
   runtime_log->last_played.year   = (unsigned)time_info.tm_year + 1900;
   runtime_log->last_played.month  = (unsigned)time_info.tm_mon + 1;
   runtime_log->last_played.day    = (unsigned)time_info.tm_mday;
   runtime_log->last_played.hour   = (unsigned)time_info.tm_hour;
   runtime_log->last_played.minute = (unsigned)time_info.tm_min;
   runtime_log->last_played.second = (unsigned)time_info.tm_sec;
}

/* Resets log to default (zero) values */
void runtime_log_reset(runtime_log_t *runtime_log)
{
   if (!runtime_log)
      return;

   runtime_log->runtime.hours      = 0;
   runtime_log->runtime.minutes    = 0;
   runtime_log->runtime.seconds    = 0;

   runtime_log->last_played.year   = 0;
   runtime_log->last_played.month  = 0;
   runtime_log->last_played.day    = 0;
   runtime_log->last_played.hour   = 0;
   runtime_log->last_played.minute = 0;
   runtime_log->last_played.second = 0;

   runtime_log->play_count         = 0;

   runtime_log->state_slot         = UINT_MAX;
}

/* Getters */

/* Gets runtime in hours, minutes, seconds */
static void runtime_log_get_runtime_hms(runtime_log_t *runtime_log,
      unsigned *hours, unsigned *minutes, unsigned *seconds)
{
   if (!runtime_log)
      return;

   *hours   = runtime_log->runtime.hours;
   *minutes = runtime_log->runtime.minutes;
   *seconds = runtime_log->runtime.seconds;
}

/* Gets runtime as a pre-formatted string */
size_t runtime_log_get_runtime_str(runtime_log_t *runtime_log,
      char *s, size_t len)
{
   size_t _len = strlcpy(s,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PLAYLIST_SUBLABEL_RUNTIME),
         len);
   /* A label longer than @s: see runtime_log_get_last_played_str() */
   if (_len >= len)
      return len ? len - 1 : 0;
   if (runtime_log)
      _len += snprintf(s + _len, len - _len, " %02u:%02u:%02u",
            runtime_log->runtime.hours, runtime_log->runtime.minutes,
            runtime_log->runtime.seconds);
   else
      _len += strlcpy_lit(s + _len, " 00:00:00", len - _len);
   return _len;
}

/* Gets last played entry values */
void runtime_log_get_last_played(runtime_log_t *runtime_log,
      unsigned *year, unsigned *month, unsigned *day,
      unsigned *hour, unsigned *minute, unsigned *second)
{
   if (!runtime_log)
   {
      *year   = 0;
      *month  = 0;
      *day    = 0;
      *hour   = 0;
      *minute = 0;
      *second = 0;
      return;
   }

   *year   = runtime_log->last_played.year;
   *month  = runtime_log->last_played.month;
   *day    = runtime_log->last_played.day;
   *hour   = runtime_log->last_played.hour;
   *minute = runtime_log->last_played.minute;
   *second = runtime_log->last_played.second;
}

/* Gets last played entry values as a struct tm 'object'
 * (e.g. for printing with strftime()) */
static void runtime_log_get_last_played_time(runtime_log_t *runtime_log,
      struct tm *time_info)
{
   if (!runtime_log)
      return;

   /* Set tm values */
   time_info->tm_year  = (int)runtime_log->last_played.year  - 1900;
   time_info->tm_mon   = (int)runtime_log->last_played.month - 1;
   time_info->tm_mday  = (int)runtime_log->last_played.day;
   time_info->tm_hour  = (int)runtime_log->last_played.hour;
   time_info->tm_min   = (int)runtime_log->last_played.minute;
   time_info->tm_sec   = (int)runtime_log->last_played.second;
   time_info->tm_isdst = -1;

   /* Perform any required range adjustment + populate
    * missing entries */
   mktime(time_info);
}

static size_t runtime_last_played_human(runtime_log_t *runtime_log,
      char *s, size_t len)
{
   size_t _len;
   int _ret;
   struct tm time_info;
   time_t last_played;
   time_t current;
   time_t delta;
   unsigned i;

   unsigned units[7][2] =
   {
      {MENU_ENUM_LABEL_VALUE_TIME_UNIT_SECONDS_SINGLE, MENU_ENUM_LABEL_VALUE_TIME_UNIT_SECONDS_PLURAL},
      {MENU_ENUM_LABEL_VALUE_TIME_UNIT_MINUTES_SINGLE, MENU_ENUM_LABEL_VALUE_TIME_UNIT_MINUTES_PLURAL},
      {MENU_ENUM_LABEL_VALUE_TIME_UNIT_HOURS_SINGLE, MENU_ENUM_LABEL_VALUE_TIME_UNIT_HOURS_PLURAL},
      {MENU_ENUM_LABEL_VALUE_TIME_UNIT_DAYS_SINGLE, MENU_ENUM_LABEL_VALUE_TIME_UNIT_DAYS_PLURAL},
      {MENU_ENUM_LABEL_VALUE_TIME_UNIT_WEEKS_SINGLE, MENU_ENUM_LABEL_VALUE_TIME_UNIT_WEEKS_PLURAL},
      {MENU_ENUM_LABEL_VALUE_TIME_UNIT_MONTHS_SINGLE, MENU_ENUM_LABEL_VALUE_TIME_UNIT_MONTHS_PLURAL},
      {MENU_ENUM_LABEL_VALUE_TIME_UNIT_YEARS_SINGLE, MENU_ENUM_LABEL_VALUE_TIME_UNIT_YEARS_PLURAL},
   };

   float periods[6] = {60.0f, 60.0f, 24.0f, 7.0f, 4.35f, 12.0f};

   if (!runtime_log)
      return 0;

   /* Get time */
   runtime_log_get_last_played_time(runtime_log, &time_info);

   last_played = mktime(&time_info);
   current     = time(NULL);

   if ((delta = current - last_played) <= 0)
      return 0;

   for (i = 0; i < ARRAY_SIZE(periods) - 1 && delta >= periods[i]; i++)
      delta /= periods[i];

   /* Generate string. snprintf() reports the length it would have
    * written, so take the length that landed. */
   _ret  = snprintf(s, len, "%u ", (unsigned)delta);
   _len  = (_ret < 0 || (size_t)_ret >= len) ? (len ? len - 1 : 0)
                                            : (size_t)_ret;
   _len += strlcpy(s + _len,
         msg_hash_to_str((enum msg_hash_enums)units[i][(delta == 1) ? 0 : 1]),
         len - _len);

   if (_len + 2 >= len)
      return _len;

   s[  _len] = ' ';
   s[++_len] = '\0';
   _len += strlcpy(s   + _len,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_TIME_UNIT_AGO),
         len - _len);

   return _len;
}

/* Gets last played entry value as a pre-formatted string */
void runtime_log_get_last_played_str(runtime_log_t *runtime_log,
      char *s, size_t len,
      enum playlist_sublabel_last_played_style_type timedate_style,
      enum playlist_sublabel_last_played_date_separator_type date_separator)
{
   const char *format_str = "";
   /* strlcpy() reports the length of its source, so a translation of
    * the label longer than @s would carry _len past len and leave
    * every len - _len below wrapping to a very large size_t. */
   size_t _len            = strlcpy(s, msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_PLAYLIST_SUBLABEL_LAST_PLAYED), len);

   if (_len >= len)
      _len = len ? len - 1 : 0;

   if (runtime_log)
   {
      bool has_am_pm      = false;
      /* Handle 12-hour clock options
       * > These require extra work, due to AM/PM localisation */
      switch (timedate_style)
      {
         case PLAYLIST_LAST_PLAYED_STYLE_YMD_HMS_AMPM:
            has_am_pm = true;
            /* Using switch statements to set the format
             * string is verbose, but has far less performance
             * impact than setting the date separator dynamically
             * (i.e. no snprintf() or character replacement...) */
            switch (date_separator)
            {
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_SLASH:
                  format_str = " %Y/%m/%d %I:%M:%S %p";
                  break;
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_PERIOD:
                  format_str = " %Y.%m.%d %I:%M:%S %p";
                  break;
               default:
                  format_str = " %Y-%m-%d %I:%M:%S %p";
                  break;
            }
            break;
         case PLAYLIST_LAST_PLAYED_STYLE_YMD_HM_AMPM:
            has_am_pm = true;
            switch (date_separator)
            {
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_SLASH:
                  format_str = " %Y/%m/%d %I:%M %p";
                  break;
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_PERIOD:
                  format_str = " %Y.%m.%d %I:%M %p";
                  break;
               default:
                  format_str = " %Y-%m-%d %I:%M %p";
                  break;
            }
            break;
         case PLAYLIST_LAST_PLAYED_STYLE_MDYYYY_HMS_AMPM:
            has_am_pm = true;
            switch (date_separator)
            {
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_SLASH:
                  format_str = " %m/%d/%Y %I:%M:%S %p";
                  break;
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_PERIOD:
                  format_str = " %m.%d.%Y %I:%M:%S %p";
                  break;
               default:
                  format_str = " %m-%d-%Y %I:%M:%S %p";
                  break;
            }
            break;
         case PLAYLIST_LAST_PLAYED_STYLE_MDYYYY_HM_AMPM:
            has_am_pm = true;
            switch (date_separator)
            {
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_SLASH:
                  format_str = " %m/%d/%Y %I:%M %p";
                  break;
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_PERIOD:
                  format_str = " %m.%d.%Y %I:%M %p";
                  break;
               default:
                  format_str = " %m-%d-%Y %I:%M %p";
                  break;
            }
            break;
         case PLAYLIST_LAST_PLAYED_STYLE_MD_HM_AMPM:
            has_am_pm = true;
            switch (date_separator)
            {
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_SLASH:
                  format_str = " %m/%d %I:%M %p";
                  break;
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_PERIOD:
                  format_str = " %m.%d %I:%M %p";
                  break;
               default:
                  format_str = " %m-%d %I:%M %p";
                  break;
            }
            break;
         case PLAYLIST_LAST_PLAYED_STYLE_DDMMYYYY_HMS_AMPM:
            has_am_pm = true;
            switch (date_separator)
            {
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_SLASH:
                  format_str = " %d/%m/%Y %I:%M:%S %p";
                  break;
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_PERIOD:
                  format_str = " %d.%m.%Y %I:%M:%S %p";
                  break;
               default:
                  format_str = " %d-%m-%Y %I:%M:%S %p";
                  break;
            }
            break;
         case PLAYLIST_LAST_PLAYED_STYLE_DDMMYYYY_HM_AMPM:
            has_am_pm = true;
            switch (date_separator)
            {
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_SLASH:
                  format_str = " %d/%m/%Y %I:%M %p";
                  break;
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_PERIOD:
                  format_str = " %d.%m.%Y %I:%M %p";
                  break;
               default:
                  format_str = " %d-%m-%Y %I:%M %p";
                  break;
            }
            break;
         case PLAYLIST_LAST_PLAYED_STYLE_DDMM_HM_AMPM:
            has_am_pm = true;
            switch (date_separator)
            {
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_SLASH:
                  format_str = " %d/%m %I:%M %p";
                  break;
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_PERIOD:
                  format_str = " %d.%m %I:%M %p";
                  break;
               default:
                  format_str = " %d-%m %I:%M %p";
                  break;
            }
            break;
         default:
            break;
      }

      if (has_am_pm)
      {
         /* Get time */
         struct tm time_info;
         runtime_log_get_last_played_time(runtime_log, &time_info);
         strftime_am_pm(s + _len, len - _len, format_str, &time_info);
         return;
      }

      /* Handle non-12-hour clock options */
      switch (timedate_style)
      {
         case PLAYLIST_LAST_PLAYED_STYLE_YMD_HM:
            switch (date_separator)
            {
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_SLASH:
                  format_str = " %04u/%02u/%02u %02u:%02u";
                  break;
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_PERIOD:
                  format_str = " %04u.%02u.%02u %02u:%02u";
                  break;
               default:
                  format_str = " %04u-%02u-%02u %02u:%02u";
                  break;
            }
            snprintf(s + _len, len - _len, format_str,
                  runtime_log->last_played.year,
                  runtime_log->last_played.month,
                  runtime_log->last_played.day,
                  runtime_log->last_played.hour,
                  runtime_log->last_played.minute);
            return;
         case PLAYLIST_LAST_PLAYED_STYLE_YMD:
            switch (date_separator)
            {
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_SLASH:
                  format_str = " %04u/%02u/%02u";
                  break;
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_PERIOD:
                  format_str = " %04u.%02u.%02u";
                  break;
               default:
                  format_str = " %04u-%02u-%02u";
                  break;
            }
            snprintf(s + _len, len - _len, format_str,
                  runtime_log->last_played.year,
                  runtime_log->last_played.month,
                  runtime_log->last_played.day);
            return;
         case PLAYLIST_LAST_PLAYED_STYLE_YM:
            switch (date_separator)
            {
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_SLASH:
                  format_str = " %04u/%02u";
                  break;
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_PERIOD:
                  format_str = " %04u.%02u";
                  break;
               default:
                  format_str = " %04u-%02u";
                  break;
            }
            snprintf(s + _len, len - _len, format_str,
                  runtime_log->last_played.year,
                  runtime_log->last_played.month);
            return;
         case PLAYLIST_LAST_PLAYED_STYLE_MDYYYY_HMS:
            switch (date_separator)
            {
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_SLASH:
                  format_str = " %02u/%02u/%04u %02u:%02u:%02u";
                  break;
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_PERIOD:
                  format_str = " %02u.%02u.%04u %02u:%02u:%02u";
                  break;
               default:
                  format_str = " %02u-%02u-%04u %02u:%02u:%02u";
                  break;
            }
            snprintf(s + _len, len - _len, format_str,
                  runtime_log->last_played.month,
                  runtime_log->last_played.day,
                  runtime_log->last_played.year,
                  runtime_log->last_played.hour,
                  runtime_log->last_played.minute,
                  runtime_log->last_played.second);
            return;
         case PLAYLIST_LAST_PLAYED_STYLE_MDYYYY_HM:
            switch (date_separator)
            {
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_SLASH:
                  format_str = " %02u/%02u/%04u %02u:%02u";
                  break;
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_PERIOD:
                  format_str = " %02u.%02u.%04u %02u:%02u";
                  break;
               default:
                  format_str = " %02u-%02u-%04u %02u:%02u";
                  break;
            }
            snprintf(s + _len, len - _len, format_str,
                  runtime_log->last_played.month,
                  runtime_log->last_played.day,
                  runtime_log->last_played.year,
                  runtime_log->last_played.hour,
                  runtime_log->last_played.minute);
            return;
         case PLAYLIST_LAST_PLAYED_STYLE_MD_HM:
            switch (date_separator)
            {
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_SLASH:
                  format_str = " %02u/%02u %02u:%02u";
                  break;
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_PERIOD:
                  format_str = " %02u.%02u %02u:%02u";
                  break;
               default:
                  format_str = " %02u-%02u %02u:%02u";
                  break;
            }
            snprintf(s + _len, len - _len, format_str,
                  runtime_log->last_played.month,
                  runtime_log->last_played.day,
                  runtime_log->last_played.hour,
                  runtime_log->last_played.minute);
            return;
         case PLAYLIST_LAST_PLAYED_STYLE_MDYYYY:
            switch (date_separator)
            {
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_SLASH:
                  format_str = " %02u/%02u/%04u";
                  break;
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_PERIOD:
                  format_str = " %02u.%02u.%04u";
                  break;
               default:
                  format_str = " %02u-%02u-%04u";
                  break;
            }
            snprintf(s + _len, len - _len, format_str,
                  runtime_log->last_played.month,
                  runtime_log->last_played.day,
                  runtime_log->last_played.year);
            return;
         case PLAYLIST_LAST_PLAYED_STYLE_MD:
            switch (date_separator)
            {
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_SLASH:
                  format_str = " %02u/%02u";
                  break;
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_PERIOD:
                  format_str = " %02u.%02u";
                  break;
               default:
                  format_str = " %02u-%02u";
                  break;
            }
            snprintf(s + _len, len - _len, format_str,
                  runtime_log->last_played.month,
                  runtime_log->last_played.day);
            return;
         case PLAYLIST_LAST_PLAYED_STYLE_DDMMYYYY_HMS:
            switch (date_separator)
            {
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_SLASH:
                  format_str = " %02u/%02u/%04u %02u:%02u:%02u";
                  break;
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_PERIOD:
                  format_str = " %02u.%02u.%04u %02u:%02u:%02u";
                  break;
               default:
                  format_str = " %02u-%02u-%04u %02u:%02u:%02u";
                  break;
            }
            snprintf(s + _len, len - _len, format_str,
                  runtime_log->last_played.day,
                  runtime_log->last_played.month,
                  runtime_log->last_played.year,
                  runtime_log->last_played.hour,
                  runtime_log->last_played.minute,
                  runtime_log->last_played.second);
            return;
         case PLAYLIST_LAST_PLAYED_STYLE_DDMMYYYY_HM:
            switch (date_separator)
            {
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_SLASH:
                  format_str = " %02u/%02u/%04u %02u:%02u";
                  break;
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_PERIOD:
                  format_str = " %02u.%02u.%04u %02u:%02u";
                  break;
               default:
                  format_str = " %02u-%02u-%04u %02u:%02u";
                  break;
            }
            snprintf(s + _len, len - _len, format_str,
                  runtime_log->last_played.day,
                  runtime_log->last_played.month,
                  runtime_log->last_played.year,
                  runtime_log->last_played.hour,
                  runtime_log->last_played.minute);
            return;
         case PLAYLIST_LAST_PLAYED_STYLE_DDMM_HM:
            switch (date_separator)
            {
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_SLASH:
                  format_str = " %02u/%02u %02u:%02u";
                  break;
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_PERIOD:
                  format_str = " %02u.%02u %02u:%02u";
                  break;
               default:
                  format_str = " %02u-%02u %02u:%02u";
                  break;
            }
            snprintf(s + _len, len - _len, format_str,
                  runtime_log->last_played.day,
                  runtime_log->last_played.month,
                  runtime_log->last_played.hour,
                  runtime_log->last_played.minute);
            return;
         case PLAYLIST_LAST_PLAYED_STYLE_DDMMYYYY:
            switch (date_separator)
            {
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_SLASH:
                  format_str = " %02u/%02u/%04u";
                  break;
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_PERIOD:
                  format_str = " %02u.%02u.%04u";
                  break;
               default:
                  format_str = " %02u-%02u-%04u";
                  break;
            }
            snprintf(s + _len, len - _len, format_str,
                  runtime_log->last_played.day,
                  runtime_log->last_played.month,
                  runtime_log->last_played.year);
            return;
         case PLAYLIST_LAST_PLAYED_STYLE_DDMM:
            switch (date_separator)
            {
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_SLASH:
                  format_str = " %02u/%02u";
                  break;
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_PERIOD:
                  format_str = " %02u.%02u";
                  break;
               default:
                  format_str = " %02u-%02u";
                  break;
            }
            snprintf(s + _len, len - _len, format_str,
                  runtime_log->last_played.day, runtime_log->last_played.month);
            return;
         case PLAYLIST_LAST_PLAYED_STYLE_AGO:
            /* Two octets are held back below, so there has to be room
             * for the separator and for them. */
            if (_len + 3 >= len)
               return;
            s[  _len] = ' ';
            s[++_len] = '\0';
            if ((runtime_last_played_human(runtime_log, s + _len, len - _len - 2)) == 0)
               strlcpy(s + _len,
                     msg_hash_to_str(
                        MENU_ENUM_LABEL_VALUE_PLAYLIST_INLINE_CORE_DISPLAY_NEVER),
                     len - _len - 2);
            return;
         case PLAYLIST_LAST_PLAYED_STYLE_YMD_HMS:
         default:
            switch (date_separator)
            {
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_SLASH:
                  format_str = " %04u/%02u/%02u %02u:%02u:%02u";
                  break;
               case PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_PERIOD:
                  format_str = " %04u.%02u.%02u %02u:%02u:%02u";
                  break;
               default:
                  format_str = " %04u-%02u-%02u %02u:%02u:%02u";
                  break;
            }
            snprintf(s + _len, len - _len, format_str,
                  runtime_log->last_played.year,
                  runtime_log->last_played.month,
                  runtime_log->last_played.day,
                  runtime_log->last_played.hour,
                  runtime_log->last_played.minute,
                  runtime_log->last_played.second);
            return;
      }
   }
   else
      snprintf(s + _len, len - _len,
            " %s", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PLAYLIST_INLINE_CORE_DISPLAY_NEVER));
}

/* Status */

/* Returns true if log has a non-zero runtime entry */
bool runtime_log_has_runtime(runtime_log_t *runtime_log)
{
   if (runtime_log)
      return !(
               (runtime_log->runtime.hours   == 0)
            && (runtime_log->runtime.minutes == 0)
            && (runtime_log->runtime.seconds == 0));
   return false;
}

/* Saving */

/* With @log, names that as the log it was put aside for */
static bool runtime_log_write(const runtime_log_t *runtime_log,
      const char *log)
{
   /* Fixed text and eleven numbers of at most ten digits */
   char local[384];
   bool ret;
   /* An octet of @log takes two at most */
   size_t size = sizeof(local) + (log ? 2 * strlen(log) : 0);
   char *buf   = log ? (char*)malloc(size) : local;
   int _len;

   if (!buf)
      return false;
   /* Every value is a number, so nothing needs escaping. */
   _len = snprintf(buf, size,
         "{\n"
         "  \"version\": \"1.0\",\n"
         "  \"runtime\": \"%u:%02u:%02u\",\n"
         "  \"last_played\": \"%04u-%02u-%02u %02u:%02u:%02u\",\n"
         "  \"play_count\": \"%u\",\n"
         "  \"state_slot\": \"%u\"%s",
         runtime_log->runtime.hours, runtime_log->runtime.minutes,
         runtime_log->runtime.seconds,
         runtime_log->last_played.year, runtime_log->last_played.month,
         runtime_log->last_played.day,
         runtime_log->last_played.hour, runtime_log->last_played.minute,
         runtime_log->last_played.second,
         runtime_log->play_count, runtime_log->state_slot,
         log ? RTL_JSON_LOG : "\n}\n");
   if (log && _len > 0)
   {
      for (; *log; log++)
      {
         if (*log == '"' || *log == '\\')
            buf[_len++] = '\\';
         buf[_len++]    = *log;
      }
      _len += (int)strlcpy(buf + _len, "\"\n}\n", size - _len);
   }

   ret = _len > 0 && (size_t)_len < size
         && filestream_write_file_atomic(runtime_log->path, buf, _len);
   if (buf != local)
      free(buf);
   return ret;
}

/* Makes the directory of @runtime_log. The path stands in for it, cut
 * after the last slash. */
static bool runtime_log_mkdir(runtime_log_t *runtime_log)
{
   char first;
   bool ret;
   char *dir_end = find_last_slash(runtime_log->path);
   if (!dir_end)
      return true;
   first         = *++dir_end;
   *dir_end      = '\0';
   ret           =   path_is_directory(runtime_log->path)
                  || path_mkdir(runtime_log->path);
   *dir_end      = first;
   return ret;
}

/* Whether the folder that the logs are in is gone with its drive */
static bool runtime_log_is_away(const runtime_log_t *runtime_log)
{
   settings_t *settings = config_get_ptr();
   const char *dir      = settings->paths.directory_runtime_log;
   if (!*dir)
      dir               = settings->paths.directory_playlist;
   return !path_is_share(runtime_log->path) && path_dir_is_away(dir);
}

/* Puts what @runtime_log has beyond its file aside, the file being on a
 * share that does not take it. */
static void runtime_log_put_aside(const runtime_log_t *runtime_log)
{
   runtime_log_t *aside, *before;
   retro_time_t usec = runtime_log_convert_hms2usec(
            runtime_log->runtime.hours, runtime_log->runtime.minutes,
            runtime_log->runtime.seconds)
      - runtime_log_convert_hms2usec(
            runtime_log->file_runtime.hours, runtime_log->file_runtime.minutes,
            runtime_log->file_runtime.seconds);

   if (     runtime_log->play_count <= runtime_log->file_play_count
         || usec < 0
         || !(aside = (runtime_log_t*)malloc(sizeof(*aside))))
      return;

   *aside             = *runtime_log;
   aside->play_count -= runtime_log->file_play_count;
   runtime_log_convert_usec2hms(usec, &aside->runtime.hours,
         &aside->runtime.minutes, &aside->runtime.seconds);
   /* One that was read has it already */
   if (     runtime_log->unread
         && (before = runtime_log_aside_read(runtime_log->path)))
   {
      runtime_log_add(aside, before);
      free(before);
   }
   if (     runtime_log_aside_path(aside->path, sizeof(aside->path),
               runtime_log->path)
         && runtime_log_mkdir(aside)
         && runtime_log_write(aside, runtime_log->path))
      RARCH_LOG("[Runtime] Put aside until it can be written: \"%s\".\n",
            aside->path);
   else
      RARCH_ERR("[Runtime] Could not put the play time aside: \"%s\".\n",
            aside->path);
   free(aside);
}

/* Saves specified runtime log to disk */
void runtime_log_save(runtime_log_t *runtime_log)
{
   if (!runtime_log)
      return;

   /* The time in it would be replaced by this session's */
   if (runtime_log->unread)
   {
      RARCH_WARN("[Runtime] Not saved, the runtime log file could not be read: \"%s\".\n",
            runtime_log->path);
      if (path_is_share(runtime_log->path))
         runtime_log_put_aside(runtime_log);
      return;
   }

   /* One whose folder was gone: its log is read with each entry that is
    * shown, and this is not looked for there */
   if (!path_is_share(runtime_log->path))
      runtime_log_take_aside(runtime_log);
   if (runtime_log_is_away(runtime_log))
   {
      RARCH_WARN("[Runtime] Its folder is gone: \"%s\".\n", runtime_log->path);
      runtime_log_put_aside(runtime_log);
      return;
   }

   RARCH_LOG("[Runtime] Saving runtime log file: \"%s\".\n", runtime_log->path);

   /* Create the log directory, if required (deferred from
    * runtime_log_init(), which also runs on read-only paths
    * that never write a log). */
   if (!runtime_log_mkdir(runtime_log))
      RARCH_ERR("[Runtime] Failed to create directory for"
            " runtime log: \"%s\".\n", runtime_log->path);
   else if (!runtime_log_write(runtime_log, NULL))
      RARCH_ERR("[Runtime] Error writing runtime log file: \"%s\".\n", runtime_log->path);
   else
   {
      runtime_log_t *aside = runtime_log->aside
            ? runtime_log_aside_read(runtime_log->path) : NULL;
      if (aside)
         filestream_delete(aside->path);
      free(aside);
      runtime_log->aside   = false;
      return;
   }
   if (path_is_share(runtime_log->path))
      runtime_log_put_aside(runtime_log);
}

/* The path of the log that @file is put aside for */
static bool runtime_log_aside_of(const char *file, char *s, size_t len)
{
   int64_t size = 0;
   void *buf    = NULL;
   size_t _len  = 0;
   const char *at;
   bool ret     = false;
   if (     filestream_read_file(file, &buf, &size)
         && (at = strstr((const char*)buf, RTL_JSON_LOG)))
   {
      for (at += STRLEN_CONST(RTL_JSON_LOG); *at && *at != '"'; at++)
      {
         if (*at == '\\' && at[1])
            at++;
         if (_len + 1 >= len)
            break;
         s[_len++] = *at;
      }
      s[_len] = '\0';
      ret     = *at == '"' && _len;
   }
   free(buf);
   return ret;
}

enum kept_result runtime_log_send_aside(const char *file)
{
   int there;
   enum kept_result ret = KEPT_LEFT;
   runtime_log_t *aside = (runtime_log_t*)calloc(2, sizeof(*aside));
   runtime_log_t *log   = aside + 1;

   if (!aside)
      return ret;
   if (     runtime_log_aside_of(file, log->path, sizeof(log->path))
         && path_is_share(log->path)
         && strlcpy(aside->path, file, sizeof(aside->path)) < sizeof(aside->path))
   {
      ret               = KEPT_NO_ANSWER;
      log->state_slot   = UINT_MAX;
      aside->state_slot = UINT_MAX;
      if ((there = path_presence(log->path)) > 0)
         runtime_log_read_file(log);
      runtime_log_read_file(aside);
      if (there >= 0 && !log->unread && !aside->unread)
      {
         /* The share did take it, and only its answer was lost */
         bool done = there && !memcmp(&aside->last_played, &log->last_played,
               sizeof(aside->last_played));
         if (!done)
         {
            runtime_log_add(log, aside);
            done   = runtime_log_mkdir(log) && runtime_log_write(log, NULL);
         }
         if (done)
         {
            RARCH_LOG("[Runtime] What was put aside is in \"%s\".\n",
                  log->path);
            filestream_delete(file);
            ret    = KEPT_SENT;
         }
      }
   }
   free(aside);
   return ret;
}

/* Utility functions */

/* Convert from microseconds to hours, minutes, seconds */
void runtime_log_convert_usec2hms(retro_time_t usec,
      unsigned *hours, unsigned *minutes, unsigned *seconds)
{
   *seconds  = (unsigned)(usec / 1000000);
   *minutes  = *seconds / 60;
   *hours    = *minutes / 60;

   *seconds -= *minutes * 60;
   *minutes -= *hours * 60;
}

/* Playlist manipulation */

/* Updates specified playlist entry runtime values with
 * contents of associated log file */
void runtime_update_playlist(
      playlist_t *playlist, size_t idx)
{
   char runtime_str[64];
   char last_played_str[64];
   runtime_log_t *runtime_log             = NULL;
   const struct playlist_entry *entry     = NULL;
   struct playlist_entry update_entry     = {0};
   settings_t *settings                   = config_get_ptr();
   const char *dir_runtime_log            = settings->paths.directory_runtime_log;
   const char *dir_playlist               = settings->paths.directory_playlist;
   unsigned runtime_type                  = settings->uints.playlist_sublabel_runtime_type;
   bool log_per_core                      = (runtime_type == PLAYLIST_RUNTIME_PER_CORE);
   enum playlist_sublabel_last_played_style_type
         timedate_style                   = (enum playlist_sublabel_last_played_style_type)settings->uints.playlist_sublabel_last_played_style;
   enum playlist_sublabel_last_played_date_separator_type
         date_separator                   = (enum playlist_sublabel_last_played_date_separator_type)settings->uints.menu_timedate_date_separator;

   /* Sanity check */
   if (!playlist)
      return;

   if (idx >= playlist_get_size(playlist))
      return;

   /* Set fallback playlist 'runtime_status'
    * (saves 'if' checks later...) */
   PLAYLIST_SET_RUNTIME_STATUS(&update_entry, PLAYLIST_RUNTIME_MISSING);

   /* 'Attach' runtime/last played strings */
   runtime_str[0]               = '\0';
   last_played_str[0]           = '\0';
   update_entry.runtime_str     = runtime_str;
   update_entry.last_played_str = last_played_str;

   /* Read current playlist entry */
   playlist_get_index(playlist, idx, &entry);

   /* Attempt to open log file */
   if ((runtime_log = runtime_log_init(
         entry->path,
         entry->core_path,
         dir_runtime_log,
         dir_playlist,
         log_per_core)))
   {
      /* Check whether a non-zero runtime has been recorded */
      if (runtime_log_has_runtime(runtime_log))
      {
         /* Read current runtime */
         {
            unsigned rt_h = 0;
            unsigned rt_m = 0;
            unsigned rt_s = 0;

            runtime_log_get_runtime_hms(runtime_log, &rt_h, &rt_m, &rt_s);
            PLAYLIST_SET_RUNTIME_HOURS(&update_entry, rt_h);
            PLAYLIST_SET_RUNTIME_MINUTES(&update_entry, rt_m);
            PLAYLIST_SET_RUNTIME_SECONDS(&update_entry, rt_s);
         }

         runtime_log_get_runtime_str(runtime_log,
               runtime_str, sizeof(runtime_str));

         /* Read last played timestamp */
         {
            unsigned lp_y  = 0;
            unsigned lp_mo = 0;
            unsigned lp_d  = 0;
            unsigned lp_h  = 0;
            unsigned lp_mi = 0;
            unsigned lp_s  = 0;

            runtime_log_get_last_played(runtime_log,
                  &lp_y, &lp_mo, &lp_d, &lp_h, &lp_mi, &lp_s);
            PLAYLIST_SET_LAST_PLAYED_YEAR(&update_entry,   lp_y);
            PLAYLIST_SET_LAST_PLAYED_MONTH(&update_entry,  lp_mo);
            PLAYLIST_SET_LAST_PLAYED_DAY(&update_entry,    lp_d);
            PLAYLIST_SET_LAST_PLAYED_HOUR(&update_entry,   lp_h);
            PLAYLIST_SET_LAST_PLAYED_MINUTE(&update_entry, lp_mi);
            PLAYLIST_SET_LAST_PLAYED_SECOND(&update_entry, lp_s);
         }

         runtime_log_get_last_played_str(runtime_log,
               last_played_str, sizeof(last_played_str),
               timedate_style, date_separator);

         /* Playlist entry now contains valid runtime data */
         PLAYLIST_SET_RUNTIME_STATUS(&update_entry, PLAYLIST_RUNTIME_VALID);
      }

      /* Clean up */
      free(runtime_log);
   }

#if defined(HAVE_MENU) && (defined(HAVE_OZONE) || defined(HAVE_MATERIALUI))
   /* Ozone and GLUI require runtime/last played strings
    * to be populated even when no runtime is recorded */
   if (PLAYLIST_RUNTIME_STATUS(&update_entry) != PLAYLIST_RUNTIME_VALID)
   {
      const char *menu_ident = menu_driver_ident();
      if (     !strcmp(menu_ident, "ozone")
            || !strcmp(menu_ident, "glui"))
      {
         runtime_log_get_runtime_str(NULL,
               runtime_str, sizeof(runtime_str));
         runtime_log_get_last_played_str(NULL,
               last_played_str, sizeof(last_played_str),
               timedate_style, date_separator);

         /* While runtime data does not exist, the playlist
          * entry does now contain valid information... */
         PLAYLIST_SET_RUNTIME_STATUS(&update_entry, PLAYLIST_RUNTIME_VALID);
      }
   }
#endif

   /* Update playlist */
   playlist_update_runtime(playlist, idx, &update_entry, false);
}

#if defined(HAVE_MENU)
/* Contentless cores manipulation */

/* Updates specified contentless core runtime values with
 * contents of associated log file */
void runtime_update_contentless_core(
      const char *core_path,
      const char *dir_runtime_log,
      const char *dir_playlist,
      bool log_per_core,
      enum playlist_sublabel_last_played_style_type timedate_style,
      enum playlist_sublabel_last_played_date_separator_type date_separator)
{
   char runtime_str[64];
   char last_played_str[64];
   core_info_t *core_info                       = NULL;
   runtime_log_t *runtime_log                   = NULL;
   contentless_core_runtime_info_t runtime_info = {0};

   /* Sanity check */
   if (    (!core_path || !*core_path)
       || !core_info_find(core_path, &core_info)
       || !(core_info->flags & CORE_INFO_FLAG_SUPPORTS_NO_GAME))
      return;

   /* Set fallback runtime status
    * (saves 'if' checks later...) */
   runtime_info.status = CONTENTLESS_CORE_RUNTIME_MISSING;

   /* 'Attach' runtime/last played strings */
   runtime_str[0]               = '\0';
   last_played_str[0]           = '\0';
   runtime_info.runtime_str     = runtime_str;
   runtime_info.last_played_str = last_played_str;

   /* Attempt to open log file */
   runtime_log = runtime_log_init(
         NULL,
         core_path,
         dir_runtime_log,
         dir_playlist,
         log_per_core);

   if (runtime_log)
   {
      /* Check whether a non-zero runtime has been recorded */
      if (runtime_log_has_runtime(runtime_log))
      {
         /* Read current runtime */
         runtime_log_get_runtime_str(runtime_log,
               runtime_str, sizeof(runtime_str));

         /* Read last played timestamp */
         runtime_log_get_last_played_str(runtime_log,
               last_played_str, sizeof(last_played_str),
               timedate_style, date_separator);

         /* Contentless core entry now contains valid runtime data */
         runtime_info.status = CONTENTLESS_CORE_RUNTIME_VALID;
      }

      /* Clean up */
      free(runtime_log);
   }

#if (defined(HAVE_OZONE) || defined(HAVE_MATERIALUI))
   /* Ozone and GLUI require runtime/last played strings
    * to be populated even when no runtime is recorded */
   if (runtime_info.status != CONTENTLESS_CORE_RUNTIME_VALID)
   {
      const char *menu_ident = menu_driver_ident();
      if (     !strcmp(menu_ident, "ozone")
            || !strcmp(menu_ident, "glui"))
      {
         runtime_log_get_runtime_str(NULL,
               runtime_str, sizeof(runtime_str));
         runtime_log_get_last_played_str(NULL,
               last_played_str, sizeof(last_played_str),
               timedate_style, date_separator);

         /* While runtime data does not exist, the contentless
          * core entry does now contain valid information... */
         runtime_info.status = CONTENTLESS_CORE_RUNTIME_VALID;
      }
   }
#endif

   /* Update contentless core */
   menu_contentless_cores_set_runtime(core_info->core_file_id.str,
         &runtime_info);
}
#endif
