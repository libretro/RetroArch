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

static core_info_t core;
static bool core_found;

bool core_info_find(const char *core_path, core_info_t **core_info)
{
   (void)core_path;
   if (core_found)
      *core_info = &core;
   return core_found;
}

static bool log_path_is(const char *content, const char *core_path,
      bool per_core, const char *expected)
{
   bool ret           = false;
   runtime_log_t *log = runtime_log_init(content, core_path,
         "logs", NULL, per_core);
   if (log)
   {
      if (!(ret = !strcmp(log->path, expected)))
         fprintf(stderr, "got %s\n", log->path);
      free(log);
   }
   return ret;
}

static void test_log_path(void)
{
   const char *game = "roms/game.gb";
   const char *path = "cores/gambatte_libretro.so";

   fixture          = "{}";

   core_found       = true;
   core.core_name   = (char*)"Gambatte";
   CHECK_SLOT(log_path_is(game, path, true,  "logs/Gambatte/game.lrtl"));
   CHECK_SLOT(log_path_is(game, path, false, "logs/game.lrtl"));

   /* A core with an empty info file, then one without any */
   core.core_name   = NULL;
   CHECK_SLOT(log_path_is(game, path, true,  "logs/gambatte_libretro/game.lrtl"));
   CHECK_SLOT(log_path_is(game, path, false, "logs/game.lrtl"));
   core_found       = false;
   CHECK_SLOT(log_path_is(game, path, true,  "logs/gambatte_libretro/game.lrtl"));
   CHECK_SLOT(log_path_is(game, path, false, "logs/game.lrtl"));

   CHECK_SLOT(!runtime_log_init(game, "",        "logs", NULL, false));
   CHECK_SLOT(!runtime_log_init(game, "builtin", "logs", NULL, false));
   CHECK_SLOT(!runtime_log_init(game, "DETECT",  "logs", NULL, false));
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

   errors = 0;
   test_log_path();
   CHECK_SLOT(errors == 0);

   puts(failures ? "runtime state-slot failures" : "runtime state-slot tests passed");
   return failures ? 1 : 0;
}
