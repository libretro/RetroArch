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

static char made_dir[PATH_MAX_LENGTH];
static char written_path[PATH_MAX_LENGTH];
static char written[512];
static bool mkdir_works = true;

bool path_is_directory(const char *path) { (void)path; return false; }
bool path_mkdir(const char *dir)
{
   strlcpy(made_dir, dir, sizeof(made_dir));
   return mkdir_works;
}

bool filestream_write_file_atomic(const char *path, const void *data, int64_t size)
{
   strlcpy(written_path, path, sizeof(written_path));
   if (size < 0 || size >= (int64_t)sizeof(written))
      return false;
   memcpy(written, data, (size_t)size);
   written[size] = '\0';
   return true;
}

void RARCH_LOG(const char *fmt, ...) { (void)fmt; }

const char *msg_hash_to_str(enum msg_hash_enums msg)
{
   switch (msg)
   {
      case MENU_ENUM_LABEL_VALUE_PLAYLIST_SUBLABEL_LAST_PLAYED:
         return "Last Played:";
      case MENU_ENUM_LABEL_VALUE_TIME_UNIT_MONTHS_PLURAL:
         return "months";
      case MENU_ENUM_LABEL_VALUE_TIME_UNIT_YEARS_SINGLE:
         return "year";
      case MENU_ENUM_LABEL_VALUE_TIME_UNIT_YEARS_PLURAL:
         return "years";
      case MENU_ENUM_LABEL_VALUE_TIME_UNIT_AGO:
         return "ago";
      default:
         break;
   }
   return "?";
}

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

   /* Contentless: the core names the log */
   info_present         = true;
   info_entry.core_name = name;
   CHECK_SLOT(log_path_is(NULL, "cores/gambatte_libretro.so", true, NULL));
   info_entry.flags     = CORE_INFO_FLAG_SUPPORTS_NO_GAME;
   CHECK_SLOT(log_path_is(NULL, "cores/gambatte_libretro.so",
         true, "logs/Gambatte/Gambatte.lrtl"));
   info_entry.flags     = 0;
}

static void test_log_limits(void)
{
   char content[400];
   runtime_log_t *log;
   const char *base;

   /* The playlist directory's own "logs" when none is set */
   log = runtime_log_init("game.gb", "gambatte_libretro.so", "", "lists", false);
   CHECK_SLOT(log && !strncmp(log->path, "lists", 5)
         && !strcmp(path_basename(log->path), "game.lrtl")
         && strstr(log->path, "logs"));
   free(log);

   /* A file name stays within what file systems take */
   memset(content, 'a', sizeof(content));
   content[sizeof(content) - 1] = '\0';
   log  = runtime_log_init(content, "gambatte_libretro.so", "logs", "", false);
   base = log ? path_basename(log->path) : "";
   CHECK_SLOT(strlen(base) == NAME_MAX_LENGTH - 1);
   free(log);
}

static void test_log_save(void)
{
   runtime_log_t log;
   memset(&log, 0, sizeof(log));
   strcpy(log.path, "logs/Gambatte/game.lrtl");
   log.runtime.hours      = 123;
   log.runtime.minutes    = 4;
   log.runtime.seconds    = 5;
   log.last_played.year   = 2026;
   log.last_played.month  = 1;
   log.last_played.day    = 2;
   log.last_played.hour   = 3;
   log.last_played.minute = 4;
   log.last_played.second = 5;
   log.play_count         = 7;
   log.state_slot         = UINT_MAX;

   runtime_log_save(&log);
   CHECK_SLOT(!strcmp(made_dir, "logs/Gambatte/"));
   CHECK_SLOT(!strcmp(written_path, "logs/Gambatte/game.lrtl"));
   CHECK_SLOT(!strcmp(written,
         "{\n"
         "  \"version\": \"1.0\",\n"
         "  \"runtime\": \"123:04:05\",\n"
         "  \"last_played\": \"2026-01-02 03:04:05\",\n"
         "  \"play_count\": \"7\",\n"
         "  \"state_slot\": \"4294967295\"\n"
         "}\n"));

   /* What was written reads back */
   fixture = written;
   memset(&log.runtime, 0, sizeof(log.runtime));
   log.play_count = 0;
   runtime_log_read_file(&log);
   CHECK_SLOT(log.runtime.hours == 123 && log.runtime.seconds == 5
         && log.play_count == 7 && log.state_slot == UINT_MAX);

   /* Every field at its widest still fits */
   memset(&log.runtime,     0xff, sizeof(log.runtime));
   memset(&log.last_played, 0xff, sizeof(log.last_played));
   log.play_count = UINT_MAX;
   *written       = '\0';
   runtime_log_save(&log);
   CHECK_SLOT(strstr(written, "\"state_slot\": \"4294967295\"\n}\n") != NULL);

   /* No directory: nothing is written, and the path is whole */
   mkdir_works   = false;
   *written_path = '\0';
   runtime_log_save(&log);
   CHECK_SLOT(!*written_path && !strcmp(log.path, "logs/Gambatte/game.lrtl"));
   mkdir_works   = true;
}

/* Does a game last played @days ago read as @expected in the "Ago" style? */
static bool last_played_is(unsigned days, const char *expected)
{
   char s[64];
   runtime_log_t log;
   time_t then   = time(NULL) - (time_t)days * 86400;
   struct tm *tm = localtime(&then);

   memset(&log, 0, sizeof(log));
   log.last_played.year   = tm->tm_year + 1900;
   log.last_played.month  = tm->tm_mon + 1;
   log.last_played.day    = tm->tm_mday;
   log.last_played.hour   = tm->tm_hour;
   log.last_played.minute = tm->tm_min;
   log.last_played.second = tm->tm_sec;

   runtime_log_get_last_played_str(&log, s, sizeof(s),
         PLAYLIST_LAST_PLAYED_STYLE_AGO,
         PLAYLIST_LAST_PLAYED_DATE_SEPARATOR_HYPHEN);
   if (!strcmp(s, expected))
      return true;
   fprintf(stderr, "%u days: %s\n", days, s);
   return false;
}

static void test_last_played_ago(void)
{
   CHECK_SLOT(last_played_is(370,  "Last Played: 11 months ago"));
   CHECK_SLOT(last_played_is(372,  "Last Played: 1 year ago"));
   CHECK_SLOT(last_played_is(1100, "Last Played: 3 years ago"));
   CHECK_SLOT(last_played_is(3700, "Last Played: 10 years ago"));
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
   test_log_limits();
   CHECK_SLOT(errors == 0);
   test_log_save();
   test_last_played_ago();

   puts(failures ? "runtime state-slot failures" : "runtime state-slot tests passed");
   return failures ? 1 : 0;
}
