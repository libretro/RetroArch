/* The favorites and the histories on a share that does not answer: they
 * come back at once with nothing in them, and are filled in once it does,
 * with what was added to them meanwhile. The share is a folder here, and
 * its silence a flag its files are opened under. */

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <file/file_path.h>
#include <streams/interface_stream.h>
#include <retro_atomic.h>
#include <retro_timers.h>
#include <features/features_cpu.h>

#include "../../core_info.h"

void frontend_driver_attach_console(void) { }
void frontend_driver_detach_console(void) { }

bool core_info_find(const char *core_path, core_info_t **core_info)
{
   *core_info = NULL;
   return false;
}

bool core_info_core_file_id_is_equal(const char *a, const char *b)
{
   return !strcmp(a, b);
}

static retro_atomic_int_t silent;
static retro_atomic_int_t asked;
static retro_atomic_int_t slow_ms;

static bool (*given_up)(void*);   /* the thread's, as is what it is for */
static void *given_up_data;

static bool is_kept(const char *path)
{
   return strstr(path, "/kept/") != NULL;
}

static bool share_answers(void);
static intfstream_t *share_open(const char *path, unsigned mode);
static int share_presence(const char *path);

/* "usb" is a drive of this device */
#define path_is_share(path)               (!is_kept(path) && !strstr(path, "/usb/"))
#define path_is_unanswered(path)          (retro_atomic_load_acquire_int(&silent) != 0)
#define path_presence(path)               share_presence(path)
#define path_presence_soon(path)          share_presence(path)
#define intfstream_open_rzip_file(p, m)   share_open(p, m)
#include "../../share_cancel.h"
#define share_cancel_begin(scope, fn, data) \
   ((void)(scope), given_up = (fn), given_up_data = (data))
#include "../../playlist.c"
#undef path_presence
#undef intfstream_open_rzip_file

/* Half a second of silence, or until it is given up */
static bool share_answers(void)
{
   int i, slow = retro_atomic_load_acquire_int(&slow_ms);
   retro_atomic_fetch_add_int(&asked, 1);
   if (slow)
      retro_sleep(slow);
   for (i = 0; i < 50 && retro_atomic_load_acquire_int(&silent); i++)
   {
      if (given_up && given_up(given_up_data))
         return false;
      retro_sleep(10);
   }
   return !retro_atomic_load_acquire_int(&silent);
}

static intfstream_t *share_open(const char *path, unsigned mode)
{
   return is_kept(path) || share_answers()
         ? intfstream_open_rzip_file(path, mode) : NULL;
}

static int share_presence(const char *path)
{
   return share_answers() ? path_presence(path) : -1;
}

#define DIR_LATE "late_tmp"
#define HIST DIR_LATE "/hist.lpl"
#define FAV  DIR_LATE "/new/fav.lpl"

#define KEPT DIR_LATE "/kept/"

static bool kept_path(char *s, size_t len, const char *path)
{
   return fill_pathname_join(s, KEPT, path_basename(path), len) < len;
}

static void config_for(playlist_config_t *config, const char *path,
      size_t capacity)
{
   memset(config, 0, sizeof(*config));
   config->capacity = capacity;
   playlist_config_set_path(config, path);
}

static void push(playlist_t *list, const char *name)
{
   char path[64];
   struct playlist_entry entry;
   memset(&entry, 0, sizeof(entry));
   snprintf(path, sizeof(path), "/x/%s.bin", name);
   entry.path      = path;
   entry.label     = (char*)name;
   entry.core_path = (char*)"/x/c_libretro.so";
   entry.core_name = (char*)"C";
   assert(playlist_push(list, &entry));
}

/* The labels of @list, first to last, with nothing between them */
static bool has(playlist_t *list, const char *labels)
{
   char s[64];
   size_t i, _len = 0;
   s[0] = '\0';
   for (i = 0; i < playlist_size(list); i++)
   {
      const struct playlist_entry *entry = NULL;
      playlist_get_index(list, i, &entry);
      _len += strlcpy(s + _len, entry->label, sizeof(s) - _len);
   }
   if (!strcmp(s, labels))
      return true;
   fprintf(stderr, "is \"%s\", not \"%s\"\n", s, labels);
   return false;
}

static bool file_has(const char *path, const char *labels)
{
   bool ret;
   playlist_config_t config;
   playlist_t *list;
   config_for(&config, path, 100);
   list = playlist_init(&config);
   ret  = has(list, labels);
   playlist_free(list);
   return ret;
}

static void file_set(const char *path, const char *labels)
{
   char name[2];
   size_t i = strlen(labels);
   playlist_config_t config;
   playlist_t *list;
   filestream_delete(path);
   config_for(&config, path, 100);
   list    = playlist_init(&config);
   name[1] = '\0';
   while (i--)
   {
      name[0] = labels[i];
      push(list, name);
   }
   playlist_write_file(list);
   playlist_free(list);
}

static playlist_t *next_within(int ms)
{
   playlist_t *list = NULL;
   for (; !(list = playlist_late_next()) && ms > 0; ms -= 5)
      retro_sleep(5);
   return list;
}

static int ms_since(retro_time_t t)
{
   return (int)((cpu_features_get_time_usec() - t) / 1000);
}

#define USB   DIR_LATE "/usb/pl"
#define U_FAV USB "/ufav.lpl"

/* A drive that is not there: its list is not one with nothing in it, which
 * would be written over the real one when it is back */
static void test_drive(void)
{
   playlist_config_t config;
   playlist_t *list;
   path_mkdir(USB);
   file_set(U_FAV, "abc");
   config_for(&config, U_FAV, 100);
   assert(!rename(DIR_LATE "/usb", DIR_LATE "/pulled"));

   list = playlist_init_late(&config, true);
   assert(has(list, "") && (list->flags & CNT_PLAYLIST_FLG_UNREAD));
   push(list, "d");
   playlist_write_file(list);
   assert(!playlist_is_saved(list) && playlist_late_keep(list));
   assert(!path_is_directory(DIR_LATE "/usb") && path_is_valid(KEPT "ufav.lpl"));
   playlist_late_close(list);
   playlist_late_stop();

   /* the next session, and it is plugged in meanwhile */
   list = playlist_init_late(&config, true);
   assert(has(list, "d"));
   assert(!rename(DIR_LATE "/pulled", DIR_LATE "/usb"));
   push(list, "e");
   playlist_write_file(list);
   assert(file_has(U_FAV, "abc"));
   assert(next_within(8000) == list && has(list, "edabc"));
   playlist_write_file(list);
   assert(file_has(U_FAV, "edabc") && !path_is_valid(KEPT "ufav.lpl"));

   /* pulled out with the list read */
   assert(!rename(DIR_LATE "/usb", DIR_LATE "/pulled"));
   push(list, "f");
   playlist_late_close(list);
   assert(path_is_valid(KEPT "ufav.lpl"));
   playlist_late_stop();
   /* as without threads */
   list = playlist_late_read_kept(&config, true);
   assert(has(list, "f") && (list->flags & CNT_PLAYLIST_FLG_UNREAD));
   playlist_free(list);
   assert(!rename(DIR_LATE "/pulled", DIR_LATE "/usb"));
   list = playlist_init_late(&config, true);
   assert(has(list, "fedabc") && file_has(U_FAV, "fedabc")
         && !path_is_valid(KEPT "ufav.lpl"));
   playlist_late_close(list);

   filestream_delete(U_FAV);
   rmdir(USB);
   rmdir(DIR_LATE "/usb");
}

int main(void)
{
   playlist_config_t config, fav_config;
   playlist_t *list, *fav;
   retro_time_t t;
   int n;

   retro_atomic_int_init(&silent, 0);
   retro_atomic_int_init(&asked, 0);
   retro_atomic_int_init(&slow_ms, 0);
   filestream_delete(FAV);
   filestream_delete(KEPT "hist.lpl");
   filestream_delete(KEPT "fav.lpl");
   rmdir(DIR_LATE "/new");
   path_mkdir(DIR_LATE);
   file_set(HIST, "abc");
   playlist_late_set_kept_path(kept_path);
   config_for(&config, HIST, 4);
   config_for(&fav_config, FAV, 4);

   /* One that answers: the list is there, and the favorites' folder */
   list = playlist_init_late(&config, false);
   assert(has(list, "abc") && !(list->flags & CNT_PLAYLIST_FLG_UNREAD));
   fav  = playlist_init_late(&fav_config, true);
   assert(has(fav, "") && !(fav->flags & CNT_PLAYLIST_FLG_UNREAD));
   assert(path_is_directory(DIR_LATE "/new"));
   assert(!playlist_reader_st->lists && !playlist_late_next());
   push(fav, "z");
   playlist_write_file(fav);
   assert(file_has(FAV, "z"));
   playlist_late_close(list);
   playlist_late_close(fav);

   /* One that takes its time: read later, and nothing is written */
   retro_atomic_store_release_int(&slow_ms, 200);
   retro_sleep(1100);
   t    = cpu_features_get_time_usec();
   list = playlist_init_late(&config, false);
   fav  = playlist_init_late(&fav_config, true);
   assert(ms_since(t) < 600);
   assert(has(fav, "") && (fav->flags & CNT_PLAYLIST_FLG_UNREAD));
   while (playlist_reader_st->lists)
      assert(next_within(3000));
   retro_atomic_store_release_int(&slow_ms, 0);
   assert(has(list, "abc") && has(fav, "z") && !playlist_is_modified(fav));

   /* Silent: at once for both, and what is added comes to what is read */
   playlist_late_close(list);
   playlist_late_close(fav);
   retro_atomic_store_release_int(&silent, 1);
   retro_sleep(1100);
   t    = cpu_features_get_time_usec();
   list = playlist_init_late(&config, false);
   fav  = playlist_init_late(&fav_config, true);
   assert(ms_since(t) < 400);
   push(list, "d");
   push(list, "e");
   push(fav, "a");
   playlist_write_file(list);
   assert(has(list, "ed") && !playlist_late_next());

   /* The game that was started and left takes them back */
   playlist_late_close(list);
   playlist_late_close(fav);
   playlist_late_retry(false);
   assert(list == playlist_init_late(&config, false) && has(list, "ed"));
   assert(fav == playlist_init_late(&fav_config, true) && has(fav, "a"));

   /* One try each during a game */
   retro_sleep(5000);
   n    = retro_atomic_load_acquire_int(&asked);
   retro_atomic_store_release_int(&silent, 0);
   retro_sleep(6000);
   assert(n == retro_atomic_load_acquire_int(&asked));
   assert(!playlist_late_next() && file_has(HIST, "abc"));

   /* Then again. The history lets go of its oldest */
   playlist_late_retry(true);
   n    = 0;
   while (playlist_reader_st->lists)
   {
      assert(next_within(3000));
      n++;
   }
   assert(n == 2 && has(list, "edab") && has(fav, "az"));
   assert(playlist_is_modified(list) && playlist_is_modified(fav));
   playlist_write_file(list);
   playlist_write_file(fav);
   assert(file_has(HIST, "edab") && file_has(FAV, "az"));

   /* The favorites let go of none that is there: the first has the room */
   playlist_late_close(list);
   playlist_late_close(fav);
   file_set(FAV, "stu");
   retro_atomic_store_release_int(&silent, 1);
   retro_sleep(1100);
   fav  = playlist_init_late(&fav_config, true);
   push(fav, "v");
   push(fav, "w");
   retro_atomic_store_release_int(&silent, 0);
   assert(next_within(3000) == fav && has(fav, "vstu"));

   /* Left behind while it is silent: its thread does not hold that up,
    * and the list in use stays */
   playlist_late_close(fav);
   retro_atomic_store_release_int(&silent, 1);
   list = playlist_init_late(&config, false);
   fav  = playlist_init_late(&fav_config, true);
   push(list, "f");
   playlist_late_close(fav);
   retro_sleep(100);
   t    = cpu_features_get_time_usec();
   playlist_late_stop();
   assert(ms_since(t) < 500);
   assert(has(list, "f"));
   playlist_late_close(list);
   assert(file_has(KEPT "hist.lpl", "f") && !path_is_valid(KEPT "fav.lpl"));

   /* The next start has it, silent or not, and keeps what is added at
    * once: the core of the game may crash */
   list = playlist_init_late(&config, false);
   assert(has(list, "f"));
   push(list, "g");
   assert(playlist_late_keep(list));
   assert(file_has(KEPT "hist.lpl", "gf"));
   playlist_late_close(list);
   playlist_late_stop();
   retro_atomic_store_release_int(&silent, 0);
   assert(file_has(HIST, "edab"));
   retro_sleep(1100);
   list = playlist_init_late(&config, false);
   assert(has(list, "gfed") && file_has(HIST, "gfed"));
   assert(!path_is_valid(KEPT "hist.lpl") && playlist_is_saved(list));

   /* Read, then silent: what was added alone is kept, and goes to what
    * another has made of the list meanwhile */
   retro_atomic_store_release_int(&silent, 1);
   push(list, "h");
   push(list, "e");
   playlist_late_close(list);
   assert(file_has(KEPT "hist.lpl", "eh"));
   retro_atomic_store_release_int(&silent, 0);
   file_set(HIST, "xy");
   retro_sleep(1100);
   list = playlist_init_late(&config, false);
   assert(has(list, "ehxy") && file_has(HIST, "ehxy"));
   assert(!path_is_valid(KEPT "hist.lpl"));

   /* Late: it is there until the list is written */
   retro_atomic_store_release_int(&silent, 1);
   push(list, "k");
   playlist_late_close(list);
   retro_sleep(1100);
   list = playlist_init_late(&config, false);
   assert(has(list, "k"));
   retro_atomic_store_release_int(&silent, 0);
   assert(next_within(8000) == list && has(list, "kehx"));
   assert(playlist_is_modified(list) && path_is_valid(KEPT "hist.lpl"));
   playlist_write_file(list);
   assert(!path_is_valid(KEPT "hist.lpl") && file_has(HIST, "kehx"));

   /* The share did take it, and only its answer was lost */
   retro_atomic_store_release_int(&silent, 1);
   push(list, "m");
   playlist_late_close(list);
   retro_atomic_store_release_int(&silent, 0);
   file_set(HIST, "mkeh");
   retro_sleep(1100);
   list = playlist_init_late(&config, false);
   assert(has(list, "mkeh") && !path_is_valid(KEPT "hist.lpl"));
   playlist_late_close(list);
   playlist_late_stop();
   test_drive();

   rmdir(DIR_LATE "/kept");
   filestream_delete(HIST);
   filestream_delete(FAV);
   rmdir(DIR_LATE "/new");
   rmdir(DIR_LATE);
   puts("playlist_late_test: OK");
   return 0;
}
