#include <limits.h>
#include "../../../runtime_file.c"

static const char *fixture;
static unsigned errors;
static unsigned failures;

#define CHECK_SLOT(condition) do { \
   if (!(condition)) { \
      fprintf(stderr, "runtime slot line %d: %s\n", __LINE__, #condition); \
      failures++; \
   } \
} while (0)

int64_t filestream_read_file(const char *path, void **data, int64_t *len)
{
   (void)path;
   *len = (int64_t)strlen(fixture);
   *data = strdup(fixture);
   return *data != NULL;
}

bool path_is_valid(const char *path) { (void)path; return true; }
void RARCH_ERR(const char *fmt, ...) { (void)fmt; errors++; }

/* The info list: one core, or none when no info file was found */
static core_info_t info_entry;
static bool info_present;

bool core_info_find(const char *core_path, core_info_t **core_info)
{
   (void)core_path;
   if (!info_present)
      return false;
   *core_info = &info_entry;
   return true;
}

/* As core_info.c has it: the name without extension or platform suffix */
size_t core_info_get_file_id(const char *core_filename, char *s, size_t len)
{
   char *last;
   size_t _len;
   if (!core_filename || !*core_filename)
      return 0;
   _len = fill_pathname(s, core_filename, "", len);
   if ((last = strrchr(s, '_')) && strcmp(last, "_libretro"))
   {
      *last = '\0';
      _len  = last - s;
   }
   return _len;
}

/* Is the log for @content under @core the file @expected in "logs"?
 * @expected NULL: there is to be no log. */
static bool log_path_is(const char *content, const char *core,
      bool per_core, const char *expected)
{
   bool ret;
   char *c;
   runtime_log_t *log = runtime_log_init(content, core, "logs", "", per_core);
   if (!log)
      return !expected;
   for (c = log->path; *c; c++)
      if (*c == '\\')
         *c = '/';
   ret = expected && !strcmp(log->path, expected);
   if (!ret)
      fprintf(stderr, "log path: %s\n", log->path);
   free(log);
   return ret;
}

static void test_log_path(void)
{
   static char name[] = "Gambatte";
   fixture = "{}";

   info_present         = true;
   info_entry.core_name = name;
   CHECK_SLOT(log_path_is("roms/game.gb", "cores/gambatte_libretro.so",
         true, "logs/Gambatte/game.lrtl"));
   CHECK_SLOT(log_path_is("roms/game.gb", "cores/gambatte_libretro.so",
         false, "logs/game.lrtl"));

   /* An info file that names no core */
   info_entry.core_name = NULL;
   CHECK_SLOT(log_path_is("roms/game.gb", "cores/gambatte_libretro.so",
         true, "logs/gambatte_libretro/game.lrtl"));

   /* No info file at all */
   info_present = false;
   CHECK_SLOT(log_path_is("roms/game.gb", "cores/gambatte_libretro.so",
         true, "logs/gambatte_libretro/game.lrtl"));
   CHECK_SLOT(log_path_is("roms/game.gb", "cores/gambatte_libretro_android.so",
         true, "logs/gambatte_libretro/game.lrtl"));
   CHECK_SLOT(log_path_is("roms/game.gb", "cores/gambatte_libretro.so",
         false, "logs/game.lrtl"));
   /* This core's content is named by its directory */
   CHECK_SLOT(log_path_is("roms/id1/pak0.pak", "cores/tyrquake_libretro.so",
         false, "logs/id1.lrtl"));

   CHECK_SLOT(log_path_is("roms/game.gb", "", true, NULL));
   CHECK_SLOT(log_path_is("roms/game.gb", "builtin", true, NULL));
   CHECK_SLOT(log_path_is("roms/game.gb", "DETECT", true, NULL));
   CHECK_SLOT(log_path_is(NULL, "cores/gambatte_libretro.so", true, NULL));
}

int main(void)
{
   runtime_log_t log;
   memset(&log, 0, sizeof(log));
   strcpy(log.path, "test.lrtl");
   log.state_slot = UINT_MAX;

   fixture = "{\"state_slot\":\"9\"}";
   runtime_log_read_file(&log);
   CHECK_SLOT(log.state_slot == 9);

   fixture = "{\"runtime\":\"0:00:01\"}";
   runtime_log_read_file(&log);
   CHECK_SLOT(log.state_slot == UINT_MAX && log.runtime.seconds == 1);
   CHECK_SLOT(errors == 0);

   fixture = "{\"state_slot\":\"0\"}";
   runtime_log_read_file(&log);
   CHECK_SLOT(log.state_slot == 0);

   fixture = "{\"state_slot\":\" +0\"}";
   runtime_log_read_file(&log);
   CHECK_SLOT(log.state_slot == 0 && errors == 0);
   fixture = "{\"state_slot\":\"4294967295\"}";
   runtime_log_read_file(&log);
   CHECK_SLOT(log.state_slot == UINT_MAX && errors == 0);

   log.state_slot = 9;
   fixture = "{\"state_slot\":\"invalid\"}";
   runtime_log_read_file(&log);
   CHECK_SLOT(errors > 0 && log.state_slot == 9);

   fixture = "{\"state_slot\":\"4294967296\"}";
   runtime_log_read_file(&log);
   CHECK_SLOT(log.state_slot == 9);

   log.state_slot = 9;
   fixture = "{\"state_slot\":\"-4294967295\"}";
   runtime_log_read_file(&log);
   CHECK_SLOT(log.state_slot == 9);

   log.state_slot = 9;
   fixture = "{\"play_count\":\"4294967296\",\"state_slot\":\"8\"}";
   runtime_log_read_file(&log);
   CHECK_SLOT(log.state_slot == 9);

   errno = ERANGE;
   fixture = "{\"play_count\":\"2\",\"state_slot\":\"8\"}";
   runtime_log_read_file(&log);
   CHECK_SLOT(log.state_slot == 8 && log.play_count == 2);
   /* Values are held in fixed slots: the longest that fits reads as
    * written, one past it is invalid and keeps the last record. */
   fixture = "{\"state_slot\":\"                              7\"}";
   runtime_log_read_file(&log);
   CHECK_SLOT(log.state_slot == 7);
   errors = 0;
   fixture = "{\"state_slot\":\"                               6\"}";
   runtime_log_read_file(&log);
   CHECK_SLOT(log.state_slot == 7 && errors > 0);
   errors = 0;
   fixture = "{\"runtime\":\"12:34:56\",\"last_played\":\"2026-11-26 13:38:05\","
         "\"play_count\":\"3\",\"state_slot\":\"5\"}";
   runtime_log_read_file(&log);
   CHECK_SLOT(errors == 0 && log.runtime.hours == 12 && log.runtime.minutes == 34
         && log.runtime.seconds == 56 && log.last_played.year == 2026
         && log.last_played.month == 11 && log.last_played.second == 5
         && log.play_count == 3 && log.state_slot == 5);
   fixture = "{\"runtime\":\"1:00:00\",\"last_played\":"
         "\"2026-11-26 13:38:05 and a great deal more text after it\"}";
   runtime_log_read_file(&log);
   CHECK_SLOT(errors > 0 && log.runtime.hours == 12);

   test_log_path();

   puts(failures ? "runtime state-slot failures" : "runtime state-slot tests passed");
   return failures ? 1 : 0;
}
