/* The menu tints a setting that differs from the global configuration
 * or from the defaults, as menu_changed_setting_source picks. Each
 * source compares against its own baseline, and a path that a save and
 * a load rewrote without changing it is not tinted. */
#include "../../../configuration.c"
#include "../../../gfx/video_views.c"
#include "../../../libretro-common/compat/compat_strl.c"
#include "../../../libretro-common/file/config_file.c"
#include "../../../libretro-common/string/rstrtod.c"

#include <stdio.h>

/* The row names, as intl/msg_hash_us.c lays them out */
#define MSG_HASH_LBL_ROW(Id, str) str,
const struct msg_hash_us_lbl_blob_s msg_hash_us_lbl_blob =
{
#include "../../../intl/msg_hash_lbl_rows.h"
};
#undef MSG_HASH_LBL_ROW

struct defaults g_defaults;
void RARCH_ERR(const char *fmt, ...) { (void)fmt; }

bool *audio_get_bool_ptr(enum audio_action action)
{
   static bool values[2];
   (void)action;
   return values;
}
bool *video_driver_get_threaded(void)
{
   static bool value;
   return &value;
}
void video_driver_set_threaded(bool val) { (void)val; }
void audio_set_float(enum audio_action action, float val) { (void)action; (void)val; }
const char *config_get_default_ui_companion(void) { return "null"; }
void dir_clear(enum rarch_dir_type type) { (void)type; }
void dir_set(enum rarch_dir_type type, const char *path) { (void)type; (void)path; }
bool path_set(enum rarch_path_type type, const char *path) { (void)type; (void)path; return true; }
size_t fill_pathname_expand_special(char *out, const char *in, size_t size)
{ return strlcpy(out, in, size); }
size_t fill_pathname_join(char *out, const char *dir, const char *path, size_t size)
{
   /* Alias-safe like the real helper: @out may be @dir. */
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
void input_config_reset_binds(void) { }
void input_config_forget_controllers(void) { }
void input_config_set_device(unsigned port, unsigned id) { (void)port; (void)id; }
void input_remapping_deinit(bool save) { (void)save; }
void input_remapping_set_defaults(bool clear) { (void)clear; }
void input_remapping_defaults_into(struct settings *settings) { (void)settings; }
bool path_is_directory(const char *path) { (void)path; return false; }
bool path_mkdir(const char *dir) { (void)dir; return true; }
recording_state_t *recording_state_get_ptr(void)
{ static recording_state_t st; return &st; }
bool retroarch_ctl(enum rarch_ctl_state state, void *data)
{ (void)state; (void)data; return false; }
bool retroarch_override_setting_is_set(enum rarch_override_setting enum_idx, void *data)
{ (void)enum_idx; (void)data; return false; }
uint32_t retroarch_get_flags(void) { return 0; }

char *dir_get_ptr(enum rarch_dir_type type)
{
   static char dirs[8][DIR_MAX_LENGTH];
   return dirs[(unsigned)type % ARRAY_SIZE(dirs)];
}
const char *path_get(enum rarch_path_type type) { (void)type; return ""; }
bool path_get_mtime(const char *path, int64_t *mtime)
{ (void)path; (void)mtime; return false; }
size_t fill_pathname_join_delim(char *s, const char *dir, const char *path,
      const char delim, size_t len)
{ (void)delim; return fill_pathname_join(s, dir, path, len); }

/* Binds: a button is a plain number here */
static struct retro_keybind binds[MAX_USERS][RARCH_BIND_LIST_END];
struct retro_keybind *input_config_binds[MAX_USERS];
bool input_config_parse_joykey(const char *s, uint16_t *joykey)
{ *joykey = (uint16_t)atoi(s); return true; }
bool input_config_parse_joyaxis(const char *s, uint32_t *joyaxis)
{ (void)s; (void)joyaxis; return false; }
enum retro_key input_config_translate_str_to_rk(const char *str, size_t len)
{ (void)str; (void)len; return RETROK_UNKNOWN; }

static unsigned failures;

static void expect(const char *what, bool got, bool want)
{
   if (got == want)
      return;
   printf("FAIL: %s: %s\n", what, got ? "differs" : "does not differ");
   failures++;
}

/* A setting the source has nothing for counts as a failure: every one
 * compared here is in both baselines */
static bool differs_from(const rarch_setting_t *setting, int source)
{
   bool differs = false;
   if (!config_baseline_compare_setting(config_get_ptr(), setting,
            source, &differs))
   {
      printf("FAIL: source %d has no value to compare with\n", source);
      failures++;
   }
   return differs;
}

/* Whether the button of @user's bind @id differs from the file's */
static bool bind_differs(unsigned user, unsigned id)
{
   rarch_setting_t setting;
   memset(&setting, 0, sizeof(setting));
   setting.type         = ST_BIND;
   setting.index_offset = user;
   setting.detail.bind_type    = MENU_SETTINGS_BIND_BEGIN + id;
   return differs_from(&setting, MENU_CHANGED_SETTING_SOURCE_CONFIG);
}

/* What the loader reads a user's binds with */
static void bind_keys(void)
{
   char key[64];
   bool names = true;
   uint32_t named;
   size_t len;
   struct retro_keybind bind;
   struct input_bind_label got = { NULL, NULL };
   config_file_t *conf         = config_file_new_alloc();
   if (!conf)
      exit(2);
   config_set_string(conf, "input_player10_a_btn", "3");
   config_set_string(conf, "input_player17_a_btn", "4");
   config_set_string(conf, "video_label", "x");
   named = input_config_users_named(conf, &names);
   expect("users named, the first and the tenth", named != 0x201, false);
   expect("a bind name in a file without one", names, false);
   config_set_string(conf, "input_player10_a_btn_label", "Cross");
   input_config_users_named(conf, &names);
   expect("a bind name in a file with one", names, true);

   key[0] = '!';
   len = input_config_bind_key(key, sizeof("input_player10_a_axis_label") - 1,
         9, RETRO_DEVICE_ID_JOYPAD_A);
   expect("short key buffer left untouched", len || key[0] != '!', false);
   len = input_config_bind_key(key, sizeof("input_player10_a_axis_label"),
         9, RETRO_DEVICE_ID_JOYPAD_A);
   expect("room for longest suffix", len != sizeof("input_player10_a") - 1, false);

   memset(&bind, 0, sizeof(bind));
   len = input_config_bind_key(key, sizeof(key), 9,
         RETRO_DEVICE_ID_JOYPAD_A);
   expect("key of the tenth user's bind",
         !string_is_equal(key, "input_player10_a"), false);
   input_config_read_bind(conf, key, len, sizeof(key), &bind, &got);
   expect("button of the tenth user's bind", bind.joykey != 3, false);
   expect("name of that button",
         !got.joykey || !string_is_equal(got.joykey, "Cross"), false);
   expect("name of its axis", got.joyaxis != NULL, false);
   free(got.joykey);

   len = input_config_bind_key(key, sizeof(key), 0, RARCH_MENU_TOGGLE);
   expect("key of a hotkey",
         !len || !string_is_equal(key, "input_menu_toggle"), false);
   expect("hotkey of a later user",
         input_config_bind_key(key, sizeof(key), 1, RARCH_MENU_TOGGLE) != 0,
         false);
   config_file_free(conf);
}

static void path_case(const char *what, char *field, size_t size,
      const char *value, bool want)
{
   rarch_setting_t setting;
   char was[PATH_MAX_LENGTH];
   memset(&setting, 0, sizeof(setting));
   setting.type                = ST_STRING;
   setting.size                = (uint32_t)size;
   setting.value.target.string = field;
   strlcpy(was, field, sizeof(was));
   strlcpy(field, value, size);
   expect(what, differs_from(&setting, MENU_CHANGED_SETTING_SOURCE_DEFAULT),
         want);
   strlcpy(field, was, size);
}

/* The values a config may hold for Save File Compression are taken as the
 * loader takes them, so none is tinted once loaded */
static void compression_values(settings_t *st)
{
   static const struct
   {
      const char *value;
      unsigned mode;
   } cases[] = {
      { "true",  SAVE_FILE_COMPRESSION_STANDARD },
      { "false", SAVE_FILE_COMPRESSION_OFF },
      { "1",     1 },
      { "99",    SAVE_FILE_COMPRESSION_LAST - 1 },
      { "-1",    SAVE_FILE_COMPRESSION_OFF }
   };
   unsigned i;
   rarch_setting_t setting;

   memset(&setting, 0, sizeof(setting));
   setting.type                          = ST_UINT;
   setting.value.target.unsigned_integer = &st->uints.save_file_compression;
   for (i = 0; i < ARRAY_SIZE(cases); i++)
   {
      char what[64];
      config_file_t *conf = config_file_new_alloc();
      if (!conf)
         exit(2);
      config_set_string(conf, "save_file_compression", cases[i].value);
      config_baseline_update(conf);
      config_file_free(conf);
      st->uints.save_file_compression = cases[i].mode;
      snprintf(what, sizeof(what), "save_file_compression \"%s\", loaded",
            cases[i].value);
      expect(what, differs_from(&setting,
               MENU_CHANGED_SETTING_SOURCE_CONFIG), false);
   }
}

int main(void)
{
   settings_t *st;
   config_file_t *conf;
   rarch_setting_t setting;
   char url[PATH_MAX_LENGTH];
   size_t len;
   unsigned i;
   bool differs = false;

   for (i = 0; i < MAX_USERS; i++)
   {
      RETRO_KEYBIND_SET_VALID(&binds[i][RETRO_DEVICE_ID_JOYPAD_A], true);
      binds[i][RETRO_DEVICE_ID_JOYPAD_A].joykey = 1;
      input_config_binds[i]                     = binds[i];
   }
   retroarch_config_init();
   st = config_get_ptr();
   if (!st)
      return 2;
   config_set_defaults(st);
   strlcpy(st->paths.network_buildbot_assets_url, "http://host/assets/",
         sizeof(st->paths.network_buildbot_assets_url));

   memset(&setting, 0, sizeof(setting));
   setting.type                 = ST_BOOL;
   setting.value.target.boolean = &st->bools.video_vsync;
   st->bools.video_vsync        = true;

   /* Nothing taken yet: nothing to tint by, and no slot is touched */
   if (     config_baseline_compare_setting(st, &setting,
               MENU_CHANGED_SETTING_SOURCE_CONFIG, &differs)
         || config_baseline_compare_setting(st, &setting,
               MENU_CHANGED_SETTING_SOURCE_DEFAULT, &differs))
   {
      printf("FAIL: compared before a baseline was taken\n");
      failures++;
   }

   /* Default on, off in the file */
   config_baseline_capture_defaults();
   if (!(conf = config_file_new_alloc()))
      return 2;
   config_set_string(conf, "video_vsync", "false");
   config_set_string(conf, "app_icon", "flat");
   config_set_string(conf, "input_player1_a_btn", "7");
   config_set_string(conf, "input_player16_a_btn", "9");
   config_baseline_update(conf);
   config_file_free(conf);

   expect("default value, default source",
         differs_from(&setting, MENU_CHANGED_SETTING_SOURCE_DEFAULT), false);
   expect("default value, config source",
         differs_from(&setting, MENU_CHANGED_SETTING_SOURCE_CONFIG), true);
   st->bools.video_vsync = false;
   expect("saved value, default source",
         differs_from(&setting, MENU_CHANGED_SETTING_SOURCE_DEFAULT), true);
   expect("saved value, config source",
         differs_from(&setting, MENU_CHANGED_SETTING_SOURCE_CONFIG), false);

   /* The first and the last user the file names, and one it does not */
   expect("bind of user 1",
         bind_differs(0, RETRO_DEVICE_ID_JOYPAD_A), true);
   expect("bind of a user not in the file",
         bind_differs(1, RETRO_DEVICE_ID_JOYPAD_A), false);
   expect("bind of user 16",
         bind_differs(MAX_USERS - 1, RETRO_DEVICE_ID_JOYPAD_A), true);
   binds[0][RETRO_DEVICE_ID_JOYPAD_A].joykey             = 7;
   binds[MAX_USERS - 1][RETRO_DEVICE_ID_JOYPAD_A].joykey = 9;
   expect("bind of user 1 as saved",
         bind_differs(0, RETRO_DEVICE_ID_JOYPAD_A), false);
   expect("bind of user 16 as saved",
         bind_differs(MAX_USERS - 1, RETRO_DEVICE_ID_JOYPAD_A), false);

   bind_keys();

   /* A hand-edited value outside the range tints nothing */
   if (     config_baseline_compare_setting(st, &setting, -1, &differs)
         || config_baseline_compare_setting(st, &setting,
               MENU_CHANGED_SETTING_SOURCE_LAST, &differs))
   {
      printf("FAIL: an unknown source was compared\n");
      failures++;
   }

   /* What a save and a load do to a path is not a change */
   strlcpy(url, st->paths.network_buildbot_assets_url, sizeof(url));
   len = strlen(url);
   path_case("url as it was", st->paths.network_buildbot_assets_url,
         sizeof(st->paths.network_buildbot_assets_url), url, false);
   url[len - 1] = '\0';
   path_case("url without its separator",
         st->paths.network_buildbot_assets_url,
         sizeof(st->paths.network_buildbot_assets_url), url, false);
   url[len - 2] = '\0';
   path_case("url cut by two", st->paths.network_buildbot_assets_url,
         sizeof(st->paths.network_buildbot_assets_url), url, true);
   path_case("empty path read back", st->paths.app_icon,
         sizeof(st->paths.app_icon), "default", false);
   path_case("icon picked", st->paths.app_icon,
         sizeof(st->paths.app_icon), "flat", true);

   /* A string the file has comes from it, one it has not from the
    * defaults */
   setting.type                = ST_STRING;
   setting.size                = sizeof(st->paths.app_icon);
   setting.value.target.string = st->paths.app_icon;
   expect("icon not as saved",
         differs_from(&setting, MENU_CHANGED_SETTING_SOURCE_CONFIG), true);
   strlcpy(st->paths.app_icon, "flat", sizeof(st->paths.app_icon));
   expect("icon as saved",
         differs_from(&setting, MENU_CHANGED_SETTING_SOURCE_CONFIG), false);
   setting.size                = sizeof(st->paths.network_buildbot_assets_url);
   setting.value.target.string = st->paths.network_buildbot_assets_url;
   expect("url the file leaves alone",
         differs_from(&setting, MENU_CHANGED_SETTING_SOURCE_CONFIG), false);
   strlcpy(st->paths.network_buildbot_assets_url, "http://other/",
         sizeof(st->paths.network_buildbot_assets_url));
   expect("url changed since",
         differs_from(&setting, MENU_CHANGED_SETTING_SOURCE_CONFIG), true);

   compression_values(st);

   retroarch_config_deinit();
   if (failures)
      return 1;
   printf("baseline source: config and defaults compared as picked\n");
   return 0;
}
