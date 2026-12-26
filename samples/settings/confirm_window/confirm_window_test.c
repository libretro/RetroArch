/* confirm_window: a value outside the menu's range, written by hand or
 * by another frontend, is brought into it when the config is loaded. */
#include "../../../configuration.c"
#include "../../../gfx/video_screen_prefs.c"
#include "../../../libretro-common/compat/fopen_utf8.c"
#include "../../../libretro-common/compat/compat_strl.c"
#include "../../../libretro-common/compat/compat_strcasestr.c"
#include "../../../libretro-common/compat/compat_posix_string.c"
#include "../../../libretro-common/encodings/encoding_utf.c"
#include "../../../libretro-common/file/file_path.c"
#include "../../../libretro-common/file/file_path_io.c"
#include "../../../libretro-common/file/config_file.c"
#include "../../../libretro-common/file/config_file_io.c"
#include "../../../libretro-common/lists/string_list.c"
#include "../../../libretro-common/streams/file_stream.c"
#include "../../../libretro-common/string/rstrtod.c"
#include "../../../libretro-common/vfs/vfs_implementation.c"
#include "../../../libretro-common/time/rtime.c"

#include <stdio.h>

#define TEST_CFG "confirm_window_test.cfg"

struct defaults g_defaults;
void RARCH_ERR(const char *fmt, ...) { (void)fmt; }
recording_state_t *recording_state_get_ptr(void)
{
   static recording_state_t st;
   return &st;
}
char *dir_get_ptr(enum rarch_dir_type type)
{
   static char dir[PATH_MAX_LENGTH];
   (void)type;
   return dir;
}

/* What config_load_file() calls outside configuration.c */
static char test_paths[RARCH_PATH_CONFIG_DEFAULT + 1][PATH_MAX_LENGTH];
static runloop_state_t test_runloop;
static bool test_bool;
retro_atomic_int_t input_binds_generation;
bool path_set(enum rarch_path_type type, const char *path)
{
   strlcpy(test_paths[type], path, sizeof(test_paths[type]));
   return true;
}
const char *path_get(enum rarch_path_type type) { return test_paths[type]; }
bool path_is_empty(enum rarch_path_type type) { return !*test_paths[type]; }
runloop_state_t *runloop_state_get_ptr(void) { return &test_runloop; }
uint32_t retroarch_get_flags(void) { return 0; }
bool retroarch_override_setting_is_set(enum rarch_override_setting s,
      void *data) { return false; }
bool retroarch_ctl(enum rarch_ctl_state state, void *data) { return false; }
bool *audio_get_bool_ptr(enum audio_action action) { return &test_bool; }
bool *video_driver_get_threaded(void) { return &test_bool; }
void audio_set_float(enum audio_action action, float val) { }
void config_read_keybinds_conf(void *data) { }
void core_session_names(void) { }
void dir_set(enum rarch_dir_type type, const char *path) { }
bool fill_pathname_application_data(char *s, size_t len) { return false; }
enum retro_language frontend_driver_get_user_language(void)
{
   return RETRO_LANGUAGE_ENGLISH;
}
bool frontend_driver_has_gamemode(void) { return false; }
bool frontend_driver_set_gamemode(bool on) { return false; }
bool frontend_driver_set_power_plan(bool on, bool idle_disable) { return true; }
void frontend_driver_set_sustained_performance_mode(bool on) { }
void input_binds_kept_invalidate(void) { }
bool input_config_sanitize_joypad_indices(void) { return false; }
void input_driver_deadzones_refresh(void) { }
void input_plays_as_read(void *conf) { }
void input_plays_as_merge(void *conf) { }
void input_plays_as_hand_out(void) { }
void msg_hash_set_uint(enum msg_hash_action type, unsigned val) { }
void RARCH_LOG(const char *fmt, ...) { }
void RARCH_WARN(const char *fmt, ...) { }
void recording_driver_update_streaming_url(void) { }
void verbosity_enable(void) { }
void verbosity_disable(void) { }
void verbosity_set_log_level(unsigned level) { }
void video_views_xr_reset(video_screen_xr_t *screens, unsigned count) { }
void video_views_xr_normalize(video_screen_xr_t *screen) { }

static settings_t settings;
static int failures = 0;

#define CHECK(c) do { if (!(c)) { \
   printf("FAIL %s:%d: %s\n", __func__, __LINE__, #c); failures++; } } while (0)

/* confirm_window as config_load_file() leaves it for this value */
static unsigned load_window(const char *value)
{
   char text[64];
   snprintf(text, sizeof(text), "confirm_window = \"%s\"\n", value);
   CHECK(filestream_write_file(TEST_CFG, text, strlen(text)));
   settings.uints.confirm_window = DEFAULT_CONFIRM_WINDOW;
   CHECK(config_load_file(TEST_CFG, &settings));
   return settings.uints.confirm_window;
}

int main(void)
{
   /* 0 would never see a second press: the hotkeys would never fire */
   CHECK(load_window("0")     == MINIMUM_CONFIRM_WINDOW);
   CHECK(load_window("100")   == MINIMUM_CONFIRM_WINDOW);
   CHECK(load_window("1000")  == 1000);
   CHECK(load_window("20000") == MAXIMUM_CONFIRM_WINDOW);
   filestream_delete(TEST_CFG);
   if (failures)
   {
      printf("confirm_window: FAIL (%d failures)\n", failures);
      return 1;
   }
   printf("confirm_window: PASS (0 failures)\n");
   return 0;
}
