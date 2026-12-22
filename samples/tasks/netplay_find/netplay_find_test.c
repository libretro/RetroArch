/* The netplay content search: one pass over the playlists, each read
 * once under the shared per-frame window, finds what the old CRC
 * search followed by the old file name search found. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <lists/string_list.h>

#include "../../../tasks/task_netplay_find_content.c"

static unsigned failures = 0;

#define CHECK(cond, ...) \
   do { \
      if (!(cond)) \
      { \
         fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
         fprintf(stderr, __VA_ARGS__); \
         fprintf(stderr, "\n"); \
         failures++; \
      } \
   } while (0)

/* A clock that moves on at every reading: the window closes after a
 * few, so a search over many playlists takes many steps */
static retro_time_t clock_now;
retro_time_t cpu_features_get_time_usec(void) { return clock_now += 300; }
uint64_t cpu_features_get(void) { return 0; }
unsigned cpu_features_get_core_amount(void) { return 1; }


/* ---- the rest of the frontend, stubbed ---- */

static settings_t stub_settings;
settings_t *config_get_ptr(void) { return &stub_settings; }
bool command_event(enum event_command action, void *data)
{ (void)action; (void)data; return false; }
static const char *added_paths[3];
static size_t added_count;
void content_add_subsystem(const char *path)
{
   if (added_count < ARRAY_SIZE(added_paths))
      added_paths[added_count] = path;
   added_count++;
}
void content_clear_subsystem(void) { }
uint8_t content_get_flags(void) { return 0; }
bool content_set_subsystem_by_name(const char *name) { (void)name; return false; }
bool core_info_core_file_id_is_equal(const char *a, const char *b)
{ (void)a; (void)b; return false; }
bool core_info_find(const char *p, core_info_t **c) { (void)p; if (c) *c = NULL; return false; }
bool core_info_get_list(core_info_list_t **c) { if (c) *c = NULL; return false; }
const char *msg_hash_to_str(enum msg_hash_enums msg) { (void)msg; return "msg"; }
uint32_t netplay_content_crc(void) { return 0; }
bool netplay_driver_ctl(enum rarch_netplay_ctl_state s, void *d)
{ (void)s; (void)d; return false; }
const char *path_get(enum rarch_path_type type) { (void)type; return ""; }
static struct subsystem_paths *current_paths;
struct subsystem_paths *path_get_subsystem_list(void) { return current_paths; }
bool path_is_empty(enum rarch_path_type type) { (void)type; return true; }
void runloop_msg_queue_push(const char *msg, size_t len, unsigned prio,
      unsigned duration, bool flush, char *title,
      enum message_queue_icon icon, enum message_queue_category category)
{ (void)msg; (void)len; (void)prio; (void)duration; (void)flush;
  (void)title; (void)icon; (void)category; }
static runloop_state_t stub_runloop;
runloop_state_t *runloop_state_get_ptr(void) { return &stub_runloop; }
bool task_push_load_content_with_core(const char *fullpath,
      content_ctx_info_t *content_info, enum rarch_core_type type,
      retro_task_callback_t cb, void *user_data)
{ (void)fullpath; (void)content_info; (void)type; (void)cb; (void)user_data; return false; }
bool task_push_load_new_core(const char *core_path, const char *fullpath,
      content_ctx_info_t *content_info, enum rarch_core_type type,
      retro_task_callback_t cb, void *user_data)
{ (void)core_path; (void)fullpath; (void)content_info; (void)type; (void)cb;
  (void)user_data; return false; }
bool task_push_load_subsystem_with_core(const char *fullpath,
      const char *label, content_ctx_info_t *content_info,
      enum rarch_core_type type, retro_task_callback_t cb, void *user_data)
{ (void)fullpath; (void)label; (void)content_info; (void)type; (void)cb;
  (void)user_data; return false; }
bool task_push_start_current_core(content_ctx_info_t *content_info)
{ (void)content_info; return false; }
void frontend_driver_attach_console(void) { }
void frontend_driver_detach_console(void) { }

/* ---- what the search was before: a CRC pass, then a name pass ---- */

static bool old_find_content_by_crc(playlist_config_t *playlist_config,
      const struct string_list *playlists, uint32_t crc,
      struct string_list *paths, bool first_only)
{
   size_t i, j;
   char crc_ident[16];
   playlist_t *playlist;
   union string_list_elem_attr attr;
   bool ret = false;

   snprintf(crc_ident, sizeof(crc_ident), "%08lX|crc", (unsigned long)crc);
   attr.i = 0;

   for (i = 0; i < playlists->size; i++)
   {
      playlist_config_set_path(playlist_config, playlists->elems[i].data);

      if (!(playlist = playlist_init(playlist_config)))
         continue;

      for (j = 0; j < playlist_get_size(playlist); j++)
      {
         const struct playlist_entry *entry = NULL;

         playlist_get_index(playlist, j, &entry);
         if (!entry)
            continue;

         if (string_is_equal(entry->crc32, crc_ident)
               && (entry->path && *entry->path))
         {
            if (!string_list_append(paths, entry->path, attr))
            {
               playlist_free(playlist);
               return false;
            }

            if (first_only)
            {
               playlist_free(playlist);
               return true;
            }

            ret = true;
         }
      }

      playlist_free(playlist);
   }

   return ret;
}

static bool old_find_content_by_name(playlist_config_t *playlist_config,
      const struct string_list *playlists, const struct string_list *names,
      const struct string_list *extensions, struct string_list *paths,
      bool with_extension)
{
   size_t i, j, k;
   char buf[PATH_MAX_LENGTH];
   bool has_extensions;
   union string_list_elem_attr attr;
   bool err                   = false;
   playlist_t *playlist       = NULL;
   playlist_t **playlist_ptrs =
      (playlist_t**)calloc(playlists->size, sizeof(*playlist_ptrs));

   if (!playlist_ptrs)
      return false;

   has_extensions = extensions && extensions->size > 0;
   attr.i         = 0;

   for (i = 0; i < names->size && !err; i++)
   {
      bool found       = false;
      const char *name = names->elems[i].data;

      for (j = 0; j < playlists->size; j++)
      {
         /* We do it like this
            because we want names and paths to have the same order;
            we also want to read and parse a playlist only the first time. */
         if (!(playlist = playlist_ptrs[j]))
         {
            playlist_config_set_path(playlist_config,
               playlists->elems[j].data);

            if (!(playlist = playlist_init(playlist_config)))
               continue;
            playlist_ptrs[j] = playlist;
         }

         for (k = 0; k < playlist_get_size(playlist); k++)
         {
            const struct playlist_entry *entry = NULL;

            playlist_get_index(playlist, k, &entry);
            if (!entry)
               continue;

            /* If we don't have an extensions list, accept anything,
               as long as the name matches. */
            if (has_extensions)
            {
               const char *extension = path_get_extension(entry->path);

               if ((!extension || !*extension) || !string_list_find_elem(
                     extensions, extension))
                  continue;
            }

            if (!with_extension)
               fill_pathname(buf, path_basename(entry->path),
                     "", sizeof(buf));
            else
               strlcpy(buf, path_basename(entry->path), sizeof(buf));

            if (string_is_equal_case_insensitive(buf, name))
            {
               found = true;

               if (!string_list_append(paths, entry->path, attr))
                  err = true;

               break;
            }
         }

         if (found)
            break;
      }

      if (!found)
         break;
   }

   for (j = 0; j < playlists->size; j++)
      playlist_free(playlist_ptrs[j]);
   free(playlist_ptrs);

   return !err && i == names->size;
}


/* ---- the fixture ---- */

static char fixture_dir[256];
#define FIND_PLAYLISTS 12

/* Small sets of names, extensions and CRCs, so matches repeat across
 * and within playlists; some playlists are missing */
static void write_playlists(unsigned seed, struct string_list *playlists)
{
   static const char *exts[] = { "nes", "sfc", "zip", "" };
   unsigned p, i;
   uint32_t x = seed * 2654435761u + 7;
   union string_list_elem_attr attr;
   attr.i = 0;
   for (p = 0; p < FIND_PLAYLISTS; p++)
   {
      char path[512];
      FILE *f;
      snprintf(path, sizeof(path), "%s/p%u.lpl", fixture_dir, p);
      string_list_append(playlists, path, attr);
      x = x * 1664525u + 1013904223u;
      if ((x >> 28) == 0)
      {
         remove(path);
         continue;
      }
      if (!(f = fopen(path, "wb")))
         continue;
      fprintf(f, "{\"version\": \"1.5\", \"items\": [");
      for (i = 0; i < 40; i++)
      {
         const char *ext;
         x   = x * 1664525u + 1013904223u;
         ext = exts[(x >> 4) % 4];
         fprintf(f, "%s{\"path\": \"/r/%c%u/G%u%s%s\", \"label\": \"\","
               " \"core_path\": \"DETECT\", \"core_name\": \"DETECT\","
               " \"crc32\": \"%08X|crc\", \"db_name\": \"\"}",
               i ? ", " : "", 'a' + p, i, (x >> 8) % 9,
               *ext ? "." : "", ext, 0x1000u + (x >> 20) % 23);
      }
      fprintf(f, "]}\n");
      fclose(f);
   }
}

/* ---- running the task ---- */

static struct netplay_crc_scan_state run_state;
static int got_state;
static struct string_list got_paths;

static void capture(retro_task_t *task, void *task_data, void *user_data,
      const char *err)
{
   struct netplay_crc_scan_data *data = (struct netplay_crc_scan_data*)task_data;
   size_t i;
   union string_list_elem_attr attr;
   (void)task; (void)user_data; (void)err;
   attr.i    = 0;
   got_state = run_state.state;
   string_list_deinitialize(&got_paths);
   string_list_initialize(&got_paths);
   if ((got_state & STATE_MASK) && !(got_state & STATE_RELOAD))
      for (i = 0; i < data->match_count; i++)
         string_list_append(&got_paths, data->matches[i].path,
               attr);
}

static unsigned run_search(const struct string_list *playlists,
      const struct string_list *extensions, uint32_t crc,
      const char *content, const char *subsystem)
{
   unsigned ticks = 0;
   retro_task_t *task = task_init();
   struct netplay_crc_scan_data *data = (struct netplay_crc_scan_data*)
      calloc(1, sizeof(*data));
   struct netplay_playlist_walk walk = {data, 0};
   size_t i;

   for (i = 0; i < playlists->size; i++)
      netplay_store_playlist_name(&walk, playlists->elems[i].data,
            strlen(playlists->elems[i].data) + 1);
   if (extensions)
   {
      size_t bytes = 1;
      for (i = 0; i < extensions->size; i++)
         bytes += strlen(extensions->elems[i].data) + 1;
      data->extensions = (char*)calloc(bytes, 1);
      string_list_join_concat(data->extensions, bytes, extensions, "|");
   }
   data->crc = crc;
   strlcpy(data->content,   content,   sizeof(data->content));
   strlcpy(data->subsystem, subsystem, sizeof(data->subsystem));
   strlcpy(data->core, "/c/x_libretro.so", sizeof(data->core));
   data->playlist_config.capacity = 1000;

   memset(&run_state, 0, sizeof(run_state));
   got_state      = -1;
   task->handler   = task_netplay_crc_scan_handler;
   task->state     = &run_state;
   task->task_data = data;
   task->callback  = capture;
   task->cleanup   = task_netplay_crc_scan_cleanup;
   task->flags    |= RETRO_TASK_FLG_MUTE;
   task_queue_push(task);
   while (got_state < 0 && ticks < 100000)
   {
      task_queue_check();
      ticks++;
   }
   return ticks;
}

static void lane_matches_old(void)
{
   unsigned seed, trial;
   unsigned had = failures, crc_hits = 0, name_hits = 0, sub_hits = 0;
   unsigned most_ticks = 0;
   playlist_config_t config;

   memset(&config, 0, sizeof(config));
   config.capacity = 1000;
   task_queue_init(false, NULL);
   for (seed = 1; seed <= 6; seed++)
   {
      struct string_list playlists;
      struct string_list exts;
      union string_list_elem_attr attr;
      attr.i = 0;
      string_list_initialize(&playlists);
      string_list_initialize(&exts);
      string_list_append(&exts, "nes", attr);
      string_list_append(&exts, "zip", attr);
      write_playlists(seed, &playlists);

      for (trial = 0; trial < 40; trial++)
      {
         char content[64], sub[128];
         struct string_list want, names;
         uint32_t crc = (trial % 3 == 0) ? 0 : 0x1000u + (trial * 7) % 30;
         const struct string_list *use_exts = (trial & 1) ? &exts : NULL;
         bool subsystem = (trial % 5) == 4;
         unsigned ticks;

         string_list_initialize(&want);
         string_list_initialize(&names);
         if (!subsystem)
         {
            snprintf(content, sizeof(content), "G%u", trial % 11);
            /* What it was: the CRC first, then the name */
            if (!(crc > 0 && old_find_content_by_crc(&config, &playlists,
                  crc, &want, true)))
            {
               string_list_deinitialize(&want);
               string_list_initialize(&want);
               string_list_append(&names, content, attr);
               if (!old_find_content_by_name(&config, &playlists, &names,
                     use_exts, &want, false))
               {
                  string_list_deinitialize(&want);
                  string_list_initialize(&want);
               }
               else
                  name_hits++;
            }
            else
               crc_hits++;
            ticks = run_search(&playlists, use_exts, crc, content, "");
         }
         else
         {
            snprintf(sub, sizeof(sub), "G%u.nes|G%u.zip|G%u.sfc",
                  trial % 9, (trial + 3) % 9, trial % 9);
            string_split_noalloc(&names, sub, "|");
            if (!old_find_content_by_name(&config, &playlists, &names,
                  use_exts, &want, true))
            {
               string_list_deinitialize(&want);
               string_list_initialize(&want);
            }
            else
               sub_hits++;
            ticks = run_search(&playlists, use_exts, 0, sub, "Sub");
         }
         if (ticks > most_ticks)
            most_ticks = ticks;

         CHECK(got_paths.size == want.size,
               "seed %u trial %u: %u paths, wanted %u", seed, trial,
               (unsigned)got_paths.size, (unsigned)want.size);
         if (got_paths.size == want.size)
         {
            size_t i;
            for (i = 0; i < want.size; i++)
               CHECK(string_is_equal(got_paths.elems[i].data,
                     want.elems[i].data),
                     "seed %u trial %u: %s, wanted %s", seed, trial,
                     got_paths.elems[i].data, want.elems[i].data);
         }
         string_list_deinitialize(&want);
         string_list_deinitialize(&names);
      }
      string_list_deinitialize(&playlists);
      string_list_deinitialize(&exts);
   }
   task_queue_deinit();
   string_list_deinitialize(&got_paths);
   CHECK(crc_hits && name_hits && sub_hits,
         "the fixture found %u CRC, %u name and %u subsystem matches",
         crc_hits, name_hits, sub_hits);
   CHECK(most_ticks > 3, "a search took at most %u steps", most_ticks);
   if (failures == had)
      fprintf(stderr, "[pass] matches the old search (%u CRC, %u name, %u "
            "subsystem matches; up to %u steps)\n", crc_hits, name_hits,
            sub_hits, most_ticks);
}

static void lane_playlist_snapshot(void)
{
   struct netplay_crc_scan_data data = {0};
   char dir[sizeof(fixture_dir) + 2], history[] = "outside/history.lpl";
   struct dir_listing *files;
   size_t i;
   snprintf(dir, sizeof(dir), "%s/", fixture_dir);
   files = dir_paths_new(dir, "lpl", false, true, false, false);
   netplay_collect_playlists(&data, dir, history);
   dir[0] = history[0] = '\0';
   CHECK(files && files->size, "expected playlist discovery fixtures");
   for (i = 0; files && i < files->size && data.find_playlist < data.history_offset; i++)
   {
      netplay_set_next_playlist(&data);
      CHECK(!strcmp(data.playlist_config.path, files->entries[i].name),
            "playlist path or discovery order changed");
   }
   CHECK(files && i == files->size && data.find_playlist == data.history_offset,
         "did not consume exactly the discovered playlists");
   if (data.find_playlist < data.playlist_bytes)
      netplay_set_next_playlist(&data);
   CHECK(!strcmp(data.playlist_config.path, "outside/history.lpl") &&
         data.find_playlist == data.playlist_bytes, "expected independent history path last");
   dir_listing_free(files);
   free(data.playlist_names);
}

static void lane_subsystem_snapshot(void)
{
   struct netplay_crc_scan_data data = {0};
   static const char *const paths[] = { "first.rom", "", "third.rom" };
   size_t i;
   for (i = 0; i < ARRAY_SIZE(paths); i++)
      CHECK(subsystem_paths_append(&current_paths, paths[i]), "append subsystem path");
   data.current.subsystem_content = netplay_snapshot_subsystem();
   free(current_paths);
   current_paths = NULL;
   netplay_add_subsystem_paths(&data, true);
   CHECK(added_count == ARRAY_SIZE(paths), "reload path count changed");
   for (i = 0; i < ARRAY_SIZE(paths); i++)
      CHECK(added_paths[i] && !strcmp(added_paths[i], paths[i]), "reload slot %u", (unsigned)i);
   free(data.current.subsystem_content);
}

int main(void)
{
   char cmd[600];
   snprintf(fixture_dir, sizeof(fixture_dir), "/tmp/netplay_find_%ld",
         (long)getpid());
   snprintf(cmd, sizeof(cmd), "mkdir -p '%s'", fixture_dir);
   if (system(cmd) != 0)
      return 1;
   lane_matches_old();
   lane_playlist_snapshot();
   lane_subsystem_snapshot();
   snprintf(cmd, sizeof(cmd), "rm -rf '%s'", fixture_dir);
   if (system(cmd) != 0) { }
   if (failures)
   {
      fprintf(stderr, "FAILED (%u failures)\n", failures);
      return 1;
   }
   fprintf(stderr, "PASS netplay_find_test\n");
   return 0;
}
