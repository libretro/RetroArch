/* A minimal-mode config_save_file() builds its defaults in a struct of
 * its own. Filling that struct reset the frontend state some settings
 * rows stand for (the threaded flag, the mutes, the language, the save
 * and recording directories, the audio gains, the patch preferences,
 * the config path), and those rows were then compared with themselves,
 * so a user's value was never written and the session lost it. */
/* libounce has USB file transfer without HAVE_COMMAND. */
#define HAVE_SWITCH_MTP 1
#include "../../../configuration.c"
#include "../../../gfx/video_screen_prefs.c"
#include "../../../libretro-common/compat/compat_strl.c"
#include "../../../gfx/video_views.c"

#include <stdio.h>

struct defaults g_defaults;
void RARCH_ERR(const char *fmt, ...) { (void)fmt; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; }
void RARCH_LOG(const char *fmt, ...) { (void)fmt; }

/* Frontend state, and how often anything other than the save wrote it */
static bool     fe_threaded;
static bool     fe_mutes[2];
static unsigned fe_language;
static char     fe_dirs[RARCH_DIR_SAVESTATE + 1 > 8 ? RARCH_DIR_SAVESTATE + 1 : 8][DIR_MAX_LENGTH];
static unsigned fe_writes;

bool *audio_get_bool_ptr(enum audio_action action)
{
   return &fe_mutes[action == AUDIO_ACTION_MIXER_MUTE_ENABLE];
}
bool *video_driver_get_threaded(void) { return &fe_threaded; }
void video_driver_set_threaded(bool val) { fe_threaded = val; fe_writes++; }
void audio_set_float(enum audio_action action, float val)
{ (void)action; (void)val; fe_writes++; }
unsigned *msg_hash_get_uint(enum msg_hash_action type)
{ (void)type; return &fe_language; }
void msg_hash_set_uint(enum msg_hash_action type, unsigned val)
{ (void)type; fe_language = val; fe_writes++; }
enum retro_language frontend_driver_get_user_language(void) { return RETRO_LANGUAGE_ENGLISH; }
char *dir_get_ptr(enum rarch_dir_type type) { return fe_dirs[type]; }
void dir_clear(enum rarch_dir_type type) { *fe_dirs[type] = '\0'; fe_writes++; }
void dir_set(enum rarch_dir_type type, const char *path)
{ strlcpy(fe_dirs[type], path, sizeof(fe_dirs[type])); fe_writes++; }
bool path_set(enum rarch_path_type type, const char *path)
{ (void)type; (void)path; fe_writes++; return true; }
const char *path_get(enum rarch_path_type type) { (void)type; return ""; }
bool path_set_private(const char *path) { (void)path; return false; }
recording_state_t *recording_state_get_ptr(void)
{ static recording_state_t st; return &st; }
bool retroarch_ctl(enum rarch_ctl_state state, void *data)
{
   (void)data;
   switch (state)
   {
      case RARCH_CTL_UNSET_UPS_PREF:
      case RARCH_CTL_UNSET_BPS_PREF:
      case RARCH_CTL_UNSET_IPS_PREF:
      case RARCH_CTL_UNSET_XDELTA_PREF:
      case RARCH_CTL_SET_BLOCK_CONFIG_READ:
      case RARCH_CTL_UNSET_BLOCK_CONFIG_READ:
         fe_writes++;
         break;
      default:
         break;
   }
   return false;
}
bool retroarch_override_setting_is_set(enum rarch_override_setting enum_idx, void *data)
{ (void)enum_idx; (void)data; return false; }
uint32_t retroarch_get_flags(void) { return 0; }
uint32_t runloop_get_flags(void) { return 0; }
bool verbosity_is_enabled(void) { return false; }
const char *config_get_default_ui_companion(void) { return "null"; }

size_t fill_pathname_expand_special(char *out, const char *in, size_t size)
{ return strlcpy(out, in, size); }
size_t fill_pathname_join(char *out, const char *dir, const char *path, size_t size)
{
   size_t n = strlen(dir);
   if (size)
   {
      if (n > size - 1)
         n = size - 1;
      memmove(out, dir, n);
      out[n] = '\0';
   }
   else
      n = 0;
   return n + strlcpy(out + n, path, size ? size - n : 0);
}
size_t fill_pathname_join_delim(char *s, const char *dir, const char *path,
      const char delim, size_t len)
{ (void)delim; return fill_pathname_join(s, dir, path, len); }
size_t fill_pathname_basedir(char *s, const char *in_path, size_t len)
{ (void)in_path; if (len) *s = '\0'; return 0; }
/* The drive that is not plugged in, or is */
static bool fe_plugged;
bool path_is_directory(const char *path)
{ return strncmp(path, "/drive/", 7) ? *path == '/' : fe_plugged; }
const char *msg_hash_to_str(enum msg_hash_enums msg) { (void)msg; return ""; }
static unsigned fe_notices;
void runloop_msg_queue_push(const char *msg, size_t len, unsigned prio,
      unsigned duration, bool flush, char *title,
      enum message_queue_icon icon, enum message_queue_category category)
{ fe_notices++; }
bool path_dir_is_away(const char *dir) { (void)dir; return false; }
bool path_mkdir(const char *dir) { (void)dir; return true; }

/* Input: nothing of it is under test */
static struct retro_keybind binds[MAX_USERS][RARCH_BIND_LIST_END];
struct retro_keybind *input_config_binds[MAX_USERS];
const struct retro_keybind_def *input_config_bind_def(unsigned user, unsigned id)
{ static struct retro_keybind_def def; (void)user; (void)id; return &def; }
void input_config_bind_from_def(struct retro_keybind *bind,
      const struct retro_keybind_def *def) { (void)def; memset(bind, 0, sizeof(*bind)); }
void input_config_format_joykey(char *s, size_t len, uint16_t joykey)
{ (void)joykey; if (len) *s = '\0'; }
void input_config_format_joyaxis(char *s, size_t len, uint32_t joyaxis)
{ (void)joyaxis; if (len) *s = '\0'; }
unsigned input_config_get_saved_joypad_index(unsigned port) { return port; }
void input_entries_write(void *conf) { (void)conf; }
void input_plays_as_lay_out(void) { }
void input_plays_as_write(void *conf) { (void)conf; }
const char *input_keymaps_get_key_name(enum retro_key key)
{ (void)key; return ""; }
void input_config_reset_binds(void) { }
void input_config_forget_controllers(void) { }
void input_config_set_device(unsigned port, unsigned id) { (void)port; (void)id; }
void input_remapping_deinit(bool save) { (void)save; }
void input_remapping_set_defaults(bool clear) { (void)clear; }
void input_remapping_defaults_into(struct settings *settings) { (void)settings; }

/* The configuration file: keys written, the last value each */
#define KEYS_MAX 4096
static struct { char key[64]; char val[DIR_MAX_LENGTH]; } keys[KEYS_MAX];
static unsigned keys_count;
static config_file_t conf_file;

static int key_find(const char *key)
{
   unsigned i;
   for (i = 0; i < keys_count; i++)
      if (!strcmp(keys[i].key, key))
         return (int)i;
   return -1;
}
static void key_put(const char *key, const char *val)
{
   int i = key_find(key);
   if (i < 0)
   {
      if (keys_count >= KEYS_MAX)
         return;
      i = (int)keys_count++;
      strlcpy(keys[i].key, key, sizeof(keys[i].key));
   }
   strlcpy(keys[i].val, val, sizeof(keys[i].val));
}
static void key_putu(const char *key, unsigned long v)
{
   char buf[32];
   snprintf(buf, sizeof(buf), "%lu", v);
   key_put(key, buf);
}

config_file_t *config_file_new_from_path_to_string(const char *path)
{ (void)path; return &conf_file; }
config_file_t *config_file_new_present(const char *path, bool *unread)
{ (void)path; *unread = false; return NULL; }
config_file_t *config_file_new_alloc(void) { return &conf_file; }
void config_file_reserve(config_file_t *conf, size_t entries)
{ (void)conf; (void)entries; }
void config_file_free(config_file_t *conf) { (void)conf; }
bool config_file_write(config_file_t *conf, const char *path, bool val)
{ (void)conf; (void)path; (void)val; return true; }
bool config_file_write_synced(config_file_t *conf, const char *path, bool val)
{ (void)conf; (void)path; (void)val; return true; }
bool path_sync(const char *path) { (void)path; return true; }
bool path_is_valid(const char *path) { (void)path; return false; }
RFILE *filestream_open(const char *path, unsigned mode, unsigned hints)
{ (void)path; (void)mode; (void)hints; return NULL; }
int filestream_close(RFILE *file) { (void)file; return 0; }
int64_t filestream_get_size(RFILE *file) { (void)file; return 0; }
int64_t filestream_read(RFILE *file, void *data, int64_t len)
{ (void)file; (void)data; (void)len; return -1; }
int64_t filestream_seek(RFILE *file, int64_t offset, int whence)
{ (void)file; (void)offset; (void)whence; return -1; }
bool filestream_atomic_temp_name(char *s, size_t len, const char *path)
{ (void)s; (void)len; (void)path; return false; }
int filestream_finish_atomic_temp(const char *path, const char *temp, bool ok)
{ (void)path; (void)temp; (void)ok; return -1; }
struct config_entry_list *config_get_entry(const config_file_t *conf, const char *key)
{ (void)conf; (void)key; return NULL; }
bool config_get_uint(config_file_t *conf, const char *entry, unsigned *val)
{
   int i = key_find(entry);
   (void)conf;
   if (i < 0)
      return false;
   *val = (unsigned)strtoul(keys[i].val, NULL, 10);
   return true;
}
void config_set_string(config_file_t *conf, const char *entry, const char *val)
{ (void)conf; key_put(entry, val); }
void config_set_path(config_file_t *conf, const char *entry, const char *val)
{ (void)conf; key_put(entry, val); }
size_t config_set_int(config_file_t *conf, const char *entry, int val)
{ (void)conf; key_putu(entry, (unsigned long)val); return 0; }
size_t config_set_uint(config_file_t *conf, const char *entry, unsigned val)
{ (void)conf; key_putu(entry, val); return 0; }
size_t config_set_hex(config_file_t *conf, const char *entry, unsigned val)
{ (void)conf; key_putu(entry, val); return 0; }
size_t config_set_uint64(config_file_t *conf, const char *entry, uint64_t val)
{ (void)conf; key_putu(entry, (unsigned long)val); return 0; }
size_t config_set_float(config_file_t *conf, const char *entry, float val)
{ (void)conf; key_putu(entry, (unsigned long)val); return 0; }
void config_unset(config_file_t *conf, const char *key)
{
   int i;
   (void)conf;
   if ((i = key_find(key)) >= 0)
      keys[i] = keys[--keys_count];
}

static int fails;

static void expect_key(const char *key, const char *val)
{
   int i = key_find(key);
   if (i < 0)
   {
      printf("FAIL: \"%s\" was not saved\n", key);
      fails++;
   }
   else if (strcmp(keys[i].val, val))
   {
      printf("FAIL: \"%s\" saved as \"%s\", not \"%s\"\n",
            key, keys[i].val, val);
      fails++;
   }
}

static void expect_no_key(const char *key)
{
   int i = key_find(key);
   if (i >= 0)
   {
      printf("FAIL: \"%s\" saved as \"%s\" while at its default\n",
            key, keys[i].val);
      fails++;
   }
}

static void expect(bool ok, const char *what)
{
   if (!ok)
   {
      printf("FAIL: %s\n", what);
      fails++;
   }
}

int main(void)
{
   settings_t *live;
   recording_state_t *rec = recording_state_get_ptr();
   unsigned u;

   for (u = 0; u < MAX_USERS; u++)
      input_config_binds[u] = binds[u];
   retroarch_config_init();
   live = config_get_ptr();
   config_set_defaults(live);
   live->bools.config_save_minimal = true;
   live->bools.switch_mtp_enable   = true;

   /* Every row standing for frontend state, away from its default */
   fe_threaded = !DEFAULT_VIDEO_THREADED;
   fe_mutes[0] = true;
   fe_mutes[1] = true;
   fe_language = 5;
   strlcpy(fe_dirs[RARCH_DIR_SAVEFILE],  "/saves",  sizeof(fe_dirs[0]));
   strlcpy(fe_dirs[RARCH_DIR_SAVESTATE], "/states", sizeof(fe_dirs[0]));
   strlcpy(rec->output_dir, "/rec_out", sizeof(rec->output_dir));
   strlcpy(rec->config_dir, "/rec_cfg", sizeof(rec->config_dir));
   fe_writes = 0;

   expect(config_save_file("minimal.cfg"), "the save failed");

   expect(fe_writes == 0, "the save wrote frontend state");
   expect(fe_threaded == !DEFAULT_VIDEO_THREADED, "the save reset the threaded flag");
   expect(fe_mutes[0] && fe_mutes[1], "the save unmuted");
   expect(fe_language == 5, "the save reset the language");
   expect(!strcmp(fe_dirs[RARCH_DIR_SAVEFILE], "/saves"), "the save cleared the save directory");
   expect(!strcmp(fe_dirs[RARCH_DIR_SAVESTATE], "/states"), "the save cleared the state directory");
   expect(!strcmp(rec->output_dir, "/rec_out"), "the save cleared the recording directory");
   expect(!strcmp(rec->config_dir, "/rec_cfg"), "the save cleared the recording config directory");

   expect_key("video_threaded", DEFAULT_VIDEO_THREADED ? "false" : "true");
   expect_key("switch_mtp_enable", "true");
   live->bools.switch_mtp_enable = false;
   expect_key("audio_mute_enable", "true");
   expect_key("audio_mixer_mute_enable", "true");
   expect_key("user_language", "5");
   expect_key("savefile_directory", "/saves");
   expect_key("savestate_directory", "/states");
   expect_key("recording_output_directory", "/rec_out");
   expect_key("recording_config_directory", "/rec_cfg");

   /* Back at their defaults, minimal mode leaves them out */
   fe_threaded = DEFAULT_VIDEO_THREADED;
   fe_mutes[0] = false;
   fe_mutes[1] = false;
   fe_language = 0;
   *fe_dirs[RARCH_DIR_SAVEFILE]  = '\0';
   *fe_dirs[RARCH_DIR_SAVESTATE] = '\0';
   *rec->output_dir = '\0';
   *rec->config_dir = '\0';

   expect(config_save_file("minimal.cfg"), "the second save failed");

   expect_no_key("video_threaded");
   expect_no_key("switch_mtp_enable");
   expect_no_key("audio_mute_enable");
   expect_no_key("audio_mixer_mute_enable");
   expect_no_key("user_language");
   expect_no_key("savefile_directory");
   expect_no_key("savestate_directory");
   expect_no_key("recording_output_directory");
   expect_no_key("recording_config_directory");

   /* Each kind of row is read from the defaults in place, at its
    * offset: only what moved is written, each half of a packed pair
    * on its own, and a directory loses a trailing separator both when
    * it is written and when it is compared with its default. */
   {
      int dx = VIDEO_POS_X(live->uints.window_position_pos);
      VIDEO_POS_PUT_X(live->uints.window_position_pos, dx + 7);
      VIDEO_SCALE_PUT_W(live->uints.window_position_dims,
            VIDEO_SCALE_W(live->uints.window_position_dims) + 3);
      live->floats.slowmotion_ratio += 1.0f;
      live->sizes.rewind_buffer_size += 1;
      strlcpy(live->arrays.video_driver, "zz_test",
            sizeof(live->arrays.video_driver));
      strlcpy(live->paths.directory_screenshot, "/shots/",
            sizeof(live->paths.directory_screenshot));
      strlcpy(live->paths.directory_system, "/sys/",
            sizeof(live->paths.directory_system));
      strlcpy(g_defaults.dirs[DEFAULT_DIR_SYSTEM], "/sys",
            sizeof(g_defaults.dirs[DEFAULT_DIR_SYSTEM]));

      expect(config_save_file("minimal.cfg"), "the third save failed");

      {
         char buf[32];
         snprintf(buf, sizeof(buf), "%lu", (unsigned long)(dx + 7));
         expect_key("video_windowed_position_x", buf);
      }
      expect_no_key("video_windowed_position_y");
      expect(key_find("video_windowed_position_width") >= 0,
            "the moved width half was not saved");
      expect_no_key("video_windowed_position_height");
      expect(key_find("slowmotion_ratio") >= 0, "a moved float was not saved");
      expect(key_find("rewind_buffer_size") >= 0, "a moved size was not saved");
      expect_key("video_driver", "zz_test");
      expect_key("screenshot_directory", "/shots");
      expect_no_key("system_directory");
      expect(!strcmp(live->paths.directory_screenshot, "/shots/"),
            "the save rewrote the live path");
   }

   /* A folder that was not there when the config was loaded is saved as
    * it was, not as what is used for it, unless that was changed since */
   {
      unsigned minimal;
      bool saves, states;
      for (minimal = 0; minimal < 2; minimal++)
      {
         live->bools.config_save_minimal = minimal != 0;
         fe_plugged = false;
         *live->paths.directory_screenshot = '\0';
         strlcpy(fe_dirs[RARCH_DIR_SAVEFILE],  "/else",  sizeof(fe_dirs[0]));
         strlcpy(fe_dirs[RARCH_DIR_SAVESTATE], "/else", sizeof(fe_dirs[0]));
         config_dir_away_set(CONFIG_DIR_AWAY_SAVEFILE,   "/drive/saves",  "/else");
         config_dir_away_set(CONFIG_DIR_AWAY_SAVESTATE,  "/drive/states", "/else");
         config_dir_away_set(CONFIG_DIR_AWAY_SCREENSHOT, "/drive/shots",  "");
         fe_notices = 0;
         config_dirs_away_check();
         expect(fe_notices == 2, "the folders that are away were not told of");
         config_dirs_away_get(&saves, &states);
         expect(saves && states, "the folders in use are not told apart");
         expect(!strcmp(fe_dirs[RARCH_DIR_SAVEFILE], "/else"),
               "a folder that is away is used");
         expect(config_save_file("minimal.cfg"), "the save with folders away failed");
         expect_key("savefile_directory", "/drive/saves");
         expect_key("savestate_directory", "/drive/states");
         expect_key("screenshot_directory", "/drive/shots");

         strlcpy(fe_dirs[RARCH_DIR_SAVESTATE], "/mine", sizeof(fe_dirs[0]));
         fe_plugged = true;
         config_dirs_away_check();
         expect(!strcmp(fe_dirs[RARCH_DIR_SAVEFILE], "/drive/saves")
               && !strcmp(live->paths.directory_screenshot, "/drive/shots"),
               "a folder that is back is not used");
         expect(!strcmp(fe_dirs[RARCH_DIR_SAVESTATE], "/mine"),
               "a folder chosen since was replaced");
         config_dirs_away_get(&saves, &states);
         expect(!saves && !states, "a folder that is configured is not told apart");
         expect(config_save_file("minimal.cfg"), "the save with folders back failed");
         expect_key("savefile_directory", "/drive/saves");
         expect_key("savestate_directory", "/mine");

         /* pulled out since the config was loaded */
         fe_plugged = false;
         fe_notices = 0;
         strlcpy(g_defaults.dirs[DEFAULT_DIR_SRAM], "/else", sizeof(fe_dirs[0]));
         config_dirs_away_check();
         expect(fe_notices == 1 && !strcmp(fe_dirs[RARCH_DIR_SAVEFILE], "/else")
               && !strcmp(fe_dirs[RARCH_DIR_SAVESTATE], "/mine"),
               "a folder that went is used");
         config_dirs_away_get(&saves, &states);
         expect(saves && !states, "the folder that went is not told apart");
         expect(config_save_file("minimal.cfg"), "the save with a folder gone failed");
         expect_key("savefile_directory", "/drive/saves");
         fe_plugged = true;
         config_dirs_away_check();
         expect(!strcmp(fe_dirs[RARCH_DIR_SAVEFILE], "/drive/saves"),
               "a folder that went and is back is not used");
      }
   }

   retroarch_config_deinit();
   if (fails)
      return 1;
   printf("[pass] minimal_save_test\n");
   return 0;
}
