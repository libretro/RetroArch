/* Exercises indexed XR settings and the screens' own windows through
 * shipping configuration and video objects. */
/* HAVE_XCB and the like are config.h's, not the command line's */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <math.h>

#include <compat/strl.h>
#include <file/config_file.h>
#include <file/file_path.h>
#include <streams/file_stream.h>
#include <time/rtime.h>
#include <features/features_cpu.h>
#include <string/stdstring.h>
#include <retro_timers.h>

#include "../../../configuration.h"
#include "../../../configuration_baseline.h"
#include "../../../config.def.h"
#include "../../../verbosity.h"
#include "../../../gfx/video_windows.h"
#include "../../../retroarch.h"
#include "../../../runloop.h"
#include "../../../core_session.h"
#include "../../../paths.h"
#include "../../../frontend/frontend_driver.h"
#include "../../../menu/menu_setting.h"
#include "../../../menu/menu_driver.h"
#include "../../../menu/menu_displaylist.h"
#include "../../../menu/menu_cbs.h"
#include "../../../gfx/video_driver.h"
#include "../../../gfx/video_thread_wrapper.h"
#include "../../../gfx/video_screen_images.h"
#ifdef HAVE_GFX_WIDGETS
#include "../../../gfx/gfx_display.h"
#include "../../../gfx/gfx_widgets.h"
#endif
#ifdef HAVE_VULKAN
#include "../../../gfx/common/vulkan_common.h"
#endif
#include "../../../input/input_driver.h"
#include "../../../input/input_defines.h"
#include "../../../input/input_keymaps.h"
#include "../../../input/input_remapping.h"
#include "../../../tasks/tasks_internal.h"
#include "../../../ui/ui_companion_driver.h"
#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#include <retro_atomic.h>
#endif

#ifdef HAVE_X11
#include <dynamic/dylib.h>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/resource.h>
#include <X11/Xatom.h>
#ifdef HAVE_XINERAMA
#include <X11/extensions/Xinerama.h>
#endif

#include "../../../gfx/common/x11_common.h"
#ifdef HAVE_XINERAMA
#include "../../../gfx/common/xinerama_common.h"
#endif
#include "../../../gfx/common/x11_monitors.h"
#include "../../../gfx/common/dbus_common.h"
#ifdef HAVE_XRANDR
#include <X11/extensions/Xrandr.h>
#endif
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
#define NATIVE_GLX
#include <GL/glx.h>
#endif
#endif

#ifdef HAVE_WAYLAND
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>
#include "../../../gfx/common/wayland_common.h"
#endif

#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
#define NATIVE_WIN32
#include "../../../gfx/common/win32_common.h"
#include "../../../ui/ui_companion_driver.h"
#include <queues/task_queue.h>
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
#define NATIVE_WGL
#endif
#endif

#if defined(HAVE_SDL3) || defined(HAVE_SDL2)
#define NATIVE_SDL
#ifndef SDL_MAIN_HANDLED
#define SDL_MAIN_HANDLED
#endif
#ifndef HAVE_LIBDECOR_H
#define NATIVE_NO_LIBDECOR
#endif
#ifdef HAVE_SDL3
#include "../../../gfx/common/sdl3_common.h"
#else
#include "../../../gfx/common/sdl2_common.h"
#include "SDL_syswm.h"
#endif
/* SDL 2's SDL_config.h has its own build's HAVE_LIBDECOR_H */
#ifdef NATIVE_NO_LIBDECOR
#undef HAVE_LIBDECOR_H
#endif
#endif

#if defined(HAVE_X11) || defined(HAVE_WAYLAND) || defined(NATIVE_WIN32) \
   || defined(NATIVE_SDL)
#define NATIVE_WINDOWS
#if defined(HAVE_EGL) && !defined(HAVE_DYNAMIC_EGL)
#define NATIVE_EGL
#include <EGL/egl.h>
#endif
#endif

static unsigned failures;
static char fixture_path[2048];
static char saved_path[2048];
static char override_path[2048];
static char generated_path[2048];

#define CHECK(condition) \
   do { \
      if (!(condition)) \
      { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
         failures++; \
      } \
   } while (0)

static video_views_layout_settings_t window_test_settings;
/* The map and the placement count the driver was handed */
static video_views_map_t window_test_seen_views;
static unsigned window_test_seen_placed;
static video_views_layout_t window_test_seen_layout;
/* Game Screen 2's headset placement the driver was handed */
static video_screen_xr_t window_test_seen_xr;

static bool window_test_saved_images;

static uint32_t screens_test_dsi_pixels[48 * 32];

static char images_test_untouched;

static struct retro_video_screen_image images_test_image;
static unsigned images_test_screen_flags;   /* screen 2's */
/* The core's screens_left_out, a marker before each map */
static unsigned images_test_left_out;

/* The stand-in's textures: handles from 101, and what the last load or
 * update was given */
static unsigned images_test_loads;
static unsigned images_test_updates;
static unsigned images_test_unloads;
static bool images_test_load_fails;
/* The order of the loads, unloads and the driver's free: the count of
 * these calls at the last of each */
static unsigned images_test_seq;
static unsigned images_test_load_at;
static unsigned images_test_unload_at;
static unsigned images_test_free_at;
static uintptr_t images_test_next_tex;
static uintptr_t images_test_updated;
static uintptr_t images_test_unloaded;
static const void *images_test_pixels;
static unsigned images_test_width;
static unsigned images_test_height;
static bool images_test_rgba;
static uint32_t images_test_words[48 * 32];

#if defined(HAVE_DYNAMIC) && defined(HAVE_RUNAHEAD) && !defined(_WIN32)
static struct retro_video_screen_buffer images_test_second_lend;
static unsigned images_test_second_unloads;
static bool images_test_second_held;
#endif

static char layer_test_log_path[2048];

static unsigned layer_test_blend = RETRO_VIDEO_SCREEN_BLEND_MULTIPLY;

static unsigned upright_test_rotation;

/* Two monitors, RetroArch's first, in place of the list a test found */
static video_window_display_t screens_test_kept[VIDEO_WINDOW_DISPLAYS_MAX];
static unsigned screens_test_kept_count;

/* $CONFIG for the per-core screen files, under the fixture dir */
static char screens_config_dir[2048];
static char screens_kept_config_dir[PATH_MAX_LENGTH];

/* The table's fixture presets, in the output dir */
static char screens_preset_dir[PATH_MAX_LENGTH];

/* Screen 1's window as a context keeps it, for the geometry below */
static video_window_common_t screens_test_window;
static video_window_native_t screens_test_native;

#ifdef HAVE_COMPANION_WIMP
/* A desktop companion's combo box for a screen row: as Qt's do, it shows
 * the row's value when it paints, and writes it when that is not what it
 * showed */
typedef struct screens_test_combo
{
   rarch_setting_t *row;
   char text[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
   unsigned value;
   unsigned bit;
} screens_test_combo_t;

static screens_test_combo_t screens_test_combos[8];
static unsigned screens_test_combos_count;
#endif

/* The table's fixture presets in the shader directory, run as a slang
 * driver runs them, Video Shaders on */
static char screens_saved_shader_dir[PATH_MAX_LENGTH];
static unsigned screens_saved_presets;
static bool screens_saved_shader_enable;

#ifdef HAVE_THREADS
static const struct video_shader *screens_seen_preset;
static int screens_seen_gen;
#endif

/* The newest list, copied as a test keeps it across publishes */
static unsigned window_test_displays(video_window_display_t *out,
      unsigned capacity)
{
   unsigned count;
   const video_window_display_t *list =
      video_driver_borrow_window_displays(&count);
   if (count > capacity)
      count = capacity;
   if (count)
      memcpy(out, list, count * sizeof(*out));
   return count;
}

static void write_config(const char *path, const char *text)
{
   CHECK(filestream_write_file(path, text, strlen(text)));
}

static void load_fixture(const char *text)
{
   write_config(fixture_path, text);
   path_clear(RARCH_PATH_CONFIG_OVERRIDE);
   path_clear(RARCH_PATH_CONFIG_APPEND);
   path_set(RARCH_PATH_CONFIG, fixture_path);
   config_load();
}

static void test_window_config(void)
{
   static const char *fields[] = {"mode", "x", "y", "width", "height", "pos_set", "monitor", "fullscreen"};
   static rarch_system_info_t system_info;
   settings_t *settings = config_get_ptr();
   config_file_t *conf;
   unsigned i, j, minimal;
   int value;
   bool flag;
   char text[64];
   memset(&system_info, 0, sizeof(system_info));
   system_info.info.library_name = "video_screens_test";
   load_fixture("");
   CHECK(!settings->bools.video_windows_enable);
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      CHECK(!settings->arrays.video_screen_display[i][0]);
      CHECK(settings->uints.video_screen_window_dims[i] == 0);
      CHECK(settings->uints.video_screen_window_pos[i] == 0);
      CHECK(!settings->bools.video_screen_window_fullscreen[i]);
      CHECK(!settings->bools.video_screen_window_pos_set[i]);
   }
   settings->bools.config_save_minimal = true;
   CHECK(config_save_file(saved_path));
   conf = config_file_new_from_path_to_string(saved_path);
   CHECK(conf != NULL);
   if (conf)
   {
      char key[64];
      CHECK(config_get_entry(conf, "video_windows_enable") == NULL);
      for (i = 1; i <= RETRO_VIDEO_VIEWS_MAX; i++)
         for (j = 0; j < sizeof(fields) / sizeof(fields[0]); j++)
         {
            snprintf(key, sizeof(key), "video_screen%u_window_%s", i, fields[j]);
            CHECK(config_get_entry(conf, key) == NULL);
         }
      config_file_free(conf);
   }
   for (minimal = 0; minimal < 2; minimal++)
   {
      load_fixture("video_windows_enable = \"true\"\n"
            "video_screen1_window_mode = \"2\"\n"
            "video_screen2_window_mode = \"2\"\n"
            "video_screen2_window_x = \"-1200\"\n"
            "video_screen2_window_y = \"-30\"\n"
            "video_screen2_window_width = \"640\"\n"
            "video_screen2_window_height = \"480\"\n"
            "video_screen2_window_pos_set = \"true\"\n"
            "video_screen2_window_monitor = \"3\"\n"
            "video_screen2_window_fullscreen = \"true\"\n"
            "video_screen8_window_mode = \"0\"\n");
      CHECK(settings->bools.video_windows_enable);
      CHECK(string_is_equal(settings->arrays.video_screen_display[0],
               VIDEO_WINDOW_DISPLAY_OFF));
      CHECK(string_is_equal(settings->arrays.video_screen_display[1],
               VIDEO_WINDOW_DISPLAY_OFF));
      CHECK(settings->uints.video_screen_window_pos[1] == VIDEO_POS_PACK(-1200, -30));
      settings->bools.config_save_minimal = minimal != 0;
      write_config(saved_path, "video_screen2_window_monitor = \"3\"\n");
      CHECK(config_save_file(saved_path));
      conf = config_file_new_from_path_to_string(saved_path);
      CHECK(conf != NULL);
      if (conf)
      {
         CHECK(config_get_entry(conf, "video_screen2_window_monitor") == NULL);
         config_file_free(conf);
      }
      path_set(RARCH_PATH_CONFIG, saved_path);
      config_load();
      CHECK(settings->uints.video_screen_window_pos[1] == VIDEO_POS_PACK(-1200, -30));
      CHECK(settings->uints.video_screen_window_dims[1] == VIDEO_SCALE_PACK(640, 480));
      CHECK(settings->bools.video_screen_window_fullscreen[1]);
      CHECK(settings->bools.video_screen_window_pos_set[1]);
      CHECK(string_is_equal(settings->arrays.video_screen_display[1],
               VIDEO_WINDOW_DISPLAY_OFF));
      CHECK(string_is_equal(settings->arrays.video_screen_display[7],
               VIDEO_WINDOW_DISPLAY_MAIN));
      write_config(override_path, "video_windows_enable = \"false\"\n"
            "video_screen2_display = \"\"\n"
            "video_screen2_window_x = \"0\"\n"
            "video_screen2_window_y = \"0\"\n"
            "video_screen2_window_width = \"800\"\n"
            "video_screen2_window_height = \"600\"\n"
            "video_screen2_window_pos_set = \"false\"\n"
            "video_screen2_window_monitor = \"0\"\n"
            "video_screen2_window_fullscreen = \"false\"\n");
      CHECK(config_load_override_file(override_path));
      CHECK(!settings->bools.video_windows_enable);
      CHECK(!settings->arrays.video_screen_display[1][0]);
      CHECK(settings->uints.video_screen_window_pos[1] == VIDEO_POS_PACK(0, 0));
      CHECK(settings->uints.video_screen_window_dims[1] == VIDEO_SCALE_PACK(800, 600));
      CHECK(!settings->bools.video_screen_window_pos_set[1]);
      path_set(RARCH_PATH_BASENAME, "window_game.rom");
      CHECK(config_save_overrides(OVERRIDE_GAME, &system_info, false, NULL) == 1);
      strlcpy(generated_path, path_get(RARCH_PATH_CONFIG_OVERRIDE), sizeof(generated_path));
      conf = config_file_new_from_path_to_string(generated_path);
      CHECK(conf != NULL);
      if (conf)
      {
         CHECK(config_get_int(conf, "video_screen2_window_x", &value) && value == 0);
         CHECK(config_get_int(conf, "video_screen2_window_width", &value) && value == 800);
         CHECK(config_get_entry(conf, "video_screen2_window_monitor") == NULL);
         CHECK(config_get_bool(conf, "video_screen2_window_pos_set", &flag) && !flag);
         CHECK(config_get_array(conf, "video_screen2_display", text, sizeof(text))
               && !text[0]);
         CHECK(config_get_entry(conf, "video_screen2_window_mode") == NULL);
         CHECK(config_get_bool(conf, "video_windows_enable", &flag) && !flag);
         config_file_free(conf);
      }
      CHECK(config_unload_override());
      CHECK(settings->bools.video_windows_enable);
      CHECK(string_is_equal(settings->arrays.video_screen_display[1],
               VIDEO_WINDOW_DISPLAY_OFF));
      CHECK(settings->uints.video_screen_window_pos[1] == VIDEO_POS_PACK(-1200, -30));
      CHECK(settings->bools.video_screen_window_pos_set[1]);
      CHECK(config_load_override_file(generated_path));
      CHECK(settings->uints.video_screen_window_pos[1] == VIDEO_POS_PACK(0, 0));
      CHECK(!settings->bools.video_screen_window_fullscreen[1]);
      CHECK(!settings->bools.video_screen_window_pos_set[1]);
      CHECK(config_unload_override());
      path_clear(RARCH_PATH_BASENAME);
   }
   load_fixture("video_screen1_window_mode = \"1\"\n"
         "video_screen2_window_mode = \"99\"\n"
         "video_screen2_window_x = \"-32769\"\n"
         "video_screen2_window_y = \"32768\"\n"
         "video_screen2_window_width = \"65536\"\n"
         "video_screen2_window_height = \"1\"\n"
         "video_screen3_window_x = \"-32768\"\n"
         "video_screen3_window_y = \"32767\"\n"
         "video_screen3_window_width = \"65535\"\n"
         "video_screen3_window_height = \"65535\"\n");
   CHECK(!settings->arrays.video_screen_display[0][0]);
   CHECK(!settings->arrays.video_screen_display[1][0]);
   CHECK(settings->uints.video_screen_window_pos[1] == 0);
   CHECK(settings->uints.video_screen_window_dims[1] == 0);
   CHECK(settings->uints.video_screen_window_pos[2] == VIDEO_POS_PACK(-32768, 32767));
   CHECK(settings->uints.video_screen_window_dims[2] == VIDEO_SCALE_PACK(65535, 65535));
}

/* Removing an override takes its file out of the active override list
 * the Overrides menu shows, leaving the ones still applied; the
 * overrides stay active, the settings holding their values until the
 * content closes. */
static void test_override_remove_active(void)
{
   static rarch_system_info_t system_info;
   static char core_cfg[2048];
   static char game_cfg[2048];
   static char active[4200];
   settings_t *settings        = config_get_ptr();
   runloop_state_t *runloop_st = runloop_state_get_ptr();

   memset(&system_info, 0, sizeof(system_info));
   system_info.info.library_name = "video_screens_test";
   load_fixture("");
   path_set(RARCH_PATH_BASENAME, "remove_game.rom");
   settings->bools.video_windows_enable = true;
   CHECK(config_save_overrides(OVERRIDE_CORE, &system_info, false, NULL) == 1);
   strlcpy(core_cfg, path_get(RARCH_PATH_CONFIG_OVERRIDE), sizeof(core_cfg));
   settings->uints.video_screen_window_dims[1] = VIDEO_SCALE_PACK(640, 480);
   CHECK(config_save_overrides(OVERRIDE_GAME, &system_info, false, NULL) == 1);
   strlcpy(game_cfg, path_get(RARCH_PATH_CONFIG_OVERRIDE), sizeof(game_cfg));
   CHECK(!string_is_equal(core_cfg, game_cfg));
   CHECK(path_is_valid(core_cfg) && path_is_valid(game_cfg));

   /* Both applied, as config_load_override() leaves it */
   snprintf(active, sizeof(active), "%s|%s", core_cfg, game_cfg);
   path_set(RARCH_PATH_CONFIG_OVERRIDE, active);
   runloop_st->flags |= RUNLOOP_FLAG_OVERRIDES_ACTIVE;

   config_save_overrides(OVERRIDE_GAME, &system_info, true, NULL);
   CHECK(!path_is_valid(game_cfg));
   CHECK(string_is_equal(path_get(RARCH_PATH_CONFIG_OVERRIDE), core_cfg));
   CHECK(runloop_st->flags & RUNLOOP_FLAG_OVERRIDES_ACTIVE);

   /* A file not in the list leaves it as it is */
   path_set(RARCH_PATH_CONFIG_OVERRIDE, core_cfg);
   settings->uints.video_screen_window_dims[1] = VIDEO_SCALE_PACK(320, 240);
   CHECK(config_save_overrides(OVERRIDE_GAME, &system_info, false, NULL) == 1);
   path_set(RARCH_PATH_CONFIG_OVERRIDE, core_cfg);
   config_save_overrides(OVERRIDE_GAME, &system_info, true, NULL);
   CHECK(string_is_equal(path_get(RARCH_PATH_CONFIG_OVERRIDE), core_cfg));

   /* The first of several: the rest stay, in order */
   snprintf(active, sizeof(active), "%s|%s|%s", core_cfg, game_cfg, game_cfg);
   path_set(RARCH_PATH_CONFIG_OVERRIDE, active);
   config_save_overrides(OVERRIDE_CORE, &system_info, true, NULL);
   CHECK(!path_is_valid(core_cfg));
   snprintf(active, sizeof(active), "%s|%s", game_cfg, game_cfg);
   CHECK(string_is_equal(path_get(RARCH_PATH_CONFIG_OVERRIDE), active));

   /* The only one */
   settings->bools.video_windows_enable = false;
   CHECK(config_save_overrides(OVERRIDE_CORE, &system_info, false, NULL) == 1);
   path_set(RARCH_PATH_CONFIG_OVERRIDE, core_cfg);
   config_save_overrides(OVERRIDE_CORE, &system_info, true, NULL);
   CHECK(path_is_empty(RARCH_PATH_CONFIG_OVERRIDE));
   CHECK(runloop_st->flags & RUNLOOP_FLAG_OVERRIDES_ACTIVE);
   config_save_overrides(OVERRIDE_GAME, &system_info, true, NULL);

   runloop_st->flags &= ~RUNLOOP_FLAG_OVERRIDES_ACTIVE;
   path_clear(RARCH_PATH_BASENAME);
   load_fixture("");
}

static void test_xr_config_roundtrip(void)
{
   settings_t *settings = config_get_ptr();
   unsigned i;
   load_fixture(
         "video_screen1_xr_x = \"1.5\"\n"
         "video_screen1_xr_y = \"-2\"\n"
         "video_screen1_xr_z = \"3\"\n"
         "video_screen1_xr_yaw = \"90\"\n"
         "video_screen1_xr_pitch = \"-45\"\n"
         "video_screen1_xr_roll = \"180\"\n"
         "video_screen1_xr_scale = \"2\"\n"
         "video_screen1_xr_visible = \"false\"\n"
         "video_screen2_xr_x = \"0.25\"\n"
         "video_screen8_xr_y = \"4\"\n"
         "video_screen8_xr_yaw = \"-30\"\n");
   CHECK(settings->floats.video_screen_xr_x[0] == 1.5f);
   CHECK(settings->floats.video_screen_xr_x[1] == 0.25f);
   CHECK(settings->floats.video_screen_xr_scale[7] == 1.0f);
   CHECK(settings->bools.video_screen_xr_visible[7]);
   settings->bools.config_save_minimal = false;
   CHECK(config_save_file(saved_path));
   path_set(RARCH_PATH_CONFIG, saved_path);
   config_load();
   CHECK(settings->floats.video_screen_xr_x[0] == 1.5f);
   CHECK(settings->floats.video_screen_xr_y[0] == -2.0f);
   CHECK(settings->floats.video_screen_xr_z[0] == 3.0f);
   CHECK(settings->floats.video_screen_xr_yaw[0] == 90.0f);
   CHECK(settings->floats.video_screen_xr_pitch[0] == -45.0f);
   CHECK(settings->floats.video_screen_xr_roll[0] == 180.0f);
   CHECK(settings->floats.video_screen_xr_scale[0] == 2.0f);
   CHECK(!settings->bools.video_screen_xr_visible[0]);
   CHECK(settings->floats.video_screen_xr_y[7] == 4.0f);
   CHECK(settings->floats.video_screen_xr_yaw[7] == -30.0f);
   config_reset_video_screen_xr(settings, 0, 1);
   CHECK(settings->floats.video_screen_xr_x[1] == 0.25f);
   CHECK(settings->floats.video_screen_xr_x[0] == 0.0f);
   CHECK(settings->floats.video_screen_xr_scale[7] == 1.0f);
   CHECK(settings->bools.video_screen_xr_visible[7]);
   settings->floats.video_screen_xr_x[0] = 3.0f;
   config_reset_video_screen_xr(settings, 1, 1);
   CHECK(settings->floats.video_screen_xr_x[1] == 0.0f);
   CHECK(settings->floats.video_screen_xr_x[0] == 3.0f);
   config_reset_video_screen_xr(settings, RETRO_VIDEO_VIEWS_MAX, UINT_MAX);
   CHECK(settings->floats.video_screen_xr_y[7] == 4.0f);
   config_reset_video_screen_xr(settings, 7, UINT_MAX);
   CHECK(settings->floats.video_screen_xr_y[7] == 0.0f);
   CHECK(settings->floats.video_screen_xr_x[0] == 3.0f);
   config_reset_video_screen_xr(settings, 0, RETRO_VIDEO_VIEWS_MAX);
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      CHECK(settings->floats.video_screen_xr_x[i] == 0.0f);
      CHECK(settings->floats.video_screen_xr_y[i] == 0.0f);
      CHECK(settings->floats.video_screen_xr_z[i] == 0.0f);
      CHECK(settings->floats.video_screen_xr_yaw[i] == 0.0f);
      CHECK(settings->floats.video_screen_xr_pitch[i] == 0.0f);
      CHECK(settings->floats.video_screen_xr_roll[i] == 0.0f);
      CHECK(settings->floats.video_screen_xr_scale[i] == 1.0f);
      CHECK(settings->bools.video_screen_xr_visible[i]);
   }

   write_config(override_path, "video_screen2_xr_x = \"0.5\"\n");
   path_set(RARCH_PATH_CONFIG_APPEND, override_path);
   config_load();
   CHECK(settings->floats.video_screen_xr_x[1] == 0.5f);
   write_config(fixture_path, "video_screen2_xr_x = \"0.75\"\n");
   CHECK(config_load_override_file(fixture_path));
   CHECK(settings->floats.video_screen_xr_x[1] == 0.75f);
   CHECK(config_unload_override());
   CHECK(settings->floats.video_screen_xr_x[1] == 0.5f);
   path_clear(RARCH_PATH_CONFIG_APPEND);
}

static void test_xr_minimal_save(void)
{
   static const char *fields[] = {"x", "y", "z", "yaw", "pitch", "roll", "scale", "visible"};
   settings_t *settings = config_get_ptr();
   config_file_t *conf;
   unsigned i, j;
   char key[64];
   float value = 0.0f;
   bool visible = true;
   load_fixture("config_save_minimal = \"true\"\n");
   CHECK(config_save_file(saved_path));
   conf = config_file_new_from_path_to_string(saved_path);
   CHECK(conf != NULL);
   if (conf)
   {
      for (i = 1; i <= RETRO_VIDEO_VIEWS_MAX; i++)
         for (j = 0; j < sizeof(fields) / sizeof(fields[0]); j++)
         {
            snprintf(key, sizeof(key), "video_screen%u_xr_%s", i, fields[j]);
            CHECK(config_get_entry(conf, key) == NULL);
         }
      config_file_free(conf);
   }
   settings->floats.video_screen_xr_x[1] = 0.25f;
   settings->bools.video_screen_xr_visible[7] = false;
   CHECK(config_save_file(saved_path));
   conf = config_file_new_from_path_to_string(saved_path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(config_get_float(conf, "video_screen2_xr_x", &value));
      CHECK(value == 0.25f);
      CHECK(config_get_bool(conf, "video_screen8_xr_visible", &visible));
      CHECK(!visible);
      CHECK(config_get_entry(conf, "video_screen8_xr_scale") == NULL);
      config_file_free(conf);
   }
   path_set(RARCH_PATH_CONFIG, saved_path);
   config_load();
   CHECK(settings->floats.video_screen_xr_x[1] == 0.25f);
   CHECK(settings->floats.video_screen_xr_scale[7] == 1.0f);
   CHECK(!settings->bools.video_screen_xr_visible[7]);
}

static void test_xr_override_unload(void)
{
   settings_t *settings = config_get_ptr();
   static rarch_system_info_t system_info;
   config_file_t *conf;
   float value = -1.0f;
   bool visible = false;
   unsigned minimal;
   memset(&system_info, 0, sizeof(system_info));
   system_info.info.library_name = "video_screens_test";
   path_set(RARCH_PATH_BASENAME, "screen_game.rom");
   for (minimal = 0; minimal < 2; minimal++)
   {
      load_fixture(minimal
            ? "config_save_minimal = \"true\"\nvideo_screen1_xr_x = \"1.5\"\nvideo_screen8_xr_scale = \"2\"\nvideo_screen8_xr_visible = \"false\"\n"
            : "config_save_minimal = \"false\"\nvideo_screen1_xr_x = \"1.5\"\nvideo_screen8_xr_scale = \"2\"\nvideo_screen8_xr_visible = \"false\"\n");
      write_config(override_path,
            "video_screen1_xr_x = \"0\"\n"
            "video_screen2_xr_y = \"-3\"\n"
            "video_screen8_xr_scale = \"1\"\n"
            "video_screen8_xr_visible = \"true\"\n");
      CHECK(config_load_override_file(override_path));
      CHECK(settings->floats.video_screen_xr_x[0] == 0.0f);
      CHECK(settings->floats.video_screen_xr_y[1] == -3.0f);
      CHECK(settings->floats.video_screen_xr_scale[7] == 1.0f);
      CHECK(settings->bools.video_screen_xr_visible[7]);
      CHECK(config_save_overrides(OVERRIDE_GAME, &system_info, false, NULL) == 1);
      strlcpy(generated_path, path_get(RARCH_PATH_CONFIG_OVERRIDE), sizeof(generated_path));
      conf = config_file_new_from_path_to_string(generated_path);
      CHECK(conf != NULL);
      if (conf)
      {
         CHECK(config_get_float(conf, "video_screen1_xr_x", &value));
         CHECK(value == 0.0f);
         CHECK(config_get_float(conf, "video_screen8_xr_scale", &value));
         CHECK(value == 1.0f);
         CHECK(config_get_bool(conf, "video_screen8_xr_visible", &visible));
         CHECK(visible);
         CHECK(config_get_entry(conf, "video_screen1_xr_scale") == NULL);
         config_file_free(conf);
      }
      CHECK(config_unload_override());
      CHECK(settings->floats.video_screen_xr_x[0] == 1.5f);
      CHECK(settings->floats.video_screen_xr_y[1] == 0.0f);
      CHECK(settings->floats.video_screen_xr_scale[7] == 2.0f);
      CHECK(!settings->bools.video_screen_xr_visible[7]);
      CHECK(config_load_override_file(generated_path));
      CHECK(settings->floats.video_screen_xr_x[0] == 0.0f);
      CHECK(settings->floats.video_screen_xr_y[1] == -3.0f);
      CHECK(settings->floats.video_screen_xr_scale[7] == 1.0f);
      CHECK(settings->bools.video_screen_xr_visible[7]);
      CHECK(config_unload_override());
      CHECK(settings->floats.video_screen_xr_x[0] == 1.5f);
      CHECK(settings->floats.video_screen_xr_y[1] == 0.0f);
      CHECK(settings->floats.video_screen_xr_scale[7] == 2.0f);
      CHECK(!settings->bools.video_screen_xr_visible[7]);
   }
   path_clear(RARCH_PATH_BASENAME);
}

static void test_xr_config_invalid(void)
{
   settings_t *settings = config_get_ptr();
   load_fixture(
         "video_screen1_xr_x = \"100\"\n"
         "video_screen1_xr_y = \"-100\"\n"
         "video_screen1_xr_z = \"nan\"\n"
         "video_screen1_xr_yaw = \"999\"\n"
         "video_screen1_xr_pitch = \"-999\"\n"
         "video_screen1_xr_roll = \"inf\"\n"
         "video_screen1_xr_scale = \"-1\"\n"
         "video_screen1_xr_visible = \"false\"\n"
         "video_screen2_xr_x = \"nan\"\n"
         "video_screen2_xr_y = \"inf\"\n"
         "video_screen2_xr_z = \"-inf\"\n"
         "video_screen2_xr_yaw = \"nan\"\n"
         "video_screen2_xr_pitch = \"inf\"\n"
         "video_screen2_xr_roll = \"-inf\"\n"
         "video_screen2_xr_scale = \"nan\"\n"
         "video_screen8_xr_scale = \"999\"\n"
         "video_screen9_xr_x = \"5\"\n");
   CHECK(settings->floats.video_screen_xr_x[0] == 10.0f);
   CHECK(settings->floats.video_screen_xr_y[0] == -10.0f);
   CHECK(settings->floats.video_screen_xr_z[0] == 0.0f);
   CHECK(settings->floats.video_screen_xr_yaw[0] == 180.0f);
   CHECK(settings->floats.video_screen_xr_pitch[0] == -180.0f);
   CHECK(settings->floats.video_screen_xr_roll[0] == 0.0f);
   CHECK(settings->floats.video_screen_xr_scale[0] == 0.1f);
   CHECK(!settings->bools.video_screen_xr_visible[0]);
   CHECK(settings->floats.video_screen_xr_x[1] == 0.0f);
   CHECK(settings->floats.video_screen_xr_y[1] == 0.0f);
   CHECK(settings->floats.video_screen_xr_z[1] == 0.0f);
   CHECK(settings->floats.video_screen_xr_yaw[1] == 0.0f);
   CHECK(settings->floats.video_screen_xr_pitch[1] == 0.0f);
   CHECK(settings->floats.video_screen_xr_roll[1] == 0.0f);
   CHECK(settings->floats.video_screen_xr_scale[1] == 1.0f);
   CHECK(settings->floats.video_screen_xr_scale[7] == 10.0f);
   CHECK(settings->floats.video_screen_xr_x[7] == 0.0f);
}

static void test_xr_menu_place_config(void)
{
   static rarch_system_info_t system_info;
   settings_t *settings = config_get_ptr();
   config_file_t *conf;
   float value = 0.0f;
   bool placed = true;

   load_fixture(
         "video_openxr_menu_xr_x = \"0.5\"\n"
         "video_openxr_menu_xr_z = \"-0.25\"\n"
         "video_openxr_menu_xr_yaw = \"30\"\n"
         "video_openxr_menu_xr_pitch = \"-15\"\n"
         "video_openxr_menu_xr_roll = \"45\"\n"
         "video_openxr_menu_xr_scale = \"0.75\"\n"
         "video_openxr_menu_placed = \"true\"\n");
   CHECK(settings->floats.video_openxr_menu_xr_x == 0.5f);
   CHECK(settings->floats.video_openxr_menu_xr_z == -0.25f);
   CHECK(settings->floats.video_openxr_menu_xr_yaw == 30.0f);
   CHECK(settings->floats.video_openxr_menu_xr_scale == 0.75f);
   CHECK(settings->bools.video_openxr_menu_placed);
   settings->bools.config_save_minimal = false;
   CHECK(config_save_file(saved_path));
   path_set(RARCH_PATH_CONFIG, saved_path);
   config_load();
   CHECK(settings->floats.video_openxr_menu_xr_x == 0.5f);
   CHECK(settings->floats.video_openxr_menu_xr_z == -0.25f);
   CHECK(settings->floats.video_openxr_menu_xr_yaw == 30.0f);
   CHECK(settings->floats.video_openxr_menu_xr_pitch == -15.0f);
   CHECK(settings->floats.video_openxr_menu_xr_roll == 45.0f);
   CHECK(settings->floats.video_openxr_menu_xr_scale == 0.75f);
   CHECK(settings->bools.video_openxr_menu_placed);

   /* Minimal: only what differs from the defaults. */
   load_fixture("config_save_minimal = \"true\"\nvideo_openxr_menu_xr_y = \"1.5\"\n");
   CHECK(!settings->bools.video_openxr_menu_placed);
   CHECK(config_save_file(saved_path));
   conf = config_file_new_from_path_to_string(saved_path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(config_get_float(conf, "video_openxr_menu_xr_y", &value));
      CHECK(value == 1.5f);
      CHECK(config_get_entry(conf, "video_openxr_menu_xr_x") == NULL);
      CHECK(config_get_entry(conf, "video_openxr_menu_xr_scale") == NULL);
      CHECK(config_get_entry(conf, "video_openxr_menu_placed") == NULL);
      config_file_free(conf);
   }

   /* Out of range clamps, non-finite takes the default. */
   load_fixture(
         "video_openxr_menu_xr_x = \"100\"\n"
         "video_openxr_menu_xr_roll = \"nan\"\n"
         "video_openxr_menu_xr_scale = \"0\"\n");
   CHECK(settings->floats.video_openxr_menu_xr_x == 10.0f);
   CHECK(settings->floats.video_openxr_menu_xr_roll == 0.0f);
   CHECK(settings->floats.video_openxr_menu_xr_scale == 0.1f);

   /* A game override's place, and the base's back on unload. */
   memset(&system_info, 0, sizeof(system_info));
   system_info.info.library_name = "video_screens_test";
   path_set(RARCH_PATH_BASENAME, "menu_game.rom");
   load_fixture("config_save_minimal = \"true\"\n"
         "video_openxr_menu_placed = \"true\"\n"
         "video_openxr_menu_xr_x = \"1\"\n");
   write_config(override_path,
         "video_openxr_menu_placed = \"false\"\n"
         "video_openxr_menu_xr_x = \"0\"\n"
         "video_openxr_menu_xr_pitch = \"-20\"\n");
   settings->floats.video_openxr_menu_xr_y = 2.0f;
   CHECK(config_load_override_file(override_path));
   CHECK(!settings->bools.video_openxr_menu_placed);
   CHECK(settings->floats.video_openxr_menu_xr_pitch == -20.0f);
   /* In neither file: the default. */
   CHECK(settings->floats.video_openxr_menu_xr_y == 0.0f);
   CHECK(config_save_overrides(OVERRIDE_GAME, &system_info, false, NULL) == 1);
   strlcpy(generated_path, path_get(RARCH_PATH_CONFIG_OVERRIDE), sizeof(generated_path));
   conf = config_file_new_from_path_to_string(generated_path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(config_get_bool(conf, "video_openxr_menu_placed", &placed));
      CHECK(!placed);
      CHECK(config_get_float(conf, "video_openxr_menu_xr_pitch", &value));
      CHECK(value == -20.0f);
      CHECK(config_get_entry(conf, "video_openxr_menu_xr_scale") == NULL);
      config_file_free(conf);
   }
   CHECK(config_unload_override());
   CHECK(settings->bools.video_openxr_menu_placed);
   CHECK(settings->floats.video_openxr_menu_xr_x == 1.0f);
   CHECK(settings->floats.video_openxr_menu_xr_pitch == 0.0f);
   path_clear(RARCH_PATH_BASENAME);

   config_reset_video_menu_xr(settings);
   CHECK(!settings->bools.video_openxr_menu_placed);
   CHECK(settings->floats.video_openxr_menu_xr_x == 0.0f);
   CHECK(settings->floats.video_openxr_menu_xr_scale == 1.0f);
}

/* A presented map fixture, as consumed by the shipping menu. */
static void set_menu_map(unsigned screens)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   unsigned i;
   memset(&video_st->views_core, 0, sizeof(video_st->views_core));
   for (i = 0; i < screens; i++)
   {
      struct retro_video_view *view = &video_st->views_core.views[i];
      view->screen = i;
      view->width = 100;
      view->height = 100;
   }
   video_st->views_core.num_views = screens;
   video_st->views_core.num_screens = screens;
   video_st->views_presented = screens != 0;
   video_st->views_frame_dims = VIDEO_SCALE_PACK(100, 100);
}

#ifdef HAVE_OPENXR
/* The headset menu follows the configured driver. A Windows build
 * can have OpenXR through Vulkan alone. */
static void select_headset_driver(settings_t *settings)
{
   const char *driver = video_driver_has_headset_path("glcore") ? "glcore"
                      : video_driver_has_headset_path("vulkan") ? "vulkan"
                      : "gl";
   CHECK(video_driver_has_headset_path(driver));
   strlcpy(settings->arrays.video_driver, driver,
         sizeof(settings->arrays.video_driver));
}

static bool menu_has_setting(const char *name)
{
   settings_t *settings = config_get_ptr();
   menu_rows_t *list = (menu_rows_t*)calloc(1, sizeof(*list));
   bool found = false;
   size_t i;
   CHECK(list != NULL);
   if (!list)
      return false;
   menu_displaylist_build_list(list, settings,
         DISPLAYLIST_VIDEO_HEADSET_SETTINGS_LIST, false);
   for (i = 0; i < list->size; i++)
      if (list->list[i].label && !strcmp(list->list[i].label, name))
         found = true;
   menu_rows_free(list);
   return found;
}

/* Whether the headset list shows name right after prev. */
static bool menu_setting_follows(const char *name, const char *prev)
{
   settings_t *settings = config_get_ptr();
   menu_rows_t *list = (menu_rows_t*)calloc(1, sizeof(*list));
   bool follows = false;
   size_t i;
   CHECK(list != NULL);
   if (!list)
      return false;
   menu_displaylist_build_list(list, settings,
         DISPLAYLIST_VIDEO_HEADSET_SETTINGS_LIST, false);
   for (i = 1; i < list->size; i++)
      if (     list->list[i].label && list->list[i - 1].label
            && !strcmp(list->list[i].label, name)
            && !strcmp(list->list[i - 1].label, prev))
         follows = true;
   menu_rows_free(list);
   return follows;
}

#endif

static void menu_action(const char *name, unsigned action)
{
   rarch_setting_t *setting = menu_setting_find(name);
   CHECK(setting != NULL);
   if (setting)
      CHECK(menu_action_handle_setting(setting, 0, action, false) == 0);
}

static void menu_value(const char *name, const char *value)
{
   rarch_setting_t *setting = menu_setting_find(name);
   char text[64];
   CHECK(setting != NULL);
   if (!setting)
      return;
   text[0] = '\0';
   CHECK(setting->actions->repr != NULL);
   if (setting->actions->repr)
      setting->actions->repr(setting, text, sizeof(text));
   CHECK(!strcmp(text, value));
}

static void screens_test_full(struct retro_video_views *map,
      struct retro_video_view *views, struct retro_video_screen *screens);

static void test_xr_screen_menu(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   settings_t *settings = config_get_ptr();
   struct retro_video_views map;
   video_screen_values_t values;
   load_fixture("");
#ifdef HAVE_OPENXR
   select_headset_driver(settings);
#endif
   set_menu_map(2);
#ifdef HAVE_OPENXR
   CHECK(menu_has_setting("video_screen_selected"));
#endif
   menu_action("video_screen_selected", MENU_ACTION_RIGHT);
   menu_value("video_screen_selected", "2");
   CHECK(menu_state_get_ptr()->video_screen_selected == 1u);
   settings->flags &= ~SETTINGS_FLG_MODIFIED;
   menu_action("video_screen_xr_x", MENU_ACTION_RIGHT);
   CHECK(settings->floats.video_screen_xr_x[0] == 0.0f);
   CHECK(settings->floats.video_screen_xr_x[1] == 0.1f);
   CHECK(settings->flags & SETTINGS_FLG_MODIFIED);
   menu_value("video_screen_xr_x", "0.1 m");
   video_driver_screen_get(1, &values);
   values.xr.y = -1.5f;
   video_driver_screen_set(1, VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_XR_Y),
         &values);
   CHECK(settings->floats.video_screen_xr_y[1] == -1.5f);
   menu_value("video_screen_xr_y", "-1.5 m");
   menu_action("video_screen_xr_z", MENU_ACTION_LEFT);
   CHECK(settings->floats.video_screen_xr_z[1] == -0.1f);
   menu_value("video_screen_xr_z", "-0.1 m");
   menu_action("video_screen_xr_pitch", MENU_ACTION_LEFT);
   CHECK(settings->floats.video_screen_xr_pitch[1] == -1.0f);
   menu_value("video_screen_xr_pitch", "-1 deg");
   menu_action("video_screen_xr_roll", MENU_ACTION_RIGHT);
   CHECK(settings->floats.video_screen_xr_roll[1] == 1.0f);
   menu_value("video_screen_xr_roll", "1 deg");
   menu_action("video_screen_xr_yaw", MENU_ACTION_RIGHT);
   CHECK(settings->floats.video_screen_xr_yaw[1] == 1.0f);
   menu_value("video_screen_xr_yaw", "1 deg");
   menu_action("video_screen_xr_scale", MENU_ACTION_RIGHT);
   menu_value("video_screen_xr_scale", "1.1");
   menu_action("video_screen_xr_visible", MENU_ACTION_RIGHT);
   CHECK(!settings->bools.video_screen_xr_visible[1]);
   settings->bools.video_screen_xr_visible[0] = false;
#ifdef HAVE_OPENXR
   CHECK(menu_has_setting("video_screen_selected"));
   CHECK(menu_has_setting("video_screen_xr_reset"));
   CHECK(menu_has_setting("video_screen_xr_reset_all"));
#endif
   settings->floats.video_screen_xr_scale[7] = 3.0f;
   settings->flags &= ~SETTINGS_FLG_MODIFIED;
   menu_action("video_screen_xr_reset", MENU_ACTION_OK);
   CHECK(settings->flags & SETTINGS_FLG_MODIFIED);
   CHECK(settings->floats.video_screen_xr_x[0] == 0.0f);
   CHECK(settings->floats.video_screen_xr_x[1] == 0.0f);
   CHECK(menu_state_get_ptr()->video_screen_selected == 1u);
   menu_value("video_screen_selected", "2");
   CHECK(settings->floats.video_screen_xr_y[1] == 0.0f);
   CHECK(settings->floats.video_screen_xr_scale[1] == 1.0f);
   CHECK(settings->bools.video_screen_xr_visible[1]);
   CHECK(!settings->bools.video_screen_xr_visible[0]);
   CHECK(settings->floats.video_screen_xr_scale[7] == 3.0f);
   settings->flags &= ~SETTINGS_FLG_MODIFIED;
   menu_action("video_screen_xr_reset_all", MENU_ACTION_OK);
   CHECK(settings->flags & SETTINGS_FLG_MODIFIED);
   CHECK(settings->bools.video_screen_xr_visible[0]);
   CHECK(settings->floats.video_screen_xr_scale[7] == 1.0f);
   settings->bools.menu_navigation_wraparound_enable = false;
   settings->floats.video_screen_xr_x[1] = 10.0f;
   menu_action("video_screen_xr_x", MENU_ACTION_RIGHT);
   CHECK(settings->floats.video_screen_xr_x[1] == 10.0f);
   settings->floats.video_screen_xr_yaw[1] = -180.0f;
   menu_action("video_screen_xr_yaw", MENU_ACTION_LEFT);
   CHECK(settings->floats.video_screen_xr_yaw[1] == -180.0f);
   settings->floats.video_screen_xr_scale[1] = 0.1f;
   menu_action("video_screen_xr_scale", MENU_ACTION_LEFT);
   CHECK(settings->floats.video_screen_xr_scale[1] == 0.1f);
   menu_action("video_screen_xr_x", MENU_ACTION_START);
   CHECK(settings->floats.video_screen_xr_x[1] == 0.0f);
   CHECK(menu_state_get_ptr()->video_screen_selected == 1u);
   screens_test_full(&map, views, screens);
   CHECK(video_driver_set_views(&map));
   menu_value("video_screen_selected", "Bottom");
   video_driver_clear_views();
}

static void test_xr_menu_map_change(void)
{
   settings_t *settings = config_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   rarch_setting_t *x;
   load_fixture("");
#ifdef HAVE_OPENXR
   select_headset_driver(settings);
#endif
   set_menu_map(2);
   settings->floats.video_screen_xr_x[1] = 4.0f;
   video_st->views_core.views[0].screen = 1;
   video_st->views_core.views[1].screen = 0;
   menu_action("video_screen_xr_x", MENU_ACTION_RIGHT);
   CHECK(settings->floats.video_screen_xr_x[1] == 4.1f);
   CHECK(settings->floats.video_screen_xr_x[0] == 0.0f);
   x = menu_setting_find("video_screen_xr_x");
   CHECK(x != NULL);
   set_menu_map(1);
   if (x)
      CHECK(menu_action_handle_setting(x, 0, MENU_ACTION_RIGHT, false) == 0);
   menu_value("video_screen_selected", "1");
   CHECK(menu_state_get_ptr()->video_screen_selected == 0u);
   CHECK(settings->floats.video_screen_xr_x[0] == 0.1f);
   CHECK(settings->floats.video_screen_xr_x[1] == 4.1f);
   set_menu_map(0);
   {
      rarch_setting_t *setting = menu_setting_find("video_screen_xr_x");
      CHECK(setting != NULL);
      /* Without a map the whole frame is screen 1. */
      if (setting)
         CHECK(menu_action_handle_setting(setting, 0, MENU_ACTION_RIGHT, false) == 0);
      CHECK(menu_state_get_ptr()->video_screen_selected == 0u);
      CHECK(fabs(settings->floats.video_screen_xr_x[0] - 0.2f) < 1e-6);
      CHECK(settings->floats.video_screen_xr_x[1] == 4.1f);
   }
   menu_value("video_screen_selected", "1");
   menu_action("video_screen_selected", MENU_ACTION_RIGHT);
   menu_value("video_screen_selected", "1");
#ifdef HAVE_OPENXR
   CHECK(menu_has_setting("video_screen_selected"));
   CHECK(menu_has_setting("video_screen_xr_x"));
   CHECK(menu_has_setting("video_screen_xr_visible"));
   CHECK(menu_has_setting("video_screen_xr_reset"));
   CHECK(menu_has_setting("video_openxr_distance"));
   CHECK(menu_has_setting("video_screen_xr_reset_all"));
#endif
}

/* Reset All Screens puts the menu back in front of screen 1. */
static void test_xr_menu_reset_all(void)
{
   settings_t *settings = config_get_ptr();
   load_fixture("video_driver = \"glcore\"\n"
         "video_openxr_menu_placed = \"true\"\n"
         "video_openxr_menu_xr_x = \"2\"\n");
   set_menu_map(1);
   CHECK(settings->bools.video_openxr_menu_placed);
   menu_action("video_screen_xr_reset_all", MENU_ACTION_OK);
   CHECK(!settings->bools.video_openxr_menu_placed);
   CHECK(settings->floats.video_openxr_menu_xr_x == 0.0f);
}

/* Screen 2 moved, turned, scaled and hidden, as before each reset. */
static void xr_edit_screen2_moved(settings_t *settings)
{
   settings->floats.video_screen_xr_x[1]      = 1.5f;
   settings->floats.video_screen_xr_y[1]      = -0.5f;
   settings->floats.video_screen_xr_z[1]      = 2.0f;
   settings->floats.video_screen_xr_yaw[1]    = 30.0f;
   settings->floats.video_screen_xr_pitch[1]  = -10.0f;
   settings->floats.video_screen_xr_roll[1]   = 5.0f;
   settings->floats.video_screen_xr_scale[1]  = 2.5f;
   settings->bools.video_screen_xr_visible[1] = false;
   settings->flags                           &= ~SETTINGS_FLG_MODIFIED;
}

/* Edit mode's writes are the menu rows' writes: the same settings, the
 * same saved keys, clamped as a loaded value is; visibility stays the
 * menu's. Its reset is Reset Screen's, or the menu's own. */
static void test_xr_edit_writes(void)
{
   settings_t *settings = config_get_ptr();
   video_screen_xr_t values, got;
   config_file_t *conf;
   float row_x, row_yaw, row_scale;
   float value = 0.0f;

   load_fixture("video_driver = \"glcore\"\nconfig_save_minimal = \"true\"\n");
   set_menu_map(2);
   menu_state_get_ptr()->video_screen_selected = 1;
   menu_action("video_screen_xr_x", MENU_ACTION_RIGHT);
   menu_action("video_screen_xr_yaw", MENU_ACTION_LEFT);
   menu_action("video_screen_xr_scale", MENU_ACTION_RIGHT);
   row_x     = settings->floats.video_screen_xr_x[1];
   row_yaw   = settings->floats.video_screen_xr_yaw[1];
   row_scale = settings->floats.video_screen_xr_scale[1];

   load_fixture("video_driver = \"glcore\"\nconfig_save_minimal = \"true\"\n");
   settings->flags &= ~SETTINGS_FLG_MODIFIED;
   video_views_xr_reset(&values, 1);
   values.x       = row_x;
   values.yaw     = row_yaw;
   values.scale   = row_scale;
   values.visible = false;
   config_set_video_screen_xr(1, &values);
   CHECK(settings->flags & SETTINGS_FLG_MODIFIED);
   CHECK(settings->floats.video_screen_xr_x[1] == row_x);
   CHECK(settings->floats.video_screen_xr_yaw[1] == row_yaw);
   CHECK(settings->floats.video_screen_xr_scale[1] == row_scale);
   CHECK(settings->bools.video_screen_xr_visible[1]);
   CHECK(settings->floats.video_screen_xr_x[0] == 0.0f);
   config_get_video_screen_xr(1, &got);
   CHECK(got.x == row_x && got.yaw == row_yaw && got.scale == row_scale
         && got.visible);
   CHECK(config_save_file(saved_path));
   conf = config_file_new_from_path_to_string(saved_path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(config_get_float(conf, "video_screen2_xr_x", &value));
      CHECK(value == row_x);
      CHECK(config_get_float(conf, "video_screen2_xr_yaw", &value));
      CHECK(value == row_yaw);
      CHECK(config_get_float(conf, "video_screen2_xr_scale", &value));
      CHECK(value == row_scale);
      CHECK(config_get_entry(conf, "video_screen2_xr_visible") == NULL);
      config_file_free(conf);
   }

   values.x     = 12.0f;
   values.scale = 0.0f;
   config_set_video_screen_xr(1, &values);
   CHECK(settings->floats.video_screen_xr_x[1] == 10.0f);
   CHECK(settings->floats.video_screen_xr_scale[1] == 0.1f);

   /* Reset: what Reset Screen leaves, hidden screens shown again. */
   set_menu_map(2);
   menu_state_get_ptr()->video_screen_selected = 1;
   xr_edit_screen2_moved(settings);
   menu_action("video_screen_xr_reset", MENU_ACTION_OK);
   config_get_video_screen_xr(1, &values);
   xr_edit_screen2_moved(settings);
   config_set_video_screen_xr(1, NULL);
   CHECK(settings->flags & SETTINGS_FLG_MODIFIED);
   config_get_video_screen_xr(1, &got);
   CHECK(got.x == values.x && got.y == values.y && got.z == values.z
         && got.yaw == values.yaw && got.pitch == values.pitch
         && got.roll == values.roll && got.scale == values.scale
         && got.visible == values.visible);
   CHECK(got.visible && got.scale == 1.0f && got.z == 0.0f);

   video_views_xr_reset(&values, 1);
   values.x     = 0.5f;
   values.scale = 0.75f;
   settings->flags &= ~SETTINGS_FLG_MODIFIED;
   CHECK(!config_get_video_menu_xr(&got));
   config_set_video_menu_xr(&values);
   CHECK(settings->flags & SETTINGS_FLG_MODIFIED);
   CHECK(settings->bools.video_openxr_menu_placed);
   CHECK(settings->floats.video_openxr_menu_xr_x == 0.5f);
   CHECK(settings->floats.video_openxr_menu_xr_scale == 0.75f);
   CHECK(config_get_video_menu_xr(&got) && got.x == 0.5f
         && got.scale == 0.75f);
   settings->flags &= ~SETTINGS_FLG_MODIFIED;
   config_set_video_menu_xr(NULL);
   CHECK(settings->flags & SETTINGS_FLG_MODIFIED);
   CHECK(!settings->bools.video_openxr_menu_placed);
   CHECK(settings->floats.video_openxr_menu_xr_x == 0.0f);
   CHECK(settings->floats.video_openxr_menu_xr_scale == 1.0f);
   CHECK(!config_get_video_menu_xr(&got));
}

#ifdef HAVE_OPENXR
static unsigned menu_test_headset_state(void *user)
{
   return *(unsigned*)user;
}

static unsigned menu_test_headset_transition(void *user)
{
   unsigned *state = (unsigned*)user;
   unsigned current = *state;
   *state ^= VIDEO_XR_HEADSET_TRACKING;
   return current;
}

static bool menu_test_headset_space(void *user,
      enum retro_vr_reference_space *space, unsigned *width, unsigned *height)
{
   *width = 100;
   *height = 100;
   return true;
}

static bool menu_test_headset_content(void *data,
      const video_vr_content_info_t *info)
{
   return true;
}

static void test_xr_menu_tracked_screen(void)
{
   settings_t *settings = config_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   video_driver_t *saved_driver = video_st->current_video;
   static video_driver_t driver;
   video_xr_host_t host;
   struct retro_video_views views;
   unsigned state = VIDEO_XR_HEADSET_TRACKING;
   memset(&driver, 0, sizeof(driver));
   driver.set_vr_content_info = menu_test_headset_content;
   memset(&host, 0, sizeof(host));
   host.state = menu_test_headset_state;
   host.set_space = menu_test_headset_space;
   host.user = &state;
   video_st->current_video = &driver;
   video_driver_set_xr_host(&host);
   load_fixture("");
   select_headset_driver(settings);
   set_menu_map(3);
   video_st->views_core.views[0].eye = RETRO_VIDEO_VIEW_EYE_LEFT;
   video_st->views_core.views[1].eye = RETRO_VIDEO_VIEW_EYE_RIGHT;
   video_st->views_core.views[1].screen = 0;
   video_st->views_core.views[2].screen = 1;
   video_st->views_core.num_screens = 2;
   memset(&views, 0, sizeof(views));
   views.views = video_st->views_core.views;
   views.num_views = 3;
   views.flags = RETRO_VIDEO_VIEWS_FLAG_TRACKED;
   CHECK(video_driver_set_views(&views));
   CHECK(video_driver_vr_content_active());
   menu_state_get_ptr()->video_screen_selected = 0;
   settings->floats.video_screen_xr_x[0] = 2.0f;
   menu_value("video_screen_selected", "2");
   menu_action("video_screen_selected", MENU_ACTION_RIGHT);
   menu_value("video_screen_selected", "2");
   menu_action("video_screen_xr_x", MENU_ACTION_RIGHT);
   CHECK(settings->floats.video_screen_xr_x[0] == 2.0f);
   CHECK(settings->floats.video_screen_xr_x[1] == 0.1f);
   CHECK(menu_has_setting("video_screen_xr_x"));
   video_st->views_core.num_views = 2;
   video_st->views_core.num_screens = 1;
   CHECK(!menu_has_setting("video_screen_selected"));
   CHECK(!menu_has_setting("video_screen_xr_x"));
   CHECK(!menu_has_setting("video_screen_xr_reset"));
   CHECK(menu_has_setting("video_openxr_distance"));
   CHECK(menu_has_setting("video_screen_xr_reset_all"));
   CHECK(settings->floats.video_screen_xr_x[0] == 2.0f);
   CHECK(settings->floats.video_screen_xr_x[1] == 0.1f);
   state = 0;
   CHECK(menu_has_setting("video_screen_selected"));
   menu_value("video_screen_selected", "1");
   {
      rarch_setting_t *selector = menu_setting_find("video_screen_selected");
      unsigned i;
      CHECK(selector != NULL);
      host.state = menu_test_headset_transition;
      video_driver_set_xr_host(&host);
      if (selector)
         for (i = 0; i < 4; i++)
         {
            state = 0;
            CHECK(menu_action_handle_setting(selector, 0,
                     MENU_ACTION_RIGHT, false) == 0);
            CHECK(menu_state_get_ptr()->video_screen_selected == 0u);
            state = VIDEO_XR_HEADSET_TRACKING;
            CHECK(menu_action_handle_setting(selector, 0,
                     MENU_ACTION_LEFT, false) == -1);
            CHECK(menu_state_get_ptr()->video_screen_selected == 0u);
         }
      CHECK(settings->floats.video_screen_xr_x[0] == 2.0f);
      CHECK(settings->floats.video_screen_xr_x[1] == 0.1f);
   }
   video_driver_vr_content_clear();
   video_driver_set_xr_host(NULL);
   video_st->current_video = saved_driver;
}

/* Edit Screens, While Editing Screens and Snap to Screens show with
 * Headset Output on; the hotkey exists; without a session the row is
 * refused and the menu stays. */
static void test_xr_edit_rows(void)
{
   settings_t *settings = config_get_ptr();
   const char *base     = NULL;
   unsigned i;
   load_fixture("video_openxr_enable = \"false\"\n");
   select_headset_driver(settings);
   set_menu_map(1);
   CHECK(!menu_has_setting("video_screen_xr_edit"));
   CHECK(!menu_has_setting("video_openxr_edit_pause"));
   CHECK(!menu_has_setting("video_openxr_edit_snap"));
   CHECK(!menu_has_setting("video_openxr_edit_snap_angles"));
   CHECK(!menu_has_setting("video_openxr_edit_hinge_gap"));
   CHECK(!menu_has_setting("video_openxr_edit_smoothing"));
   settings->bools.video_openxr_enable = true;
   CHECK(menu_has_setting("video_screen_xr_edit"));
   CHECK(menu_has_setting("video_openxr_edit_pause"));
   menu_value("video_openxr_edit_pause", "Keep Running");
   menu_action("video_openxr_edit_pause", MENU_ACTION_RIGHT);
   CHECK(settings->bools.video_openxr_edit_pause);
   menu_value("video_openxr_edit_pause", "Pause");
   CHECK(menu_has_setting("video_openxr_edit_snap"));
   CHECK(settings->bools.video_openxr_edit_snap);
   menu_value("video_openxr_edit_snap", "ON");
   menu_action("video_openxr_edit_snap", MENU_ACTION_RIGHT);
   CHECK(!settings->bools.video_openxr_edit_snap);
   menu_value("video_openxr_edit_snap", "OFF");
   CHECK(menu_setting_follows("video_openxr_edit_snap_angles",
         "video_openxr_edit_snap"));
   CHECK(settings->uints.video_openxr_edit_snap_angles
         == VIDEO_OPENXR_EDIT_SNAP_ANGLES_15);
   menu_value("video_openxr_edit_snap_angles", "15°");
   menu_action("video_openxr_edit_snap_angles", MENU_ACTION_RIGHT);
   CHECK(settings->uints.video_openxr_edit_snap_angles
         == VIDEO_OPENXR_EDIT_SNAP_ANGLES_30);
   menu_value("video_openxr_edit_snap_angles", "30°");
   CHECK(menu_setting_follows("video_openxr_edit_hinge_gap",
         "video_openxr_edit_snap_angles"));
   CHECK(settings->uints.video_openxr_edit_hinge_gap
         == VIDEO_OPENXR_EDIT_HINGE_GAP_2);
   menu_value("video_openxr_edit_hinge_gap", "2 cm");
   menu_action("video_openxr_edit_hinge_gap", MENU_ACTION_RIGHT);
   CHECK(settings->uints.video_openxr_edit_hinge_gap
         == VIDEO_OPENXR_EDIT_HINGE_GAP_3);
   menu_value("video_openxr_edit_hinge_gap", "3 cm");
   CHECK(menu_setting_follows("video_screen_xr_edit",
         "video_openxr_enable"));
   CHECK(menu_setting_follows("video_openxr_edit_snap",
         "video_screen_xr_edit"));
   CHECK(menu_setting_follows("video_openxr_edit_smoothing",
         "video_openxr_edit_hinge_gap"));
   CHECK(menu_setting_follows("video_openxr_edit_pause",
         "video_openxr_edit_smoothing"));
   CHECK(menu_setting_follows("video_openxr_refresh_rate",
         "video_openxr_edit_pause"));
   CHECK(menu_setting_follows("video_openxr_placement",
         "video_openxr_perf_boost"));
   CHECK(menu_setting_follows("video_openxr_width",
         "video_openxr_distance"));
   CHECK(menu_setting_follows("video_openxr_menu_follow",
         "video_openxr_width"));
   CHECK(menu_setting_follows("video_screen_selected",
         "video_openxr_menu_follow"));
   /* Off unless asked for: the menu opens where it always did. */
   CHECK(!settings->bools.video_openxr_menu_follow);
   menu_value("video_openxr_menu_follow", "OFF");
   menu_action("video_openxr_menu_follow", MENU_ACTION_RIGHT);
   CHECK(settings->bools.video_openxr_menu_follow);
   menu_value("video_openxr_menu_follow", "ON");
   menu_action("video_openxr_menu_follow", MENU_ACTION_LEFT);
   CHECK(!settings->bools.video_openxr_menu_follow);
   CHECK(menu_setting_follows("video_screen_xr_visible",
         "video_screen_selected"));
   CHECK(menu_setting_follows("video_screen_xr_x",
         "video_screen_xr_visible"));
   CHECK(menu_has_setting("video_openxr_edit_smoothing"));
   CHECK(settings->uints.video_openxr_edit_smoothing
         == VIDEO_OPENXR_EDIT_SMOOTHING_MEDIUM);
   menu_value("video_openxr_edit_smoothing", "Medium");
   menu_action("video_openxr_edit_smoothing", MENU_ACTION_RIGHT);
   CHECK(settings->uints.video_openxr_edit_smoothing
         == VIDEO_OPENXR_EDIT_SMOOTHING_HIGH);
   menu_value("video_openxr_edit_smoothing", "High");
   for (i = 0; input_config_bind_map_get_valid(i); i++)
      if (input_config_bind_map_get_retro_key(i) == RARCH_HEADSET_EDIT_SCREENS)
         base = input_config_bind_map_get_base(i);
   CHECK(base && !strcmp(base, "headset_edit_screens"));
   /* The row asks for edit mode, which the desktop is told it cannot
    * have; it is no Reset Screen. */
   runloop_msg_queue_init();
   settings->floats.video_screen_xr_x[0] = 2.0f;
   menu_action("video_screen_xr_edit", MENU_ACTION_OK);
   CHECK(!video_state_get_ptr()->headset_editing);
   {
      const char *msg = runloop_notice_frame(&runloop_state_get_ptr()->notices);
      CHECK(msg && !strcmp(msg,
               msg_hash_to_str(MSG_OPENXR_EDIT_UNAVAILABLE)));
   }
   CHECK(settings->floats.video_screen_xr_x[0] == 2.0f);
   runloop_msg_queue_deinit();
   settings->bools.video_openxr_enable = false;
}

/* Laser Beam is on Settings > Input > Controllers > Headset Controls,
 * not with the headset's rows: Edit Mode Only unless the config says
 * otherwise; the menu steps through its values. */
static void test_xr_laser_beam_row(void)
{
   settings_t *settings = config_get_ptr();
   load_fixture("");
   select_headset_driver(settings);
   CHECK(!menu_has_setting("video_openxr_laser_beam"));
   CHECK(settings->uints.video_openxr_laser_beam
         == VIDEO_OPENXR_LASER_BEAM_EDIT);
   menu_value("video_openxr_laser_beam", "Edit Mode Only");
   menu_action("video_openxr_laser_beam", MENU_ACTION_RIGHT);
   CHECK(settings->uints.video_openxr_laser_beam
         == VIDEO_OPENXR_LASER_BEAM_ALWAYS);
   menu_value("video_openxr_laser_beam", "Always");
   load_fixture("video_driver = \"glcore\"\n"
         "video_openxr_laser_beam = \"0\"\n");
   CHECK(settings->uints.video_openxr_laser_beam
         == VIDEO_OPENXR_LASER_BEAM_OFF);
   menu_value("video_openxr_laser_beam", "Off");
}

static void test_xr_edit_smoothing_row(void)
{
   settings_t *settings = config_get_ptr();
   load_fixture("video_driver = \"glcore\"\n"
         "video_openxr_enable = \"true\"\n"
         "video_openxr_edit_smoothing = \"0\"\n");
   CHECK(settings->uints.video_openxr_edit_smoothing
         == VIDEO_OPENXR_EDIT_SMOOTHING_OFF);
   menu_value("video_openxr_edit_smoothing", "Off");
   load_fixture("video_driver = \"glcore\"\n"
         "video_openxr_enable = \"true\"\n"
         "video_openxr_edit_smoothing = \"1\"\n");
   menu_value("video_openxr_edit_smoothing", "Low");
}

static void test_xr_edit_snap_angles_row(void)
{
   settings_t *settings = config_get_ptr();
   load_fixture("video_driver = \"glcore\"\n"
         "video_openxr_enable = \"true\"\n"
         "video_openxr_edit_snap_angles = \"0\"\n");
   CHECK(settings->uints.video_openxr_edit_snap_angles
         == VIDEO_OPENXR_EDIT_SNAP_ANGLES_OFF);
   menu_value("video_openxr_edit_snap_angles", "Off");
   load_fixture("video_driver = \"glcore\"\n"
         "video_openxr_enable = \"true\"\n"
         "video_openxr_edit_snap_angles = \"3\"\n");
   menu_value("video_openxr_edit_snap_angles", "45°");
   load_fixture("video_driver = \"glcore\"\n"
         "video_openxr_enable = \"true\"\n"
         "video_openxr_edit_snap_angles = \"4\"\n");
   menu_value("video_openxr_edit_snap_angles", "90°");
}

/* Each Hinge Gap shows its own value, and survives a save and load. */
static void test_xr_edit_hinge_gap_row(void)
{
   static const char *const shown[] = { "0 cm", "1 cm", "2 cm", "3 cm",
      "5 cm", "10 cm" };
   char fixture[128];
   settings_t *settings = config_get_ptr();
   unsigned i;
   for (i = 0; i < 6; i++)
   {
      snprintf(fixture, sizeof(fixture), "video_driver = \"glcore\"\n"
            "video_openxr_enable = \"true\"\n"
            "video_openxr_edit_hinge_gap = \"%u\"\n", i);
      load_fixture(fixture);
      CHECK(settings->uints.video_openxr_edit_hinge_gap == i);
      menu_value("video_openxr_edit_hinge_gap", shown[i]);
      settings->bools.config_save_minimal = false;
      CHECK(config_save_file(saved_path));
      path_set(RARCH_PATH_CONFIG, saved_path);
      config_load();
      CHECK(settings->uints.video_openxr_edit_hinge_gap == i);
   }
}
#endif

#ifdef VIDEO_SCREENS_RUNTIME_TEST
int rarch_main(int argc, char *argv[], void *data);

static void video_screens_test_ack(unsigned serial)
{
   const char *ack = getenv("RA_SCREEN_TEST_ACK");
   if (ack)
   {
      char value[32];
      snprintf(value, sizeof(value), "%u %u\n", serial,
            (unsigned)video_driver_get_frame_count());
      filestream_write_file(ack, value, strlen(value));
   }
}

int video_screens_test_iterate(void)
{
   static unsigned applied;
   static unsigned sync_serial;
   static uint64_t sync_target;
   static uint64_t sync_shown;
   const char *path = getenv("RA_SCREEN_TEST_SCRIPT");
   int result = runloop_iterate();
   /* Frames the core ran, and as many put on screen: threaded video
    * replaces most of the first where drawing is slow, and what follows
    * a sync looks at the screen. */
   if (     sync_serial
         && video_driver_get_frame_count() >= sync_target
         && video_thread_swap_count()      >= sync_shown)
   {
      applied = sync_serial;
      sync_serial = 0;
      video_screens_test_ack(applied);
   }
   else if (!sync_serial && path)
   {
      RFILE *file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE);
      if (file)
      {
         char text[128];
         if (filestream_gets(file, text, sizeof(text)))
         {
            unsigned serial, screen, visible, frames, i;
            float x, scale;
            char cmd[32], arg[64];
            if (     sscanf(text, "%u %u %f %f %u",
                     &serial, &screen, &x, &scale, &visible) == 5
                  && serial > applied && screen <= RETRO_VIDEO_VIEWS_MAX)
            {
               settings_t *settings = config_get_ptr();
               for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
                  if (screen == i || screen == RETRO_VIDEO_VIEWS_MAX)
                  {
                     settings->floats.video_screen_xr_x[i] = x;
                     settings->floats.video_screen_xr_scale[i] = scale;
                     settings->bools.video_screen_xr_visible[i] = visible != 0;
                  }
               applied = serial;
               video_screens_test_ack(applied);
            }
            else if (sscanf(text, "%u %31s %u %63s",
                     &serial, cmd, &screen, arg) == 4
                  && serial > applied
                  && strcmp(cmd, "display") == 0
                  && screen < RETRO_VIDEO_VIEWS_MAX)
            {
               if (strcmp(arg, "default") == 0)
                  video_driver_screen_set(screen,
                        VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY),
                        NULL);
               else
               {
                  video_screen_values_t values;
                  memset(&values, 0, sizeof(values));
                  strlcpy(values.display,
                        strcmp(arg, "auto") == 0 ? "" : arg,
                        sizeof(values.display));
                  video_driver_screen_set(screen,
                        VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY),
                        &values);
               }
               applied = serial;
               video_screens_test_ack(applied);
            }
            else if (sscanf(text, "%u %31s %63s",
                     &serial, cmd, arg) == 3
                  && serial > applied
                  && strcmp(cmd, "driver") == 0)
            {
               settings_t *settings = config_get_ptr();
               if (settings)
               {
                  strlcpy(settings->arrays.video_driver, arg,
                        sizeof(settings->arrays.video_driver));
                  command_event(CMD_EVENT_REINIT, NULL);
               }
               applied = serial;
               video_screens_test_ack(applied);
            }
            else if (sscanf(text, "%u %31s %u",
                     &serial, cmd, &frames) == 3
                  && serial > applied
                  && strcmp(cmd, "sync") == 0)
            {
               sync_serial = serial;
               sync_target = video_driver_get_frame_count() + frames;
               sync_shown  = video_thread_swap_count() + frames;
               if (!frames)
               {
                  applied = sync_serial;
                  sync_serial = 0;
                  video_screens_test_ack(applied);
               }
            }
            else if (sscanf(text, "%u %31s", &serial, cmd) == 2
                  && serial > applied
                  && strcmp(cmd, "restart") == 0)
            {
               command_event(CMD_EVENT_REINIT, NULL);
               applied = serial;
               video_screens_test_ack(applied);
            }
         }
         filestream_close(file);
      }
   }
   return result;
}
#endif

/* A driver that draws views itself, and the screens' own windows while
 * window_test_flags says so: frame() keeps the windows it was handed. */
static uint32_t window_test_flags;
static unsigned window_test_frames;
static const video_windows_frame_t *window_test_handed;
static video_windows_frame_t window_test_seen;
static video_driver_t window_test_driver;
static video_poke_interface_t window_test_poke;
static video_driver_t *window_test_saved_video;
static const video_poke_interface_t *window_test_saved_poke;
static void *window_test_saved_data;
static uint32_t window_test_saved_flags;
static unsigned window_test_saved_dims;
static uint32_t window_test_saved_runloop;
static enum rarch_core_type window_test_saved_core;

static bool window_test_frame(void *data, const void *frame, unsigned dims,
      uint64_t count, unsigned pitch, const char *msg,
      video_frame_info_t *info)
{
   (void)data;
   (void)frame;
   (void)dims;
   (void)count;
   (void)pitch;
   (void)msg;
   window_test_frames++;
   window_test_handed = info->windows;
   if (info->windows)
      window_test_seen = *info->windows;
   window_test_settings    = info->views_settings;
   window_test_seen_views  = info->views;
   window_test_seen_placed = info->views_layout.num_placements;
   window_test_seen_layout = info->views_layout;
   window_test_seen_xr     = info->headset_screens[1];
   return true;
}

static void window_test_viewport(void *data, struct video_viewport *vp)
{
   (void)data;
   vp->pos       = VIDEO_POS_PACK(0, 0);
   vp->dims      = VIDEO_SCALE_PACK(800, 480);
   vp->full_dims = VIDEO_SCALE_PACK(800, 480);
}

static uint32_t window_test_get_flags(void *data)
{
   (void)data;
   return window_test_flags;
}

/* Two 4x2 screens side by side in an 8x2 frame */
static void window_test_views(void)
{
   static struct retro_video_view views[2];
   struct retro_video_views map;
   memset(views, 0, sizeof(views));
   views[0].width  = views[1].width  = 4;
   views[0].height = views[1].height = 2;
   views[1].x      = 4;
   views[1].screen = 1;
   memset(&map, 0, sizeof(map));
   map.views     = views;
   map.num_views = 2;
   CHECK(video_driver_set_views(&map));
}

/* One screen: the 8x2 frame, or with @eyes a half for each eye */
static void window_test_one_screen(bool eyes)
{
   static struct retro_video_view views[2];
   struct retro_video_views map;
   memset(views, 0, sizeof(views));
   views[0].width  = views[1].width  = eyes ? 4 : 8;
   views[0].height = views[1].height = 2;
   views[1].x      = 4;
   if (eyes)
   {
      views[0].eye = RETRO_VIDEO_VIEW_EYE_LEFT;
      views[1].eye = RETRO_VIDEO_VIEW_EYE_RIGHT;
   }
   memset(&map, 0, sizeof(map));
   map.views     = views;
   map.num_views = eyes ? 2 : 1;
   CHECK(video_driver_set_views(&map));
}

/* window_test_views() drawn by the test driver into an 800x480
 * window, the second screen Separate */
static void window_test_begin(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   memset(&window_test_driver, 0, sizeof(window_test_driver));
   window_test_driver.frame         = window_test_frame;
   window_test_driver.viewport_info = window_test_viewport;
   window_test_driver.ident         = "window_test";
   memset(&window_test_poke, 0, sizeof(window_test_poke));
   window_test_poke.get_flags       = window_test_get_flags;
   window_test_saved_video  = video_st->current_video;
   window_test_saved_poke   = video_st->poke;
   window_test_saved_data   = video_st->data;
   window_test_saved_flags  = video_st->main_flags;
   window_test_saved_dims   = video_driver_get_output_dims();
   /* As before a driver's init: the title mailbox the frames use */
   video_driver_lock_new();
   video_st->current_video  = &window_test_driver;
   video_st->poke           = &window_test_poke;
   video_st->data           = &window_test_driver;
   video_st->main_flags    |= VIDEO_FLAG_ACTIVE;
   /* As init caches it; a test sets it beside window_test_flags */
   window_test_saved_images = video_st->views_images;
   video_st->views_images   = window_test_driver.views_images;
   video_driver_set_output_dims(VIDEO_SCALE_PACK(800, 480));
   /* A core runs, and placement decides afresh */
   window_test_saved_runloop = runloop_state_get_ptr()->flags;
   window_test_saved_core    = runloop_state_get_ptr()->current_core_type;
   runloop_state_get_ptr()->flags            |= RUNLOOP_FLAG_CORE_RUNNING;
   runloop_state_get_ptr()->current_core_type = CORE_TYPE_PLAIN;
   video_windows_host_reset(&video_st->windows_host);
   settings->bools.video_windows_enable          = true;
   settings->arrays.video_screen_display[1][0]   = '\0';
   window_test_flags = (1u << GFX_CTX_FLAGS_VIDEO_VIEWS)
                     | (1u << GFX_CTX_FLAGS_VIDEO_WINDOWS);
   window_test_views();
}

static void window_test_run(void)
{
   static uint32_t pixels[8 * 2];
   window_test_frames = 0;
   window_test_handed = NULL;
   video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
   CHECK(window_test_frames == 1);
}

static void window_test_end(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   video_driver_clear_views();
   video_st->current_video = window_test_saved_video;
   video_st->poke          = window_test_saved_poke;
   video_st->data          = window_test_saved_data;
   video_st->main_flags    = window_test_saved_flags;
   video_st->views_images  = window_test_saved_images;
   video_driver_set_output_dims(window_test_saved_dims);
   config_get_ptr()->bools.video_windows_enable = false;
   runloop_state_get_ptr()->flags             = window_test_saved_runloop;
   runloop_state_get_ptr()->current_core_type = window_test_saved_core;
}

static unsigned window_test_placements(void)
{
   const video_views_layout_t *layout = video_driver_get_views_layout();
   return layout ? layout->num_placements : 0;
}

/* video_screenN_display: saved, overridden, and Auto when absent */
static void test_window_display_config(void)
{
   static rarch_system_info_t system_info;
   settings_t *settings = config_get_ptr();
   config_file_t *conf;
   char value[64];
   unsigned i;
   memset(&system_info, 0, sizeof(system_info));
   system_info.info.library_name = "video_screens_test";
   load_fixture("");
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      CHECK(!settings->arrays.video_screen_display[i][0]);

   load_fixture("video_screen1_window_mode = \"1\"\n"
         "video_screen1_display = \"DP Screen\"\n"
         "video_screen2_display = \"Screen-2 2\"\n");
   CHECK(string_is_equal(settings->arrays.video_screen_display[0], "DP Screen"));
   CHECK(string_is_equal(settings->arrays.video_screen_display[1], "Screen-2 2"));
   CHECK(!settings->arrays.video_screen_display[2][0]);

   /* A minimal save keeps only names that are set */
   settings->bools.config_save_minimal = true;
   CHECK(config_save_file(saved_path));
   conf = config_file_new_from_path_to_string(saved_path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(config_get_array(conf, "video_screen1_display", value, sizeof(value))
            && string_is_equal(value, "DP Screen"));
      CHECK(config_get_array(conf, "video_screen2_display", value, sizeof(value))
            && string_is_equal(value, "Screen-2 2"));
      CHECK(config_get_entry(conf, "video_screen3_display") == NULL);
      config_file_free(conf);
   }
   settings->bools.config_save_minimal = false;
   CHECK(config_save_file(saved_path));
   conf = config_file_new_from_path_to_string(saved_path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(config_get_entry(conf, "video_screen8_display") != NULL);
      config_file_free(conf);
   }

   /* An override sets and clears names; only the changed ones are
    * written */
   write_config(override_path, "video_screen1_display = \"\"\n"
         "video_screen3_display = \"Screen-2\"\n");
   CHECK(config_load_override_file(override_path));
   CHECK(!settings->arrays.video_screen_display[0][0]);
   CHECK(string_is_equal(settings->arrays.video_screen_display[1], "Screen-2 2"));
   CHECK(string_is_equal(settings->arrays.video_screen_display[2], "Screen-2"));
   path_set(RARCH_PATH_BASENAME, "window_names.rom");
   CHECK(config_save_overrides(OVERRIDE_GAME, &system_info, false, NULL) == 1);
   strlcpy(generated_path, path_get(RARCH_PATH_CONFIG_OVERRIDE), sizeof(generated_path));
   conf = config_file_new_from_path_to_string(generated_path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(config_get_array(conf, "video_screen1_display", value, sizeof(value))
            && !value[0]);
      CHECK(config_get_array(conf, "video_screen3_display", value, sizeof(value))
            && string_is_equal(value, "Screen-2"));
      CHECK(config_get_entry(conf, "video_screen2_display") == NULL);
      config_file_free(conf);
   }
   CHECK(config_unload_override());
   CHECK(string_is_equal(settings->arrays.video_screen_display[0], "DP Screen"));
   CHECK(!settings->arrays.video_screen_display[2][0]);
   path_clear(RARCH_PATH_BASENAME);

   /* A load starts from Auto */
   load_fixture("");
   CHECK(!settings->arrays.video_screen_display[0][0]);
}

/* Per-display HDR slots: bad values load as Default, slots left all
 * Default, nameless or repeating a display are dropped */
static void check_hdr_display_slots(const settings_t *settings)
{
   unsigned i;
   CHECK(string_is_equal(settings->arrays.video_hdr_display_name[0], "DP-2"));
   CHECK(settings->uints.video_hdr_display_mode[0] == VIDEO_HDR_DISPLAY_MODE_HDR10);
   CHECK(settings->floats.video_hdr_display_paper_white_nits[0] == 400.0f);
   CHECK(settings->floats.video_hdr_display_menu_nits[0] == 0.0f);
   CHECK(string_is_equal(settings->arrays.video_hdr_display_name[1], "Built-in Screen"));
   CHECK(settings->uints.video_hdr_display_mode[1] == VIDEO_HDR_DISPLAY_MODE_DEFAULT);
   CHECK(settings->floats.video_hdr_display_paper_white_nits[1] == 0.0f);
   CHECK(settings->floats.video_hdr_display_menu_nits[1] == 150.0f);
   CHECK(string_is_equal(settings->arrays.video_hdr_display_name[2], "Gone"));
   CHECK(settings->uints.video_hdr_display_mode[2] == VIDEO_HDR_DISPLAY_MODE_OFF);
   for (i = 3; i < VIDEO_HDR_DISPLAYS_MAX; i++)
      CHECK(!settings->arrays.video_hdr_display_name[i][0]);
   CHECK(string_is_equal(settings->arrays.video_hdr_main_display, "DP-2"));
}

/* Slots first to VIDEO_HDR_DISPLAYS_MAX, counted from 1, have no keys */
static void check_hdr_display_keys_unset(config_file_t *conf, unsigned first)
{
   static const char *fields[] = {"name", "mode", "paper_white_nits", "menu_nits"};
   char key[64];
   unsigned i, j;
   for (i = first; i <= VIDEO_HDR_DISPLAYS_MAX; i++)
      for (j = 0; j < ARRAY_SIZE(fields); j++)
      {
         snprintf(key, sizeof(key), "video_hdr_display%u_%s", i, fields[j]);
         CHECK(config_get_entry(conf, key) == NULL);
      }
}

static void test_hdr_display_config(void)
{
   /* Over C89's 509 characters as one literal */
   static const char *fixture[] = {
      "video_hdr_main_display = \"DP-2\"\n",
      "video_hdr_display1_name = \"DP-2\"\n",
      "video_hdr_display1_mode = \"1\"\n",
      "video_hdr_display1_paper_white_nits = \"400\"\n",
      "video_hdr_display2_name = \"Built-in Screen\"\n",
      "video_hdr_display2_menu_nits = \"150\"\n",
      "video_hdr_display3_name = \"Gone\"\n",
      "video_hdr_display3_mode = \"0\"\n",
      "video_hdr_display4_name = \"Defaults\"\n",
      "video_hdr_display5_mode = \"2\"\n",
      "video_hdr_display6_name = \"Bad\"\n",
      "video_hdr_display6_mode = \"7\"\n",
      "video_hdr_display6_paper_white_nits = \"-5\"\n",
      "video_hdr_display6_menu_nits = \"20\"\n",
      "video_hdr_display7_name = \"DP-2\"\n",
      "video_hdr_display7_mode = \"2\"\n"
   };
   static rarch_system_info_t system_info;
   static char text[1024];
   settings_t *settings = config_get_ptr();
   config_file_t *conf;
   char value[64];
   float nits;
   unsigned hdr_mode;
   unsigned i;
   memset(&system_info, 0, sizeof(system_info));
   system_info.info.library_name = "video_screens_test";
   text[0] = '\0';
   for (i = 0; i < ARRAY_SIZE(fixture); i++)
      strlcat(text, fixture[i], sizeof(text));
   load_fixture(text);
   check_hdr_display_slots(settings);

   /* Slots are written at their own index, minimal or not */
   for (i = 0; i < 2; i++)
   {
      settings->bools.config_save_minimal = !i;
      CHECK(config_save_file(saved_path));
      conf = config_file_new_from_path_to_string(saved_path);
      CHECK(conf != NULL);
      if (!conf)
         continue;
      CHECK(config_get_array(conf, "video_hdr_display1_name", value, sizeof(value))
            && string_is_equal(value, "DP-2"));
      CHECK(config_get_array(conf, "video_hdr_display1_mode", value, sizeof(value))
            && string_is_equal(value, "1"));
      CHECK(config_get_float(conf, "video_hdr_display1_paper_white_nits", &nits)
            && nits == 400.0f);
      CHECK(config_get_entry(conf, "video_hdr_display1_menu_nits") == NULL);
      CHECK(config_get_float(conf, "video_hdr_display2_menu_nits", &nits)
            && nits == 150.0f);
      CHECK(config_get_entry(conf, "video_hdr_display2_mode") == NULL);
      CHECK(config_get_array(conf, "video_hdr_display3_mode", value, sizeof(value))
            && string_is_equal(value, "0"));
      check_hdr_display_keys_unset(conf, 4);
      CHECK(config_get_array(conf, "video_hdr_main_display", value, sizeof(value))
            && string_is_equal(value, "DP-2"));
      config_file_free(conf);
   }
   path_set(RARCH_PATH_CONFIG, saved_path);
   config_load();
   check_hdr_display_slots(settings);

   /* An override neither sets the slots nor saves them, and an edit
    * made under it survives the unload */
   hdr_mode = settings->uints.video_hdr_mode;
   write_config(override_path, "video_hdr_mode = \"2\"\n"
         "video_hdr_display1_mode = \"2\"\n"
         "video_hdr_main_display = \"X\"\n");
   CHECK(config_load_override_file(override_path));
   CHECK(settings->uints.video_hdr_mode == 2);
   CHECK(settings->uints.video_hdr_display_mode[0] == VIDEO_HDR_DISPLAY_MODE_HDR10);
   CHECK(string_is_equal(settings->arrays.video_hdr_main_display, "DP-2"));
   settings->floats.video_hdr_display_paper_white_nits[1] = 300.0f;
   path_set(RARCH_PATH_BASENAME, "hdr_displays.rom");
   CHECK(config_save_overrides(OVERRIDE_GAME, &system_info, false, NULL) == 1);
   strlcpy(generated_path, path_get(RARCH_PATH_CONFIG_OVERRIDE), sizeof(generated_path));
   conf = config_file_new_from_path_to_string(generated_path);
   CHECK(conf != NULL);
   if (conf)
   {
      check_hdr_display_keys_unset(conf, 1);
      CHECK(config_get_entry(conf, "video_hdr_main_display") == NULL);
      config_file_free(conf);
   }
   CHECK(config_unload_override());
   CHECK(settings->uints.video_hdr_mode == hdr_mode);
   CHECK(settings->floats.video_hdr_display_paper_white_nits[1] == 300.0f);
   path_clear(RARCH_PATH_BASENAME);

   load_fixture("");
   for (i = 0; i < VIDEO_HDR_DISPLAYS_MAX; i++)
      CHECK(!settings->arrays.video_hdr_display_name[i][0]);
   CHECK(!settings->arrays.video_hdr_main_display[0]);
}

/* video_screenN_window_mode, saved before a display could be Off: read
 * on load, never written again */
static void test_window_migration(void)
{
   static rarch_system_info_t system_info;
   settings_t *settings = config_get_ptr();
   config_file_t *conf;
   char value[64];
   unsigned minimal;
   memset(&system_info, 0, sizeof(system_info));
   system_info.info.library_name = "video_screens_test";

   /* migration: old Hidden becomes Off */
   load_fixture("video_screen1_window_mode = \"2\"\n"
         "video_screen3_window_mode = \"2\"\n"
         "video_screen3_display = \"\"\n");
   CHECK(string_is_equal(settings->arrays.video_screen_display[0],
            VIDEO_WINDOW_DISPLAY_OFF));
   CHECK(!settings->arrays.video_screen_display[1][0]);
   CHECK(string_is_equal(settings->arrays.video_screen_display[2],
            VIDEO_WINDOW_DISPLAY_OFF));

   /* migration: old With RetroArch becomes Main Window past Screen 1;
    * Screen 1's, Separate and no mode stay Auto */
   load_fixture("video_screen1_window_mode = \"0\"\n"
         "video_screen2_window_mode = \"0\"\n"
         "video_screen3_window_mode = \"1\"\n"
         "video_screen4_window_mode = \"2\"\n");
   CHECK(!settings->arrays.video_screen_display[0][0]);
   CHECK(string_is_equal(settings->arrays.video_screen_display[1],
            VIDEO_WINDOW_DISPLAY_MAIN));
   CHECK(!settings->arrays.video_screen_display[2][0]);
   CHECK(string_is_equal(settings->arrays.video_screen_display[3],
            VIDEO_WINDOW_DISPLAY_OFF));
   CHECK(!settings->arrays.video_screen_display[4][0]);
   load_fixture("video_screen2_window_mode = \"0\"\n"
         "video_screen2_display = \"DP-1\"\n");
   CHECK(string_is_equal(settings->arrays.video_screen_display[1], "DP-1"));

   /* migration: a display key wins over the old mode */
   load_fixture("video_screen1_window_mode = \"2\"\n"
         "video_screen1_display = \"Screen-2\"\n"
         "video_screen2_window_mode = \"0\"\n"
         "video_screen2_display = \"off\"\n");
   CHECK(string_is_equal(settings->arrays.video_screen_display[0],
            "Screen-2"));
   CHECK(string_is_equal(settings->arrays.video_screen_display[1],
            VIDEO_WINDOW_DISPLAY_OFF));

   /* An old override's Hidden over a base saved since */
   load_fixture("video_screen2_display = \"\"\n");
   write_config(override_path, "video_screen2_window_mode = \"2\"\n");
   CHECK(config_load_override_file(override_path));
   CHECK(string_is_equal(settings->arrays.video_screen_display[1],
            VIDEO_WINDOW_DISPLAY_OFF));
   path_set(RARCH_PATH_BASENAME, "window_migration.rom");
   CHECK(config_save_overrides(OVERRIDE_GAME, &system_info, false, NULL) == 1);
   strlcpy(generated_path, path_get(RARCH_PATH_CONFIG_OVERRIDE),
         sizeof(generated_path));
   conf = config_file_new_from_path_to_string(generated_path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(config_get_array(conf, "video_screen2_display", value, sizeof(value))
            && string_is_equal(value, VIDEO_WINDOW_DISPLAY_OFF));
      CHECK(config_get_entry(conf, "video_screen2_window_mode") == NULL);
      config_file_free(conf);
   }
   CHECK(config_unload_override());
   CHECK(!settings->arrays.video_screen_display[1][0]);
   path_clear(RARCH_PATH_BASENAME);

   /* migration: the old mode key is not written */
   for (minimal = 0; minimal < 2; minimal++)
   {
      write_config(saved_path, "video_screen2_window_mode = \"2\"\n");
      load_fixture("video_screen2_window_mode = \"2\"\n");
      settings->bools.config_save_minimal = minimal != 0;
      CHECK(config_save_file(saved_path));
      conf = config_file_new_from_path_to_string(saved_path);
      CHECK(conf != NULL);
      if (conf)
      {
         CHECK(config_get_entry(conf, "video_screen2_window_mode") == NULL);
         CHECK(config_get_array(conf, "video_screen2_display", value,
                  sizeof(value))
               && string_is_equal(value, VIDEO_WINDOW_DISPLAY_OFF));
         config_file_free(conf);
      }
   }
   settings->bools.config_save_minimal = false;
   load_fixture("");
}

/* The menu's keys: defaults, saved, overridden, and kept in range */
static void test_window_menu_config(void)
{
   static rarch_system_info_t system_info;
   settings_t *settings = config_get_ptr();
   config_file_t *conf;
   char value[64];
   int number;
   memset(&system_info, 0, sizeof(system_info));
   system_info.info.library_name = "video_screens_test";
   CHECK(sizeof(settings->arrays.video_menu_display)
         == VIDEO_WINDOW_DISPLAY_NAME_SIZE);
   load_fixture("");
   CHECK(settings->uints.video_menu_follows == 0);
   CHECK(settings->uints.video_notifications_window
         == VIDEO_NOTIFICATIONS_WITH_GAME);
   CHECK(!settings->arrays.video_menu_display[0]);
   settings->bools.config_save_minimal = true;
   CHECK(config_save_file(saved_path));
   conf = config_file_new_from_path_to_string(saved_path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(config_get_entry(conf, "video_menu_follows") == NULL);
      CHECK(config_get_entry(conf, "video_menu_display") == NULL);
      CHECK(config_get_entry(conf, "video_notifications_window") == NULL);
      config_file_free(conf);
   }

   load_fixture("video_menu_follows = \"8\"\n"
         "video_menu_display = \"Screen-2\"\n"
         "video_notifications_window = \"1\"\n");
   CHECK(settings->uints.video_menu_follows == VIDEO_MENU_FOLLOWS_SEPARATE);
   CHECK(string_is_equal(settings->arrays.video_menu_display, "Screen-2"));
   CHECK(settings->uints.video_notifications_window
         == VIDEO_NOTIFICATIONS_WITH_MENU);
   CHECK(config_save_file(saved_path));
   conf = config_file_new_from_path_to_string(saved_path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(config_get_int(conf, "video_menu_follows", &number)
            && number == VIDEO_MENU_FOLLOWS_SEPARATE);
      CHECK(config_get_array(conf, "video_menu_display", value, sizeof(value))
            && string_is_equal(value, "Screen-2"));
      CHECK(config_get_int(conf, "video_notifications_window", &number)
            && number == VIDEO_NOTIFICATIONS_WITH_MENU);
      config_file_free(conf);
   }
   settings->bools.config_save_minimal = false;

   /* An override changes two; only those are written */
   write_config(override_path, "video_menu_follows = \"1\"\n"
         "video_menu_display = \"\"\n");
   CHECK(config_load_override_file(override_path));
   CHECK(settings->uints.video_menu_follows == 1);
   CHECK(!settings->arrays.video_menu_display[0]);
   CHECK(settings->uints.video_notifications_window
         == VIDEO_NOTIFICATIONS_WITH_MENU);
   path_set(RARCH_PATH_BASENAME, "window_menu.rom");
   CHECK(config_save_overrides(OVERRIDE_GAME, &system_info, false, NULL) == 1);
   strlcpy(generated_path, path_get(RARCH_PATH_CONFIG_OVERRIDE),
         sizeof(generated_path));
   conf = config_file_new_from_path_to_string(generated_path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(config_get_int(conf, "video_menu_follows", &number)
            && number == 1);
      CHECK(config_get_array(conf, "video_menu_display", value, sizeof(value))
            && !value[0]);
      CHECK(config_get_entry(conf, "video_notifications_window") == NULL);
      config_file_free(conf);
   }
   CHECK(config_unload_override());
   CHECK(settings->uints.video_menu_follows == VIDEO_MENU_FOLLOWS_SEPARATE);
   CHECK(string_is_equal(settings->arrays.video_menu_display, "Screen-2"));
   path_clear(RARCH_PATH_BASENAME);

   /* Out of range: the defaults */
   load_fixture("video_menu_follows = \"9\"\n"
         "video_notifications_window = \"2\"\n");
   CHECK(settings->uints.video_menu_follows == 0);
   CHECK(settings->uints.video_notifications_window
         == VIDEO_NOTIFICATIONS_WITH_GAME);
   load_fixture("");
}

/* A screen's own window, laid out from a frame's snapshot */
static void test_window_layout(void)
{
   video_windows_frame_t frame;
   video_views_layout_settings_t settings;
   video_views_layout_t layout;
   unsigned i;
   memset(&frame, 0, sizeof(frame));
   memset(&settings, 0, sizeof(settings));
   /* Three 100x100 screens stacked, screen 2 a stereo pair with its
    * right eye first */
   for (i = 0; i < 3; i++)
   {
      frame.core.views[i].screen = i;
      frame.core.views[i].y      = i * 100;
      frame.core.views[i].width  = frame.core.views[i].height = 100;
   }
   frame.core.views[3]     = frame.core.views[1];
   frame.core.views[3].eye = RETRO_VIDEO_VIEW_EYE_LEFT;
   frame.core.views[3].x   = 100;
   frame.core.views[1].eye = RETRO_VIDEO_VIEW_EYE_RIGHT;
   frame.core.num_views    = 4;
   frame.core.num_screens  = 3;
   frame.core_dims         = VIDEO_SCALE_PACK(200, 300);
   video_driver_window_layout_screens(&frame, &settings, 4u,
         VIDEO_SCALE_PACK(300, 200), &layout);
   CHECK(layout.num_placements == 1 && layout.placements[0].view == 2);
   CHECK(layout.placements[0].dst.dims == VIDEO_SCALE_PACK(200, 200));
   CHECK(layout.placements[0].dst.pos == VIDEO_POS_PACK(50, 0));
   /* One window for screens 1 and 2, stacked */
   video_driver_window_layout_screens(&frame, &settings, 6u,
         VIDEO_SCALE_PACK(300, 200), &layout);
   CHECK(layout.num_placements == 2);
   CHECK(layout.placements[0].view == 3 && layout.placements[1].view == 2);
   CHECK(layout.placements[0].dst.pos == VIDEO_POS_PACK(100, 0));
   CHECK(layout.placements[1].dst.pos == VIDEO_POS_PACK(100, 100));
   CHECK(layout.placements[1].dst.dims == VIDEO_SCALE_PACK(100, 100));
   settings.stretch = true;
   video_driver_window_layout_screens(&frame, &settings, 4u,
         VIDEO_SCALE_PACK(300, 200), &layout);
   CHECK(layout.placements[0].dst.dims == VIDEO_SCALE_PACK(300, 200));
   settings.stretch     = false;
   settings.stereo_mode = VIDEO_STEREO_MODE_SBS_FULL;
   video_driver_window_layout_screens(&frame, &settings, 2u,
         VIDEO_SCALE_PACK(400, 200), &layout);
   CHECK(layout.num_placements == 2);
   CHECK(layout.placements[0].view == 3 && layout.placements[1].view == 1);
   settings.swap_eyes = true;
   video_driver_window_layout_screens(&frame, &settings, 2u,
         VIDEO_SCALE_PACK(400, 200), &layout);
   CHECK(layout.placements[0].view == 1 && layout.placements[1].view == 3);
   video_driver_window_layout_screens(&frame, &settings, 32u,
         VIDEO_SCALE_PACK(400, 200), &layout);
   CHECK(layout.num_placements == 0);
}

static void window_test_display(video_window_display_t *d,
      unsigned ordinal, unsigned connection, bool own, const char *name)
{
   memset(d, 0, sizeof(*d));
   d->ordinal    = ordinal;
   d->connection = connection;
   d->own        = own;
   d->valid      = true;
   d->on         = true;
   d->physical   = true;
   /* Android's default display is listed first and takes no Presentation. */
   d->is_default = ordinal == 1;
   d->refused    = d->is_default;
   strlcpy(d->name, name, sizeof(d->name));
}

#ifdef HAVE_OVERLAY
/* Desktop, Overlay on Touch Screen: the overlay goes across Game Screen
 * 2's own window on the other touch monitor, waits for it to draw, and
 * then its touches are the overlay's; not to a monitor without touch,
 * nor with the setting off or no overlay up */
static void test_window_overlay_desktop(void)
{
   static input_overlay_t ol;
   static struct overlay page;
   video_window_display_t monitors[2];
   video_views_layout_t layout;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   input_driver_state_t *input_st = input_state_get_ptr();
   input_overlay_t *saved_ol      = input_st->overlay_ptr;
   bool saved_touch               = settings->bools.input_overlay_touch_screen;
   unsigned overlay_bit           = VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_OVERLAY);

   window_test_begin();
   window_test_flags = (1u << GFX_CTX_FLAGS_VIDEO_VIEWS)
                     | (1u << GFX_CTX_FLAGS_VIDEO_WINDOWS);
   settings->bools.video_windows_enable       = true;
   settings->bools.input_overlay_touch_screen = true;
   settings->arrays.video_screen_display[1][0] = '\0';
   memset(&ol, 0, sizeof(ol));
   ol.flags                = INPUT_OVERLAY_ALIVE | INPUT_OVERLAY_ENABLE;
   ol.active               = &page;
   input_st->overlay_ptr   = &ol;
   /* Two touch panels, RetroArch on the upper */
   window_test_display(&monitors[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "\\\\.\\DISPLAY1");
   window_test_display(&monitors[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "\\\\.\\DISPLAY2");
   monitors[0].monitor = monitors[1].monitor = true;
   monitors[0].touch   = monitors[1].touch   = true;
   monitors[0].dims    = monitors[1].dims    = VIDEO_SCALE_PACK(2880, 1800);
   monitors[1].pos     = VIDEO_POS_PACK(0, 1800);
   video_driver_publish_window_displays(monitors, 2);
   window_test_run();
   CHECK(window_test_seen.plan.separate_mask == 2u);
   CHECK(window_test_seen.window_ui[1] == overlay_bit);
   /* Not drawn yet: it waits, and its touches are not the overlay's;
    * a snapshot carries the targets the frame was laid out with, so
    * the next one has it */
   CHECK(video_st->windows_ui[VIDEO_WINDOW_UI_OVERLAY].window == 1);
   CHECK(video_st->windows_ui[VIDEO_WINDOW_UI_OVERLAY].wait);
   CHECK(!video_driver_overlay_on_touch_screen());
   CHECK(window_test_seen.ui[VIDEO_WINDOW_UI_MENU].window == 0);
   /* It drew: at its client size, and the touches are the overlay's */
   video_driver_window_layout_screens(&window_test_seen,
         &window_test_settings, 2u, VIDEO_SCALE_PACK(2880, 1800), &layout);
   video_driver_publish_window_layout(1, 9, 0, &layout,
         &window_test_seen.core, window_test_seen.core_dims,
         VIDEO_SCALE_PACK(2880, 1800));
   window_test_run();
   CHECK(window_test_seen.ui[VIDEO_WINDOW_UI_OVERLAY].window == 1);
   CHECK(!video_st->windows_ui[VIDEO_WINDOW_UI_OVERLAY].wait);
   CHECK(video_st->windows_ui[VIDEO_WINDOW_UI_OVERLAY].dims
         == VIDEO_SCALE_PACK(2880, 1800));
   CHECK(video_driver_overlay_on_touch_screen());
   /* The other panel takes no touch: the main window keeps it */
   monitors[1].touch = false;
   video_driver_publish_window_displays(monitors, 2);
   window_test_run();
   CHECK(!window_test_seen.window_ui[1]);
   CHECK(!video_st->windows_ui[VIDEO_WINDOW_UI_OVERLAY].window);
   CHECK(!video_driver_overlay_on_touch_screen());
   monitors[1].touch = true;
   video_driver_publish_window_displays(monitors, 2);
   /* The setting off, or no overlay up: the main window's */
   window_test_run();
   CHECK(video_st->windows_ui[VIDEO_WINDOW_UI_OVERLAY].window == 1);
   settings->bools.input_overlay_touch_screen = false;
   window_test_run();
   CHECK(!video_st->windows_ui[VIDEO_WINDOW_UI_OVERLAY].window);
   settings->bools.input_overlay_touch_screen = true;
   window_test_run();
   CHECK(video_st->windows_ui[VIDEO_WINDOW_UI_OVERLAY].window == 1);
   ol.flags &= ~INPUT_OVERLAY_ENABLE;
   window_test_run();
   CHECK(!video_st->windows_ui[VIDEO_WINDOW_UI_OVERLAY].window);

   video_driver_publish_window_layout(1, 0, 0, NULL, NULL, 0, 0);
   video_driver_publish_window_displays(NULL, 0);
   input_st->overlay_ptr                      = saved_ol;
   settings->bools.input_overlay_touch_screen = saved_touch;
   window_test_end();
}
#endif

static bool hdr_resolves_to(const char *key, unsigned mode,
      float paper_white_nits, float menu_nits)
{
   video_hdr_values_t values;
   video_driver_hdr_resolve(config_get_ptr(), key, &values);
   return values.mode == mode
      && values.paper_white_nits == paper_white_nits
      && values.menu_nits == menu_nits;
}

static void test_hdr_display_resolve(void)
{
   load_fixture(
         "video_hdr_mode = \"2\"\n"
         "video_hdr_paper_white_nits = \"200\"\n"
         "video_hdr_menu_nits = \"120\"\n"
         "video_hdr_display1_name = \"DP-2\"\n"
         "video_hdr_display1_mode = \"1\"\n"
         "video_hdr_display1_paper_white_nits = \"400\"\n"
         "video_hdr_display2_name = \"Screen-2\"\n"
         "video_hdr_display2_mode = \"0\"\n"
         "video_hdr_display3_name = \"Screen-2 2\"\n"
         "video_hdr_display3_menu_nits = \"300\"\n");
   CHECK(hdr_resolves_to("DP-2", 1, 400.0f, 120.0f));
   CHECK(hdr_resolves_to("Screen-2", 0, 200.0f, 120.0f));
   CHECK(hdr_resolves_to("Screen-2 2", 2, 200.0f, 300.0f));
   CHECK(hdr_resolves_to("Built-in Screen", 2, 200.0f, 120.0f));
   CHECK(hdr_resolves_to(NULL, 2, 200.0f, 120.0f));
   CHECK(hdr_resolves_to("", 2, 200.0f, 120.0f));
}

static void test_hdr_display_slot(void)
{
   static char text[2048];
   video_window_display_t d[VIDEO_HDR_DISPLAYS_MAX];
   settings_t *settings = config_get_ptr();
   char line[64];
   unsigned i;
   /* Over C89's 509 characters as one literal */
   text[0] = '\0';
   for (i = 0; i < VIDEO_HDR_DISPLAYS_MAX; i++)
   {
      if (i < 6)
         snprintf(line, sizeof(line),
               "video_hdr_display%u_name = \"U%u\"\n", i + 1, i + 1);
      else
         snprintf(line, sizeof(line), "video_hdr_display%u_name = \"%s\"\n",
               i + 1, i == 6 ? "A" : "B");
      strlcat(text, line, sizeof(text));
      snprintf(line, sizeof(line), "video_hdr_display%u_mode = \"1\"\n", i + 1);
      strlcat(text, line, sizeof(text));
      snprintf(line, sizeof(line),
            "video_hdr_display%u_paper_white_nits = \"300\"\n", i + 1);
      strlcat(text, line, sizeof(text));
      snprintf(line, sizeof(line),
            "video_hdr_display%u_menu_nits = \"200\"\n", i + 1);
      strlcat(text, line, sizeof(text));
   }
   load_fixture(text);
   window_test_display(&d[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN, true, "A");
   window_test_display(&d[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN, false, "B");
   window_test_display(&d[2], 3, VIDEO_WINDOW_CONNECTION_UNKNOWN, false, "C");
   CHECK(video_driver_hdr_display_slot(settings, "A", d, 3, false) == 6);
   CHECK(video_driver_hdr_display_slot(settings, "C", d, 3, false) == -1);
   /* No free slot: the lowest whose display is not listed */
   CHECK(video_driver_hdr_display_slot(settings, "C", d, 3, true) == 0);
   CHECK(string_is_equal(settings->arrays.video_hdr_display_name[0], "C"));
   CHECK(settings->uints.video_hdr_display_mode[0] == VIDEO_HDR_DISPLAY_MODE_DEFAULT);
   CHECK(settings->floats.video_hdr_display_paper_white_nits[0] == 0.0f);
   CHECK(settings->floats.video_hdr_display_menu_nits[0] == 0.0f);

   /* Never a listed display's slot */
   for (i = 0; i < VIDEO_HDR_DISPLAYS_MAX; i++)
      window_test_display(&d[i], i + 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
            i == 0, settings->arrays.video_hdr_display_name[i]);
   CHECK(video_driver_hdr_display_slot(settings, "D9", d,
            VIDEO_HDR_DISPLAYS_MAX, true) == -1);
   settings->arrays.video_hdr_display_name[3][0] = '\0';
   CHECK(video_driver_hdr_display_slot(settings, "D9", d,
            VIDEO_HDR_DISPLAYS_MAX, true) == 3);
   CHECK(string_is_equal(settings->arrays.video_hdr_display_name[3], "D9"));
   CHECK(settings->uints.video_hdr_display_mode[3] == VIDEO_HDR_DISPLAY_MODE_DEFAULT);
   CHECK(settings->floats.video_hdr_display_paper_white_nits[3] == 0.0f);
   CHECK(settings->floats.video_hdr_display_menu_nits[3] == 0.0f);
}

static void test_hdr_main_display(void)
{
   video_window_display_t d[2];
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   enum retro_pixel_format pix_fmt = video_st->pix_fmt;
   load_fixture(
         "video_hdr_mode = \"0\"\n"
         "video_hdr_main_display = \"DP-2\"\n"
         "video_hdr_display1_name = \"DP-2\"\n"
         "video_hdr_display1_mode = \"2\"\n"
         "video_hdr_display1_paper_white_nits = \"350\"\n");
   video_st->pix_fmt       = RETRO_PIXEL_FORMAT_0RGB1555;
   video_st->hdr_main_held = false;
   video_driver_publish_window_displays(NULL, 0);
   video_driver_hdr_main_adopt();
   CHECK(video_driver_hdr_main()->mode == 2);
   CHECK(video_driver_hdr_main()->paper_white_nits == 350.0f);

   window_test_display(&d[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "Built-in Screen");
   window_test_display(&d[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "DP-2");
   settings->flags &= ~SETTINGS_FLG_MODIFIED;
   video_driver_publish_window_displays(d, 2);
   video_driver_hdr_main_adopt();
   CHECK(video_driver_hdr_main()->mode == 0);
   CHECK(string_is_equal(settings->arrays.video_hdr_main_display,
            "Built-in Screen"));
   CHECK(settings->flags & SETTINGS_FLG_MODIFIED);

   d[0].own = false;
   d[1].own = true;
   video_driver_publish_window_displays(d, 2);
   video_driver_hdr_main_adopt();
   CHECK(video_driver_hdr_main()->mode == 2);
   CHECK(string_is_equal(settings->arrays.video_hdr_main_display, "DP-2"));

   d[1].own = false;
   video_driver_publish_window_displays(d, 2);
   video_driver_hdr_main_adopt();
   CHECK(video_driver_hdr_main()->mode == 2);
   CHECK(string_is_equal(settings->arrays.video_hdr_main_display, "DP-2"));

   /* Content sending HDR frames holds the mode, not the brightness */
   d[1].own          = true;
   video_st->pix_fmt = RETRO_PIXEL_FORMAT_HDR10_2101010;
   video_driver_publish_window_displays(d, 2);
   video_driver_hdr_main_adopt();
   CHECK(video_driver_hdr_main()->mode == 2);
   CHECK(video_st->hdr_main_held);
   d[0].own = true;
   d[1].own = false;
   video_driver_publish_window_displays(d, 2);
   video_driver_hdr_main_adopt();
   CHECK(video_driver_hdr_main()->mode == 2);
   CHECK(video_driver_hdr_main()->paper_white_nits
         == DEFAULT_VIDEO_HDR_PAPER_WHITE_NITS);
   /* As a core init leaves them */
   video_st->hdr_main_held = false;
   video_st->pix_fmt       = RETRO_PIXEL_FORMAT_0RGB1555;
   video_driver_hdr_main_adopt();
   CHECK(video_driver_hdr_main()->mode == 0);

   /* With no list, the remembered display's, and Video > HDR's once
    * there is none */
   video_driver_publish_window_displays(NULL, 0);
   strlcpy(settings->arrays.video_hdr_main_display, "DP-2",
         sizeof(settings->arrays.video_hdr_main_display));
   video_driver_hdr_main_adopt();
   CHECK(video_driver_hdr_main()->mode == 2);
   settings->arrays.video_hdr_main_display[0] = '\0';
   video_driver_hdr_main_adopt();
   CHECK(video_driver_hdr_main()->mode == 0);
   video_st->pix_fmt = pix_fmt;
}

static void test_hdr_main_metadata(void)
{
   struct retro_hdr_metadata hdr;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   void *data                     = video_st->data;
   load_fixture(
         "video_hdr_mode = \"1\"\n"
         "video_hdr_main_display = \"DP-2\"\n"
         "video_hdr_display1_name = \"DP-2\"\n"
         "video_hdr_display1_paper_white_nits = \"350\"\n");
   video_st->hdr_main_held = false;
   video_driver_publish_window_displays(NULL, 0);
   video_driver_hdr_main_adopt();
   settings->floats.video_hdr_display_paper_white_nits[0] = 400.0f;

   /* With a driver up, the values it was given, read by any thread
    * without comparing settings; settings once none is up */
   video_st->data = &hdr;
   memset(&hdr, 0, sizeof(hdr));
   hdr.version    = 1;
   hdr.size       = sizeof(hdr);
   CHECK(video_driver_get_display_metadata(
            RETRO_ENVIRONMENT_GET_HDR_METADATA, &hdr));
   CHECK(hdr.paper_white_nits == 350.0f);
   video_st->data = NULL;
   memset(&hdr, 0, sizeof(hdr));
   hdr.version    = 1;
   hdr.size       = sizeof(hdr);
   CHECK(video_driver_get_display_metadata(
            RETRO_ENVIRONMENT_GET_HDR_METADATA, &hdr));
   CHECK(hdr.paper_white_nits == 400.0f);
   video_st->data = data;
}

static void test_hdr_display_override(void)
{
   settings_t *settings = config_get_ptr();
   /* Minimal, so the unload puts back Default for what the file omits */
   load_fixture(
         "config_save_minimal = \"true\"\n"
         "video_hdr_mode = \"1\"\n"
         "video_hdr_display1_name = \"DP-2\"\n"
         "video_hdr_display1_mode = \"2\"\n");
   write_config(override_path, "video_hdr_mode = \"0\"\n"
         "video_hdr_paper_white_nits = \"250\"\n");
   CHECK(config_load_override_file(override_path));
   /* It reaches only what a display leaves at Default */
   CHECK(hdr_resolves_to("DP-2", 2, 250.0f,
            settings->floats.video_hdr_menu_nits));
   CHECK(hdr_resolves_to("Built-in Screen", 0, 250.0f,
            settings->floats.video_hdr_menu_nits));
   CHECK(config_unload_override());
   CHECK(hdr_resolves_to("Built-in Screen", 1,
            DEFAULT_VIDEO_HDR_PAPER_WHITE_NITS,
            settings->floats.video_hdr_menu_nits));

   /* The slots are left as they are across a load and a minimal unload:
    * an edit made in the session stays, an override's slot keys are not
    * read, and neither the defaults nor the file put the saved ones back */
   settings->uints.video_hdr_display_mode[0]             =
      VIDEO_HDR_DISPLAY_MODE_HDR10;
   settings->floats.video_hdr_display_paper_white_nits[0] = 300.0f;
   write_config(override_path, "video_hdr_paper_white_nits = \"250\"\n"
         "video_hdr_display1_name = \"HDMI-1\"\n"
         "video_hdr_display1_mode = \"0\"\n");
   CHECK(config_load_override_file(override_path));
   CHECK(string_is_equal(settings->arrays.video_hdr_display_name[0], "DP-2"));
   CHECK(hdr_resolves_to("DP-2", 1, 300.0f,
            settings->floats.video_hdr_menu_nits));
   CHECK(hdr_resolves_to("HDMI-1", 1, 250.0f,
            settings->floats.video_hdr_menu_nits));
   CHECK(config_unload_override());
   CHECK(hdr_resolves_to("DP-2", 1, 300.0f,
            settings->floats.video_hdr_menu_nits));
   /* An ordinary load reads the slots again */
   load_fixture(
         "config_save_minimal = \"true\"\n"
         "video_hdr_display1_name = \"HDMI-1\"\n"
         "video_hdr_display1_mode = \"2\"\n");
   CHECK(string_is_equal(settings->arrays.video_hdr_display_name[0],
            "HDMI-1"));
   CHECK(hdr_resolves_to("HDMI-1", 2, DEFAULT_VIDEO_HDR_PAPER_WHITE_NITS,
            settings->floats.video_hdr_menu_nits));
}

/* Whether @type's list has the row @name; NULL: any row */
static bool hdr_list_has(enum menu_displaylist_ctl_state type,
      const char *name)
{
   menu_rows_t list;
   size_t i;
   bool found = false;
   memset(&list, 0, sizeof(list));
   menu_displaylist_build_list(&list, config_get_ptr(), type, false);
   for (i = 0; i < list.size; i++)
      if (!name || string_is_equal(list.list[i].label, name))
         found = true;
   menu_rows_deinitialize(&list);
   return found;
}

static void test_hdr_menu_offered(void)
{
   video_window_display_t d[2];
   load_fixture("");
   video_driver_modify_disp_flags(0, VIDEO_FLAG_HDR_SUPPORT);
   video_driver_publish_window_displays(NULL, 0);
   CHECK(!video_driver_hdr_menu_offered());
   window_test_display(&d[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN, true, "A");
   window_test_display(&d[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN, false, "B");
   video_driver_publish_window_displays(d, 2);
   CHECK(!video_driver_hdr_menu_offered());
   /* A screen window's surface lists HDR */
   video_driver_set_window_hdr_seen(true);
   CHECK(video_driver_hdr_menu_offered());
   video_driver_set_window_hdr_seen(false);
   CHECK(!video_driver_hdr_menu_offered());
   d[1].hdr       = true;
   d[1].hdr_known = true;
   video_driver_publish_window_displays(d, 2);
   CHECK(video_driver_hdr_menu_offered());
   video_driver_publish_window_displays(NULL, 0);
   video_driver_modify_disp_flags(VIDEO_FLAG_HDR_SUPPORT, 0);
   CHECK(video_driver_hdr_menu_offered());
   video_driver_modify_disp_flags(0, VIDEO_FLAG_HDR_SUPPORT);
}

static void test_hdr_any_display_on(void)
{
   video_window_display_t d[2];
   settings_t *settings = config_get_ptr();
   load_fixture("video_hdr_mode = \"0\"\n");
   video_driver_publish_window_displays(NULL, 0);
   CHECK(!video_driver_hdr_any_display_on());
   window_test_display(&d[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN, true, "A");
   window_test_display(&d[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN, false, "B");
   video_driver_publish_window_displays(d, 2);
   CHECK(!video_driver_hdr_any_display_on());
   load_fixture(
         "video_hdr_mode = \"0\"\n"
         "video_hdr_display1_name = \"B\"\n"
         "video_hdr_display1_mode = \"1\"\n");
   CHECK(video_driver_hdr_any_display_on());
   load_fixture(
         "video_hdr_mode = \"1\"\n"
         "video_hdr_display1_name = \"A\"\n"
         "video_hdr_display1_mode = \"0\"\n"
         "video_hdr_display2_name = \"B\"\n"
         "video_hdr_display2_mode = \"0\"\n");
   CHECK(!video_driver_hdr_any_display_on());
   settings->arrays.video_hdr_display_name[1][0] = '\0';
   CHECK(video_driver_hdr_any_display_on());
   video_driver_publish_window_displays(NULL, 0);

   /* No list: the main window's display, as remembered */
   load_fixture(
         "video_hdr_mode = \"0\"\n"
         "video_hdr_main_display = \"B\"\n"
         "video_hdr_display1_name = \"B\"\n"
         "video_hdr_display1_mode = \"1\"\n");
   CHECK(video_driver_hdr_any_display_on());
   load_fixture(
         "video_hdr_mode = \"1\"\n"
         "video_hdr_main_display = \"B\"\n"
         "video_hdr_display1_name = \"B\"\n"
         "video_hdr_display1_mode = \"0\"\n");
   CHECK(!video_driver_hdr_any_display_on());
}

static void test_hdr_menu_gates(void)
{
   video_window_display_t d[2];
   settings_t *settings = config_get_ptr();
   load_fixture(
         "video_hdr_mode = \"0\"\n"
         "video_hdr_display1_name = \"B\"\n"
         "video_hdr_display1_mode = \"1\"\n");
   video_driver_modify_disp_flags(0, VIDEO_FLAG_HDR_SUPPORT);
   window_test_display(&d[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN, true, "A");
   window_test_display(&d[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN, false, "B");
   d[1].hdr       = true;
   d[1].hdr_known = true;
   video_driver_publish_window_displays(d, 2);
   CHECK(hdr_list_has(DISPLAYLIST_VIDEO_HDR_SETTINGS_LIST,
            "video_hdr_paper_white_nits"));
   CHECK(hdr_list_has(DISPLAYLIST_MENU_SETTINGS_LIST, "video_hdr_menu_nits"));
   settings->arrays.video_hdr_display_name[0][0] = '\0';
   CHECK(!hdr_list_has(DISPLAYLIST_VIDEO_HDR_SETTINGS_LIST,
            "video_hdr_paper_white_nits"));
   CHECK(!hdr_list_has(DISPLAYLIST_MENU_SETTINGS_LIST, "video_hdr_menu_nits"));
   d[1].hdr = false;
   video_driver_publish_window_displays(d, 2);
   CHECK(!hdr_list_has(DISPLAYLIST_VIDEO_HDR_SETTINGS_LIST, NULL));

   /* Menu Brightness needs a display that can show it */
   load_fixture("video_hdr_mode = \"1\"\n");
   CHECK(!hdr_list_has(DISPLAYLIST_MENU_SETTINGS_LIST, "video_hdr_menu_nits"));
   video_driver_publish_window_displays(NULL, 0);
   CHECK(!hdr_list_has(DISPLAYLIST_MENU_SETTINGS_LIST, "video_hdr_menu_nits"));
   video_driver_modify_disp_flags(VIDEO_FLAG_HDR_SUPPORT, 0);
   CHECK(hdr_list_has(DISPLAYLIST_MENU_SETTINGS_LIST, "video_hdr_menu_nits"));
   video_driver_modify_disp_flags(0, VIDEO_FLAG_HDR_SUPPORT);
}

static void hdr_menu_row_is(enum msg_hash_enums idx, const char *name,
      const char *desc)
{
   rarch_setting_t *row = menu_setting_find_enum(idx);
   CHECK(row != NULL);
   if (!row)
      return;
   CHECK(string_is_equal(row->name, name));
   CHECK(string_is_equal(row->short_description, desc));
}

/* A display's page: its own HDR Mode and brightness over Video > HDR's */
static void test_hdr_menu_rows(void)
{
   static char text[1024];
   static video_window_display_t d[2];
   settings_t *settings       = config_get_ptr();
   struct menu_state *menu_st = menu_state_get_ptr();
   bool wraparound            =
      settings->bools.menu_navigation_wraparound_enable;
   uint16_t menu_flags        = menu_st->flags;
   rarch_setting_t *row;
   char name[64];
   char desc[64];
   unsigned i;
   int slot;

   load_fixture(
         "video_hdr_mode = \"2\"\n"
         "video_hdr_paper_white_nits = \"200\"\n"
         "video_hdr_menu_nits = \"120\"\n");
   hdr_menu_row_is(MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_MODE,
         "video_hdr_display_mode", "HDR Mode");
   hdr_menu_row_is(MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_PAPER_WHITE_NITS,
         "video_hdr_display_paper_white_nits", "Brightness");
   hdr_menu_row_is(MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_MENU_NITS,
         "video_hdr_display_menu_nits", "Menu Brightness");
   for (i = 0; i < VIDEO_HDR_DISPLAYS_MAX; i++)
   {
      snprintf(name, sizeof(name), "video_hdr_display%u_settings", i + 1);
      snprintf(desc, sizeof(desc), "Display %u", i + 1);
      hdr_menu_row_is((enum msg_hash_enums)
            (MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_SETTINGS + i), name, desc);
   }
   CHECK(string_is_equal(menu_setting_video_hdr_display_key(), ""));

   window_test_display(&d[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN, true,
         "Built-in Screen");
   window_test_display(&d[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN, false,
         "DP-2");
   video_driver_publish_window_displays(d, 2);
   menu_setting_video_hdr_display_open("DP-2");
   CHECK(string_is_equal(menu_setting_video_hdr_display_key(), "DP-2"));

   /* HDR Mode: Default, each mode, then Default again frees the slot */
   settings->flags &= ~SETTINGS_FLG_MODIFIED;
   menu_st->flags  &= ~(MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                      | MENU_ST_FLAG_PREVENT_POPULATE);
   menu_value("video_hdr_display_mode", "Default");
   menu_action("video_hdr_display_mode", MENU_ACTION_RIGHT);
   menu_value("video_hdr_display_mode",
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_HDR_MODE_HDR10));
   slot = video_driver_hdr_display_slot(settings, "DP-2", NULL, 0, false);
   CHECK(slot >= 0 && settings->uints.video_hdr_display_mode[slot]
         == VIDEO_HDR_DISPLAY_MODE_HDR10);
   CHECK(settings->flags & SETTINGS_FLG_MODIFIED);
   CHECK(menu_st->flags & MENU_ST_FLAG_ENTRIES_NEED_REFRESH);
   CHECK(menu_st->flags & MENU_ST_FLAG_PREVENT_POPULATE);
   menu_action("video_hdr_display_mode", MENU_ACTION_RIGHT);
   menu_value("video_hdr_display_mode",
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_HDR_MODE_SCRGB));
   CHECK(slot >= 0 && settings->uints.video_hdr_display_mode[slot]
         == VIDEO_HDR_DISPLAY_MODE_SCRGB);
   menu_action("video_hdr_display_mode", MENU_ACTION_RIGHT);
   menu_value("video_hdr_display_mode",
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_HDR_MODE_OFF));
   CHECK(slot >= 0 && settings->uints.video_hdr_display_mode[slot]
         == VIDEO_HDR_DISPLAY_MODE_OFF);
   for (i = 0; i < 3; i++)
      menu_action("video_hdr_display_mode", MENU_ACTION_LEFT);
   menu_value("video_hdr_display_mode", "Default");
   CHECK(slot >= 0 && !settings->arrays.video_hdr_display_name[slot][0]);

   /* Brightness: off Default at the value it followed */
   menu_value("video_hdr_display_paper_white_nits", "Default");
   menu_action("video_hdr_display_paper_white_nits", MENU_ACTION_RIGHT);
   slot = video_driver_hdr_display_slot(settings, "DP-2", NULL, 0, false);
   CHECK(slot >= 0
         && settings->floats.video_hdr_display_paper_white_nits[slot] == 200.0f);
   menu_value("video_hdr_display_paper_white_nits", "200");
   menu_action("video_hdr_display_paper_white_nits", MENU_ACTION_RIGHT);
   CHECK(slot >= 0
         && settings->floats.video_hdr_display_paper_white_nits[slot] == 210.0f);
   menu_value("video_hdr_display_paper_white_nits", "210");
   menu_action("video_hdr_display_paper_white_nits", MENU_ACTION_START);
   menu_value("video_hdr_display_paper_white_nits", "Default");
   CHECK(slot >= 0 && !settings->arrays.video_hdr_display_name[slot][0]);

   /* Menu Brightness: under 40 is Default */
   menu_action("video_hdr_display_menu_nits", MENU_ACTION_RIGHT);
   slot = video_driver_hdr_display_slot(settings, "DP-2", NULL, 0, false);
   CHECK(slot >= 0
         && settings->floats.video_hdr_display_menu_nits[slot] == 120.0f);
   row = menu_setting_find("video_hdr_display_menu_nits");
   CHECK(row != NULL);
   if (row)
   {
      *row->value.target.unsigned_integer = 40;
      row->actions->change(row);
   }
   CHECK(slot >= 0
         && settings->floats.video_hdr_display_menu_nits[slot] == 40.0f);
   menu_action("video_hdr_display_menu_nits", MENU_ACTION_LEFT);
   menu_value("video_hdr_display_menu_nits", "Default");
   CHECK(slot >= 0 && !settings->arrays.video_hdr_display_name[slot][0]);

   /* Unplugged, its page still writes its own slot */
   video_driver_publish_window_displays(d, 1);
   menu_action("video_hdr_display_paper_white_nits", MENU_ACTION_RIGHT);
   slot = video_driver_hdr_display_slot(settings, "DP-2", NULL, 0, false);
   CHECK(slot >= 0
         && settings->floats.video_hdr_display_paper_white_nits[slot] == 200.0f);

   /* The value followed, to tens; one that rounds to 0 keeps the step */
   load_fixture("");
   CHECK(video_driver_hdr_display_slot(settings, "DP-2", NULL, 0, false) < 0);
   settings->floats.video_hdr_paper_white_nits = 196.0f;
   menu_action("video_hdr_display_paper_white_nits", MENU_ACTION_RIGHT);
   slot = video_driver_hdr_display_slot(settings, "DP-2", NULL, 0, false);
   CHECK(slot >= 0
         && settings->floats.video_hdr_display_paper_white_nits[slot] == 200.0f);
   menu_action("video_hdr_display_paper_white_nits", MENU_ACTION_START);
   settings->floats.video_hdr_paper_white_nits = 4.0f;
   menu_action("video_hdr_display_paper_white_nits", MENU_ACTION_RIGHT);
   slot = video_driver_hdr_display_slot(settings, "DP-2", NULL, 0, false);
   CHECK(slot >= 0
         && settings->floats.video_hdr_display_paper_white_nits[slot] == 10.0f);

   /* A step ending at Default takes no slot, even with all eight taken
    * by displays not listed */
   text[0] = '\0';
   for (i = 0; i < VIDEO_HDR_DISPLAYS_MAX; i++)
   {
      snprintf(name, sizeof(name),
            "video_hdr_display%u_name = \"U%u\"\n", i + 1, i + 1);
      strlcat(text, name, sizeof(text));
      snprintf(name, sizeof(name),
            "video_hdr_display%u_mode = \"1\"\n", i + 1);
      strlcat(text, name, sizeof(text));
   }
   load_fixture(text);
   video_driver_publish_window_displays(d, 2);
   settings->bools.menu_navigation_wraparound_enable = false;
   menu_action("video_hdr_display_mode", MENU_ACTION_LEFT);
   menu_action("video_hdr_display_paper_white_nits", MENU_ACTION_LEFT);
   menu_action("video_hdr_display_menu_nits", MENU_ACTION_START);
   /* From Default, Video > HDR's 30 is under 40 */
   settings->floats.video_hdr_menu_nits = 30.0f;
   menu_action("video_hdr_display_menu_nits", MENU_ACTION_RIGHT);
   for (i = 0; i < VIDEO_HDR_DISPLAYS_MAX; i++)
   {
      snprintf(name, sizeof(name), "U%u", i + 1);
      CHECK(string_is_equal(settings->arrays.video_hdr_display_name[i],
               name));
      CHECK(settings->uints.video_hdr_display_mode[i]
            == VIDEO_HDR_DISPLAY_MODE_HDR10);
      CHECK(settings->floats.video_hdr_display_paper_white_nits[i] == 0.0f);
      CHECK(settings->floats.video_hdr_display_menu_nits[i] == 0.0f);
   }
   settings->bools.menu_navigation_wraparound_enable = wraparound;
   video_driver_publish_window_displays(NULL, 0);
   menu_setting_video_hdr_display_open(NULL);
   menu_st->flags = menu_flags;
   load_fixture("");
}

/* The frame's snapshot of the screens' windows, and the main window's
 * layout without the screens that have windows of their own */
static void test_window_frame(void)
{
   video_window_display_t monitors[2];
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   unsigned restore, retry;
   window_test_begin();
   window_test_flags = 1u << GFX_CTX_FLAGS_VIDEO_VIEWS;
   window_test_run();
   CHECK(window_test_placements() == 2);
   CHECK(window_test_handed == NULL);

   window_test_flags |= 1u << GFX_CTX_FLAGS_VIDEO_WINDOWS;
   window_test_run();
   CHECK(window_test_placements() == 1
         && video_driver_get_views_layout()->placements[0].view == 0);
   CHECK(window_test_handed != NULL);
   CHECK(window_test_seen.plan.main_mask == 1u);
   CHECK(window_test_seen.plan.separate_mask == 2u);
   CHECK(window_test_seen.settings[1].mode == VIDEO_WINDOW_SEPARATE);
   CHECK(window_test_seen.core.num_views == 2);
   CHECK(window_test_seen.core.views[1].x == 4);
   CHECK(window_test_seen.core_dims == VIDEO_SCALE_PACK(8, 2));
   restore = window_test_seen.restore;

   /* Off: in no window */
   strlcpy(settings->arrays.video_screen_display[1], VIDEO_WINDOW_DISPLAY_OFF,
         sizeof(settings->arrays.video_screen_display[1]));
   settings->uints.video_screen_window_pos[1]  = VIDEO_POS_PACK(-20, 30);
   window_test_run();
   CHECK(window_test_placements() == 1);
   CHECK(window_test_seen.plan.hidden_mask == 2u);
   CHECK(window_test_seen.settings[1].mode == VIDEO_WINDOW_HIDDEN);
   CHECK(window_test_seen.settings[0].mode == VIDEO_WINDOW_ATTACHED);
   CHECK(window_test_seen.settings[1].pos == VIDEO_POS_PACK(-20, 30));
   /* Game Screen 1 Off too: the desktop resolves without a list */
   strlcpy(settings->arrays.video_screen_display[0], VIDEO_WINDOW_DISPLAY_OFF,
         sizeof(settings->arrays.video_screen_display[0]));
   window_test_run();
   CHECK(window_test_seen.plan.hidden_mask & 1u);
   settings->arrays.video_screen_display[0][0] = '\0';
   /* The layout's settings; a stereo mode places screen 1 once an eye */
   settings->bools.video_scale_integer         = true;
   settings->bools.video_force_aspect          = false;
   settings->uints.video_stereo_mode           = VIDEO_STEREO_MODE_TOP_BOTTOM;
   settings->bools.video_stereo_swap_eyes      = true;
   window_test_run();
   CHECK(window_test_placements() == 2);
   CHECK(window_test_settings.scale_integer);
   CHECK(window_test_settings.stretch);
   CHECK(window_test_settings.stereo_mode == VIDEO_STEREO_MODE_TOP_BOTTOM);
   CHECK(window_test_settings.swap_eyes);
   settings->bools.video_scale_integer         = false;
   settings->bools.video_force_aspect          = true;
   settings->uints.video_stereo_mode           = VIDEO_STEREO_MODE_2D;
   settings->bools.video_stereo_swap_eyes      = false;

   /* A close attaches a screen over a new list, until the windows are
    * restored */
   settings->arrays.video_screen_display[1][0] = '\0';
   video_st->windows_closed_attached           = 2u;
   window_test_run();
   CHECK(window_test_placements() == 2);
   CHECK(window_test_seen.plan.main_mask == 3u);
   CHECK(window_test_seen.restore == restore);
   retry = window_test_seen.retry;
   window_test_display(&monitors[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "DP-1");
   window_test_display(&monitors[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "HDMI-A-1");
   monitors[0].monitor = monitors[1].monitor = true;
   video_driver_publish_window_displays(monitors, 2);
   window_test_run();
   CHECK(window_test_seen.monitors);
   CHECK(window_test_seen.retry == retry + 1);
   CHECK(window_test_seen.restore == restore);
   CHECK(window_test_seen.plan.main_mask == 3u);
   CHECK(video_st->windows_closed_attached == 2u);
   video_driver_restore_windows();
   CHECK(video_st->windows_closed_attached == 0u);
   window_test_run();
   CHECK(window_test_placements() == 1);
   CHECK(window_test_seen.plan.separate_mask == 2u);
   CHECK(window_test_seen.restore == restore + 1);
   CHECK(window_test_seen.retry == retry + 2);
   /* A failure only until the next list */
   video_st->windows_forced_attached = 2u;
   window_test_run();
   CHECK(window_test_seen.plan.main_mask == 3u);
   video_driver_publish_window_displays(NULL, 0);
   window_test_run();
   CHECK(video_st->windows_forced_attached == 0u);
   CHECK(window_test_seen.plan.separate_mask == 2u);
   CHECK(window_test_seen.restore == restore + 1);

   settings->bools.video_windows_enable = false;
   window_test_run();
   CHECK(window_test_placements() == 2);
   CHECK(window_test_handed == NULL);
   /* Content unloads (video_driver_clear_views()): none stay closed */
   video_st->windows_forced_attached = 2u;
   video_st->windows_closed_attached = 2u;
   restore                           = video_st->windows_restore;
   window_test_end();
   CHECK(video_st->windows_forced_attached == 0u);
   CHECK(video_st->windows_closed_attached == 0u);
   CHECK(video_st->windows_restore == restore + 1);
}

/* The frame carries the layout's settings by value: a screen's window
 * lays out with the ones of the frame it draws */
static void test_window_layout_frame_settings(void)
{
   settings_t *settings     = config_get_ptr();
   unsigned aspect_idx      = settings->uints.video_aspect_ratio_idx;
   unsigned screen_layout   = settings->uints.video_screen_layout;
   unsigned dims            = VIDEO_SCALE_PACK(642, 480);
   video_views_layout_settings_t first;
   video_views_layout_t layout;
   video_views_layout_t *lent;
   const video_window_layout_t *published;
   video_window_layouts_t *box;
   window_test_begin();
   settings->uints.video_aspect_ratio_idx = ASPECT_RATIO_CORE;
   settings->uints.video_screen_layout    = VIDEO_SCREEN_LAYOUT_VERTICAL;
   settings->bools.video_scale_integer    = true;
   settings->bools.video_force_aspect     = true;
   window_test_run();
   CHECK(window_test_seen.plan.separate_mask == 2u);
   CHECK(window_test_settings.screen_layout == VIDEO_SCREEN_LAYOUT_VERTICAL);
   CHECK(window_test_settings.scale_integer);
   first = window_test_settings;
   /* Laid out and published as screen 1's renderer does */
   lent = video_driver_lend_window_layout(1);
   CHECK(lent != NULL);
   video_driver_window_layout_screens(&window_test_seen,
         &window_test_settings, window_test_seen.window_screens[1], dims,
         lent);
   video_driver_publish_window_layout(1, video_driver_window_generation(),
         window_test_seen.display, lent, &window_test_seen.core,
         window_test_seen.core_dims, dims);
   box       = &video_state_get_ptr()->window_layouts[0];
   CHECK(box->last != 0);
   published = &box->slot[box->last - 1];
   video_driver_window_layout_screens(&window_test_seen,
         &window_test_settings, 0x2, dims, &layout);
   CHECK(layout.num_placements == 1 && layout.placements[0].view == 1);
   CHECK(layout.placements[0].dst.dims == VIDEO_SCALE_PACK(640, 320));
   CHECK(layout.placements[0].dst.pos == VIDEO_POS_PACK(1, 80));
   CHECK(published->layout.num_placements == 1);
   CHECK(published->layout.placements[0].view == 1);
   CHECK(published->layout.placements[0].dst.dims
         == layout.placements[0].dst.dims);
   CHECK(published->layout.placements[0].dst.pos
         == layout.placements[0].dst.pos);
   /* As the publisher sees it, also once a focus change republishes */
   CHECK(video_driver_published_window_layout(1) == published);
   CHECK(video_views_layout_same(&published->layout, &layout));
   video_driver_publish_window_focus(1, 0, false);
   CHECK(video_driver_published_window_layout(1) != published);
   CHECK(video_views_layout_same(
         &video_driver_published_window_layout(1)->layout, &layout));

   /* Settings changed between frames reach only the next one */
   settings->uints.video_screen_layout = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
   settings->bools.video_scale_integer = false;
   video_driver_window_layout_screens(&window_test_seen, &first, 0x2, dims,
         &layout);
   CHECK(layout.placements[0].dst.dims == VIDEO_SCALE_PACK(640, 320));
   window_test_run();
   CHECK(first.screen_layout == VIDEO_SCREEN_LAYOUT_VERTICAL);
   CHECK(window_test_settings.screen_layout
         == VIDEO_SCREEN_LAYOUT_HORIZONTAL);
   CHECK(!window_test_settings.scale_integer);
   video_driver_window_layout_screens(&window_test_seen,
         &window_test_settings, 0x2, dims, &layout);
   CHECK(layout.num_placements == 1);
   CHECK(layout.placements[0].dst.dims == VIDEO_SCALE_PACK(642, 321));
   video_driver_publish_window_layout(1, 0, 0, NULL, NULL, 0, 0);
   CHECK(!video_driver_published_window_layout(1));

   settings->uints.video_aspect_ratio_idx = aspect_idx;
   settings->uints.video_screen_layout    = screen_layout;
   window_test_end();
}

/* Desktop monitors: each screen's window where its Display puts it,
 * with no Presentation, move or UI routing */
static void test_window_monitors_frame(void)
{
   video_window_display_t displays[2];
   settings_t *settings = config_get_ptr();
   window_test_display(&displays[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "DP-1");
   window_test_display(&displays[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "HDMI-A-1");
   displays[0].monitor = displays[1].monitor = true;
   window_test_begin();
   video_driver_publish_window_displays(displays, 2);
   /* Auto: Game Screen 2 on the monitor RetroArch is not on */
   window_test_run();
   CHECK(window_test_seen.monitors);
   CHECK(window_test_seen.display == 0);
   CHECK(window_test_seen.plan.main_mask == 1u);
   CHECK(window_test_seen.plan.separate_mask == 2u);
   CHECK(window_test_seen.window_screens[1] == 2u);
   CHECK(window_test_seen.window_ui[1] == 0u);
   CHECK(window_test_seen.settings[1].mode == VIDEO_WINDOW_SEPARATE);
   CHECK(window_test_seen.settings[1].monitor == 2);
   /* A size alone keeps Auto's monitor; bounds with a position set, the
    * origin too, go where they are (the platform's pick) */
   settings->uints.video_screen_window_pos[1]  = VIDEO_POS_PACK(0, 0);
   settings->uints.video_screen_window_dims[1] = VIDEO_SCALE_PACK(640, 480);
   window_test_run();
   CHECK(!window_test_seen.settings[1].pos_set);
   CHECK(window_test_seen.settings[1].monitor == 2);
   settings->bools.video_screen_window_pos_set[1] = true;
   window_test_run();
   CHECK(window_test_seen.settings[1].pos_set);
   CHECK(window_test_seen.settings[1].monitor == 0);
   settings->bools.video_screen_window_pos_set[1] = false;
   settings->uints.video_screen_window_dims[1]    = 0;
   /* RetroArch's own monitor, by name */
   strlcpy(settings->arrays.video_screen_display[1], "DP-1",
         sizeof(settings->arrays.video_screen_display[1]));
   window_test_run();
   CHECK(window_test_seen.settings[1].monitor == 1);
   /* Main Window */
   strlcpy(settings->arrays.video_screen_display[1],
         VIDEO_WINDOW_DISPLAY_MAIN,
         sizeof(settings->arrays.video_screen_display[1]));
   window_test_run();
   CHECK(window_test_seen.plan.main_mask == 3u);
   CHECK(window_test_seen.plan.separate_mask == 0u);
   CHECK(window_test_placements() == 2);
   /* Game Screen 1 on a monitor: a window past the content's screens */
   strlcpy(settings->arrays.video_screen_display[0], "HDMI-A-1",
         sizeof(settings->arrays.video_screen_display[0]));
   window_test_run();
   CHECK(window_test_seen.plan.separate_mask == 1u);
   CHECK(window_test_seen.plan.main_mask == 2u);
   CHECK(window_test_seen.window_screens[2] == 1u);
   CHECK(window_test_seen.window_screens[1] == 0u);
   CHECK(window_test_seen.settings[2].mode == VIDEO_WINDOW_SEPARATE);
   CHECK(window_test_seen.settings[2].monitor == 2);
   /* Off */
   strlcpy(settings->arrays.video_screen_display[0],
         VIDEO_WINDOW_DISPLAY_OFF,
         sizeof(settings->arrays.video_screen_display[0]));
   window_test_run();
   CHECK(window_test_seen.plan.hidden_mask == 1u);
   CHECK(window_test_seen.settings[0].mode == VIDEO_WINDOW_HIDDEN);
   /* A monitor that is gone: Auto, the main window for Game Screen 1 */
   strlcpy(settings->arrays.video_screen_display[0], "DP-9",
         sizeof(settings->arrays.video_screen_display[0]));
   window_test_run();
   CHECK(window_test_seen.plan.main_mask == 3u);
   /* The listed ordinals, and by window id those that show a screen
    * whose Display names one */
   window_test_display(&displays[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "RA-A");
   window_test_display(&displays[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "RA-B");
   displays[0].monitor = displays[1].monitor = true;
   video_driver_publish_window_displays(displays, 2);
   settings->arrays.video_screen_display[0][0] = '\0';
   strlcpy(settings->arrays.video_screen_display[1], "RA-B",
         sizeof(settings->arrays.video_screen_display[1]));
   window_test_run();
   CHECK(window_test_seen.monitors_present == 3u);
   CHECK(window_test_seen.window_named == 2u);
   video_driver_publish_window_displays(displays, 1);
   window_test_run();
   CHECK(window_test_seen.monitors_present == 1u);
   CHECK(window_test_seen.window_named == 0u);
   /* Game Screen 1's spare id */
   video_driver_publish_window_displays(displays, 2);
   strlcpy(settings->arrays.video_screen_display[0], "RA-B",
         sizeof(settings->arrays.video_screen_display[0]));
   strlcpy(settings->arrays.video_screen_display[1],
         VIDEO_WINDOW_DISPLAY_MAIN,
         sizeof(settings->arrays.video_screen_display[1]));
   window_test_run();
   CHECK(window_test_seen.window_screens[2] == 1u);
   CHECK(window_test_seen.window_named == 4u);
   settings->arrays.video_screen_display[0][0] = '\0';
   settings->arrays.video_screen_display[1][0] = '\0';
   video_driver_publish_window_displays(NULL, 0);
   window_test_run();
   window_test_end();
}

/* Window @window drawn from the last snapshot, as its renderer does */
static void window_test_draw_window(unsigned window, unsigned generation)
{
   video_views_layout_t layout;
   video_driver_window_layout_screens(&window_test_seen,
         &window_test_settings,
         window_test_seen.window_screens[window],
         VIDEO_SCALE_PACK(640, 480), &layout);
   video_driver_publish_window_layout(window, generation,
         window_test_seen.display, &layout, &window_test_seen.core,
         window_test_seen.core_dims, VIDEO_SCALE_PACK(640, 480));
}

static bool window_test_has_focus;

static bool window_test_focus(void *data)
{
   (void)data;
   return window_test_has_focus;
}

/* The fullscreen hotkey: the screen whose own window has the keyboard
 * focus gets its Fullscreen flipped, as its row does; otherwise, with
 * RetroArch in the background, and on a display's Presentation, the
 * main window's is the one toggled */
static void test_window_fullscreen_hotkey(void)
{
   video_window_display_t displays[2];
   unsigned gen, edit;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   bool *fullscreen               =
      settings->bools.video_screen_window_fullscreen;
   bool main_fullscreen           = settings->bools.video_fullscreen;
   window_test_display(&displays[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "DP-1");
   window_test_display(&displays[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "HDMI-A-1");
   displays[0].monitor = displays[1].monitor = true;
   fullscreen[0]       = fullscreen[1]       = false;
   window_test_begin();
   window_test_driver.focus = window_test_focus;
   window_test_has_focus    = true;
   video_driver_publish_window_displays(displays, 2);
   window_test_run();
   CHECK(window_test_seen.window_screens[1] == 2u);
   gen = video_driver_window_generation();
   /* Drawn without the focus */
   window_test_draw_window(1, gen);
   CHECK(!video_driver_window_fullscreen_toggle());
   /* Focused: Game Screen 2's, and its window follows the edit */
   video_driver_publish_window_focus(1, gen, true);
   window_test_draw_window(1, gen);
   edit             = video_st->windows_edit[1];
   settings->flags &= ~SETTINGS_FLG_MODIFIED;
   CHECK(video_driver_window_fullscreen_toggle());
   CHECK(fullscreen[1] && !fullscreen[0]);
   CHECK(settings->bools.video_fullscreen == main_fullscreen);
   CHECK(settings->flags & SETTINGS_FLG_MODIFIED);
   CHECK(video_st->windows_edit[1] == edit + 1);
   window_test_run();
   CHECK(window_test_seen.settings[1].fullscreen);
   CHECK(video_driver_window_fullscreen_toggle());
   CHECK(!fullscreen[1]);
   /* A pad hotkey with RetroArch in the background, the loss not yet
    * published */
   window_test_has_focus = false;
   CHECK(!video_driver_window_fullscreen_toggle());
   CHECK(!fullscreen[1]);
   window_test_has_focus = true;
   /* Lost, not drawn since: minimised or hidden, or a repeated frame */
   video_driver_publish_window_focus(1, gen, false);
   CHECK(!video_driver_window_fullscreen_toggle());
   CHECK(!fullscreen[1]);
   /* Let go of while focused: neither it nor the next window in its id
    * has the focus */
   video_driver_publish_window_focus(1, gen, true);
   video_driver_publish_window_layout(1, 0, 0, NULL, NULL, 0, 0);
   CHECK(!video_driver_window_fullscreen_toggle());
   gen = video_driver_window_generation();
   window_test_draw_window(1, gen);
   CHECK(!video_driver_window_fullscreen_toggle());
   CHECK(!fullscreen[1]);
   /* Game Screen 1's own window, by its spare id */
   strlcpy(settings->arrays.video_screen_display[0], "HDMI-A-1",
         sizeof(settings->arrays.video_screen_display[0]));
   strlcpy(settings->arrays.video_screen_display[1],
         VIDEO_WINDOW_DISPLAY_MAIN,
         sizeof(settings->arrays.video_screen_display[1]));
   window_test_run();
   CHECK(window_test_seen.window_screens[2] == 1u);
   gen = video_driver_window_generation();
   /* ... focused, not drawn since */
   window_test_draw_window(2, gen);
   video_driver_publish_window_focus(2, gen, true);
   CHECK(video_driver_window_fullscreen_toggle());
   CHECK(fullscreen[0] && !fullscreen[1]);
   fullscreen[0] = false;
   /* Screen windows off */
   settings->bools.video_windows_enable = false;
   window_test_run();
   CHECK(!video_driver_window_fullscreen_toggle());
   settings->bools.video_windows_enable = true;
   video_driver_publish_window_layout(2, 0, 0, NULL, NULL, 0, 0);
   settings->arrays.video_screen_display[0][0] = '\0';
   settings->arrays.video_screen_display[1][0] = '\0';
   /* A display's Presentation, which has no windowed mode */
   displays[0].monitor = displays[1].monitor = false;
   video_driver_publish_window_displays(displays, 2);
   window_test_run();
   CHECK(window_test_seen.display == 2);
   CHECK(window_test_seen.window_screens[VIDEO_WINDOWS_PRESENTATION]
         == 2u);
   gen = video_driver_window_generation();
   video_driver_publish_window_focus(VIDEO_WINDOWS_PRESENTATION, gen,
         true);
   window_test_draw_window(VIDEO_WINDOWS_PRESENTATION, gen);
   CHECK(!video_driver_window_fullscreen_toggle());
   CHECK(!fullscreen[1]);
   video_driver_publish_window_layout(VIDEO_WINDOWS_PRESENTATION, 0, 0,
         NULL, NULL, 0, 0);
   video_driver_publish_window_displays(NULL, 0);
   window_test_run();
   input_driver_hold_clear();
   window_test_end();
}

/* A platform's display list routes the Separate screens into one
 * window for the display; a window the renderer could not make goes
 * back to the main one until the next list */
static void test_window_displays(void)
{
   video_window_display_t displays[3];
   video_window_display_t many[VIDEO_WINDOW_DISPLAYS_MAX + 1];
   video_window_display_t got[VIDEO_WINDOW_DISPLAYS_MAX + 1];
   video_views_layout_t layout;
   video_windows_frame_t before;
   unsigned restore, retry;
   unsigned i;
   /* The Thor: its own panel, then Screen-2 */
   window_test_display(&displays[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "Built-in Screen");
   window_test_display(&displays[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "Screen-2");
   window_test_display(&displays[2], 3, VIDEO_WINDOW_CONNECTION_DIRECT,
         false, "HDMI");
   displays[1].dims = VIDEO_SCALE_PACK(1240, 1080);
   window_test_begin();
   /* No list: a window a screen, as on the desktop */
   window_test_run();
   CHECK(window_test_seen.display == 0);
   CHECK(window_test_seen.window_screens[1] == 2u);
   restore = window_test_seen.restore;
   retry   = window_test_seen.retry;

   /* A new list retries, and restores nothing */
   video_driver_publish_window_displays(displays, 2);
   window_test_run();
   CHECK(window_test_seen.display == 2);
   CHECK(window_test_seen.plan.separate_mask == 2u);
   CHECK(window_test_seen.window_screens[0] == 0u);
   CHECK(window_test_seen.window_screens[1] == 2u);
   CHECK(window_test_seen.retry == retry + 1);
   CHECK(window_test_seen.restore == restore);
   CHECK(window_test_placements() == 1);
   video_driver_window_layout_screens(&window_test_seen,
         &window_test_settings, 2u, VIDEO_SCALE_PACK(400, 200), &layout);
   CHECK(layout.num_placements == 1 && layout.placements[0].view == 1);
   video_driver_window_layout_screens(&window_test_seen,
         &window_test_settings, 3u, VIDEO_SCALE_PACK(400, 200), &layout);
   CHECK(layout.num_placements == 2);
   CHECK(window_test_displays(got, VIDEO_WINDOW_DISPLAYS_MAX)
         == 2);
   CHECK(got[1].ordinal == 2 && !strcmp(got[1].name, "Screen-2"));
   CHECK(got[1].dims == VIDEO_SCALE_PACK(1240, 1080));
   /* Read in place: the slot stays put until another publish */
   {
      unsigned n;
      const video_window_display_t *a =
         video_driver_borrow_window_displays(&n);
      CHECK(n == 2 && a[0].ordinal == 1
            && !strcmp(a[0].name, "Built-in Screen"));
      CHECK(video_driver_borrow_window_displays(&n) == a);
   }
   /* A list is taken once */
   window_test_run();
   CHECK(window_test_seen.retry == retry + 1);

   /* A failure from a frame laid out before the last retry is not
    * held against the window the retry asked for */
   video_driver_attach_windows(2u, window_test_seen.retry - 1);
   window_test_run();
   CHECK(window_test_seen.plan.separate_mask == 2u);
   CHECK(window_test_seen.window_screens[1] == 2u);

   /* ... nor a close from before the last restore */
   before         = window_test_seen;
   before.restore = window_test_seen.restore - 1;
   video_driver_close_windows(&before, 2u);
   window_test_run();
   CHECK(window_test_seen.plan.separate_mask == 2u);
   CHECK(video_state_get_ptr()->windows_closed_attached == 0u);

   /* Closed from its title bar: attached over a new list, until a
    * restore */
   video_driver_close_windows(&window_test_seen, 2u);
   window_test_run();
   CHECK(window_test_seen.plan.main_mask == 3u);
   CHECK(window_test_seen.window_screens[1] == 0u);
   CHECK(video_state_get_ptr()->windows_closed_attached == 2u);
   video_driver_publish_window_displays(displays, 2);
   window_test_run();
   CHECK(window_test_seen.plan.main_mask == 3u);
   video_driver_restore_windows();
   window_test_run();
   CHECK(window_test_seen.plan.separate_mask == 2u);
   CHECK(window_test_seen.window_screens[1] == 2u);

   /* ... or an edit of its rows: a close from a frame before the edit,
    * sent before it or after, is dropped */
   before = window_test_seen;
   video_driver_close_windows(&before, 2u);
   video_driver_edit_window(1);
   window_test_run();
   CHECK(video_state_get_ptr()->windows_closed_attached == 0u);
   CHECK(window_test_seen.plan.separate_mask == 2u);
   before = window_test_seen;
   video_driver_edit_window(1);
   video_driver_close_windows(&before, 2u);
   window_test_run();
   CHECK(video_state_get_ptr()->windows_closed_attached == 0u);
   CHECK(window_test_seen.plan.separate_mask == 2u);
   /* One from a frame that carries the edit holds */
   video_driver_close_windows(&window_test_seen, 2u);
   before = window_test_seen;
   before.restore--;
   before.settings[1].edit--;
   video_driver_close_windows(&before, 2u);
   window_test_run();
   CHECK(video_state_get_ptr()->windows_closed_attached == 2u);
   CHECK(window_test_seen.plan.main_mask == 3u);
   /* A close from the refused frame and one from the retained frame
    * can both reach the app before it folds either. */
   for (i = 0; i < 2; i++)
   {
      video_driver_edit_window(1);
      window_test_run();
      before = window_test_seen;
      video_driver_edit_window(1);
      window_test_run();
      CHECK(before.restore == window_test_seen.restore);
      CHECK(before.settings[1].edit + 1 == window_test_seen.settings[1].edit);
      if (i)
         video_driver_close_windows(&before, 2u);
      video_driver_close_windows(&window_test_seen, 2u);
      if (!i)
         video_driver_close_windows(&before, 2u);
      video_driver_edit_window(0);
      window_test_run();
      CHECK(video_state_get_ptr()->windows_closed_attached == 2u);
      CHECK(window_test_seen.plan.main_mask == 3u);
   }
   /* An edit of Game Screen 1 leaves Game Screen 2's close, whether
    * it precedes the report for both screens or follows it. */
   for (i = 0; i < 2; i++)
   {
      video_driver_restore_windows();
      window_test_run();
      if (i)
         video_driver_edit_window(0);
      video_driver_close_windows(&window_test_seen, 3u);
      if (!i)
         video_driver_edit_window(0);
      window_test_run();
      CHECK(video_state_get_ptr()->windows_closed_attached == 2u);
      CHECK(window_test_seen.plan.main_mask == 3u);
   }
   video_driver_restore_windows();
   window_test_run();
   CHECK(window_test_seen.plan.separate_mask == 2u);

   /* The renderer could not make it: attached until the next list */
   video_driver_attach_windows(2u, window_test_seen.retry);
   video_driver_attach_windows(2u, window_test_seen.retry - 1);
   window_test_run();
   CHECK(window_test_seen.plan.main_mask == 3u);
   CHECK(window_test_seen.window_screens[1] == 0u);
   CHECK(window_test_placements() == 2);
   window_test_run();
   CHECK(window_test_seen.plan.main_mask == 3u);
   video_driver_publish_window_displays(displays, 2);
   window_test_run();
   CHECK(window_test_seen.plan.separate_mask == 2u);

   /* An external monitor plugged in mid-game takes Game Screen 1 in a
    * Presentation; RetroArch stays on its panel, which takes none, with
    * Game Screen 2 */
   video_driver_publish_window_displays(displays, 3);
   window_test_run();
   CHECK(window_test_seen.display == 3);
   CHECK(window_test_seen.plan.main_mask == 2u);
   CHECK(window_test_seen.plan.separate_mask == 1u);
   CHECK(window_test_seen.window_screens[VIDEO_WINDOWS_PRESENTATION]
         == 1u);
   CHECK(video_state_get_ptr()->windows_host.make == 0);
   CHECK(video_state_get_ptr()->windows_host.host == 1);
   CHECK(window_test_placements() == 1
         && video_driver_get_views_layout()->placements[0].view == 1);

   /* Nowhere to go: the screen stays attached */
   displays[1].on = false;
   video_driver_publish_window_displays(displays, 2);
   window_test_run();
   CHECK(window_test_seen.display == 0);
   CHECK(window_test_seen.plan.main_mask == 3u);
   CHECK(window_test_seen.window_screens[1] == 0u);

   /* A longer list keeps its first VIDEO_WINDOW_DISPLAYS_MAX */
   for (i = 0; i <= VIDEO_WINDOW_DISPLAYS_MAX; i++)
      window_test_display(&many[i], i + 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
            false, "Screen");
   video_driver_publish_window_displays(many, VIDEO_WINDOW_DISPLAYS_MAX + 1);
   CHECK(window_test_displays(got, VIDEO_WINDOW_DISPLAYS_MAX + 1)
         == VIDEO_WINDOW_DISPLAYS_MAX);
   CHECK(got[VIDEO_WINDOW_DISPLAYS_MAX - 1].ordinal
         == VIDEO_WINDOW_DISPLAYS_MAX);

   /* An empty list stops routing */
   video_driver_publish_window_displays(NULL, 0);
   window_test_run();
   CHECK(window_test_seen.display == 0);
   CHECK(window_test_seen.plan.separate_mask == 2u);
   CHECK(window_test_seen.window_screens[1] == 2u);
   CHECK(window_test_displays(got, VIDEO_WINDOW_DISPLAYS_MAX)
         == 0);

   /* Both: Game Screen 2 on Screen-2 and in the main window too, laid
    * out there with Game Screen 1 */
   displays[1].on = true;
   video_driver_publish_window_displays(displays, 2);
   window_test_run();
   {
      settings_t *settings = config_get_ptr();
      strlcpy(settings->arrays.video_screen_display[1],
            VIDEO_WINDOW_DISPLAY_BOTH,
            sizeof(settings->arrays.video_screen_display[1]));
      video_driver_edit_window(1);
      window_test_run();
      CHECK(window_test_seen.display == 2);
      CHECK(window_test_seen.plan.separate_mask == 2u);
      CHECK(window_test_seen.plan.main_mask == 3u);
      CHECK(window_test_seen.window_screens[1] == 2u);
      CHECK(window_test_placements() == 2);
      settings->arrays.video_screen_display[1][0] = '\0';
      video_driver_edit_window(1);
      window_test_run();
      CHECK(window_test_seen.plan.main_mask == 1u);
      CHECK(window_test_placements() == 1);
   }
   window_test_end();
}

/* The touch's screen position, as a touch driver reports it */
static uint32_t menu_test_screen_pos;
/* A pointer's back, held */
static bool menu_test_back;

static int16_t menu_test_input_state(void *data,
      const input_device_driver_t *joypad,
      rarch_joypad_info_t *joypad_info,
      const retro_keybind_set *binds,
      unsigned port, unsigned device, unsigned idx, unsigned id)
{
   (void)data;
   (void)joypad;
   (void)joypad_info;
   (void)binds;
   (void)idx;
   if (port || device != RARCH_DEVICE_POINTER_SCREEN)
      return 0;
   if (id == RETRO_DEVICE_ID_POINTER_X)
      return VIDEO_POS_X(menu_test_screen_pos);
   if (id == RETRO_DEVICE_ID_POINTER_Y)
      return VIDEO_POS_Y(menu_test_screen_pos);
   if (id == RARCH_DEVICE_ID_POINTER_BACK)
      return menu_test_back;
   return 0;
}

static void menu_test_set_texture(void *data)
{
   (void)data;
}

/* Where menu_event() puts a touch at window (x, y) */
static uint32_t menu_test_touch(struct video_viewport *vp, int x, int y)
{
   static input_bits_t none;
   menu_input_pointer_t pointer;
   uint32_t pos;
   CHECK(video_driver_translate_coord_viewport(vp, x, y, &pos,
            &menu_test_screen_pos, false));
   input_driver_poll_devices();
   menu_event(config_get_ptr(), &none, &none, false);
   menu_input_get_pointer_state(&pointer);
   return pointer.pos;
}

static bool menu_test_near(uint32_t pos, int x, int y)
{
   return abs(VIDEO_POS_X(pos) - x) <= 1 && abs(VIDEO_POS_Y(pos) - y) <= 1;
}

/* The menu's touches on the 800x480 main window: where they are on it,
 * and for RGUI through its 320x240 framebuffer, fitted 4:3 at x 80 */
static void window_test_menu_touch(struct video_viewport *vp)
{
   static input_driver_t driver;
   static menu_ctx_driver_t rgui_ctx;
   static menu_handle_t rgui;
   settings_t *settings           = config_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   input_driver_state_t *input_st = input_state_get_ptr();
   struct menu_state *menu_st     = menu_state_get_ptr();
   gfx_display_t *p_disp          = disp_get_ptr();
   input_driver_t *saved_driver   = input_st->current_driver;
   menu_handle_t *saved_menu      = menu_st->driver_data;
   unsigned saved_fb              = p_disp->framebuf_dims;
   float saved_aspect             = VIDEO_DRIVER_ASPECT_RATIO(video_st);
   bool saved_pointer             = settings->bools.menu_pointer_enable;
   bool saved_mouse               = settings->bools.menu_mouse_enable;
   bool saved_overlay             = settings->bools.input_overlay_enable;
   memset(&driver, 0, sizeof(driver));
   driver.input_state             = menu_test_input_state;
   driver.ident                   = "menu_test";
   input_st->current_driver       = &driver;
   settings->bools.menu_pointer_enable  = true;
   settings->bools.menu_mouse_enable    = false;
   settings->bools.input_overlay_enable = false;
   p_disp->framebuf_dims          = VIDEO_SCALE_PACK(800, 480);
   CHECK(menu_test_near(menu_test_touch(vp, 600, 120), 600, 120));
   memset(&rgui_ctx, 0, sizeof(rgui_ctx));
   rgui_ctx.set_texture           = menu_test_set_texture;
   memset(&rgui, 0, sizeof(rgui));
   rgui.driver_ctx                = &rgui_ctx;
   menu_st->driver_data           = &rgui;
   p_disp->framebuf_dims          = VIDEO_SCALE_PACK(320, 240);
   video_driver_aspect_ratio_put(&video_st->aspect_ratio_bits, 4.0f / 3.0f);
   video_driver_publish_vp_params();
   CHECK(menu_test_near(menu_test_touch(vp, 560, 360), 240, 180));
   video_driver_aspect_ratio_put(&video_st->aspect_ratio_bits, saved_aspect);
   video_driver_publish_vp_params();
   menu_st->driver_data           = saved_menu;
   p_disp->framebuf_dims          = saved_fb;
   input_st->current_driver       = saved_driver;
   settings->bools.menu_pointer_enable  = saved_pointer;
   settings->bools.menu_mouse_enable    = saved_mouse;
   settings->bools.input_overlay_enable = saved_overlay;
}

/* What menu_event() last returned in menu_test_window_touch() */
static unsigned menu_test_action;

/* Where menu_event() puts @count touches (0 or 1) at (x, y) of the
 * Presentation, generation @gen, or of the main window */
static uint32_t menu_test_window_touch(unsigned gen, bool presentation,
      unsigned count, int x, int y, bool *pressed)
{
   static input_bits_t none;
   input_pointer_frame_t frame;
   input_video_window_t window;
   menu_input_pointer_t pointer;
   uint32_t touch = VIDEO_POS_PACK(x, y);
   memset(&frame, 0, sizeof(frame));
   window.window     = presentation ? VIDEO_WINDOWS_PRESENTATION : 0;
   window.generation = presentation ? gen : 0;
   input_driver_publish_window_pointers(&frame, NULL, 1,
         INPUT_POINTERS_WINDOWS_SECOND);
   input_driver_publish_window_touches(&touch, &window, count,
         count ? 1 : 0, count ? 1 : 0);
   input_driver_poll_devices();
   menu_test_action = menu_event(config_get_ptr(), &none, &none, false);
   menu_input_get_pointer_state(&pointer);
   *pressed = (pointer.flags & MENU_INP_PTR_FLG_PRESSED) != 0;
   return pointer.pos;
}

/* menu_event() with no touch, the mouse's @buttons and a pointer's back
 * held or not (the driver's to answer); whether the menu's cancel is
 * inhibited */
static bool menu_test_cancel(uint16_t buttons, bool back)
{
   static input_bits_t none;
   input_pointer_frame_t frame;
   uint32_t none_pos = 0;
   memset(&frame, 0, sizeof(frame));
   frame.buttons  = buttons;
   menu_test_back = back;
   input_driver_publish_window_pointers(&frame, NULL, 1,
         INPUT_POINTERS_WINDOWS_SECOND
         | INPUT_POINTERS_POINTER_IDS_BY_DRIVER);
   input_driver_publish_window_touches(&none_pos, NULL, 0, 0, 0);
   input_driver_poll_devices();
   menu_event(config_get_ptr(), &none, &none, false);
   return menu_state_get_ptr()->input_state.cancel_inhibit;
}

/* The menu in the Presentation: its touches over that window at
 * the menu layer's size, none of the main window's; RGUI through its
 * framebuffer as it is fitted to the layer */
static void test_window_menu_touch_window(void)
{
   static input_driver_t driver;
   static menu_ctx_driver_t rgui_ctx;
   static menu_handle_t rgui;
   static menu_file_list_cbs_t resume_cbs;
   static struct menu_row resume_item;
   static menu_rows_t resume_rows;
   static menu_rows_t no_rows;
   static menu_rows_t *resume_selection[1];
   static menu_rows_t *resume_stack[1];
   static menu_list_t resume_list;
   video_views_layout_t ui_only;
   video_views_map_t no_map;
   input_pointer_frame_t frame;
   uint32_t none_pos              = 0;
   unsigned dims                  = 0;
   unsigned gen;
   unsigned i;
   unsigned j;
   bool pressed                   = false;
   float saved_aspect;
   video_window_ui_target_t saved_ui;
   settings_t *settings           = config_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   input_driver_state_t *input_st = input_state_get_ptr();
   runloop_state_t *runloop_st    = runloop_state_get_ptr();
   struct menu_state *menu_st     = menu_state_get_ptr();
   gfx_display_t *p_disp          = disp_get_ptr();
   input_driver_t *saved_driver   = input_st->current_driver;
   menu_handle_t *saved_menu      = menu_st->driver_data;
   menu_list_t *saved_list        = menu_st->entries.list;
   size_t saved_selection         = menu_st->selection_ptr;
   unsigned saved_fb              = p_disp->framebuf_dims;
   uint16_t saved_menu_flags      = menu_st->flags;
   retro_keyboard_event_t saved_key_event = runloop_st->key_event;
   retro_keyboard_event_t saved_frontend_key_event =
      runloop_st->frontend_key_event;
   bool saved_pointer             = settings->bools.menu_pointer_enable;
   bool saved_mouse               = settings->bools.menu_mouse_enable;
   bool saved_overlay             = settings->bools.input_overlay_enable;

   window_test_begin();
   saved_aspect = VIDEO_DRIVER_ASPECT_RATIO(video_st);
   saved_ui     = video_st->windows_ui[VIDEO_WINDOW_UI_MENU];
   gen          = video_driver_window_generation();
   memset(&driver, 0, sizeof(driver));
   driver.input_state             = menu_test_input_state;
   driver.ident                   = "menu_window_test";
   input_st->current_driver       = &driver;
   memset(&rgui, 0, sizeof(rgui));
   menu_st->driver_data           = &rgui;
   settings->bools.menu_pointer_enable  = true;
   settings->bools.menu_mouse_enable    = false;
   settings->bools.input_overlay_enable = false;

   /* The Presentation has drawn at 640x360; the menu lays out there */
   memset(&ui_only, 0, sizeof(ui_only));
   memset(&no_map, 0, sizeof(no_map));
   ui_only.canvas_dims = VIDEO_SCALE_PACK(640, 360);
   video_driver_publish_window_layout(VIDEO_WINDOWS_PRESENTATION, gen, 4,
         &ui_only, &no_map, 0, VIDEO_SCALE_PACK(640, 360));
   CHECK(video_driver_window_shown(VIDEO_WINDOWS_PRESENTATION, &dims) == 4);
   CHECK(dims == VIDEO_SCALE_PACK(640, 360));
   video_st->windows_ui[VIDEO_WINDOW_UI_MENU].window =
      VIDEO_WINDOWS_PRESENTATION;
   video_st->windows_ui[VIDEO_WINDOW_UI_MENU].dims   =
      VIDEO_SCALE_PACK(640, 360);
   video_st->windows_ui[VIDEO_WINDOW_UI_MENU].wait   = false;
   CHECK(video_driver_get_ui_layer_window(VIDEO_WINDOW_UI_MENU)
         == VIDEO_WINDOWS_PRESENTATION);
   CHECK(video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_MENU)
         == VIDEO_SCALE_PACK(640, 360));

   /* The menu there, then a touch there acts where it is */
   menu_test_window_touch(gen, true, 0, 0, 0, &pressed);
   CHECK(menu_test_near(menu_test_window_touch(gen, true, 1, 480, 90,
               &pressed), 480, 90));
   CHECK(pressed);
   /* The main window's touches never reach it; it keeps its place */
   CHECK(menu_test_near(menu_test_window_touch(gen, false, 1, 400, 240,
               &pressed), 480, 90));
   CHECK(!pressed);
   CHECK(menu_test_near(menu_test_window_touch(gen, true, 0, 0, 0,
               &pressed), 480, 90));
   CHECK(!pressed);

   /* A press held as the menu changes window is dropped, not a tap in
    * the other window's layout. menu_input_post_iterate(), which this
    * does not run, lifts the inhibit once select is let go. */
   menu_test_window_touch(gen, true, 1, 480, 90, &pressed);
   CHECK(pressed);
   video_st->windows_ui[VIDEO_WINDOW_UI_MENU].window = 0;
   menu_test_window_touch(gen, true, 1, 480, 90, &pressed);
   CHECK(!pressed);
   CHECK(menu_st->input_state.select_inhibit);
   CHECK(!(menu_st->input_pointer_hw_state.flags
            & MENU_INP_PTR_FLG_PRESS_SELECT));
   menu_st->input_state.select_inhibit = false;
   /* A finger already down where it goes is not the menu's until it
    * lifts; the next one is */
   video_st->windows_ui[VIDEO_WINDOW_UI_MENU].window =
      VIDEO_WINDOWS_PRESENTATION;
   menu_test_window_touch(gen, false, 1, 400, 240, &pressed);
   CHECK(!pressed);
   video_st->windows_ui[VIDEO_WINDOW_UI_MENU].window = 0;
   menu_test_window_touch(gen, false, 1, 400, 240, &pressed);
   CHECK(!pressed);
   menu_test_window_touch(gen, false, 1, 420, 250, &pressed);
   CHECK(!pressed);
   CHECK(!(menu_st->input_state.pointer.flags
            & (MENU_INP_PTR_FLG_ACTIVE | MENU_INP_PTR_FLG_DRAGGED)));
   menu_test_window_touch(gen, false, 0, 0, 0, &pressed);
   CHECK(!pressed);
   CHECK(!(menu_st->input_pointer_hw_state.flags
            & MENU_INP_PTR_FLG_PRESS_SELECT));
   menu_st->input_state.select_inhibit = false;
   menu_test_window_touch(gen, false, 1, 400, 240, &pressed);
   CHECK(pressed);
   menu_test_window_touch(gen, false, 0, 0, 0, &pressed);
   video_st->windows_ui[VIDEO_WINDOW_UI_MENU].window =
      VIDEO_WINDOWS_PRESENTATION;
   menu_test_window_touch(gen, true, 0, 0, 0, &pressed);
   CHECK(!pressed);

   /* A press already down as the menu opens is dropped until it lifts,
    * in the Presentation and in the main window, and the release of one
    * held as it closed is no tap. Opening it again while it is up (a
    * load that failed) leaves a press be. */
   for (i = 0; i < 2; i++)
   {
      bool presentation = (i == 0);
      int x             = presentation ? 480 : 400;
      int y             = presentation ?  90 : 240;
      video_st->windows_ui[VIDEO_WINDOW_UI_MENU].window =
         presentation ? VIDEO_WINDOWS_PRESENTATION : 0;
      menu_test_window_touch(gen, presentation, 0, 0, 0, &pressed);
      menu_st->flags &= ~MENU_ST_FLAG_ALIVE;
      retroarch_menu_running();
      menu_test_window_touch(gen, presentation, 1, x, y, &pressed);
      CHECK(!pressed);
      CHECK(menu_st->input_state.select_inhibit);
      menu_test_window_touch(gen, presentation, 1, x + 20, y + 10, &pressed);
      CHECK(!pressed);
      CHECK(!(menu_st->input_state.pointer.flags
               & (MENU_INP_PTR_FLG_ACTIVE | MENU_INP_PTR_FLG_DRAGGED)));
      menu_test_window_touch(gen, presentation, 0, 0, 0, &pressed);
      CHECK(!pressed);
      CHECK(!(menu_st->input_pointer_hw_state.flags
               & MENU_INP_PTR_FLG_PRESS_SELECT));
      menu_st->input_state.select_inhibit = false;
      menu_test_window_touch(gen, presentation, 1, x, y, &pressed);
      CHECK(pressed);
      retroarch_menu_running();
      menu_test_window_touch(gen, presentation, 1, x, y, &pressed);
      CHECK(pressed);
      CHECK(!menu_st->input_state.select_inhibit);
      menu_st->flags &= ~MENU_ST_FLAG_ALIVE;
      retroarch_menu_running();
      menu_test_window_touch(gen, presentation, 0, 0, 0, &pressed);
      CHECK(!pressed);
      CHECK(menu_st->input_state.select_inhibit);
      CHECK(!(menu_st->input_pointer_hw_state.flags
               & MENU_INP_PTR_FLG_PRESS_SELECT));
      menu_st->input_state.select_inhibit = false;
   }

   /* So is a cancel down as the menu opens, or down already where it
    * goes: a pointer's back in either window, the mouse's right button
    * in the main one. menu_input_post_iterate() would cancel on its
    * press, unless inhibited, and lift the inhibit once it is up. */
   for (i = 0; i < 2; i++)
   {
      video_st->windows_ui[VIDEO_WINDOW_UI_MENU].window =
         i ? 0 : VIDEO_WINDOWS_PRESENTATION;
      menu_test_cancel(0, false);
      menu_st->flags &= ~MENU_ST_FLAG_ALIVE;
      retroarch_menu_running();
      CHECK(menu_test_cancel(0, true));
      CHECK((menu_st->input_pointer_hw_state.flags
               & MENU_INP_PTR_FLG_PRESS_CANCEL) != 0);
      menu_test_cancel(0, false);
      CHECK(!(menu_st->input_pointer_hw_state.flags
               & MENU_INP_PTR_FLG_PRESS_CANCEL));
      menu_st->input_state.cancel_inhibit = false;
   }
   video_st->windows_ui[VIDEO_WINDOW_UI_MENU].window =
      VIDEO_WINDOWS_PRESENTATION;
   menu_test_cancel(0, false);
   CHECK(!menu_test_cancel(0, true));
   video_st->windows_ui[VIDEO_WINDOW_UI_MENU].window = 0;
   CHECK(menu_test_cancel(0, true));
   menu_test_cancel(0, false);
   menu_st->input_state.cancel_inhibit = false;
   settings->bools.menu_mouse_enable = true;
   menu_test_cancel(0, false);
   menu_test_cancel(0, false);
   menu_st->flags &= ~MENU_ST_FLAG_ALIVE;
   retroarch_menu_running();
   CHECK(menu_test_cancel(INPUT_POINTER_RIGHT, false));
   CHECK(menu_st->input_state.pointer.type == MENU_POINTER_MOUSE);
   CHECK((menu_st->input_pointer_hw_state.flags
            & MENU_INP_PTR_FLG_PRESS_CANCEL) != 0);
   menu_test_cancel(0, false);
   CHECK(!(menu_st->input_pointer_hw_state.flags
            & MENU_INP_PTR_FLG_PRESS_CANCEL));
   menu_st->input_state.cancel_inhibit = false;
   settings->bools.menu_mouse_enable = false;

   /* Nor does such a press act on Resume, which acts on OK's release:
    * held through an open in either window (90 frames, a long press at
    * 60 Hz), held as the menu leaves the Presentation, or down where it
    * goes. The next tap does. */
   resume_cbs.enum_idx            = MENU_ENUM_LABEL_RESUME_CONTENT;
   resume_item.actiondata         = &resume_cbs;
   resume_rows.list               = &resume_item;
   resume_rows.capacity           = 1;
   resume_rows.size               = 1;
   resume_selection[0]            = &resume_rows;
   resume_stack[0]                = &no_rows;
   resume_list.selection_buf      = resume_selection;
   resume_list.selection_buf_size = 1;
   resume_list.menu_stack         = resume_stack;
   resume_list.menu_stack_size    = 1;
   menu_st->entries.list          = &resume_list;
   menu_st->selection_ptr         = 0;
   for (i = 0; i < 4; i++)
   {
      bool in_presentation  = (i == 0 || i == 2);
      bool tap_presentation = (i == 0);
      int x                 = in_presentation ? 480 : 400;
      int y                 = in_presentation ?  90 : 240;
      video_st->windows_ui[VIDEO_WINDOW_UI_MENU].window =
         (i == 1) ? 0 : VIDEO_WINDOWS_PRESENTATION;
      menu_test_window_touch(gen, i != 1, 0, 0, 0, &pressed);
      if (i < 2)
      {
         menu_st->flags &= ~MENU_ST_FLAG_ALIVE;
         retroarch_menu_running();
      }
      else
      {
         menu_test_window_touch(gen, in_presentation, 1, x, y, &pressed);
         menu_test_window_touch(gen, in_presentation, 1, x, y, &pressed);
         CHECK(menu_test_action == MENU_ACTION_NOOP);
         video_st->windows_ui[VIDEO_WINDOW_UI_MENU].window = 0;
      }
      for (j = 0; j < 90; j++)
      {
         menu_test_window_touch(gen, in_presentation, 1, x, y, &pressed);
         CHECK(menu_test_action == MENU_ACTION_NOOP);
      }
      for (j = 0; j < 3; j++)
      {
         menu_test_window_touch(gen, in_presentation, 0, 0, 0, &pressed);
         CHECK(menu_test_action == MENU_ACTION_NOOP);
         menu_st->input_state.select_inhibit = false;
      }
      x = tap_presentation ? 480 : 400;
      y = tap_presentation ?  90 : 240;
      menu_test_window_touch(gen, tap_presentation, 1, x, y, &pressed);
      CHECK(pressed);
      menu_test_window_touch(gen, tap_presentation, 0, 0, 0, &pressed);
      CHECK(menu_test_action == MENU_ACTION_NOOP);
      menu_test_window_touch(gen, tap_presentation, 0, 0, 0, &pressed);
      CHECK(menu_test_action == MENU_ACTION_OK);
   }
   menu_st->entries.list          = saved_list;
   menu_st->selection_ptr         = saved_selection;

   menu_st->flags                 = saved_menu_flags;
   runloop_st->key_event          = saved_key_event;
   runloop_st->frontend_key_event = saved_frontend_key_event;
   video_st->windows_ui[VIDEO_WINDOW_UI_MENU].window =
      VIDEO_WINDOWS_PRESENTATION;
   menu_test_window_touch(gen, true, 0, 0, 0, &pressed);

   /* RGUI: its 320x240 framebuffer fitted 4:3 into 640x360, at x 80 */
   memset(&rgui_ctx, 0, sizeof(rgui_ctx));
   rgui_ctx.set_texture           = menu_test_set_texture;
   rgui.driver_ctx                = &rgui_ctx;
   p_disp->framebuf_dims          = VIDEO_SCALE_PACK(320, 240);
   video_driver_aspect_ratio_put(&video_st->aspect_ratio_bits, 4.0f / 3.0f);
   video_driver_publish_vp_params();
   CHECK(menu_test_near(menu_test_window_touch(gen, true, 1, 320, 180,
               &pressed), 160, 120));

   video_driver_aspect_ratio_put(&video_st->aspect_ratio_bits, saved_aspect);
   video_driver_publish_vp_params();
   memset(&frame, 0, sizeof(frame));
   input_driver_publish_window_pointers(&frame, NULL, 0, 0);
   input_driver_publish_window_touches(&none_pos, NULL, 0, 0, 0);
   video_driver_publish_window_layout(VIDEO_WINDOWS_PRESENTATION, gen, 0,
         NULL, NULL, 0, 0);
   video_st->windows_ui[VIDEO_WINDOW_UI_MENU] = saved_ui;
   menu_st->driver_data           = saved_menu;
   p_disp->framebuf_dims          = saved_fb;
   input_st->current_driver       = saved_driver;
   settings->bools.menu_pointer_enable  = saved_pointer;
   settings->bools.menu_mouse_enable    = saved_mouse;
   settings->bools.input_overlay_enable = saved_overlay;
   window_test_end();
}

/* The menu going into another window is no mouse move: the view keeps
 * the mouse where it last was */
static void test_window_menu_mouse_kept(void)
{
   static input_driver_t driver;
   input_pointer_frame_t frame;
   uint32_t none_pos              = 0;
   uint32_t at;
   video_driver_state_t *video_st = video_state_get_ptr();
   input_driver_state_t *input_st = input_state_get_ptr();
   input_driver_t *saved_driver   = input_st->current_driver;
   video_window_ui_target_t saved = video_st->windows_ui[VIDEO_WINDOW_UI_MENU];
   memset(&driver, 0, sizeof(driver));
   driver.input_state       = menu_test_input_state;
   driver.ident             = "menu_mouse_test";
   input_st->current_driver = &driver;
   memset(&frame, 0, sizeof(frame));
   frame.pos = VIDEO_POS_PACK(200, 100);
   video_st->windows_ui[VIDEO_WINDOW_UI_MENU].window = 0;
   input_driver_publish_window_pointers(&frame, NULL, 1,
         INPUT_POINTERS_WINDOWS_SECOND
         | INPUT_POINTERS_POINTER_IDS_BY_DRIVER);
   input_driver_publish_window_touches(&none_pos, NULL, 0, 0, 0);
   input_driver_poll_devices();
   at = input_driver_pointer_view()->mouse_pos;
   CHECK(at == VIDEO_POS_PACK(200, 100));
   video_st->windows_ui[VIDEO_WINDOW_UI_MENU].window =
      VIDEO_WINDOWS_PRESENTATION;
   frame.pos = VIDEO_POS_PACK(300, 150);
   input_driver_publish_window_pointers(&frame, NULL, 1,
         INPUT_POINTERS_WINDOWS_SECOND
         | INPUT_POINTERS_POINTER_IDS_BY_DRIVER);
   input_driver_publish_window_touches(&none_pos, NULL, 0, 0, 0);
   input_driver_poll_devices();
   CHECK(input_driver_pointer_view()->mouse_pos == at);
   video_st->windows_ui[VIDEO_WINDOW_UI_MENU] = saved;
   input_st->current_driver = saved_driver;
   input_driver_publish_window_pointers(&frame, NULL, 0, 0);
   input_driver_publish_window_touches(&none_pos, NULL, 0, 0, 0);
   input_driver_poll_devices();
}

/* Screens by name, as on the Thor; a main window with no screen keeps
 * the menu's touches and shows the idle logo */
static void test_window_display_names(void)
{
   const uint32_t oob = VIDEO_POS_PACK(-0x8000, -0x8000);
   video_window_display_t displays[3];
   struct video_viewport vp;
   uint32_t pos, screen_pos, main_screen;
   settings_t *settings       = config_get_ptr();
   struct menu_state *menu_st = menu_state_get_ptr();
   uint16_t saved_menu        = menu_st->flags;
   window_test_display(&displays[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "Built-in Screen");
   window_test_display(&displays[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "Screen-2");
   window_test_display(&displays[2], 3, VIDEO_WINDOW_CONNECTION_DIRECT,
         false, "DP Screen");
   CHECK(sizeof(settings->arrays.video_screen_display[0])
         == VIDEO_WINDOW_DISPLAY_NAME_SIZE);
   window_test_begin();
   menu_st->flags &= ~MENU_ST_FLAG_ALIVE;
   video_driver_publish_window_displays(displays, 3);
   /* By name, where Auto would give Game Screen 1 the DP monitor */
   strlcpy(settings->arrays.video_screen_display[0], "Built-in Screen",
         sizeof(settings->arrays.video_screen_display[0]));
   strlcpy(settings->arrays.video_screen_display[1], "Screen-2",
         sizeof(settings->arrays.video_screen_display[1]));
   window_test_run();
   CHECK(window_test_seen.display == 2);
   CHECK(window_test_seen.plan.separate_mask == 2u);
   CHECK(window_test_seen.plan.main_mask == 1u);
   CHECK(window_test_seen.window_screens[0] == 0u);
   CHECK(window_test_seen.window_screens[VIDEO_WINDOWS_PRESENTATION]
         == 2u);
   CHECK(!window_test_seen.logo);
   /* A touch on the main window lands on the screen it shows */
   CHECK(video_driver_get_viewport_info(&vp));
   CHECK(video_driver_translate_coord_viewport(&vp, 400, 240, &pos,
            &screen_pos, true));
   CHECK(VIDEO_POS_X(pos) < -0x2000);
   /* The menu on a display that refused, both screens on Screen-2: the
    * main window shows none, keeps the menu's touches and idles */
   displays[0].refused = true;
   video_driver_publish_window_displays(displays, 3);
   settings->uints.video_menu_follows = VIDEO_MENU_FOLLOWS_SEPARATE;
   strlcpy(settings->arrays.video_menu_display, "Built-in Screen",
         sizeof(settings->arrays.video_menu_display));
   strlcpy(settings->arrays.video_screen_display[0], "Screen-2",
         sizeof(settings->arrays.video_screen_display[0]));
   window_test_run();
   CHECK(window_test_seen.display == 2);
   CHECK(window_test_seen.plan.separate_mask == 3u);
   CHECK(window_test_seen.logo);
   CHECK(!video_state_get_ptr()->windows_host.moving);
   CHECK(video_driver_get_views_layout() != NULL);
   CHECK(window_test_placements() == 0);
   CHECK(video_driver_translate_coord_viewport(&vp, 400, 240, &pos,
            &main_screen, true));
   CHECK(pos == oob);
   CHECK(main_screen == screen_pos);
   CHECK(video_driver_translate_coord_viewport(&vp, 400, 240, &pos,
            &main_screen, false));
   CHECK(pos == oob);
   CHECK(main_screen == screen_pos);
   window_test_menu_touch(&vp);
   settings->uints.video_menu_follows          = 0;
   settings->arrays.video_menu_display[0]      = '\0';
   settings->arrays.video_screen_display[0][0] = '\0';
   settings->arrays.video_screen_display[1][0] = '\0';
   menu_st->flags                              = saved_menu;
   window_test_end();
}

/* The frame path asks for each move once and never keeps one in the
 * route a redraw reuses; make before break at start, the Presentation
 * kept at close. Menu Follows Game Screen 2, the Thor's bottom panel. */
static void test_window_moves(void)
{
   video_window_display_t displays[2];
   video_views_layout_t layout;
   unsigned i;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   /* Cocoon starts RetroArch on the bottom panel */
   window_test_display(&displays[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "Built-in Screen");
   window_test_display(&displays[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "Screen-2");
   settings->uints.video_menu_follows = 1;
   window_test_begin();
   video_driver_publish_window_displays(displays, 2);
   /* A two-screen game: Game Screen 2's Presentation on RetroArch's display
    * first, the main window showing Game Screen 1 */
   window_test_run();
   CHECK(window_test_seen.display == 2);
   CHECK(window_test_seen.plan.separate_mask == 2u);
   CHECK(window_test_seen.plan.main_mask == 1u);
   CHECK(video_st->windows_host.make == 2);
   CHECK(!video_st->windows_host.moving);
   /* It drew there: the move is asked once, and not kept for a redraw */
   video_driver_window_layout_screens(&window_test_seen,
         &window_test_settings, 2u, VIDEO_SCALE_PACK(1240, 1080), &layout);
   video_driver_publish_window_layout(VIDEO_WINDOWS_PRESENTATION, 1, 2,
         &layout, &window_test_seen.core, window_test_seen.core_dims,
         VIDEO_SCALE_PACK(1240, 1080));
   window_test_run();
   CHECK(video_st->windows_host.moving == 1);
   CHECK(!video_st->windows_host.make);
   CHECK(video_st->windows_route.move == 0);
   CHECK(window_test_seen.display == 2);
   window_test_run();
   CHECK(video_st->windows_host.moving == 1);
   /* The list shows RetroArch on the top panel */
   displays[0].own = true;
   displays[1].own = false;
   video_driver_publish_window_displays(displays, 2);
   window_test_run();
   CHECK(!video_st->windows_host.moving);
   CHECK(window_test_seen.display == 2);
   CHECK(window_test_seen.plan.separate_mask == 2u);
   CHECK(!window_test_seen.window_keep);
   /* The game closes: RetroArch goes back under the Presentation, which
    * is kept, not drawn, until RetroArch has drawn there */
   runloop_state_get_ptr()->flags &= ~RUNLOOP_FLAG_CORE_RUNNING;
   video_driver_clear_views();
   window_test_run();
   CHECK(window_test_seen.display == 2);
   CHECK(window_test_seen.window_keep
         == 1u << VIDEO_WINDOWS_PRESENTATION);
   CHECK(window_test_seen.window_screens[VIDEO_WINDOWS_PRESENTATION]
         == 0u);
   CHECK(video_st->windows_host.moving == 2);
   CHECK(video_st->windows_route.move == 0);
   displays[0].own = false;
   displays[1].own = true;
   video_driver_publish_window_displays(displays, 2);
   for (i = 0; i < VIDEO_WINDOWS_HOLD_FRAMES; i++)
   {
      window_test_run();
      CHECK(window_test_seen.window_keep
            == 1u << VIDEO_WINDOWS_PRESENTATION);
   }
   window_test_run();
   CHECK(!window_test_seen.window_keep);
   CHECK(window_test_seen.display == 0);
   CHECK(!video_st->windows_host.moving);
   settings->uints.video_menu_follows = 0;
   video_driver_publish_window_layout(VIDEO_WINDOWS_PRESENTATION, 0, 0,
         NULL, NULL, 0, 0);
   window_test_end();
   /* The list the later tests expect */
   video_driver_publish_window_displays(displays, 2);
}

/* The Presentation drawn from the last snapshot on its display, as a
 * driver publishes it */
static void window_test_draw(unsigned generation)
{
   video_views_layout_t layout;
   video_driver_window_layout_screens(&window_test_seen,
         &window_test_settings,
         window_test_seen.window_screens[VIDEO_WINDOWS_PRESENTATION],
         VIDEO_SCALE_PACK(1240, 1080), &layout);
   video_driver_publish_window_layout(VIDEO_WINDOWS_PRESENTATION,
         generation, window_test_seen.display, &layout,
         &window_test_seen.core, window_test_seen.core_dims,
         VIDEO_SCALE_PACK(1240, 1080));
}

/* The threaded wrapper draws behind the app thread: a layout drawn
 * before the snapshot that last let the Presentation go or moved it is
 * not shown, so make before break holds. Nothing is published here
 * until the test says the video side drew. */
static void test_window_shown_lag(void)
{
   video_window_display_t displays[2];
   unsigned i;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   struct menu_state *menu_st     = menu_state_get_ptr();
   uint16_t saved_menu            = menu_st->flags;
   window_test_display(&displays[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "Built-in Screen");
   window_test_display(&displays[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "Screen-2");
   settings->uints.video_menu_follows = 1;
   menu_st->flags &= ~MENU_ST_FLAG_ALIVE;
   window_test_begin();
   video_driver_publish_window_displays(displays, 2);
   /* No lag: drawn from the snapshot that asked, it shows at once */
   window_test_run();
   CHECK(video_st->windows_host.make == 2);
   window_test_draw(1);
   CHECK(video_driver_window_shown(VIDEO_WINDOWS_PRESENTATION, NULL) == 2);
   window_test_run();
   CHECK(!video_st->windows_host.make);
   CHECK(video_st->windows_host.moving == 1);
   displays[0].own = true;
   displays[1].own = false;
   video_driver_publish_window_displays(displays, 2);
   window_test_run();
   CHECK(!video_st->windows_host.moving);
   /* The game closes; RetroArch arrives under the kept Presentation,
    * which is then let go of */
   runloop_state_get_ptr()->flags &= ~RUNLOOP_FLAG_CORE_RUNNING;
   video_driver_clear_views();
   window_test_run();
   CHECK(window_test_seen.window_keep
         == 1u << VIDEO_WINDOWS_PRESENTATION);
   displays[0].own = false;
   displays[1].own = true;
   video_driver_publish_window_displays(displays, 2);
   for (i = 0; i <= VIDEO_WINDOWS_HOLD_FRAMES; i++)
      window_test_run();
   CHECK(!window_test_seen.window_keep);
   CHECK(window_test_seen.display == 0);
   /* Not drawn yet: the newest layout still names display 2 */
   CHECK(!video_driver_window_shown(VIDEO_WINDOWS_PRESENTATION, NULL));
   /* The game starts again at once: display 2 gets a new Presentation,
    * which must draw before RetroArch leaves */
   runloop_state_get_ptr()->flags |= RUNLOOP_FLAG_CORE_RUNNING;
   window_test_views();
   window_test_run();
   CHECK(video_st->windows_host.make == 2);
   CHECK(!video_st->windows_host.moving);
   window_test_run();
   CHECK(video_st->windows_host.make == 2);
   CHECK(!video_st->windows_host.moving);
   window_test_draw(2);
   window_test_run();
   CHECK(!video_st->windows_host.make);
   CHECK(video_st->windows_host.moving == 1);
   displays[0].own = true;
   displays[1].own = false;
   video_driver_publish_window_displays(displays, 2);
   window_test_run();
   CHECK(!video_st->windows_host.moving);
   /* Without a map, the menu following Game Screen 2: open, the
    * Presentation shows it on display 2 */
   video_driver_clear_views();
   window_test_run();
   CHECK(window_test_seen.display == 0);
   menu_st->flags |= MENU_ST_FLAG_ALIVE;
   window_test_run();
   CHECK(window_test_seen.display == 2);
   window_test_draw(3);
   window_test_run();
   CHECK(video_driver_get_ui_layer_window(VIDEO_WINDOW_UI_MENU)
         == VIDEO_WINDOWS_PRESENTATION);
   CHECK(!video_st->windows_ui[VIDEO_WINDOW_UI_MENU].wait);
   /* Closed and opened again: the wrapper took back the snapshot that
    * let it go, so the window lives on and draws the later one. Before
    * that draw, what it showed does not count. */
   menu_st->flags &= ~MENU_ST_FLAG_ALIVE;
   window_test_run();
   CHECK(window_test_seen.display == 0);
   menu_st->flags |= MENU_ST_FLAG_ALIVE;
   window_test_run();
   CHECK(window_test_seen.display == 2);
   CHECK(!video_driver_window_shown(VIDEO_WINDOWS_PRESENTATION, NULL));
   CHECK(video_st->windows_ui[VIDEO_WINDOW_UI_MENU].wait);
   window_test_draw(3);
   CHECK(video_driver_window_shown(VIDEO_WINDOWS_PRESENTATION, NULL) == 2);
   window_test_run();
   CHECK(!video_st->windows_ui[VIDEO_WINDOW_UI_MENU].wait);
   window_test_run();
   CHECK(video_driver_window_shown(VIDEO_WINDOWS_PRESENTATION, NULL) == 2);
   /* Closed, then at once Game Screen 1 is set to display 2: RetroArch moves
    * there, and keeps no Presentation that is being let go of */
   menu_st->flags &= ~MENU_ST_FLAG_ALIVE;
   window_test_run();
   CHECK(window_test_seen.display == 0);
   strlcpy(settings->arrays.video_screen_display[0], "Screen-2",
         sizeof(settings->arrays.video_screen_display[0]));
   window_test_run();
   CHECK(video_st->windows_host.moving == 2);
   CHECK(!video_st->windows_host.keep);
   CHECK(!window_test_seen.window_keep);
   settings->arrays.video_screen_display[0][0] = '\0';
   settings->uints.video_menu_follows          = 0;
   menu_st->flags                              = saved_menu;
   video_driver_publish_window_layout(VIDEO_WINDOWS_PRESENTATION, 0, 0,
         NULL, NULL, 0, 0);
   window_test_end();
   /* The list the later tests expect */
   displays[0].own = false;
   displays[1].own = true;
   video_driver_publish_window_displays(displays, 2);
}

static void window_test_free(void *data)
{
   (void)data;
}

#ifdef HAVE_THREADS
static retro_atomic_int_t window_test_bounds_reading;
static retro_atomic_int_t window_test_bounds_done;
#endif
/* The edit count window 2 is made for while it is dragged */
static unsigned window_test_bounds_edit;

/* Publishes window 2's bounds as a renderer does through a drag, every
 * other one a move */
static void window_test_publish_bounds(void *data)
{
   unsigned count = *(const unsigned*)data;
   unsigned i;
#ifdef HAVE_THREADS
   while (!retro_atomic_load_acquire_int(&window_test_bounds_reading))
      ;
#endif
   for (i = 1; i <= count; i++)
      video_driver_publish_window_bounds(2, 4u, window_test_bounds_edit,
            VIDEO_POS_PACK(i % 1000, 100), VIDEO_SCALE_PACK(200 + i, 300),
            (i & 1) != 0);
#ifdef HAVE_THREADS
   retro_atomic_store_release_int(&window_test_bounds_done, 1);
#endif
}

/* The bounds a renderer forwards for a window the user moved reach its
 * screen's settings, and only those */
static void test_window_bounds_saved(void)
{
   static struct retro_video_view views[3];
   static video_views_layout_t layout;
   static video_window_settings_t seen;
   struct retro_video_views map;
   video_window_display_t displays[2];
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   unsigned saved_pos[3], saved_dims[3];
   bool saved_pos_set[3];
   bool saved_save_positions      = settings->bools.video_window_save_positions;
   unsigned count                 = 2000;
   unsigned i, gen, spare, edit;
   uint32_t before, after;
   for (i = 0; i < 3; i++)
   {
      saved_pos[i]     = settings->uints.video_screen_window_pos[i];
      saved_dims[i]    = settings->uints.video_screen_window_dims[i];
      saved_pos_set[i] = settings->bools.video_screen_window_pos_set[i];
   }
   window_test_display(&displays[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "RA-A");
   window_test_display(&displays[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "RA-B");
   displays[0].monitor = displays[1].monitor = true;
   window_test_begin();
   /* Three screens: Game Screen 3 named on RA-B, in window 2 */
   memset(views, 0, sizeof(views));
   views[0].width  = 4;
   views[0].height = views[1].height = views[2].height = 2;
   views[1].x      = 4;
   views[1].width  = views[2].width = 2;
   views[1].screen = 1;
   views[2].x      = 6;
   views[2].screen = 2;
   memset(&map, 0, sizeof(map));
   map.views     = views;
   map.num_views = 3;
   CHECK(video_driver_set_views(&map));
   settings->arrays.video_screen_display[0][0] = '\0';
   strlcpy(settings->arrays.video_screen_display[2], "RA-B",
         sizeof(settings->arrays.video_screen_display[2]));
   video_driver_publish_window_displays(displays, 2);
   window_test_run();
   CHECK(window_test_seen.monitors);
   CHECK(window_test_seen.window_screens[2] == 4u);
   CHECK(window_test_seen.settings[2].monitor == 2);
   gen = video_driver_window_generation();
   video_driver_window_layout_screens(&window_test_seen,
         &window_test_settings, 4u, VIDEO_SCALE_PACK(800, 480), &layout);
   video_driver_publish_window_layout(2, gen, 2, &layout,
         &window_test_seen.core, window_test_seen.core_dims,
         VIDEO_SCALE_PACK(800, 480));
   CHECK(video_driver_translate_window_point(2, gen, 400, 240, true,
            &before));

   /* Moved: pos, size and pos_set, with no edit and the Display kept */
   edit             = window_test_seen.settings[2].edit;
   settings->flags &= ~SETTINGS_FLG_MODIFIED;
   video_driver_publish_window_bounds(2, 4u, video_st->windows_edit[2],
         VIDEO_POS_PACK(300, 200), VIDEO_SCALE_PACK(500, 400), true);
   window_test_run();
   CHECK(settings->uints.video_screen_window_pos[2]
         == VIDEO_POS_PACK(300, 200));
   CHECK(settings->uints.video_screen_window_dims[2]
         == VIDEO_SCALE_PACK(500, 400));
   CHECK(settings->bools.video_screen_window_pos_set[2]);
   CHECK(settings->flags & SETTINGS_FLG_MODIFIED);
   seen = window_test_seen.settings[2];
   CHECK(seen.dims == VIDEO_SCALE_PACK(500, 400) && seen.pos_set);
   CHECK(seen.edit == edit);
   CHECK(string_is_equal(settings->arrays.video_screen_display[2], "RA-B"));
   CHECK(seen.monitor == 2);
   /* The layout came with them, so input still maps the window */
   CHECK(video_driver_translate_window_point(2, gen, 400, 240, true,
            &after));
   CHECK(after == before);

   /* Resized only: the position stays */
   settings->uints.video_screen_window_pos[2] = VIDEO_POS_PACK(1, 1);
   video_driver_publish_window_bounds(2, 4u, video_st->windows_edit[2],
         VIDEO_POS_PACK(9, 9), VIDEO_SCALE_PACK(600, 450), false);
   window_test_run();
   CHECK(settings->uints.video_screen_window_dims[2]
         == VIDEO_SCALE_PACK(600, 450));
   CHECK(settings->uints.video_screen_window_pos[2] == VIDEO_POS_PACK(1, 1));
   /* The same again, and a move to where it is: nothing modified */
   settings->flags &= ~SETTINGS_FLG_MODIFIED;
   video_driver_publish_window_bounds(2, 4u, video_st->windows_edit[2],
         VIDEO_POS_PACK(9, 9), VIDEO_SCALE_PACK(600, 450), false);
   window_test_run();
   video_driver_publish_window_bounds(2, 4u, video_st->windows_edit[2],
         VIDEO_POS_PACK(1, 1), VIDEO_SCALE_PACK(600, 450), true);
   window_test_run();
   CHECK(!(settings->flags & SETTINGS_FLG_MODIFIED));
   /* Taken once: a frame with nothing new writes nothing */
   settings->uints.video_screen_window_dims[2] = VIDEO_SCALE_PACK(10, 10);
   window_test_run();
   CHECK(settings->uints.video_screen_window_dims[2]
         == VIDEO_SCALE_PACK(10, 10));
   /* Nor do the layouts after them, in whichever slot */
   for (i = 0; i < 3; i++)
   {
      video_driver_publish_window_layout(2, gen, 2, &layout,
            &window_test_seen.core, window_test_seen.core_dims,
            VIDEO_SCALE_PACK(800, 480));
      window_test_run();
   }
   CHECK(settings->uints.video_screen_window_dims[2]
         == VIDEO_SCALE_PACK(10, 10));

   /* Game Screen 1's spare id saves to Game Screen 1 */
   spare = video_windows_spare_window(window_test_seen.plan.separate_mask
         | 1u, window_test_seen.core.num_screens);
   CHECK(spare == 3);
   video_driver_publish_window_bounds(spare, 1u, video_st->windows_edit[0],
         VIDEO_POS_PACK(40, 50), VIDEO_SCALE_PACK(320, 240), true);
   window_test_run();
   CHECK(settings->uints.video_screen_window_pos[0] == VIDEO_POS_PACK(40, 50));
   CHECK(settings->uints.video_screen_window_dims[0]
         == VIDEO_SCALE_PACK(320, 240));
   CHECK(settings->bools.video_screen_window_pos_set[0]);
   CHECK(settings->uints.video_screen_window_dims[2]
         == VIDEO_SCALE_PACK(10, 10));

   /* Saved whatever Remember Window Position says */
   settings->bools.video_window_save_positions = false;
   video_driver_publish_window_bounds(2, 4u, video_st->windows_edit[2],
         VIDEO_POS_PACK(310, 210), VIDEO_SCALE_PACK(510, 410), true);
   window_test_run();
   CHECK(settings->uints.video_screen_window_pos[2]
         == VIDEO_POS_PACK(310, 210));
   CHECK(settings->uints.video_screen_window_dims[2]
         == VIDEO_SCALE_PACK(510, 410));
   settings->bools.video_window_save_positions = saved_save_positions;

   /* Wayland: a size alone never sets the position */
   settings->bools.video_screen_window_pos_set[2] = false;
   video_driver_publish_window_bounds(2, 4u, video_st->windows_edit[2],
         0, VIDEO_SCALE_PACK(520, 420), false);
   window_test_run();
   CHECK(settings->uints.video_screen_window_dims[2]
         == VIDEO_SCALE_PACK(520, 420));
   CHECK(!settings->bools.video_screen_window_pos_set[2]);
   CHECK(!window_test_seen.settings[2].pos_set);

   /* No window, no screens or no size: nothing */
   video_driver_publish_window_bounds(0, 4u, video_st->windows_edit[2],
         0, VIDEO_SCALE_PACK(1, 1), true);
   video_driver_publish_window_bounds(RETRO_VIDEO_VIEWS_MAX, 4u,
         video_st->windows_edit[2], 0, VIDEO_SCALE_PACK(1, 1), true);
   video_driver_publish_window_bounds(2, 0u, 0, 0, VIDEO_SCALE_PACK(1, 1),
         true);
   video_driver_publish_window_bounds(2, 4u, video_st->windows_edit[2],
         0, 0, true);
   window_test_run();
   CHECK(settings->uints.video_screen_window_dims[2]
         == VIDEO_SCALE_PACK(520, 420));
   CHECK(!settings->bools.video_screen_window_pos_set[2]);

   /* A quit's config save takes what no frame has */
   video_driver_publish_window_bounds(2, 4u, video_st->windows_edit[2],
         VIDEO_POS_PACK(320, 220), VIDEO_SCALE_PACK(530, 430), true);
   video_driver_take_window_bounds();
   CHECK(settings->uints.video_screen_window_pos[2]
         == VIDEO_POS_PACK(320, 220));
   CHECK(settings->uints.video_screen_window_dims[2]
         == VIDEO_SCALE_PACK(530, 430));
   CHECK(settings->bools.video_screen_window_pos_set[2]);

   /* A driver's teardown keeps what its last frames left, and the next
    * one's counts start again, and are taken */
   video_driver_publish_window_bounds(2, 4u, video_st->windows_edit[2],
         VIDEO_POS_PACK(330, 230), VIDEO_SCALE_PACK(540, 440), true);
   window_test_driver.free = window_test_free;
   video_driver_free_internal();
   CHECK(settings->uints.video_screen_window_pos[2]
         == VIDEO_POS_PACK(330, 230));
   CHECK(settings->uints.video_screen_window_dims[2]
         == VIDEO_SCALE_PACK(540, 440));
   video_st->data = &window_test_driver;
   video_st->poke = &window_test_poke;
   video_driver_publish_window_bounds(spare, 1u, video_st->windows_edit[0],
         VIDEO_POS_PACK(60, 70), VIDEO_SCALE_PACK(330, 250), true);
   window_test_run();
   CHECK(settings->uints.video_screen_window_pos[0] == VIDEO_POS_PACK(60, 70));
   CHECK(settings->uints.video_screen_window_dims[0]
         == VIDEO_SCALE_PACK(330, 250));

   /* A drag on the context's thread beside the frames: the last one
    * wins */
   window_test_bounds_edit = video_st->windows_edit[2];
#ifdef HAVE_THREADS
   {
      retro_time_t until;
      sthread_t *thread;
      retro_atomic_store_release_int(&window_test_bounds_reading, 0);
      retro_atomic_store_release_int(&window_test_bounds_done, 0);
      thread = sthread_create(window_test_publish_bounds, &count);
      CHECK(thread != NULL);
      until = cpu_features_get_time_usec() + 10000000;
      while (     thread
            && !retro_atomic_load_acquire_int(&window_test_bounds_done)
            && cpu_features_get_time_usec() < until)
      {
         window_test_run();
         retro_atomic_store_release_int(&window_test_bounds_reading, 1);
      }
      if (thread)
         sthread_join(thread);
   }
#else
   window_test_publish_bounds(&count);
#endif
   window_test_run();
   CHECK(settings->uints.video_screen_window_dims[2]
         == VIDEO_SCALE_PACK(200 + count, 300));
   CHECK(settings->uints.video_screen_window_pos[2]
         == VIDEO_POS_PACK((count - 1) % 1000, 100));
   CHECK(settings->bools.video_screen_window_pos_set[2]);

   /* The list test_window_monitors_frame() left */
   video_driver_publish_window_displays(displays, 1);
   window_test_run();
   video_driver_publish_window_layout(2, 0, 0, NULL, NULL, 0, 0);
   window_test_end();
   settings->arrays.video_screen_display[2][0] = '\0';
   for (i = 0; i < 3; i++)
   {
      settings->uints.video_screen_window_pos[i]     = saved_pos[i];
      settings->uints.video_screen_window_dims[i]    = saved_dims[i];
      settings->bools.video_screen_window_pos_set[i] = saved_pos_set[i];
   }
}

/* A menu edit crossing a save of a dragged window, with a renderer's
 * steps as gl2 and vulkan run them: the edit wins, and the window and
 * the settings end the same */
static void test_window_bounds_edit(void)
{
   static video_windows_held_t held;
   video_window_display_t displays[2];
   settings_t *settings               = config_get_ptr();
   const video_window_settings_t *win = &held.made[1];
   rarch_setting_t *x;
   unsigned retire, create;
   window_test_display(&displays[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "RA-A");
   window_test_display(&displays[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "RA-B");
   displays[0].monitor = displays[1].monitor = true;
   load_fixture("");
   settings->uints.video_screen_window_pos[1]     = VIDEO_POS_PACK(100, 50);
   settings->uints.video_screen_window_dims[1]    = VIDEO_SCALE_PACK(640, 480);
   settings->bools.video_screen_window_pos_set[1] = true;
   window_test_begin();
   video_driver_publish_window_displays(displays, 2);
   window_test_run();
   CHECK(window_test_seen.monitors);
   memset(&held, 0, sizeof(held));
   video_windows_steps(&held, &window_test_seen, &retire, &create);
   CHECK(create == 2u);
   held.live       = create;
   held.display[1] = window_test_seen.display;
   x = menu_setting_find_enum((enum msg_hash_enums)
         (MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_X + 1));
   CHECK(x != NULL);
   if (!x)
   {
      window_test_end();
      return;
   }

   /* A: Right on X is in the frame; the drag's save is judged before
    * that frame's steps, and taken after */
   CHECK(menu_action_handle_setting(x, 0, MENU_ACTION_RIGHT, false) == 0);
   window_test_run();
   video_driver_publish_window_bounds(1, held.made_screens[1], win->edit,
         VIDEO_POS_PACK(300, 200), VIDEO_SCALE_PACK(800, 600), true);
   video_windows_held_saved(&held, 1, VIDEO_POS_PACK(300, 200),
         VIDEO_SCALE_PACK(800, 600), true);
   video_windows_steps(&held, &window_test_seen, &retire, &create);
   CHECK(!retire && !create && held.update == 2u);
   CHECK(win->pos == VIDEO_POS_PACK(110, 50));
   CHECK(win->dims == VIDEO_SCALE_PACK(640, 480));
   window_test_run();
   CHECK(settings->uints.video_screen_window_pos[1]
         == VIDEO_POS_PACK(110, 50));
   CHECK(settings->uints.video_screen_window_dims[1]
         == VIDEO_SCALE_PACK(640, 480));
   video_windows_steps(&held, &window_test_seen, &retire, &create);
   CHECK(!retire && !create && !held.update);

   /* C: the save is published, and Right on X comes before the frame
    * that takes it */
   video_driver_publish_window_bounds(1, held.made_screens[1], win->edit,
         VIDEO_POS_PACK(400, 300), VIDEO_SCALE_PACK(820, 620), true);
   video_windows_held_saved(&held, 1, VIDEO_POS_PACK(400, 300),
         VIDEO_SCALE_PACK(820, 620), true);
   video_windows_steps(&held, &window_test_seen, &retire, &create);
   CHECK(!held.update);
   CHECK(menu_action_handle_setting(x, 0, MENU_ACTION_RIGHT, false) == 0);
   window_test_run();
   CHECK(settings->uints.video_screen_window_pos[1]
         == VIDEO_POS_PACK(120, 50));
   CHECK(settings->uints.video_screen_window_dims[1]
         == VIDEO_SCALE_PACK(640, 480));
   video_windows_steps(&held, &window_test_seen, &retire, &create);
   CHECK(!retire && !create && held.update == 2u);
   CHECK(win->pos == VIDEO_POS_PACK(120, 50));
   CHECK(win->dims == VIDEO_SCALE_PACK(640, 480));

   /* B: the save is taken first, with the edit it was made for, and the
    * row steps from it */
   video_driver_publish_window_bounds(1, held.made_screens[1], win->edit,
         VIDEO_POS_PACK(500, 400), VIDEO_SCALE_PACK(840, 640), true);
   video_windows_held_saved(&held, 1, VIDEO_POS_PACK(500, 400),
         VIDEO_SCALE_PACK(840, 640), true);
   video_windows_steps(&held, &window_test_seen, &retire, &create);
   window_test_run();
   CHECK(settings->uints.video_screen_window_pos[1]
         == VIDEO_POS_PACK(500, 400));
   CHECK(settings->uints.video_screen_window_dims[1]
         == VIDEO_SCALE_PACK(840, 640));
   video_windows_steps(&held, &window_test_seen, &retire, &create);
   CHECK(!retire && !create && !held.update);
   CHECK(menu_action_handle_setting(x, 0, MENU_ACTION_RIGHT, false) == 0);
   window_test_run();
   CHECK(settings->uints.video_screen_window_pos[1]
         == VIDEO_POS_PACK(510, 400));
   video_windows_steps(&held, &window_test_seen, &retire, &create);
   CHECK(held.update == 2u);
   CHECK(win->pos == VIDEO_POS_PACK(510, 400));
   CHECK(win->dims == VIDEO_SCALE_PACK(840, 640));

   /* A move from before an edit and a resize after it, taken together:
    * the resize alone */
   CHECK(menu_action_handle_setting(x, 0, MENU_ACTION_RIGHT, false) == 0);
   window_test_run();
   video_driver_publish_window_bounds(1, held.made_screens[1], win->edit,
         VIDEO_POS_PACK(600, 500), VIDEO_SCALE_PACK(860, 660), true);
   video_windows_held_saved(&held, 1, VIDEO_POS_PACK(600, 500),
         VIDEO_SCALE_PACK(860, 660), true);
   video_windows_steps(&held, &window_test_seen, &retire, &create);
   CHECK(held.update == 2u && win->pos == VIDEO_POS_PACK(520, 400));
   video_driver_publish_window_bounds(1, held.made_screens[1], win->edit,
         VIDEO_POS_PACK(520, 400), VIDEO_SCALE_PACK(880, 680), false);
   video_windows_held_saved(&held, 1, VIDEO_POS_PACK(520, 400),
         VIDEO_SCALE_PACK(880, 680), false);
   window_test_run();
   CHECK(settings->uints.video_screen_window_pos[1]
         == VIDEO_POS_PACK(520, 400));
   CHECK(settings->uints.video_screen_window_dims[1]
         == VIDEO_SCALE_PACK(880, 680));
   CHECK(settings->bools.video_screen_window_pos_set[1]);
   video_windows_steps(&held, &window_test_seen, &retire, &create);
   CHECK(!retire && !create && !held.update);
   CHECK(win->pos == VIDEO_POS_PACK(520, 400));
   CHECK(win->dims == VIDEO_SCALE_PACK(880, 680));

   /* The list test_window_bounds_saved() left */
   video_driver_publish_window_displays(displays, 1);
   window_test_run();
   window_test_end();
   settings->uints.video_screen_window_pos[1]     = 0;
   settings->uints.video_screen_window_dims[1]    = 0;
   settings->bools.video_screen_window_pos_set[1] = false;
}

/* A driver reinit: the teardown clears every layout, and the next
 * driver's init takes the kept Presentation and publishes it again,
 * with no screens. Still shown on display 2, so a close no placement
 * saw before the reinit keeps it there. */
static void test_window_shown_reinit(void)
{
   static video_views_layout_t layout;
   static video_views_map_t map;
   video_window_display_t displays[2];
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   struct menu_state *menu_st     = menu_state_get_ptr();
   uint16_t saved_menu            = menu_st->flags;
   window_test_display(&displays[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "Built-in Screen");
   window_test_display(&displays[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "Screen-2");
   settings->uints.video_menu_follows = 1;
   menu_st->flags &= ~MENU_ST_FLAG_ALIVE;
   window_test_begin();
   video_driver_publish_window_displays(displays, 2);
   /* Game Screen 2 shown on display 2, RetroArch moved to display 1 */
   window_test_run();
   window_test_draw(1);
   CHECK(video_driver_window_shown(VIDEO_WINDOWS_PRESENTATION, NULL) == 2);
   window_test_run();
   displays[0].own = true;
   displays[1].own = false;
   video_driver_publish_window_displays(displays, 2);
   window_test_run();
   CHECK(!video_st->windows_host.moving);
   window_test_driver.free = window_test_free;
   video_driver_free_internal();
   CHECK(!video_driver_window_shown(VIDEO_WINDOWS_PRESENTATION, NULL));
   video_st->data = &window_test_driver;
   video_st->poke = &window_test_poke;
   memset(&layout, 0, sizeof(layout));
   memset(&map, 0, sizeof(map));
   video_driver_publish_window_layout(VIDEO_WINDOWS_PRESENTATION, 1, 2,
         &layout, &map, 0, VIDEO_SCALE_PACK(1240, 1080));
   CHECK(video_driver_window_shown(VIDEO_WINDOWS_PRESENTATION, NULL) == 2);
   /* The game closed before the reinit */
   runloop_state_get_ptr()->flags &= ~RUNLOOP_FLAG_CORE_RUNNING;
   video_driver_clear_views();
   window_test_run();
   CHECK(window_test_seen.window_keep
         == 1u << VIDEO_WINDOWS_PRESENTATION);
   CHECK(window_test_seen.display == 2);
   settings->uints.video_menu_follows = 0;
   menu_st->flags                     = saved_menu;
   video_driver_publish_window_layout(VIDEO_WINDOWS_PRESENTATION, 0, 0,
         NULL, NULL, 0, 0);
   window_test_end();
   /* The list the later tests expect */
   displays[0].own = false;
   displays[1].own = true;
   video_driver_publish_window_displays(displays, 2);
}

/* The Presentation moved to another display while still wanted: what
 * it drew on the old display, or on the new one before the move, is
 * not shown until it draws from the snapshot that moved it */
static void test_window_shown_moved(void)
{
   video_window_display_t displays[3];
   settings_t *settings       = config_get_ptr();
   struct menu_state *menu_st = menu_state_get_ptr();
   uint16_t saved_menu        = menu_st->flags;
   window_test_display(&displays[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "Built-in Screen");
   window_test_display(&displays[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "Screen-2");
   window_test_display(&displays[2], 3, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "Screen-3");
   menu_st->flags &= ~MENU_ST_FLAG_ALIVE;
   window_test_begin();
   video_driver_publish_window_displays(displays, 3);
   /* Game Screen 2 on Auto: the second panel */
   window_test_run();
   CHECK(window_test_seen.display == 2);
   window_test_draw(1);
   CHECK(video_driver_window_shown(VIDEO_WINDOWS_PRESENTATION, NULL) == 2);
   /* Moved to display 3: the newest layout is on display 2 */
   strlcpy(settings->arrays.video_screen_display[1], "Screen-3",
         sizeof(settings->arrays.video_screen_display[1]));
   window_test_run();
   CHECK(window_test_seen.display == 3);
   CHECK(window_test_seen.window_screens[VIDEO_WINDOWS_PRESENTATION]
         == 2u);
   CHECK(!video_driver_window_shown(VIDEO_WINDOWS_PRESENTATION, NULL));
   window_test_draw(2);
   CHECK(video_driver_window_shown(VIDEO_WINDOWS_PRESENTATION, NULL) == 3);
   /* Back to 2 and on to 3 again before it draws: the layout on 3 is
    * from before the move */
   settings->arrays.video_screen_display[1][0] = '\0';
   window_test_run();
   CHECK(window_test_seen.display == 2);
   strlcpy(settings->arrays.video_screen_display[1], "Screen-3",
         sizeof(settings->arrays.video_screen_display[1]));
   window_test_run();
   CHECK(window_test_seen.display == 3);
   CHECK(window_test_seen.window_screens[VIDEO_WINDOWS_PRESENTATION]
         == 2u);
   CHECK(!video_driver_window_shown(VIDEO_WINDOWS_PRESENTATION, NULL));
   window_test_draw(4);
   CHECK(video_driver_window_shown(VIDEO_WINDOWS_PRESENTATION, NULL) == 3);
   settings->arrays.video_screen_display[1][0] = '\0';
   menu_st->flags = saved_menu;
   video_driver_publish_window_layout(VIDEO_WINDOWS_PRESENTATION, 0, 0,
         NULL, NULL, 0, 0);
   window_test_end();
   /* The list the later tests expect */
   displays[0].own = false;
   displays[1].own = true;
   video_driver_publish_window_displays(displays, 2);
}

/* With windows on, a frame has them without content views too; each UI
 * layer's window and size, the wait for the Presentation, and the
 * accessors */
static void test_window_ui_targets(void)
{
   video_window_display_t displays[2];
   video_views_layout_t layout;
   unsigned dims;
   unsigned ui;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   struct menu_state *menu_st     = menu_state_get_ptr();
   uint16_t saved_menu            = menu_st->flags;
   window_test_display(&displays[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "Built-in Screen");
   window_test_display(&displays[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "Screen-2");
   displays[1].dims = VIDEO_SCALE_PACK(1240, 1080);
   window_test_begin();
   ui = video_driver_get_ui_dims();
   video_driver_publish_window_displays(displays, 2);
   /* A game without a map, the menu following Game Screen 2: closed, it
    * lays out for the bottom panel and nothing is shown there */
   video_driver_clear_views();
   settings->uints.video_menu_follows = 1;
   menu_st->flags &= ~MENU_ST_FLAG_ALIVE;
   window_test_run();
   CHECK(window_test_handed != NULL);
   CHECK(window_test_seen.display == 0);
   CHECK(!window_test_seen.window_ui[VIDEO_WINDOWS_PRESENTATION]);
   CHECK(video_driver_get_ui_layer_window(VIDEO_WINDOW_UI_MENU)
         == VIDEO_WINDOWS_PRESENTATION);
   CHECK(video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_MENU)
         == VIDEO_SCALE_PACK(1240, 1080));
   CHECK(video_driver_get_ui_layer_window(VIDEO_WINDOW_UI_NOTIFICATIONS)
         == 0);
   CHECK(video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_NOTIFICATIONS)
         == ui);
   /* It opens: the Presentation is wanted for the menu alone, which
    * waits for it */
   menu_st->flags |= MENU_ST_FLAG_ALIVE;
   window_test_run();
   CHECK(window_test_seen.display == 2);
   CHECK(window_test_seen.window_ui[VIDEO_WINDOWS_PRESENTATION]
         == VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU));
   CHECK(window_test_seen.window_screens[VIDEO_WINDOWS_PRESENTATION]
         == 0u);
   CHECK(window_test_seen.ui[VIDEO_WINDOW_UI_MENU].window
         == VIDEO_WINDOWS_PRESENTATION);
   CHECK(window_test_seen.ui[VIDEO_WINDOW_UI_MENU].wait);
   CHECK(video_st->windows_ui[VIDEO_WINDOW_UI_MENU].wait);
   /* Its window drew there: the menu lays out at its client size, and
    * the snapshot carries what the frame was laid out with */
   video_driver_window_layout_screens(&window_test_seen,
         &window_test_settings, 0, VIDEO_SCALE_PACK(1000, 900), &layout);
   video_driver_publish_window_layout(VIDEO_WINDOWS_PRESENTATION, 7, 2,
         &layout, &window_test_seen.core, window_test_seen.core_dims,
         VIDEO_SCALE_PACK(1000, 900));
   CHECK(video_driver_window_shown(VIDEO_WINDOWS_PRESENTATION, &dims)
         == 2);
   CHECK(dims == VIDEO_SCALE_PACK(1000, 900));
   window_test_run();
   CHECK(!video_st->windows_ui[VIDEO_WINDOW_UI_MENU].wait);
   CHECK(video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_MENU)
         == VIDEO_SCALE_PACK(1000, 900));
   CHECK(window_test_seen.ui[VIDEO_WINDOW_UI_MENU].wait);
   /* The Presentation goes: the menu is the main window's at once */
   video_driver_publish_window_layout(VIDEO_WINDOWS_PRESENTATION, 0, 0,
         NULL, NULL, 0, 0);
   window_test_run();
   CHECK(!video_driver_window_shown(VIDEO_WINDOWS_PRESENTATION, NULL));
   CHECK(video_driver_get_ui_layer_window(VIDEO_WINDOW_UI_MENU) == 0);
   CHECK(video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_MENU) == ui);
   /* Closed and opened again, it waits for the new one; past the wait
    * the main window has it */
   menu_st->flags &= ~MENU_ST_FLAG_ALIVE;
   window_test_run();
   CHECK(window_test_seen.display == 0);
   CHECK(!video_st->windows_ui_asked);
   menu_st->flags |= MENU_ST_FLAG_ALIVE;
   window_test_run();
   CHECK(video_st->windows_ui[VIDEO_WINDOW_UI_MENU].wait);
   video_st->windows_ui_asked -= VIDEO_WINDOWS_UI_WAIT_USEC;
   window_test_run();
   CHECK(video_driver_get_ui_layer_window(VIDEO_WINDOW_UI_MENU) == 0);
   CHECK(!video_st->windows_ui[VIDEO_WINDOW_UI_MENU].wait);
   /* With the Menu, notifications go with it */
   settings->uints.video_notifications_window =
      VIDEO_NOTIFICATIONS_WITH_MENU;
   video_driver_publish_window_layout(VIDEO_WINDOWS_PRESENTATION, 8, 2,
         &layout, &window_test_seen.core, window_test_seen.core_dims,
         VIDEO_SCALE_PACK(1000, 900));
   window_test_run();
   CHECK(window_test_seen.window_ui[VIDEO_WINDOWS_PRESENTATION]
         == (VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU)
            | VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_NOTIFICATIONS)));
   CHECK(video_driver_get_ui_layer_window(VIDEO_WINDOW_UI_NOTIFICATIONS)
         == VIDEO_WINDOWS_PRESENTATION);
   settings->uints.video_notifications_window =
      VIDEO_NOTIFICATIONS_WITH_GAME;
   /* Windows off: the main window has everything, and placement starts
    * afresh */
   settings->bools.video_windows_enable = false;
   window_test_run();
   CHECK(window_test_handed == NULL);
   CHECK(video_driver_get_ui_layer_window(VIDEO_WINDOW_UI_MENU) == 0);
   CHECK(video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_MENU) == ui);
   CHECK(!video_st->windows_host.names);
   settings->uints.video_menu_follows = 0;
   menu_st->flags                     = saved_menu;
   video_driver_publish_window_layout(VIDEO_WINDOWS_PRESENTATION, 0, 0,
         NULL, NULL, 0, 0);
   window_test_end();
}

/* A Presentation made on another display waits for itself: the menu
 * stays laid out for it instead of falling back at once */
static void test_window_ui_wait_moved(void)
{
   video_window_display_t displays[3];
   video_views_layout_t layout;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   struct menu_state *menu_st     = menu_state_get_ptr();
   uint16_t saved_menu            = menu_st->flags;
   window_test_display(&displays[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "Built-in Screen");
   window_test_display(&displays[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "Screen-2");
   window_test_display(&displays[2], 3, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "Screen-3");
   displays[1].dims = VIDEO_SCALE_PACK(1240, 1080);
   window_test_begin();
   video_driver_publish_window_displays(displays, 3);
   video_driver_clear_views();
   settings->uints.video_menu_follows = 1;
   menu_st->flags |= MENU_ST_FLAG_ALIVE;
   window_test_run();
   CHECK(window_test_seen.display == 2);
   CHECK(video_st->windows_ui[VIDEO_WINDOW_UI_MENU].wait);
   video_driver_window_layout_screens(&window_test_seen,
         &window_test_settings, 0, VIDEO_SCALE_PACK(1000, 900), &layout);
   video_driver_publish_window_layout(VIDEO_WINDOWS_PRESENTATION, 7, 2,
         &layout, &window_test_seen.core, window_test_seen.core_dims,
         VIDEO_SCALE_PACK(1000, 900));
   window_test_run();
   CHECK(!video_st->windows_ui[VIDEO_WINDOW_UI_MENU].wait);
   strlcpy(settings->arrays.video_screen_display[1], "Screen-3",
         sizeof(settings->arrays.video_screen_display[1]));
   window_test_run();
   CHECK(window_test_seen.display == 3);
   CHECK(video_driver_get_ui_layer_window(VIDEO_WINDOW_UI_MENU)
         == VIDEO_WINDOWS_PRESENTATION);
   CHECK(video_st->windows_ui[VIDEO_WINDOW_UI_MENU].wait);
   settings->arrays.video_screen_display[1][0] = '\0';
   settings->uints.video_menu_follows          = 0;
   menu_st->flags                              = saved_menu;
   video_driver_publish_window_layout(VIDEO_WINDOWS_PRESENTATION, 0, 0,
         NULL, NULL, 0, 0);
   /* The list test_window_ui_targets() left for the later tests */
   video_driver_publish_window_displays(displays, 2);
   window_test_run();
   window_test_end();
}

static video_views_layout_t window_test_layouts[2];
static video_views_map_t window_test_map;
static unsigned window_test_generation;
#ifdef HAVE_THREADS
/* The publisher starts once the reader reads, and says when it is done:
 * the two overlap. The test may spin on them. */
static retro_atomic_int_t window_test_reading;
static retro_atomic_int_t window_test_published;
#endif

/* Publishes window 1's layouts, alternating, as a renderer does */
static void window_test_publish(void *data)
{
   unsigned count = *(const unsigned*)data;
   unsigned i;
#ifdef HAVE_THREADS
   while (!retro_atomic_load_acquire_int(&window_test_reading))
      ;
#endif
   for (i = 0; i < count; i++)
      video_driver_publish_window_layout(1, window_test_generation, 2,
            &window_test_layouts[i & 1], &window_test_map,
            VIDEO_SCALE_PACK(800, 480), VIDEO_SCALE_PACK(800, 480));
#ifdef HAVE_THREADS
   retro_atomic_store_release_int(&window_test_published, 1);
#endif
}

/* A libretro position back to the nearest pixel of a frame @size wide */
static int window_test_pixel(int16_t v, unsigned size)
{
   return (int)((((long)v + 0x8000L) * (long)(size - 1) + 0x7fffL)
         / 0xffffL);
}

static void test_window_pointer_mapping(void)
{
   static const int points[][2] = {
      {0, 0}, {400, 240}, {799, 479}, {-5, 100}, {900, 600}, {120, 30}
   };
   const uint32_t oob = VIDEO_POS_PACK(-0x8000, -0x8000);
   settings_t *settings = config_get_ptr();
   video_windows_frame_t snap;
   video_views_layout_settings_t layout_settings;
   struct retro_video_view v[3];
   struct video_viewport vp;
   uint32_t pos, main_pos, main_screen, win_pos;
   unsigned gen, i, count = 1;
   unsigned saved_index[2];

   memset(&snap, 0, sizeof(snap));
   memset(&layout_settings, 0, sizeof(layout_settings));
   memset(v, 0, sizeof(v));
   /* 3DS: the upper screen's eyes side by side, the lower one centred
    * under them, in an 800x480 frame */
   v[0].width = v[1].width = 400;
   v[0].height = v[1].height = 240;
   v[1].x      = 400;
   v[0].eye    = RETRO_VIDEO_VIEW_EYE_LEFT;
   v[1].eye    = RETRO_VIDEO_VIEW_EYE_RIGHT;
   v[2].x      = 240;
   v[2].y      = 240;
   v[2].width  = 320;
   v[2].height = 240;
   v[2].screen = 1;
   CHECK(video_views_validate(v, 3, &snap.core));
   snap.core_dims = VIDEO_SCALE_PACK(800, 480);
   /* The lower screen's window, 800x480 client pixels drawn at 1600x960
    * on a 2x display, and at 800x480 on a 1x one */
   video_driver_window_layout_screens(&snap, &layout_settings, 2u,
         VIDEO_SCALE_PACK(1600, 960), &window_test_layouts[0]);
   video_driver_window_layout_screens(&snap, &layout_settings, 2u,
         VIDEO_SCALE_PACK(800, 480), &window_test_layouts[1]);
   CHECK(window_test_layouts[0].num_placements == 1);
   CHECK(window_test_layouts[0].placements[0].view == 2);
   window_test_map        = snap.core;
   gen                    = video_driver_window_generation();
   window_test_generation = gen;
   CHECK(gen != 0);
   CHECK(!video_driver_translate_window_point(1, gen, 400, 240, true, &pos));

#ifdef HAVE_THREADS
   {
      retro_time_t until;
      sthread_t *thread;
      retro_atomic_store_release_int(&window_test_reading, 1);
      thread = sthread_create(window_test_publish, &count);
      CHECK(thread != NULL);
      /* Seen through the mailbox alone, before the join */
      until = cpu_features_get_time_usec() + 2000000;
      while (     thread
            && !video_driver_translate_window_point(1, gen, 400, 240,
                  true, &pos)
            && cpu_features_get_time_usec() < until)
         ;
      CHECK(video_driver_translate_window_point(1, gen, 400, 240, true, &pos));
      if (thread)
         sthread_join(thread);
   }
#else
   window_test_publish(&count);
#endif
   /* The centre of the window is the centre of the lower screen */
   CHECK(video_driver_translate_window_point(1, gen, 400, 240, true, &pos));
   CHECK(window_test_pixel(VIDEO_POS_X(pos), 800) >= 240);
   CHECK(window_test_pixel(VIDEO_POS_X(pos), 800) < 560);
   CHECK(window_test_pixel(VIDEO_POS_Y(pos), 480) >= 240);
   CHECK(window_test_pixel(VIDEO_POS_Y(pos), 480) < 480);
   CHECK(window_test_pixel(VIDEO_POS_X(pos), 800) == 400);
   CHECK(window_test_pixel(VIDEO_POS_Y(pos), 480) == 360);
   win_pos = pos;
   /* The letterbox: off-screen when asked, else the nearest edge */
   CHECK(video_driver_translate_window_point(1, gen, 20, 240, true, &pos));
   CHECK(pos == oob);
   CHECK(video_driver_translate_window_point(1, gen, 20, 240, false, &pos));
   CHECK(window_test_pixel(VIDEO_POS_X(pos), 800) == 240);
   /* Client pixels: x 100 is 200 of the 1600 drawn, on the screen */
   CHECK(video_driver_translate_window_point(1, gen, 100, 240, true, &pos));
   CHECK(pos != oob);
   CHECK(window_test_pixel(VIDEO_POS_X(pos), 800) == 250);
   /* Another generation, another window, no window */
   CHECK(!video_driver_translate_window_point(1, gen + 1, 400, 240, true, &pos));
   CHECK(!video_driver_translate_window_point(1, 0, 400, 240, true, &pos));
   CHECK(!video_driver_translate_window_point(2, gen, 400, 240, true, &pos));
   CHECK(!video_driver_translate_window_point(RETRO_VIDEO_VIEWS_MAX, gen,
            400, 240, true, &pos));

   /* The main window: the viewport's translation, with views or not */
   window_test_begin();
   CHECK(video_driver_get_viewport_info(&vp));
   for (i = 0; i < 2 * ARRAY_SIZE(points); i++)
   {
      int x = points[i % ARRAY_SIZE(points)][0];
      int y = points[i % ARRAY_SIZE(points)][1];
      bool oob_asked = i >= ARRAY_SIZE(points);
      CHECK(video_driver_translate_coord_viewport(&vp, x, y,
               &main_pos, &main_screen, oob_asked));
      CHECK(video_driver_translate_window_point(0, 0, x, y, oob_asked, &pos));
      CHECK(pos == main_pos);
      CHECK(video_driver_translate_window_point(0, gen, x, y, oob_asked, &pos));
      CHECK(pos == main_pos);
   }
   window_test_run();
   CHECK(window_test_placements() == 1);
   for (i = 0; i < ARRAY_SIZE(points); i++)
   {
      CHECK(video_driver_translate_coord_viewport(&vp, points[i][0],
               points[i][1], &main_pos, &main_screen, true));
      CHECK(video_driver_translate_window_point(0, 0, points[i][0],
               points[i][1], true, &pos));
      CHECK(pos == main_pos);
   }

   /* Published devices: each placed in its own window */
   {
      input_pointer_frame_t frames[2];
      input_video_window_t windows[2];
      uint32_t touch = VIDEO_POS_PACK(400, 240);
      memset(frames, 0, sizeof(frames));
      memset(windows, 0, sizeof(windows));
      frames[0].pos       = VIDEO_POS_PACK(400, 240);
      frames[0].rel       = VIDEO_POS_PACK(3, -4);
      frames[0].buttons   = INPUT_POINTER_LEFT;
      frames[1].pos       = VIDEO_POS_PACK(400, 240);
      frames[1].rel       = VIDEO_POS_PACK(5, 6);
      frames[1].buttons   = INPUT_POINTER_RIGHT;
      windows[1].window     = 1;
      windows[1].generation = gen;
      CHECK(video_driver_translate_coord_viewport(&vp, 400, 240,
               &main_pos, &main_screen, false));
      input_driver_publish_window_pointers(frames, windows, 2, 0);
      CHECK(input_driver_device_pos(0, RETRO_DEVICE_POINTER, 0) == main_pos);
      CHECK(input_driver_device_pos(0, RARCH_DEVICE_POINTER_SCREEN, 0)
            == main_screen);
      CHECK(input_driver_device_pos(0, RARCH_DEVICE_MOUSE_SCREEN, 0)
            == VIDEO_POS_PACK(400, 240));
      CHECK(input_driver_device_pos(1, RETRO_DEVICE_POINTER, 0) == win_pos);
      CHECK(input_driver_device_state(1, RETRO_DEVICE_LIGHTGUN, 0,
               RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X) == VIDEO_POS_X(win_pos));
      CHECK(input_driver_device_state(1, RETRO_DEVICE_LIGHTGUN, 0,
               RETRO_DEVICE_ID_LIGHTGUN_IS_OFFSCREEN) == 0);
      CHECK(input_driver_device_state(1, RETRO_DEVICE_POINTER, 0,
               RETRO_DEVICE_ID_POINTER_PRESSED) == 0);
      /* Motion and buttons are the device's, whatever the window */
      CHECK(input_driver_device_state(1, RETRO_DEVICE_MOUSE, 0,
               RETRO_DEVICE_ID_MOUSE_X) == 5);
      CHECK(input_driver_device_state(1, RETRO_DEVICE_MOUSE, 0,
               RETRO_DEVICE_ID_MOUSE_Y) == 6);
      CHECK(input_driver_device_state(1, RETRO_DEVICE_MOUSE, 0,
               RETRO_DEVICE_ID_MOUSE_RIGHT) == 1);
      CHECK(input_driver_device_state(0, RETRO_DEVICE_MOUSE, 0,
               RETRO_DEVICE_ID_MOUSE_X) == 3);
      /* No place on the main window's screen */
      CHECK(input_driver_device_pos(1, RARCH_DEVICE_MOUSE_SCREEN, 0) == oob);
      CHECK(input_driver_device_pos(1, RARCH_DEVICE_POINTER_SCREEN, 0) == oob);

      /* By Mouse Index, port 0 reads device 1 */
      saved_index[0] = settings->uints.input_mouse_index[0];
      saved_index[1] = settings->uints.input_mouse_index[1];
      settings->uints.input_mouse_index[0] = 1;
      settings->uints.input_mouse_index[1] = 0;
      input_driver_publish_window_pointers(frames, windows, 2,
            INPUT_POINTERS_BY_MOUSE_INDEX);
      CHECK(input_driver_device_pos(0, RETRO_DEVICE_POINTER, 0) == win_pos);
      CHECK(input_driver_device_pos(1, RETRO_DEVICE_POINTER, 0) == main_pos);
      CHECK(input_driver_device_state(0, RETRO_DEVICE_MOUSE, 0,
               RETRO_DEVICE_ID_MOUSE_X) == 5);
      CHECK(input_driver_device_state(0, RETRO_DEVICE_MOUSE, 0,
               RETRO_DEVICE_ID_MOUSE_RIGHT) == 1);
      settings->uints.input_mouse_index[0] = saved_index[0];
      settings->uints.input_mouse_index[1] = saved_index[1];

      /* The main window's call: every device in the main window */
      input_driver_publish_pointers(frames, 2, 0);
      CHECK(input_driver_device_pos(1, RETRO_DEVICE_POINTER, 0) == main_pos);

      /* A window gone: off-screen, never a place in the main window */
      windows[1].generation = gen + 1;
      input_driver_publish_window_pointers(frames, windows, 2, 0);
      CHECK(input_driver_device_pos(1, RETRO_DEVICE_POINTER, 0) == oob);
      CHECK(input_driver_device_state(1, RETRO_DEVICE_POINTER, 0,
               RETRO_DEVICE_ID_POINTER_IS_OFFSCREEN) == 1);
      CHECK(input_driver_device_state(1, RETRO_DEVICE_LIGHTGUN, 0,
               RETRO_DEVICE_ID_LIGHTGUN_IS_OFFSCREEN) == 1);
      CHECK(input_driver_device_state(1, RETRO_DEVICE_MOUSE, 0,
               RETRO_DEVICE_ID_MOUSE_X) == 5);

      /* A touch in the screen's window, and the same in the main one */
      windows[1].generation = gen;
      input_driver_publish_window_touches(&touch, &windows[1], 1, 1, 1);
      CHECK(input_driver_device_pos(0, RETRO_DEVICE_POINTER, 0) == win_pos);
      CHECK(input_driver_device_state(0, RETRO_DEVICE_POINTER, 0,
               RETRO_DEVICE_ID_POINTER_PRESSED) == 1);
      CHECK(input_driver_device_pos(0, RARCH_DEVICE_POINTER_SCREEN, 0) == oob);
      input_driver_publish_touches(&touch, 1, 1, 1);
      CHECK(input_driver_device_pos(0, RETRO_DEVICE_POINTER, 0) == main_pos);
      input_driver_publish_pointers(frames, 0, 0);
      input_driver_publish_touches(&touch, 0, 0, 0);
   }
   window_test_end();

#ifdef HAVE_THREADS
   /* Latest wins while the main thread reads: never a torn layout */
   {
      sthread_t *thread;
      unsigned torn  = 0;
      unsigned reads = 0;
      count = 20000;
      retro_atomic_store_release_int(&window_test_reading, 0);
      retro_atomic_store_release_int(&window_test_published, 0);
      thread = sthread_create(window_test_publish, &count);
      CHECK(thread != NULL);
      while (thread && !retro_atomic_load_acquire_int(&window_test_published))
      {
         if (     video_driver_translate_window_point(1, gen, 400, 240,
                     true, &pos)
               && pos != win_pos)
            torn++;
         if (!reads++)
            retro_atomic_store_release_int(&window_test_reading, 1);
      }
      if (thread)
         sthread_join(thread);
      CHECK(torn == 0);
      CHECK(reads > 1);
   }
#endif

   /* A window retired */
   video_driver_publish_window_layout(1, gen, 0, NULL, NULL, 0, 0);
   CHECK(!video_driver_translate_window_point(1, gen, 400, 240, true, &pos));
}

/* window_test_views()'s map, with screen 1 NO_INPUT, in its own window:
 * a point there is off every view, and the main window maps as before */
static void test_window_pointer_no_input(void)
{
   static const int points[][2] = {
      {0, 0}, {400, 240}, {799, 479}, {-5, 100}, {900, 600}, {120, 30}
   };
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[2];
   static video_views_layout_t layout;
   const uint32_t oob = VIDEO_POS_PACK(-0x8000, -0x8000);
   struct retro_video_views map;
   uint32_t pos, before[ARRAY_SIZE(points)];
   unsigned i, gen;

   window_test_begin();
   window_test_run();
   CHECK(window_test_placements() == 1);
   for (i = 0; i < ARRAY_SIZE(points); i++)
      CHECK(video_driver_translate_window_point(0, 0, points[i][0],
               points[i][1], true, &before[i]));
   gen = video_driver_window_generation();
   video_driver_window_layout_screens(&window_test_seen,
         &window_test_settings, 2u, VIDEO_SCALE_PACK(800, 480), &layout);
   CHECK(layout.num_placements == 1);
   video_driver_publish_window_layout(1, gen, 2, &layout,
         &window_test_seen.core, window_test_seen.core_dims,
         VIDEO_SCALE_PACK(800, 480));
   CHECK(video_driver_translate_window_point(1, gen, 400, 240, true, &pos));
   CHECK(pos != oob);

   memset(views, 0, sizeof(views));
   views[0].width  = views[1].width  = 4;
   views[0].height = views[1].height = 2;
   views[1].x      = 4;
   views[1].screen = 1;
   memset(screens, 0, sizeof(screens));
   screens[1].flags = RETRO_VIDEO_SCREEN_FLAG_NO_INPUT;
   memset(&map, 0, sizeof(map));
   map.views       = views;
   map.num_views   = 2;
   map.flags       = RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   map.screens     = screens;
   map.num_screens = 2;
   CHECK(video_driver_set_views(&map));
   window_test_run();
   CHECK(window_test_placements() == 1);
   CHECK(window_test_seen.core.no_input == 2u);
   video_driver_window_layout_screens(&window_test_seen,
         &window_test_settings, 2u, VIDEO_SCALE_PACK(800, 480), &layout);
   CHECK(layout.num_placements == 1);
   video_driver_publish_window_layout(1, gen, 2, &layout,
         &window_test_seen.core, window_test_seen.core_dims,
         VIDEO_SCALE_PACK(800, 480));
   pos = 0;
   CHECK(video_driver_translate_window_point(1, gen, 400, 240, true, &pos));
   CHECK(pos == oob);
   pos = 0;
   CHECK(video_driver_translate_window_point(1, gen, 400, 240, false, &pos));
   CHECK(pos == oob);
   for (i = 0; i < ARRAY_SIZE(points); i++)
   {
      CHECK(video_driver_translate_window_point(0, 0, points[i][0],
               points[i][1], true, &pos));
      CHECK(pos == before[i]);
   }
   video_driver_publish_window_layout(1, gen, 0, NULL, NULL, 0, 0);
   window_test_end();
}

/* A driver in views fallback draws window_test_views()'s frame whole in
 * the 800x480 viewport: a point on screen 1's half, with screen 1
 * NO_INPUT, is off every view, and one on screen 0's maps as before */
static void test_fallback_no_input(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[2];
   const uint32_t oob = VIDEO_POS_PACK(-0x8000, -0x8000);
   struct retro_video_views map;
   struct video_viewport vp;
   uint32_t pos, screen_pos, top, top_screen, left, outside;

   window_test_begin();
   window_test_flags = (1u << GFX_CTX_FLAGS_VIDEO_VIEWS)
                     | (1u << GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK);
   /* The flag holds for the frames after the one that reports it */
   window_test_run();
   window_test_run();
   CHECK(video_driver_get_views_layout() == NULL);
   CHECK(video_driver_get_viewport_info(&vp));
   CHECK(video_driver_translate_coord_viewport(&vp, 200, 240, &top,
            &top_screen, true));
   CHECK(top != oob);
   CHECK(video_driver_translate_coord_viewport(&vp, 600, 240, &pos,
            &screen_pos, true));
   CHECK(pos != oob);
   CHECK(video_driver_translate_coord_viewport(&vp, 900, 240, &pos,
            &screen_pos, false));
   CHECK(pos != oob);
   CHECK(video_driver_translate_coord_viewport(&vp, -5, 240, &left,
            &screen_pos, false));
   CHECK(video_driver_translate_coord_viewport(&vp, 900, 240, &outside,
            &screen_pos, true));

   memset(views, 0, sizeof(views));
   views[0].width  = views[1].width  = 4;
   views[0].height = views[1].height = 2;
   views[1].x      = 4;
   views[1].screen = 1;
   memset(screens, 0, sizeof(screens));
   screens[1].flags = RETRO_VIDEO_SCREEN_FLAG_NO_INPUT;
   memset(&map, 0, sizeof(map));
   map.views       = views;
   map.num_views   = 2;
   map.flags       = RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   map.screens     = screens;
   map.num_screens = 2;
   CHECK(video_driver_set_views(&map));
   window_test_run();
   window_test_run();
   CHECK(video_driver_get_views_layout() == NULL);
   CHECK(video_state_get_ptr()->views_core.no_input == 2u);
   pos = 0;
   CHECK(video_driver_translate_coord_viewport(&vp, 600, 240, &pos,
            &screen_pos, true));
   CHECK(pos == oob);
   pos = 0;
   CHECK(video_driver_translate_coord_viewport(&vp, 600, 240, &pos,
            &screen_pos, false));
   CHECK(pos == oob);
   pos = 0;
   CHECK(video_driver_translate_coord_viewport(&vp, 200, 240, &pos,
            &screen_pos, true));
   CHECK(pos == top && screen_pos == top_screen);
   /* Confined, a point past the viewport is where it is clamped to */
   pos = 0;
   CHECK(video_driver_translate_coord_viewport(&vp, 900, 240, &pos,
            &screen_pos, false));
   CHECK(pos == oob);
   pos = 0;
   CHECK(video_driver_translate_coord_viewport(&vp, 600, 600, &pos,
            &screen_pos, false));
   CHECK(pos == oob);
   pos = 0;
   CHECK(video_driver_translate_coord_viewport(&vp, -5, 240, &pos,
            &screen_pos, false));
   CHECK(pos == left);
   pos = 0;
   CHECK(video_driver_translate_coord_viewport(&vp, 900, 240, &pos,
            &screen_pos, true));
   CHECK(pos == outside);
   window_test_end();
}

/* SCREENS while the driver would draw a map's views, set or not; neither
 * the core's rotation nor the user's counts */
static void test_status_screens(void)
{
   const unsigned both         = RETRO_VIDEO_VIEWS_STATUS_PRESENTS
                               | RETRO_VIDEO_VIEWS_STATUS_SCREENS;
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   settings_t *settings        = config_get_ptr();
   unsigned core_rotation      = runloop_st->system.rotation;
   unsigned user_rotation      = settings->uints.video_rotation;

   window_test_begin();
   window_test_flags = 1u << GFX_CTX_FLAGS_VIDEO_VIEWS;
   CHECK((video_driver_views_status() & both) == both);
   video_driver_clear_views();
   CHECK((video_driver_views_status() & both) == both);
   settings->uints.video_rotation = 1;
   CHECK((video_driver_views_status() & both) == both);
   settings->uints.video_rotation = user_rotation;

   window_test_flags |= 1u << GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK;
   CHECK((video_driver_views_status() & both)
         == RETRO_VIDEO_VIEWS_STATUS_PRESENTS);
   window_test_views();
   CHECK((video_driver_views_status() & both)
         == RETRO_VIDEO_VIEWS_STATUS_PRESENTS);

   window_test_flags = 1u << GFX_CTX_FLAGS_VIDEO_VIEWS;
   video_driver_views_status_changed();
   runloop_st->system.rotation = 1;
   CHECK((video_driver_views_status() & both) == both);
   CHECK(!video_driver_views_status_changed());
   runloop_st->system.rotation = core_rotation;
   CHECK(!video_driver_views_status_changed());
   CHECK((video_driver_views_status() & both) == both);
   window_test_end();
}

/* IMAGES comes with SCREENS where the driver draws image screens */
static void test_status_images(void)
{
   const unsigned both            = RETRO_VIDEO_VIEWS_STATUS_SCREENS
                                  | RETRO_VIDEO_VIEWS_STATUS_IMAGES;
   video_driver_state_t *video_st = video_state_get_ptr();
   runloop_state_t *runloop_st    = runloop_state_get_ptr();
   unsigned core_rotation         = runloop_st->system.rotation;

   window_test_begin();
   window_test_flags      = 1u << GFX_CTX_FLAGS_VIDEO_VIEWS;
   video_st->views_images = true;
   CHECK((video_driver_views_status() & both) == both);
   window_test_flags     |= 1u << GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK;
   CHECK(!(video_driver_views_status() & both));
   window_test_flags      = 1u << GFX_CTX_FLAGS_VIDEO_VIEWS;
   video_driver_views_status_changed();
   runloop_st->system.rotation = 1;
   CHECK((video_driver_views_status() & both) == both);
   CHECK(!video_driver_views_status_changed());
   runloop_st->system.rotation = core_rotation;
   CHECK(!video_driver_views_status_changed());
   video_st->views_images = false;
   CHECK((video_driver_views_status() & both)
         == RETRO_VIDEO_VIEWS_STATUS_SCREENS);
   window_test_end();
}

/* A session takes each console's views alone: no screen information and
 * no lends, while the loaded core's screen choices stay its own */
static void test_session_screens(void)
{
#if defined(CORE_INSTANCE_HAVE_CONSOLES) && defined(HAVE_DYNAMIC)
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   const unsigned views_only      = RETRO_VIDEO_VIEWS_STATUS_PRESENTS
                                  | RETRO_VIDEO_VIEWS_STATUS_STEREO
                                  | RETRO_VIDEO_VIEWS_STATUS_HMD;
   video_driver_state_t *video_st = video_state_get_ptr();
   video_screen_prefs_t *prefs    = &video_st->screen_prefs;
   bool core_loaded               = prefs->core_loaded;
   bool in_use                    = prefs->in_use;
   retro_environment_t env[2];
   struct retro_video_screen_buffer buf;
   struct retro_video_views map;
   unsigned status;
   unsigned left_out;
   unsigned k;

   env[0] = runloop_environment_cb;
   env[1] = core_session_environment[1];
   window_test_begin();
   window_test_flags      = 1u << GFX_CTX_FLAGS_VIDEO_VIEWS;
   video_st->views_images = true;
   CHECK(env[0](RETRO_ENVIRONMENT_GET_VIDEO_VIEWS_STATUS, &status));
   CHECK(status & RETRO_VIDEO_VIEWS_STATUS_IMAGES);

   /* Two screens with views and a third, an image, without */
   memset(views, 0, sizeof(views));
   views[0].width  = views[1].width  = 4;
   views[0].height = views[1].height = 2;
   views[1].x      = 4;
   views[1].screen = 1;
   memset(screens, 0, sizeof(screens));
   memset(&map, 0, sizeof(map));
   map.views            = views;
   map.num_views        = 2;
   map.flags            = RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   map.num_screens      = 3;
   map.screens          = screens;
   map.screens_left_out = &left_out;

   core_session_count = 2;
   prefs->core_loaded = true;
   for (k = 0; k < 2; k++)
   {
      status = ~0u;
      CHECK(env[k](RETRO_ENVIRONMENT_GET_VIDEO_VIEWS_STATUS, &status));
      CHECK(     (status & RETRO_VIDEO_VIEWS_STATUS_PRESENTS)
            && !(status & ~views_only));
      memset(&buf, 0, sizeof(buf));
      buf.screen = 2;
      buf.width  = 16;
      buf.height = 16;
      buf.format = RETRO_PIXEL_FORMAT_XRGB8888;
      CHECK(!env[k](RETRO_ENVIRONMENT_GET_VIDEO_SCREEN_BUFFER, &buf));
      left_out      = ~0u;
      prefs->in_use = false;
      CHECK(env[k](RETRO_ENVIRONMENT_SET_VIDEO_VIEWS, &map));
      CHECK(left_out == 1u << 2);
      CHECK(prefs->in_use);
   }
   core_session_count = 0;
   video_driver_session_end();
   prefs->core_loaded = core_loaded;
   prefs->in_use      = in_use;
   window_test_end();
#endif
}

/* Two stacked screens and a VMU, screen 2, with no view */
static void screens_test_full(struct retro_video_views *map,
      struct retro_video_view *views, struct retro_video_screen *screens)
{
   memset(views, 0, 2 * sizeof(*views));
   views[0].width  = views[1].width  = 256;
   views[0].height = views[1].height = 192;
   views[1].y      = 192;
   views[1].screen = 1;
   memset(screens, 0, 3 * sizeof(*screens));
   screens[0].name      = "Top";
   screens[0].flags     = RETRO_VIDEO_SCREEN_FLAG_GROUP_VERTICAL
                        | RETRO_VIDEO_SCREEN_FLAG_EMPHASIS;
   screens[0].order     = 2;
   screens[0].swap_with = 2;
   screens[0].group     = 1;
   screens[1].name      = "Bottom";
   screens[1].flags     = RETRO_VIDEO_SCREEN_FLAG_NO_INPUT
                        | RETRO_VIDEO_SCREEN_FLAG_SHARP
                        | RETRO_VIDEO_SCREEN_FLAG_INTEGER;
   screens[1].state     = RETRO_VIDEO_SCREEN_STATE_BLANK;
   screens[1].size      = 0.5f;
   screens[1].order     = 1;
   screens[1].group     = 1;
   screens[2].name      = "VMU A1";
   screens[2].flags     = RETRO_VIDEO_SCREEN_FLAG_PRIVATE
                        | RETRO_VIDEO_SCREEN_FLAG_NO_INPUT
                        | RETRO_VIDEO_SCREEN_FLAG_SHARP;
   screens[2].state     = RETRO_VIDEO_SCREEN_STATE_ABSENT;
   screens[2].show      = RETRO_VIDEO_SCREEN_SHOW_OVER;
   screens[2].size      = 0.25f;
   screens[2].anchor    = RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT;
   screens[2].opacity   = 0.75f;
   screens[2].order     = 3;
   screens[2].owners    = 0x1;
   memset(map, 0, sizeof(*map));
   map->views       = views;
   map->num_views   = 2;
   map->flags       = RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   map->screens     = screens;
   map->num_screens = 3;
}

/* "dsi": two stacked screens and a VMU, screen 2, drawn from a 48x32
 * XRGB8888 image */
static void screens_test_dsi(struct retro_video_views *map,
      struct retro_video_view *views, struct retro_video_screen *screens,
      struct retro_video_screen_image *image)
{
   memset(views, 0, 2 * sizeof(*views));
   views[0].width  = views[1].width  = 256;
   views[0].height = views[1].height = 192;
   views[1].y      = 192;
   views[1].screen = 1;
   memset(screens, 0, 3 * sizeof(*screens));
   screens[0].name  = "Top";
   screens[1].name  = "Bottom";
   screens[2].name  = "VMU";
   screens[2].image = image;
   memset(image, 0, sizeof(*image));
   image->data   = screens_test_dsi_pixels;
   image->width  = 48;
   image->height = 32;
   image->pitch  = 48 * sizeof(uint32_t);
   image->format = RETRO_PIXEL_FORMAT_XRGB8888;
   image->serial = 1;
   memset(map, 0, sizeof(*map));
   map->views       = views;
   map->num_views   = 2;
   map->flags       = RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   map->screens     = screens;
   map->num_screens = 3;
}

/* screens_test_dsi() in window_test_run()'s 8x2 frame */
static void screens_test_dsi_small(struct retro_video_views *map,
      struct retro_video_view *views, struct retro_video_screen *screens,
      struct retro_video_screen_image *image)
{
   screens_test_dsi(map, views, screens, image);
   views[0].width  = views[1].width  = 8;
   views[0].height = views[1].height = 1;
   views[1].y      = 1;
}

/* The driver's last layout's IMAGE placements for @screen with @flags */
static unsigned screens_test_image_placed(unsigned screen, unsigned flags)
{
   const video_views_layout_t *l = &window_test_seen_layout;
   unsigned want                 = VIDEO_VIEWS_PLACEMENT_IMAGE | flags;
   unsigned i;
   unsigned n = 0;
   for (i = 0; i < l->num_placements; i++)
      if (     l->placements[i].view == screen
            && (l->placements[i].flags & want) == want)
         n++;
   return n;
}

static bool screens_test_label(unsigned screen, const char *want)
{
   char label[64];
   size_t len = video_driver_screen_label(screen, "Screen %u", label,
         sizeof(label));
   return len == strlen(want) && string_is_equal(label, want);
}

static bool screens_test_unnamed(const video_views_names_t *names)
{
   unsigned i;
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
      if (*names->name[i])
         return false;
   return true;
}

/* SET_VIDEO_VIEWS keeps the screens a core describes: their names label
 * the screens and reach other threads, stamped, only when one changes */
static void test_views_screens_frontend(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   video_driver_state_t *video_st = video_state_get_ptr();
   struct retro_video_views map;
   struct retro_video_screen_image image;
   video_views_names_t names;
   video_views_map_t kept;
   unsigned status;
   unsigned left_out;
   int stamp;

   video_driver_clear_views();
   stamp = video_driver_screen_names_stamp();
   screens_test_full(&map, views, screens);
   CHECK(video_driver_set_views(&map));
   CHECK(screens_test_label(2, "VMU A1"));
   CHECK(screens_test_label(3, "Screen 4"));
   CHECK(video_driver_get_screen_names(&names) != stamp);
   CHECK(string_is_equal(names.name[0], "Top"));
   CHECK(string_is_equal(names.name[1], "Bottom"));
   CHECK(string_is_equal(names.name[2], "VMU A1"));
   CHECK(!*names.name[3]);
   CHECK(video_st->views_screens.screens[1].state
         == RETRO_VIDEO_SCREEN_STATE_BLANK);
   stamp = video_driver_screen_names_stamp();
   /* A label reads the names as published, which any thread can, not
    * the main thread's own, which a new map writes */
   strlcpy(video_st->views_screens.screens[2].name, "Half",
         sizeof(video_st->views_screens.screens[2].name));
   CHECK(screens_test_label(2, "VMU A1"));
   strlcpy(video_st->views_screens.screens[2].name, "VMU A1",
         sizeof(video_st->views_screens.screens[2].name));

   /* The same map, and a live state change: the names stay out */
   CHECK(video_driver_set_views(&map));
   CHECK(video_driver_screen_names_stamp() == stamp);
   screens[1].state = RETRO_VIDEO_SCREEN_STATE_ACTIVE;
   CHECK(video_driver_set_views(&map));
   CHECK(video_st->views_screens.screens[1].state
         == RETRO_VIDEO_SCREEN_STATE_ACTIVE);
   CHECK(video_driver_screen_names_stamp() == stamp);

   /* Refused: nothing moves */
   kept              = video_st->views;
   screens[2].anchor = 9;
   CHECK(!video_driver_set_views(&map));
   screens[2].anchor = RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT;
   CHECK(!memcmp(&kept, &video_st->views, sizeof(kept)));
   CHECK(screens_test_label(2, "VMU A1"));
   CHECK(video_driver_screen_names_stamp() == stamp);

   /* An image map while IMAGES is unset: accepted, the image left out */
   screens_test_dsi(&map, views, screens, &image);
   left_out             = 0xA5A5A5A5;
   map.screens_left_out = &left_out;
   CHECK(video_driver_set_views(&map));
   CHECK(video_st->views.rules_out == 0x4 && left_out == 0x4);
   CHECK(screens_test_label(0, "Top"));
   CHECK(screens_test_label(1, "Bottom"));
   CHECK(screens_test_label(2, "VMU"));
   screens_test_full(&map, views, screens);

   /* Without the flag the screens are RetroArch's to name */
   map.flags = 0;
   CHECK(video_driver_set_views(&map));
   CHECK(screens_test_label(2, "Screen 3"));
   CHECK(video_driver_get_screen_names(&names) != stamp);
   CHECK(screens_test_unnamed(&names));

   /* Two empty maps in a row: the names go once */
   map.flags = RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   CHECK(video_driver_set_views(&map));
   stamp         = video_driver_screen_names_stamp();
   map.num_views = 0;
   CHECK(video_driver_set_views(&map));
   CHECK(video_driver_get_screen_names(&names) != stamp);
   CHECK(screens_test_unnamed(&names));
   stamp = video_driver_screen_names_stamp();
   CHECK(video_driver_set_views(&map));
   CHECK(video_driver_screen_names_stamp() == stamp);
   CHECK(screens_test_label(0, "Screen 1"));

   /* Content closing */
   map.num_views = 2;
   CHECK(video_driver_set_views(&map));
   CHECK(screens_test_label(0, "Top"));
   stamp = video_driver_screen_names_stamp();
   video_driver_clear_views();
   CHECK(screens_test_label(0, "Screen 1"));
   CHECK(video_driver_get_screen_names(&names) != stamp);
   CHECK(screens_test_unnamed(&names));

   /* IMAGES stays unset */
   window_test_begin();
   status = video_driver_views_status();
   CHECK(status & RETRO_VIDEO_VIEWS_STATUS_PRESENTS);
   CHECK(!(status & RETRO_VIDEO_VIEWS_STATUS_IMAGES));
   window_test_end();
}

/* IMAGES gone under an accepted image map leaves its image screen, root
 * or inset, out, and a new image map takes nothing; back, the screen is
 * placed again with no new map */
static void test_screens_images_gone(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   static struct retro_video_screen_image image;
   video_driver_state_t *video_st = video_state_get_ptr();
   struct retro_video_views map;
   unsigned left_out = 0xA5A5A5A5;

   window_test_begin();
   config_get_ptr()->bools.video_windows_enable = false;
   video_st->views_images = true;
   screens_test_dsi_small(&map, views, screens, &image);
   CHECK(video_driver_set_views(&map));
   window_test_run();
   CHECK(window_test_seen_placed == 3);
   CHECK(screens_test_image_placed(2, 0) == 1);
   CHECK(!video_st->views_core.left_out);

   window_test_flags |= 1u << GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK;
   window_test_run();
   CHECK(window_test_seen_placed == 2);
   CHECK(!screens_test_image_placed(2, 0));
   CHECK(video_st->views_core.left_out & 0x4u);
   image.serial         = 2;
   map.screens_left_out = &left_out;
   CHECK(video_driver_set_views(&map) && left_out == 0x4);
   window_test_flags &= ~(1u << GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK);
   image.data           = NULL;
   CHECK(video_driver_set_views(&map) && left_out == 0x4);
   image.serial         = 1;
   CHECK(video_driver_set_views(&map) && left_out == 0);
   image.data           = screens_test_dsi_pixels;
   window_test_run();
   CHECK(window_test_seen_placed == 3);
   CHECK(screens_test_image_placed(2, 0) == 1);
   CHECK(!video_st->views_core.left_out);

   /* An inset, on a driver that draws no image screens */
   screens[2].show   = RETRO_VIDEO_SCREEN_SHOW_OVER;
   screens[2].anchor = RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT;
   screens[2].size   = 0.25f;
   CHECK(video_driver_set_views(&map));
   window_test_run();
   CHECK(screens_test_image_placed(2, VIDEO_VIEWS_PLACEMENT_INSET) == 1);
   video_st->views_images = false;
   window_test_run();
   CHECK(window_test_seen_placed == 2);
   CHECK(!screens_test_image_placed(2, 0));
   CHECK(video_st->views_core.left_out & 0x4u);
   video_st->views_images = true;
   window_test_run();
   CHECK(screens_test_image_placed(2, VIDEO_VIEWS_PLACEMENT_INSET) == 1);
   window_test_end();
}

/* The stand-in draws image screens */
static void images_test_begin(void)
{
   window_test_begin();
   window_test_driver.views_images     = true;
   video_state_get_ptr()->views_images = true;
}

/* GET_VIDEO_SCREEN_BUFFER, with data and pitch set to a marker first */
static bool images_test_get(struct retro_video_screen_buffer *buf,
      unsigned screen, unsigned width, unsigned height, unsigned format)
{
   memset(buf, 0, sizeof(*buf));
   buf->screen = screen;
   buf->width  = width;
   buf->height = height;
   buf->format = format;
   buf->data   = &images_test_untouched;
   buf->pitch  = 1;
   return runloop_environment_cb(RETRO_ENVIRONMENT_GET_VIDEO_SCREEN_BUFFER,
         buf);
}

static bool images_test_untouched_buf(
      const struct retro_video_screen_buffer *buf)
{
   return buf->data == &images_test_untouched && buf->pitch == 1;
}

/* Writes every pixel of a lent buffer, as a core does */
static void images_test_fill(const struct retro_video_screen_buffer *buf,
      int value)
{
   if (!images_test_untouched_buf(buf))
      memset(buf->data, value, buf->pitch * buf->height);
}

/* screens_test_dsi()'s picture at @data with @serial */
static void images_test_picture(const void *data, unsigned serial)
{
   memset(&images_test_image, 0, sizeof(images_test_image));
   images_test_image.data   = data;
   images_test_image.width  = 48;
   images_test_image.height = 32;
   images_test_image.pitch  = 48 * sizeof(uint32_t);
   images_test_image.format = RETRO_PIXEL_FORMAT_XRGB8888;
   images_test_image.serial = serial;
}

/* The dsi map in window_test_run()'s frame with images_test_image as
 * screen 2's */
static bool images_test_set(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_screen_image dsi;
   struct retro_video_views map;
   screens_test_dsi_small(&map, views, screens, &dsi);
   screens[2].image     = &images_test_image;
   screens[2].flags     = images_test_screen_flags;
   images_test_left_out = 0xA5A5A5A5;
   map.screens_left_out = &images_test_left_out;
   return video_driver_set_views(&map);
}

static bool images_test_hand(const void *data, unsigned serial)
{
   images_test_picture(data, serial);
   return images_test_set();
}

/* GET lends the asked size, packed, and declines what it cannot lend */
static void test_images_get(void)
{
   struct retro_video_screen_buffer buf;
   images_test_begin();
   CHECK(images_test_get(&buf, 2, 48, 32, RETRO_PIXEL_FORMAT_XRGB8888));
   CHECK(buf.data && !images_test_untouched_buf(&buf));
   CHECK(buf.pitch == 192);
   images_test_fill(&buf, 0x11);
   CHECK(!images_test_get(&buf, 2, 48, 32, RETRO_PIXEL_FORMAT_RGB565));
   CHECK(images_test_untouched_buf(&buf));
   CHECK(!images_test_get(&buf, 2, 48, 32,
            RETRO_VIDEO_SCREEN_FORMAT_ARGB8888));
   CHECK(images_test_untouched_buf(&buf));
   CHECK(!images_test_get(&buf, 2, VIDEO_VIEWS_IMAGE_MAX + 1, 32,
            RETRO_PIXEL_FORMAT_XRGB8888));
   CHECK(images_test_untouched_buf(&buf));
   CHECK(!images_test_get(&buf, 2, 32, VIDEO_VIEWS_IMAGE_MAX + 1,
            RETRO_PIXEL_FORMAT_XRGB8888));
   CHECK(images_test_untouched_buf(&buf));
   CHECK(!images_test_get(&buf, 2, 48, 0, RETRO_PIXEL_FORMAT_XRGB8888));
   CHECK(images_test_untouched_buf(&buf));
   CHECK(!images_test_get(&buf, 8, 48, 32, RETRO_PIXEL_FORMAT_XRGB8888));
   CHECK(images_test_untouched_buf(&buf));
   CHECK(images_test_get(&buf, 2, VIDEO_VIEWS_IMAGE_MAX, 2,
            RETRO_PIXEL_FORMAT_XRGB8888));
   CHECK(buf.data && buf.pitch == VIDEO_VIEWS_IMAGE_MAX * sizeof(uint32_t));
   window_test_driver.views_images     = false;
   video_state_get_ptr()->views_images = false;
   CHECK(!images_test_get(&buf, 2, 48, 32, RETRO_PIXEL_FORMAT_XRGB8888));
   CHECK(images_test_untouched_buf(&buf));
   window_test_end();
}

/* A second GET takes the first lend back */
static void test_images_get_again(void)
{
   struct retro_video_screen_buffer first;
   struct retro_video_screen_buffer second;
   images_test_begin();
   CHECK(images_test_get(&first, 2, 48, 32, RETRO_PIXEL_FORMAT_XRGB8888));
   CHECK(images_test_get(&second, 2, 32, 16, RETRO_PIXEL_FORMAT_XRGB8888));
   CHECK(first.data != second.data);
   images_test_fill(&second, 0x11);
   CHECK(!images_test_hand(first.data, 1));
   images_test_picture(second.data, 1);
   images_test_image.width  = 32;
   images_test_image.height = 16;
   images_test_image.pitch  = 32 * sizeof(uint32_t);
   CHECK(images_test_set());
   window_test_end();
}

/* A lent buffer handed in is kept, and no longer lent */
static void test_images_lend_hand_in(void)
{
   struct retro_video_screen_buffer buf;
   images_test_begin();
   CHECK(images_test_get(&buf, 2, 48, 32, RETRO_PIXEL_FORMAT_XRGB8888));
   images_test_fill(&buf, 0x5a);
   CHECK(images_test_hand(buf.data, 1));
   CHECK(!images_test_hand(buf.data, 2));
   CHECK(images_test_hand(NULL, 1) && !images_test_left_out);
   window_test_end();
}

/* The core's own pixels are taken by a copy */
static void test_images_copy(void)
{
   images_test_begin();
   CHECK(images_test_hand(screens_test_dsi_pixels, 1));
   CHECK(images_test_hand(NULL, 1) && !images_test_left_out);
   CHECK(images_test_hand(NULL, 2) && images_test_left_out == 0x4);
   window_test_end();
}

/* The store's refusals; a refused hand-in keeps the lend */
static void test_images_refusals(void)
{
   struct retro_video_screen_buffer kept;
   struct retro_video_screen_buffer buf;
   struct retro_video_screen_buffer other;
   images_test_begin();
   CHECK(images_test_hand(NULL, 1) && images_test_left_out == 0x4);
   CHECK(images_test_get(&kept, 2, 48, 32, RETRO_PIXEL_FORMAT_XRGB8888));
   images_test_fill(&kept, 0x22);
   CHECK(images_test_hand(kept.data, 1));
   CHECK(images_test_get(&buf, 2, 48, 32, RETRO_PIXEL_FORMAT_XRGB8888));
   CHECK(images_test_get(&other, 3, 48, 32, RETRO_PIXEL_FORMAT_XRGB8888));
   images_test_fill(&buf, 0x33);
   images_test_fill(&other, 0x44);

   CHECK(images_test_hand(NULL, 7) && images_test_left_out == 0x4);
   images_test_picture(screens_test_dsi_pixels, 1);
   images_test_image.width = 32;
   images_test_image.pitch = 32 * sizeof(uint32_t);
   CHECK(!images_test_set());
   CHECK(!images_test_hand(other.data, 2));
   images_test_picture(buf.data, 2);
   images_test_image.width  = 47;
   CHECK(!images_test_set());
   images_test_picture(buf.data, 2);
   images_test_image.format = RETRO_PIXEL_FORMAT_RGB565;
   CHECK(!images_test_set());
   images_test_picture(buf.data, 2);
   images_test_image.pitch  = 196;
   CHECK(!images_test_set());
   images_test_picture((const uint8_t*)kept.data + kept.pitch, 2);
   images_test_image.height = 31;
   CHECK(!images_test_set());

   CHECK(images_test_hand(NULL, 1) && !images_test_left_out);
   CHECK(images_test_hand(buf.data, 2));
   window_test_end();
}

/* BLANK, ABSENT with the image set and a refused map keep the picture */
static void test_images_keep_last(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_screen_image image;
   struct retro_video_views map;
   images_test_begin();
   CHECK(images_test_hand(screens_test_dsi_pixels, 1));
   screens_test_dsi(&map, views, screens, &image);
   image.data       = NULL;
   screens[2].state = RETRO_VIDEO_SCREEN_STATE_BLANK;
   CHECK(video_driver_set_views(&map));
   CHECK(images_test_hand(NULL, 1) && !images_test_left_out);
   screens[2].state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
   CHECK(video_driver_set_views(&map));
   CHECK(images_test_hand(NULL, 1) && !images_test_left_out);
   /* A view on the image screen */
   screens[1].state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
   screens[2].state = RETRO_VIDEO_SCREEN_STATE_ACTIVE;
   views[1].screen  = 2;
   CHECK(!video_driver_set_views(&map));
   CHECK(images_test_hand(NULL, 1) && !images_test_left_out);
   window_test_end();
}

/* An accepted map without the image drops it, but not a lent buffer */
static void test_images_dropped(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_screen_image image;
   struct retro_video_screen_buffer buf;
   struct retro_video_views map;
   images_test_begin();
   CHECK(images_test_hand(screens_test_dsi_pixels, 1));
   screens_test_dsi(&map, views, screens, &image);
   screens[2].image = NULL;
   screens[2].state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
   CHECK(video_driver_set_views(&map));
   CHECK(images_test_hand(NULL, 1) && images_test_left_out == 0x4);
   CHECK(images_test_hand(screens_test_dsi_pixels, 1));
   map.num_views = 0;
   CHECK(video_driver_set_views(&map));
   CHECK(images_test_hand(NULL, 1) && images_test_left_out == 0x4);

   /* Lent before the drop, written and handed in after it */
   CHECK(images_test_hand(screens_test_dsi_pixels, 1));
   CHECK(images_test_get(&buf, 2, 48, 32, RETRO_PIXEL_FORMAT_XRGB8888));
   map.num_views = 2;
   CHECK(video_driver_set_views(&map));
   images_test_fill(&buf, 0x66);
   CHECK(images_test_hand(buf.data, 2));
   window_test_end();
}

/* Lends never handed in, between copies and a hand-in, leave the copy a
 * slot */
static void test_images_get_unused(void)
{
   struct retro_video_screen_buffer buf;
   unsigned i;
   images_test_begin();
   for (i = 0; i < 10; i++)
      CHECK(images_test_get(&buf, 2, 48, 32, RETRO_PIXEL_FORMAT_XRGB8888));
   CHECK(images_test_hand(screens_test_dsi_pixels, 1));
   for (i = 0; i < 10; i++)
      CHECK(images_test_get(&buf, 2, 48, 32, RETRO_PIXEL_FORMAT_XRGB8888));
   CHECK(images_test_hand(screens_test_dsi_pixels, 2));
   images_test_fill(&buf, 0x77);
   CHECK(images_test_hand(buf.data, 3));
   for (i = 0; i < 10; i++)
      CHECK(images_test_get(&buf, 2, 32, 16, RETRO_PIXEL_FORMAT_XRGB8888));
   CHECK(images_test_hand(screens_test_dsi_pixels, 4));
   window_test_end();
}

/* Unload drops the picture and ends the lend */
static void test_images_unload(void)
{
   struct retro_video_screen_buffer kept;
   struct retro_video_screen_buffer buf;
   images_test_begin();
   CHECK(images_test_get(&kept, 2, 48, 32, RETRO_PIXEL_FORMAT_XRGB8888));
   images_test_fill(&kept, 0x22);
   CHECK(images_test_hand(kept.data, 1));
   CHECK(images_test_get(&buf, 2, 48, 32, RETRO_PIXEL_FORMAT_XRGB8888));
   video_driver_clear_views();
   CHECK(images_test_hand(NULL, 1) && images_test_left_out == 0x4);
   CHECK(images_test_get(&buf, 2, 48, 32, RETRO_PIXEL_FORMAT_XRGB8888));
   images_test_fill(&buf, 0x55);
   CHECK(images_test_hand(buf.data, 1));
   window_test_end();
}

static void images_test_record(const struct texture_image *ti)
{
   size_t n = (size_t)ti->width * ti->height;
   if (n > sizeof(images_test_words) / sizeof(images_test_words[0]))
      n = sizeof(images_test_words) / sizeof(images_test_words[0]);
   images_test_pixels = ti->pixels;
   images_test_width  = ti->width;
   images_test_height = ti->height;
   images_test_rgba   = ti->supports_rgba;
   memcpy(images_test_words, ti->pixels, n * sizeof(uint32_t));
}

static uintptr_t images_test_tex_load(void *video_data, void *data,
      bool threaded, enum texture_filter_type filter_type)
{
   (void)video_data;
   (void)threaded;
   (void)filter_type;
   images_test_loads++;
   images_test_load_at = ++images_test_seq;
   images_test_record((const struct texture_image*)data);
   if (images_test_load_fails)
      return 0;
   return images_test_next_tex++;
}

static enum video_texture_update images_test_tex_update(void *video_data,
      uintptr_t id, const struct texture_image *ti, bool threaded)
{
   (void)video_data;
   (void)threaded;
   images_test_updates++;
   images_test_updated = id;
   images_test_record(ti);
   return VIDEO_TEXTURE_UPDATE_DONE;
}

static void images_test_tex_unload(void *data, bool threaded, uintptr_t id)
{
   (void)data;
   (void)threaded;
   images_test_unloads++;
   images_test_unload_at = ++images_test_seq;
   images_test_unloaded  = id;
}

static void images_test_free(void *data)
{
   (void)data;
   images_test_free_at = ++images_test_seq;
}

static void images_test_calls_reset(void)
{
   images_test_loads    = 0;
   images_test_updates  = 0;
   images_test_unloads  = 0;
   images_test_updated  = 0;
   images_test_unloaded = 0;
   images_test_seq      = 0;
   images_test_load_at  = 0;
   images_test_unload_at = 0;
   images_test_free_at  = 0;
   images_test_pixels   = NULL;
   images_test_width    = 0;
   images_test_height   = 0;
   images_test_rgba     = false;
   memset(images_test_words, 0, sizeof(images_test_words));
}

static unsigned images_test_tex_calls(void)
{
   return images_test_loads + images_test_updates + images_test_unloads;
}

/* images_test_begin() with the texture calls recorded, no windows */
static void images_test_frames_begin(void)
{
   images_test_begin();
   /* What the stand-in can do is asked of it on the main thread, which
    * is this one. No driver starts here to publish the answers. */
   task_queue_init(false, NULL);
   config_get_ptr()->bools.video_windows_enable = false;
   window_test_poke.load_texture   = images_test_tex_load;
   window_test_poke.update_texture = images_test_tex_update;
   window_test_poke.unload_texture = images_test_tex_unload;
   images_test_next_tex     = 101;
   images_test_screen_flags = 0;
   images_test_load_fails   = false;
   images_test_calls_reset();
}

/* A video driver restart, the stand-in back as the next driver and no
 * new map */
static void images_test_restart(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   window_test_driver.free = images_test_free;
   driver_uninit(DRIVER_VIDEO_MASK, 0);
   video_st->data = &window_test_driver;
   video_st->poke = &window_test_poke;
}

/* A refresh with NULL data */
static void images_test_repeat(void)
{
   window_test_frames = 0;
   video_driver_frame(NULL, 8, 2, 8 * sizeof(uint32_t));
   CHECK(window_test_frames == 1);
}

static void images_test_pattern(uint32_t first)
{
   unsigned i;
   for (i = 0; i < 48 * 32; i++)
      screens_test_dsi_pixels[i] = first + i;
}

/* A lent picture is uploaded from the lent slot once */
static void test_images_upload_lend(void)
{
   struct retro_video_screen_buffer buf;
   images_test_frames_begin();
   CHECK(images_test_get(&buf, 2, 48, 32, RETRO_PIXEL_FORMAT_XRGB8888));
   images_test_fill(&buf, 0x5a);
   CHECK(images_test_hand(buf.data, 1));
   window_test_run();
   CHECK(images_test_loads == 1 && !images_test_updates);
   CHECK(images_test_pixels == buf.data);
   CHECK(images_test_width == 48 && images_test_height == 32);
   CHECK(images_test_words[0] == 0x5a5a5a5au);
   CHECK(window_test_seen_views.image_tex[2] == 101);
   CHECK(window_test_seen_views.image_gen[2] != 0);
   images_test_calls_reset();
   window_test_run();
   CHECK(!images_test_tex_calls());
   CHECK(window_test_seen_views.image_tex[2] == 101);
   window_test_end();
}

/* The core's pixels are uploaded as handed in, not from where they lie */
static void test_images_upload_copy(void)
{
   unsigned i;
   unsigned wrong = 0;
   images_test_frames_begin();
   images_test_pattern(0x00102030u);
   CHECK(images_test_hand(screens_test_dsi_pixels, 1));
   memset(screens_test_dsi_pixels, 0, sizeof(screens_test_dsi_pixels));
   window_test_run();
   CHECK(images_test_loads == 1);
   CHECK(images_test_pixels
         && images_test_pixels != (const void*)screens_test_dsi_pixels);
   for (i = 0; i < 48 * 32; i++)
      if (images_test_words[i] != 0x00102030u + i)
         wrong++;
   CHECK(!wrong);
   window_test_end();
}

/* RGB565 goes up as XRGB8888 */
static void test_images_upload_565(void)
{
   static const uint16_t px[4] = { 0xF800, 0x07E0, 0x001F, 0xFFFF };
   images_test_frames_begin();
   images_test_picture(px, 1);
   images_test_image.width  = 4;
   images_test_image.height = 1;
   images_test_image.pitch  = sizeof(px);
   images_test_image.format = RETRO_PIXEL_FORMAT_RGB565;
   CHECK(images_test_set());
   window_test_run();
   CHECK(images_test_loads == 1);
   CHECK(images_test_width == 4 && images_test_height == 1);
   CHECK(images_test_words[0] == 0x00FF0000u);
   CHECK(images_test_words[1] == 0x0000FF00u);
   CHECK(images_test_words[2] == 0x000000FFu);
   CHECK(images_test_words[3] == 0x00FFFFFFu);
   window_test_end();
}

/* Rows wider than the picture go up packed */
static void test_images_upload_padded(void)
{
   static uint32_t wide[50 * 32];
   static uint16_t odd[48 * 4];
   static const uint16_t c565[4] = { 0xF800, 0x07E0, 0x001F, 0x0000 };
   static const uint32_t c8888[4] = {
      0x00FF0000u, 0x0000FF00u, 0x000000FFu, 0x00000000u };
   unsigned x, y;
   unsigned wrong = 0;
   images_test_frames_begin();
   for (y = 0; y < 32; y++)
      for (x = 0; x < 50; x++)
         wide[y * 50 + x] = x < 48 ? 0x00a00000u | (y << 8) | x : 0xdeadbeefu;
   images_test_picture(wide, 1);
   images_test_image.pitch = 200;
   CHECK(images_test_set());
   window_test_run();
   CHECK(images_test_width == 48 && images_test_height == 32);
   for (y = 0; y < 32; y++)
      for (x = 0; x < 48; x++)
         if (images_test_words[y * 48 + x] != (0x00a00000u | (y << 8) | x))
            wrong++;
   CHECK(!wrong);

   for (y = 0; y < 4; y++)
      for (x = 0; x < 48; x++)
         odd[y * 48 + x] = x < 47 ? c565[(x + y) % 4] : 0xFFFF;
   images_test_picture(odd, 2);
   images_test_image.width  = 47;
   images_test_image.height = 4;
   images_test_image.pitch  = 96;
   images_test_image.format = RETRO_PIXEL_FORMAT_RGB565;
   CHECK(images_test_set());
   window_test_run();
   CHECK(images_test_width == 47 && images_test_height == 4);
   for (y = 0; y < 4; y++)
      for (x = 0; x < 47; x++)
         if (images_test_words[y * 47 + x] != c8888[(x + y) % 4])
            wrong++;
   CHECK(!wrong);
   window_test_end();
}

/* A new picture of the same size updates the texture in place */
static void test_images_update_in_place(void)
{
   uint8_t gen;
   images_test_frames_begin();
   images_test_pattern(1);
   CHECK(images_test_hand(screens_test_dsi_pixels, 1));
   window_test_run();
   CHECK(images_test_loads == 1);
   gen = window_test_seen_views.image_gen[2];
   images_test_calls_reset();
   images_test_pattern(0x00abcdefu);
   CHECK(images_test_hand(screens_test_dsi_pixels, 2));
   window_test_run();
   CHECK(!images_test_loads && images_test_updates == 1);
   CHECK(images_test_updated == 101);
   CHECK(images_test_words[0] == 0x00abcdefu);
   CHECK(window_test_seen_views.image_tex[2] == 101);
   CHECK(window_test_seen_views.image_gen[2] != gen);
   memset(screens_test_dsi_pixels, 0, sizeof(screens_test_dsi_pixels));
   window_test_end();
}

/* A landing moves image_gen however many pictures were taken since the
 * last one */
static void test_images_gen_landings(void)
{
   uint8_t gen;
   unsigned n;
   images_test_frames_begin();
   images_test_pattern(1);
   CHECK(images_test_hand(screens_test_dsi_pixels, 1));
   window_test_run();
   gen = window_test_seen_views.image_gen[2];
   for (n = 2; n <= 257; n++)
      CHECK(images_test_hand(screens_test_dsi_pixels, n));
   images_test_calls_reset();
   window_test_run();
   CHECK(images_test_updates == 1);
   CHECK(window_test_seen_views.image_tex[2] == 101);
   CHECK(window_test_seen_views.image_gen[2] != gen);
   memset(screens_test_dsi_pixels, 0, sizeof(screens_test_dsi_pixels));
   window_test_end();
}

/* A picture changed on a NULL refresh goes up on it, and the refresh
 * does not blank an image screen it did not draw before */
static void test_images_null_refresh(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_screen_image image;
   struct retro_video_views map;
   video_driver_state_t *video_st = video_state_get_ptr();
   uint8_t gen;
   images_test_frames_begin();
   CHECK(images_test_hand(screens_test_dsi_pixels, 1));
   window_test_run();
   gen = window_test_seen_views.image_gen[2];
   images_test_calls_reset();
   images_test_pattern(7);
   CHECK(images_test_hand(screens_test_dsi_pixels, 2));
   images_test_repeat();
   CHECK(images_test_loads + images_test_updates == 1);
   CHECK(images_test_words[0] == 7);
   CHECK(window_test_seen_views.image_tex[2] == 101);
   CHECK(window_test_seen_views.image_gen[2] != gen);
   CHECK(!(video_st->views_core.blank & 0x4u));

   /* Shown first on a NULL refresh */
   screens_test_dsi_small(&map, views, screens, &image);
   screens[2].image = NULL;
   screens[2].state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
   CHECK(video_driver_set_views(&map));
   window_test_run();
   images_test_calls_reset();
   CHECK(images_test_hand(screens_test_dsi_pixels, 3));
   images_test_repeat();
   CHECK(images_test_loads + images_test_updates == 1);
   CHECK(window_test_seen_views.image_tex[2] != 0);
   CHECK(!(video_st->views_core.blank & 0x4u));
   memset(screens_test_dsi_pixels, 0, sizeof(screens_test_dsi_pixels));
   window_test_end();
}

/* A map that drops the image screen and moves the views: the NULL
 * refreshes before it is arranged name no texture the store let go,
 * nor one of the driver before a restart */
static void test_images_dropped_repeat(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_screen_image image;
   struct retro_video_views map;
   video_driver_state_t *video_st = video_state_get_ptr();
   images_test_frames_begin();
   CHECK(images_test_hand(screens_test_dsi_pixels, 1));
   window_test_run();
   CHECK(window_test_seen_views.image_tex[2] == 101);
   images_test_calls_reset();
   screens_test_dsi(&map, views, screens, &image);
   screens[2].image = NULL;
   screens[2].state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
   CHECK(video_driver_set_views(&map));
   CHECK(images_test_unloads == 1 && images_test_unloaded == 101);
   images_test_repeat();
   CHECK(screens_test_image_placed(2, 0) == 1);
   CHECK(!window_test_seen_views.image_tex[2]);
   CHECK(!video_st->views_core.image_tex[2]);
   window_test_end();

   images_test_frames_begin();
   CHECK(images_test_hand(screens_test_dsi_pixels, 1));
   window_test_run();
   CHECK(window_test_seen_views.image_tex[2] == 101);
   screens_test_dsi(&map, views, screens, &image);
   CHECK(video_driver_set_views(&map));
   images_test_calls_reset();
   images_test_restart();
   CHECK(images_test_unloads == 1 && images_test_unloaded == 101);
   images_test_repeat();
   CHECK(screens_test_image_placed(2, 0) == 1);
   CHECK(window_test_seen_views.image_tex[2] == 102);
   window_test_end();
}

/* A frame not shown uploads nothing */
static void test_images_not_shown(void)
{
   static uint32_t pixels[8 * 2];
   video_driver_state_t *video_st = video_state_get_ptr();
   images_test_frames_begin();
   CHECK(images_test_hand(screens_test_dsi_pixels, 1));
   video_st->main_flags &= ~VIDEO_FLAG_ACTIVE;
   video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
   CHECK(!images_test_tex_calls());
   video_st->main_flags |= VIDEO_FLAG_ACTIVE;
   window_test_run();
   CHECK(images_test_loads == 1);
   window_test_end();
}

/* A frame fast-forward skips uploads nothing; the next drawn one does */
static void test_images_frameskip(void)
{
   static uint32_t pixels[8 * 2];
   video_driver_state_t *video_st = video_state_get_ptr();
   input_driver_state_t *input    = input_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   bool saved_skip                = settings->bools.fastforward_frameskip;
   unsigned saved_nonblock        = input->flags & INP_FLAG_NONBLOCKING;
   unsigned ff_mask               = VIDEO_FLAG_FF_DECIDED
      | VIDEO_FLAG_FF_SKIP_FRAME | VIDEO_FLAG_FF_FRAME_OWED;
   unsigned saved_ff              = video_st->main_flags & ff_mask;
   images_test_frames_begin();
   CHECK(images_test_hand(screens_test_dsi_pixels, 1));
   window_test_run();
   images_test_calls_reset();
   images_test_pattern(9);
   CHECK(images_test_hand(screens_test_dsi_pixels, 2));
   input->flags |= INP_FLAG_NONBLOCKING;
   settings->bools.fastforward_frameskip = true;
   video_st->main_flags |= VIDEO_FLAG_FF_DECIDED | VIDEO_FLAG_FF_SKIP_FRAME;
   window_test_frames = 0;
   video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
   CHECK(!window_test_frames);
   CHECK(!images_test_tex_calls());
   settings->bools.fastforward_frameskip = saved_skip;
   input->flags = (input->flags & ~INP_FLAG_NONBLOCKING) | saved_nonblock;
   video_st->main_flags = (video_st->main_flags & ~ff_mask) | saved_ff;
   window_test_run();
   CHECK(images_test_loads + images_test_updates == 1);
   CHECK(images_test_words[0] == 9);
   memset(screens_test_dsi_pixels, 0, sizeof(screens_test_dsi_pixels));
   window_test_end();
}

/* A new lent picture every frame: each frame draws its own */
static void test_images_every_frame(void)
{
   struct retro_video_screen_buffer buf;
   unsigned n;
   images_test_frames_begin();
   for (n = 1; n <= 10; n++)
   {
      CHECK(images_test_get(&buf, 2, 48, 32, RETRO_PIXEL_FORMAT_XRGB8888));
      images_test_fill(&buf, (int)n);
      CHECK(images_test_hand(buf.data, n));
      images_test_calls_reset();
      window_test_run();
      CHECK(images_test_loads + images_test_updates == 1);
      CHECK(images_test_pixels == buf.data);
      CHECK(images_test_words[0] == 0x01010101u * n);
      CHECK(window_test_seen_views.image_tex[2] == 101);
   }
   window_test_end();
}

/* Sampled nearest when SHARP, or with Bilinear Filtering off */
static void test_images_nearest(void)
{
   settings_t *settings = config_get_ptr();
   bool saved_smooth    = settings->bools.video_smooth;
   images_test_frames_begin();
   settings->bools.video_smooth = true;
   images_test_screen_flags     = RETRO_VIDEO_SCREEN_FLAG_SHARP;
   CHECK(images_test_hand(screens_test_dsi_pixels, 1));
   window_test_run();
   CHECK(window_test_seen_views.nearest == 0x4u);
   images_test_screen_flags     = 0;
   CHECK(images_test_hand(NULL, 1) && !images_test_left_out);
   settings->bools.video_smooth = false;
   window_test_run();
   /* Every screen's, the views' too */
   CHECK(window_test_seen_views.nearest == 0x7u);
   settings->bools.video_smooth = true;
   window_test_run();
   CHECK(!window_test_seen_views.nearest);
   settings->bools.video_smooth = saved_smooth;
   window_test_end();
}

/* A BLANK image inset is not uploaded until it is shown */
static void test_images_blank_no_upload(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_screen_image image;
   struct retro_video_views map;
   images_test_frames_begin();
   screens_test_dsi_small(&map, views, screens, &image);
   screens[2].state  = RETRO_VIDEO_SCREEN_STATE_BLANK;
   screens[2].show   = RETRO_VIDEO_SCREEN_SHOW_OVER;
   screens[2].anchor = RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT;
   screens[2].size   = 0.25f;
   CHECK(video_driver_set_views(&map));
   window_test_run();
   CHECK(video_state_get_ptr()->views_core.blank & 0x4u);
   CHECK(!images_test_tex_calls());
   CHECK(!window_test_seen_views.image_tex[2]);
   screens[2].state = RETRO_VIDEO_SCREEN_STATE_ACTIVE;
   image.data       = NULL;
   CHECK(video_driver_set_views(&map));
   window_test_run();
   CHECK(images_test_loads == 1);
   CHECK(window_test_seen_views.image_tex[2] == 101);
   window_test_end();
}

/* Unload, and a map without the image, free the texture */
static void test_images_unload_surface(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_screen_image image;
   struct retro_video_views map;
   images_test_frames_begin();
   CHECK(images_test_hand(screens_test_dsi_pixels, 1));
   window_test_run();
   CHECK(window_test_seen_views.image_tex[2] == 101);
   images_test_calls_reset();
   video_driver_clear_views();
   CHECK(images_test_unloads == 1 && images_test_unloaded == 101);

   CHECK(images_test_hand(screens_test_dsi_pixels, 1));
   window_test_run();
   CHECK(window_test_seen_views.image_tex[2] == 102);
   images_test_calls_reset();
   screens_test_dsi_small(&map, views, screens, &image);
   screens[2].image = NULL;
   screens[2].state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
   CHECK(video_driver_set_views(&map));
   CHECK(images_test_unloads == 1 && images_test_unloaded == 102);
   window_test_end();
}

/* A driver restart frees the texture before the driver, and the next
 * frame loads the kept picture with no new map */
static void test_images_restart(void)
{
   images_test_frames_begin();
   images_test_pattern(0x00405060u);
   CHECK(images_test_hand(screens_test_dsi_pixels, 1));
   memset(screens_test_dsi_pixels, 0, sizeof(screens_test_dsi_pixels));
   window_test_run();
   CHECK(window_test_seen_views.image_tex[2] == 101);
   images_test_calls_reset();
   images_test_restart();
   CHECK(images_test_unloads == 1 && images_test_unloaded == 101);
   CHECK(images_test_unload_at && images_test_unload_at < images_test_free_at);
   window_test_run();
   CHECK(images_test_loads == 1 && !images_test_updates);
   CHECK(images_test_words[0] == 0x00405060u);
   CHECK(window_test_seen_views.image_tex[2] == 102);
   window_test_end();
}

/* A new size gets a new texture; the old one goes after the new one
 * has loaded */
static void test_images_resize(void)
{
   images_test_frames_begin();
   CHECK(images_test_hand(screens_test_dsi_pixels, 1));
   window_test_run();
   CHECK(window_test_seen_views.image_tex[2] == 101);
   images_test_calls_reset();
   images_test_picture(screens_test_dsi_pixels, 2);
   images_test_image.width  = 32;
   images_test_image.height = 16;
   images_test_image.pitch  = 32 * sizeof(uint32_t);
   CHECK(images_test_set());
   window_test_run();
   CHECK(images_test_loads == 1 && !images_test_updates);
   CHECK(images_test_width == 32 && images_test_height == 16);
   CHECK(window_test_seen_views.image_tex[2] == 102);
   CHECK(images_test_unloads == 1 && images_test_unloaded == 101);
   CHECK(images_test_load_at < images_test_unload_at);
   window_test_end();
}

/* A load that fails is not tried again until a new picture or a
 * driver restart */
static void test_images_failed(void)
{
   images_test_frames_begin();
   images_test_load_fails = true;
   CHECK(images_test_hand(screens_test_dsi_pixels, 1));
   window_test_run();
   CHECK(images_test_loads == 1);
   CHECK(!window_test_seen_views.image_tex[2]);
   images_test_calls_reset();
   window_test_run();
   window_test_run();
   CHECK(!images_test_tex_calls());
   CHECK(!window_test_seen_views.image_tex[2]);
   CHECK(images_test_hand(screens_test_dsi_pixels, 2));
   window_test_run();
   window_test_run();
   CHECK(images_test_loads == 1);
   CHECK(!window_test_seen_views.image_tex[2]);
   images_test_calls_reset();
   images_test_load_fails = false;
   images_test_restart();
   window_test_run();
   CHECK(images_test_loads == 1);
   CHECK(window_test_seen_views.image_tex[2] == 101);
   window_test_end();
}

static bool images_test_red_rgba(void)
{
   const uint8_t *b = (const uint8_t*)images_test_words;
   return images_test_rgba && b[0] == 0xFF && !b[1] && !b[2] && !b[3];
}

/* A driver that wants RGBA gets the picture in that order, copied or
 * lent, and the next driver, which does not, gets it in its own */
static void test_images_rgba(void)
{
   struct retro_video_screen_buffer buf;
   unsigned i;
   images_test_frames_begin();
   video_driver_modify_disp_flags(VIDEO_FLAG_USE_RGBA, 0);
   for (i = 0; i < 48 * 32; i++)
      screens_test_dsi_pixels[i] = 0x00FF0000u;
   CHECK(images_test_hand(screens_test_dsi_pixels, 1));
   window_test_run();
   CHECK(images_test_loads == 1);
   CHECK(images_test_red_rgba());
   CHECK(screens_test_dsi_pixels[0] == 0x00FF0000u);

   CHECK(images_test_get(&buf, 2, 48, 32, RETRO_PIXEL_FORMAT_XRGB8888));
   for (i = 0; i < 48 * 32; i++)
      ((uint32_t*)buf.data)[i] = 0x00FF0000u;
   CHECK(images_test_hand(buf.data, 2));
   images_test_calls_reset();
   window_test_run();
   CHECK(images_test_loads + images_test_updates == 1);
   CHECK(images_test_pixels == buf.data);
   CHECK(images_test_red_rgba());

   images_test_calls_reset();
   video_driver_modify_disp_flags(0, VIDEO_FLAG_USE_RGBA);
   images_test_restart();
   window_test_run();
   CHECK(images_test_loads == 1 && !images_test_rgba);
   CHECK(images_test_words[0] == 0x00FF0000u);
   memset(screens_test_dsi_pixels, 0, sizeof(screens_test_dsi_pixels));
   window_test_end();
}

/* IMAGES gone leaves the texture, and its return draws it again with
 * no upload */
static void test_images_gone_kept(void)
{
   images_test_frames_begin();
   CHECK(images_test_hand(screens_test_dsi_pixels, 1));
   window_test_run();
   CHECK(window_test_seen_views.image_tex[2] == 101);
   images_test_calls_reset();
   window_test_flags |= 1u << GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK;
   window_test_run();
   CHECK(!screens_test_image_placed(2, 0));
   CHECK(!images_test_tex_calls());
   window_test_flags &= ~(1u << GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK);
   window_test_run();
   CHECK(screens_test_image_placed(2, 0) == 1);
   CHECK(window_test_seen_views.image_tex[2] == 101);
   CHECK(!images_test_tex_calls());
   window_test_end();
}

/* images_test_hand() as run-ahead's second instance, tagged as its hook
 * does */
static bool images_test_hand_second(const void *data, unsigned serial)
{
   bool taken;
   video_screen_images_set_caller(VIDEO_SCREEN_IMAGES_SECOND);
   taken = images_test_hand(data, serial);
   video_screen_images_set_caller(VIDEO_SCREEN_IMAGES_MAIN);
   return taken;
}

/* Run-ahead's second instance keeps its own serials and lends; the
 * instance whose map was taken last is drawn */
static void test_images_per_instance(void)
{
   static uint32_t blue[48 * 32];
   struct retro_video_screen_buffer main_lend;
   struct retro_video_screen_buffer second_lend;
   unsigned i;
   images_test_frames_begin();
   for (i = 0; i < 48 * 32; i++)
   {
      screens_test_dsi_pixels[i] = 0x00FF0000u;
      blue[i]                    = 0x000000FFu;
   }
   CHECK(images_test_hand(screens_test_dsi_pixels, 1));
   CHECK(images_test_hand_second(blue, 1));
   CHECK(images_test_hand(NULL, 1) && !images_test_left_out);
   CHECK(images_test_hand_second(NULL, 2) && images_test_left_out == 0x4);
   CHECK(images_test_get(&main_lend, 2, 48, 32, RETRO_PIXEL_FORMAT_XRGB8888));
   images_test_fill(&main_lend, 0x33);
   CHECK(!images_test_hand_second(main_lend.data, 2));
   video_screen_images_set_caller(VIDEO_SCREEN_IMAGES_SECOND);
   CHECK(images_test_get(&second_lend, 2, 48, 32,
         RETRO_PIXEL_FORMAT_XRGB8888));
   video_screen_images_set_caller(VIDEO_SCREEN_IMAGES_MAIN);
   images_test_fill(&second_lend, 0x44);
   CHECK(!images_test_hand(second_lend.data, 2));
   CHECK(images_test_hand_second(NULL, 1) && !images_test_left_out);
   window_test_run();
   CHECK(images_test_loads + images_test_updates == 1);
   CHECK(images_test_words[0] == 0x000000FFu);
   /* The second instance closed: main's picture is drawn */
   video_screen_images_free_owner(VIDEO_SCREEN_IMAGES_SECOND);
   images_test_calls_reset();
   window_test_run();
   CHECK(images_test_loads + images_test_updates == 1);
   CHECK(images_test_words[0] == 0x00FF0000u);
   CHECK(images_test_hand_second(NULL, 1) && images_test_left_out == 0x4);
   CHECK(images_test_hand(NULL, 1) && !images_test_left_out);
   memset(screens_test_dsi_pixels, 0, sizeof(screens_test_dsi_pixels));
   window_test_end();
}

#if defined(HAVE_DYNAMIC) && defined(HAVE_RUNAHEAD) && !defined(_WIN32)
/* The second instance's retro_unload_game(): writes its open lend and
 * asks whether its picture is still held */
static void images_test_second_unload_game(void)
{
   video_screen_images_set_caller(VIDEO_SCREEN_IMAGES_SECOND);
   images_test_fill(&images_test_second_lend, 0x7c);
   images_test_second_held = images_test_hand(NULL, 1)
         && !images_test_left_out;
   video_screen_images_set_caller(VIDEO_SCREEN_IMAGES_MAIN);
   images_test_second_unloads++;
}

/* Run-ahead's second instance closed: its store lasts through its
 * retro_unload_game(), and is emptied with or without a library */
static void test_images_second_unload_order(void)
{
   struct retro_video_screen_buffer buf;
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   enum poll_type_override_t poll_override =
         runloop_st->core_poll_type_override;
   images_test_begin();
   CHECK(images_test_hand(screens_test_dsi_pixels, 1));
   video_screen_images_set_caller(VIDEO_SCREEN_IMAGES_SECOND);
   CHECK(images_test_get(&buf, 2, 48, 32, RETRO_PIXEL_FORMAT_XRGB8888));
   images_test_fill(&buf, 0x5a);
   CHECK(images_test_hand(buf.data, 1) && !images_test_left_out);
   CHECK(images_test_get(&images_test_second_lend, 2, 48, 32,
         RETRO_PIXEL_FORMAT_XRGB8888));
   video_screen_images_set_caller(VIDEO_SCREEN_IMAGES_MAIN);
   images_test_second_unloads = 0;
   images_test_second_held    = false;
   runloop_st->secondary_core.retro_unload_game =
         images_test_second_unload_game;
   runloop_st->secondary_core.retro_deinit = NULL;
   runloop_st->secondary_library_path      = NULL;
   /* The program's own handle */
   runloop_st->secondary_lib_handle        = dylib_load(NULL);
   CHECK(runloop_st->secondary_lib_handle != NULL);
   runahead_secondary_core_destroy(runloop_st);
   CHECK(images_test_second_unloads == 1);
   CHECK(images_test_second_held);
   CHECK(images_test_hand_second(NULL, 1) && images_test_left_out == 0x4);
   CHECK(images_test_hand(NULL, 1) && !images_test_left_out);
   /* No library open: emptied all the same */
   CHECK(!runloop_st->secondary_lib_handle);
   CHECK(images_test_hand_second(screens_test_dsi_pixels, 1)
         && !images_test_left_out);
   runahead_secondary_core_destroy(runloop_st);
   CHECK(images_test_second_unloads == 1);
   CHECK(images_test_hand_second(NULL, 1) && images_test_left_out == 0x4);
   runloop_st->core_poll_type_override = poll_override;
   window_test_end();
}
#endif

/* Main's frames shown again (run-ahead's single instance or off,
 * preemptive frames, netplay): main's picture is drawn with no new map */
static void test_images_main_again(void)
{
   static uint32_t blue[48 * 32];
   unsigned i;
   images_test_frames_begin();
   for (i = 0; i < 48 * 32; i++)
   {
      screens_test_dsi_pixels[i] = 0x00FF0000u;
      blue[i]                    = 0x000000FFu;
   }
   CHECK(images_test_hand(screens_test_dsi_pixels, 1));
   CHECK(images_test_hand_second(blue, 1));
   window_test_run();
   CHECK(images_test_words[0] == 0x000000FFu);
   images_test_calls_reset();
   video_screen_images_show_main();
   window_test_run();
   CHECK(images_test_loads + images_test_updates == 1);
   CHECK(images_test_words[0] == 0x00FF0000u);
   memset(screens_test_dsi_pixels, 0, sizeof(screens_test_dsi_pixels));
   window_test_end();
}

/* The second instance's store freed while drawn: the NULL refresh before
 * a map is arranged names main's picture, not a freed texture */
static void test_images_second_freed_repeat(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   static uint32_t blue[48 * 32];
   struct retro_video_screen_image image;
   struct retro_video_views map;
   unsigned i;
   images_test_frames_begin();
   for (i = 0; i < 48 * 32; i++)
      blue[i] = 0x000000FFu;
   CHECK(images_test_hand(screens_test_dsi_pixels, 1));
   CHECK(images_test_hand_second(blue, 1));
   window_test_run();
   CHECK(window_test_seen_views.image_tex[2] == 101);
   screens_test_dsi(&map, views, screens, &image);
   image.data = blue;
   video_screen_images_set_caller(VIDEO_SCREEN_IMAGES_SECOND);
   CHECK(video_driver_set_views(&map));
   video_screen_images_set_caller(VIDEO_SCREEN_IMAGES_MAIN);
   images_test_calls_reset();
   video_screen_images_free_owner(VIDEO_SCREEN_IMAGES_SECOND);
   CHECK(images_test_unloads == 1 && images_test_unloaded == 101);
   images_test_repeat();
   CHECK(screens_test_image_placed(2, 0) == 1);
   CHECK(window_test_seen_views.image_tex[2] == 102);
   window_test_end();
}

/* A screen whose pixels the frontend does not hold or cannot take is
 * left out and takes nothing; a refused map writes nothing */
static void test_images_left_out(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[4];
   struct retro_video_screen_image image;
   struct retro_video_screen_buffer buf;
   struct retro_video_views map;
   video_views_map_t kept;
   video_driver_state_t *video_st = video_state_get_ptr();
   unsigned left_out;
   images_test_frames_begin();
   CHECK(images_test_hand(NULL, 1) && images_test_left_out == 0x4);
   CHECK(video_st->views.rules_out == 0x4);
   window_test_run();
   CHECK(window_test_seen_placed == 2 && !screens_test_image_placed(2, 0));
   CHECK(images_test_hand(NULL, 1) && images_test_left_out == 0x4);

   /* A serial other than the held one: the held picture stays */
   CHECK(images_test_hand(screens_test_dsi_pixels, 1)
         && !images_test_left_out);
   CHECK(images_test_hand(NULL, 2) && images_test_left_out == 0x4);
   CHECK(images_test_hand(NULL, 1) && !images_test_left_out);

   /* Without IMAGES nothing is taken */
   video_st->views_images = false;
   CHECK(images_test_hand(screens_test_dsi_pixels, 2)
         && images_test_left_out == 0x4);
   /* A new size under the held serial is refused all the same */
   images_test_picture(screens_test_dsi_pixels, 1);
   images_test_image.width = 24;
   images_test_image.pitch = 24 * sizeof(uint32_t);
   CHECK(!images_test_set() && images_test_left_out == 0xA5A5A5A5);
   video_st->views_images = true;
   CHECK(images_test_hand(NULL, 2) && images_test_left_out == 0x4);
   CHECK(images_test_hand(NULL, 1) && !images_test_left_out);

   /* Refused for a lend misuse: nothing moves */
   CHECK(images_test_get(&buf, 3, 48, 32, RETRO_PIXEL_FORMAT_XRGB8888));
   kept = video_st->views;
   CHECK(!images_test_hand(buf.data, 2));
   CHECK(images_test_left_out == 0xA5A5A5A5);
   CHECK(!memcmp(&kept, &video_st->views, sizeof(kept)));

   /* Screen 2 would be left out; screen 3 hands in screen 2's lend */
   CHECK(images_test_get(&buf, 2, 48, 32, RETRO_PIXEL_FORMAT_XRGB8888));
   images_test_fill(&buf, 0x33);
   screens_test_dsi_small(&map, views, screens, &image);
   memset(&screens[3], 0, sizeof(screens[3]));
   images_test_picture(NULL, 9);
   screens[2].image     = &images_test_image;
   screens[3].name      = "VMU 2";
   screens[3].image     = &image;
   image.data           = buf.data;
   map.num_screens      = 4;
   left_out             = 0xA5A5A5A5;
   map.screens_left_out = &left_out;
   CHECK(!video_driver_set_views(&map) && left_out == 0xA5A5A5A5);
   CHECK(!memcmp(&kept, &video_st->views, sizeof(kept)));
   CHECK(images_test_hand(NULL, 1) && !images_test_left_out);
   CHECK(images_test_hand(buf.data, 3) && !images_test_left_out);

   /* Without the flag the core's unsigned is not written */
   screens_test_dsi_small(&map, views, screens, &image);
   image.data           = NULL;
   image.serial         = 9;
   map.screens_left_out = &left_out;
   map.flags            = 0;
   CHECK(video_driver_set_views(&map) && left_out == 0xA5A5A5A5);
   /* Nor asked for */
   map.flags            = RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   map.screens_left_out = NULL;
   CHECK(video_driver_set_views(&map));
   CHECK(video_st->views.rules_out == 0x4);
   window_test_end();
}

/* A lend handed in while IMAGES is unset stays open across a driver
 * restart, and is taken once IMAGES is back */
static void test_images_left_out_lend(void)
{
   struct retro_video_screen_buffer buf;
   video_driver_state_t *video_st = video_state_get_ptr();
   images_test_frames_begin();
   CHECK(images_test_get(&buf, 2, 48, 32, RETRO_PIXEL_FORMAT_XRGB8888));
   images_test_fill(&buf, 0x5a);
   video_st->views_images = false;
   CHECK(images_test_hand(buf.data, 1) && images_test_left_out == 0x4);
   images_test_restart();
   video_st->views_images = true;
   CHECK(images_test_hand(NULL, 1) && images_test_left_out == 0x4);
   CHECK(images_test_hand(buf.data, 1) && !images_test_left_out);
   window_test_run();
   CHECK(images_test_loads == 1 && images_test_pixels == buf.data);
   CHECK(images_test_words[0] == 0x5a5a5a5au);
   CHECK(window_test_seen_views.image_tex[2] == 101);
   window_test_end();
}

/* A lend outlives the frames after it and a driver restart */
static void test_images_lend_open(void)
{
   struct retro_video_screen_buffer buf;
   images_test_frames_begin();
   CHECK(images_test_get(&buf, 2, 48, 32, RETRO_PIXEL_FORMAT_XRGB8888));
   window_test_run();
   window_test_run();
   window_test_run();
   images_test_restart();
   images_test_fill(&buf, 0x6b);
   CHECK(images_test_hand(buf.data, 1) && !images_test_left_out);
   window_test_run();
   CHECK(images_test_loads == 1 && images_test_pixels == buf.data);
   CHECK(images_test_words[0] == 0x6b6b6b6bu);
   window_test_end();
}

/* How many times the log file holds @text */
static unsigned layer_test_logged(const char *text)
{
   void *buf     = NULL;
   int64_t len   = 0;
   int64_t n     = (int64_t)strlen(text);
   unsigned hits = 0;
   int64_t i;
   if (filestream_read_file(layer_test_log_path, &buf, &len))
      for (i = 0; i + n <= len; i++)
         if (!memcmp((const char*)buf + i, text, (size_t)n))
            hits++;
   free(buf);
   return hits;
}

/* The same image map every frame while IMAGES is unset: accepted and
 * left out each time, stored and logged once, nothing taken */
static void test_images_left_out_every_frame(void)
{
   video_views_map_t kept;
   video_driver_state_t *video_st = video_state_get_ptr();
   bool verbose                   = verbosity_is_enabled();
   unsigned n;
   images_test_frames_begin();
   video_st->views_images = false;
   retro_main_log_file_init(layer_test_log_path, false);
   verbosity_enable();
   for (n = 0; n < 60; n++)
   {
      CHECK(images_test_hand(screens_test_dsi_pixels, 1)
            && images_test_left_out == 0x4);
      if (!n)
         kept = video_st->views;
      CHECK(!memcmp(&kept, &video_st->views, sizeof(kept)));
      window_test_run();
      CHECK(!screens_test_image_placed(2, 0));
   }
   if (!verbose)
      verbosity_disable();
   retro_main_log_file_deinit();
   CHECK(layer_test_logged("View map:") == 1);
   CHECK(!images_test_tex_calls());
   video_st->views_images = true;
   CHECK(images_test_hand(NULL, 1) && images_test_left_out == 0x4);
   window_test_end();
}

/* A screen the map left out stays out on the NULL refreshes after it;
 * a map between refreshes counts from the next one */
static void test_screens_left_out_repeat_frame(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   unsigned n;
   images_test_frames_begin();
   CHECK(images_test_hand(NULL, 1) && images_test_left_out == 0x4);
   window_test_run();
   CHECK(video_st->views_core.left_out == 0x4);
   CHECK(!screens_test_image_placed(2, 0));
   for (n = 0; n < 3; n++)
   {
      images_test_repeat();
      CHECK(video_st->views_core.left_out == 0x4);
      CHECK(window_test_seen_views.left_out == 0x4);
      CHECK(!screens_test_image_placed(2, 0));
   }
   CHECK(images_test_hand(screens_test_dsi_pixels, 1)
         && !images_test_left_out);
   images_test_repeat();
   CHECK(!video_st->views_core.left_out);
   CHECK(!window_test_seen_views.rules_out);
   CHECK(screens_test_image_placed(2, 0) == 1);
   CHECK(images_test_hand(NULL, 2) && images_test_left_out == 0x4);
   images_test_repeat();
   CHECK(video_st->views_core.left_out == 0x4);
   CHECK(window_test_seen_views.rules_out == 0x4);
   CHECK(!screens_test_image_placed(2, 0));
   window_test_end();
}

/* images_test_set()'s map plus "Gel", screen 3: a layer_test_blend LAYER
 * on Top, or SHOWN without @layer, drawn from @gel or with NULL from a
 * view of its own */
static bool layer_test_set(const struct retro_video_screen_image *gel,
      bool layer)
{
   static struct retro_video_view views[3];
   static struct retro_video_screen screens[4];
   struct retro_video_screen_image dsi;
   struct retro_video_views map;
   screens_test_dsi_small(&map, views, screens, &dsi);
   screens[2].image = &images_test_image;
   memset(&screens[3], 0, sizeof(screens[3]));
   screens[3].name  = "Gel";
   screens[3].image = gel;
   if (layer)
   {
      screens[3].show  = RETRO_VIDEO_SCREEN_SHOW_LAYER;
      screens[3].blend = layer_test_blend;
      screens[3].z     = 1;
   }
   if (!gel)
   {
      views[2]        = views[0];
      views[2].screen = 3;
      map.num_views   = 3;
   }
   map.num_screens      = 4;
   images_test_left_out = 0xA5A5A5A5;
   map.screens_left_out = &images_test_left_out;
   return video_driver_set_views(&map);
}

/* The driver's last layout's placement of the frame's view @view */
static const video_views_placement_t *layer_test_view_placed(unsigned view)
{
   const video_views_layout_t *l = &window_test_seen_layout;
   unsigned i;
   for (i = 0; i < l->num_placements; i++)
      if (     l->placements[i].view == view
            && !(l->placements[i].flags & VIDEO_VIEWS_PLACEMENT_IMAGE))
         return &l->placements[i];
   return NULL;
}

/* The frame just drawn left Gel out, with Top where @top has it */
static void layer_test_out(const video_views_rect_t *top)
{
   video_driver_state_t *video_st     = video_state_get_ptr();
   const video_views_placement_t *now = layer_test_view_placed(0);
   CHECK(video_st->views_core.left_out & 0x8);
   CHECK(window_test_seen_views.left_out & 0x8);
   CHECK(window_test_seen_views.layer == 0x8);
   CHECK(string_is_equal(video_st->screens_routed[3],
            VIDEO_WINDOW_DISPLAY_OFF));
   CHECK(!screens_test_image_placed(3, 0) && !layer_test_view_placed(2));
   CHECK(now && now->dst.pos == top->pos && now->dst.dims == top->dims);
}

/* A LAYER is left out on every frame and NULL refresh, whatever it is
 * drawn from, and an image format not taken leaves only its screen out */
static void test_screens_layer_left_out(void)
{
   static uint32_t pixels[48 * 32];
   struct retro_video_screen_image gel;
   video_views_rect_t top;
   const video_views_placement_t *placed;
   rarch_setting_t *row;
   video_driver_state_t *video_st = video_state_get_ptr();
   bool verbose                   = verbosity_is_enabled();
   unsigned n;
   images_test_frames_begin();
   retro_main_log_file_init(layer_test_log_path, false);
   verbosity_enable();

   CHECK(images_test_hand(screens_test_dsi_pixels, 1)
         && !images_test_left_out);
   window_test_run();
   placed = layer_test_view_placed(0);
   CHECK(placed && window_test_seen_placed == 3);
   memset(&top, 0, sizeof(top));
   if (placed)
      top = placed->dst;

   memset(&gel, 0, sizeof(gel));
   gel.data   = pixels;
   gel.width  = 48;
   gel.height = 32;
   gel.pitch  = 48 * sizeof(uint32_t);
   gel.format = RETRO_PIXEL_FORMAT_XRGB8888;
   gel.serial = 1;

   /* SHOWN, then a LAYER between refreshes: out from the next one */
   CHECK(layer_test_set(&gel, false) && !images_test_left_out);
   window_test_run();
   CHECK(screens_test_image_placed(3, 0) == 1);
   CHECK(layer_test_set(&gel, true) && images_test_left_out == 0x8);
   CHECK(!video_st->views.rules_out && video_st->views.layer == 0x8);
   for (n = 0; n < 3; n++)
   {
      images_test_repeat();
      layer_test_out(&top);
   }
   window_test_run();
   layer_test_out(&top);
   CHECK(window_test_seen_placed == 3);
   /* No row offers Over Gel */
   menu_setting_video_screen_display_values();
   row = menu_setting_find_enum(MENU_ENUM_LABEL_VIDEO_SCREEN_DISPLAY);
   CHECK(row && strstr(row->aux.values, "|over:2|")
         && !strstr(row->aux.values, "over:4"));

   /* An ARGB8888 image: out with its layer, nothing taken */
   gel.format = RETRO_VIDEO_SCREEN_FORMAT_ARGB8888;
   gel.serial = 2;
   CHECK(layer_test_set(&gel, true) && images_test_left_out == 0x8);
   window_test_run();
   layer_test_out(&top);

   /* From the frame */
   CHECK(layer_test_set(NULL, true) && images_test_left_out == 0x8);
   window_test_run();
   layer_test_out(&top);
   CHECK(window_test_seen_placed == 3);
   for (n = 0; n < 3; n++)
   {
      images_test_repeat();
      layer_test_out(&top);
   }

   /* A format not taken leaves the VMU out and its picture kept */
   CHECK(images_test_hand(screens_test_dsi_pixels, 1)
         && !images_test_left_out);
   images_test_picture(screens_test_dsi_pixels, 2);
   images_test_image.format = RETRO_PIXEL_FORMAT_0RGB1555;
   images_test_image.pitch  = 48 * sizeof(uint16_t);
   CHECK(images_test_set() && images_test_left_out == 0x4);
   window_test_run();
   CHECK(!screens_test_image_placed(2, 0));
   CHECK(images_test_hand(NULL, 1) && !images_test_left_out);
   window_test_run();
   CHECK(screens_test_image_placed(2, 0) == 1);
   CHECK(window_test_seen_views.image_tex[2] == 101);
   /* The VMU's and SHOWN Gel's, once each */
   CHECK(images_test_loads == 2 && !images_test_updates);

   if (!verbose)
      verbosity_disable();
   retro_main_log_file_deinit();
   CHECK(layer_test_logged("Screen 4 layer: blend 2, z 1, "
            "rect 0.000 0.000 0.000 0.000.") == 1);
   CHECK(layer_test_logged("Screen 4 layer:") == 1);

   /* A blend past the status flags */
   gel.format       = RETRO_PIXEL_FORMAT_XRGB8888;
   gel.serial       = 3;
   layer_test_blend = 40;
   CHECK(layer_test_set(&gel, true) && images_test_left_out == 0x8);
   layer_test_blend = RETRO_VIDEO_SCREEN_BLEND_MULTIPLY;
   window_test_end();
}

/* An image screen has no view but a headset quad, so headset rows */
static void test_xr_menu_image_screen(void)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   images_test_frames_begin();
   CHECK(images_test_hand(screens_test_dsi_pixels, 1)
         && !images_test_left_out);
   window_test_run();
   menu_st->video_screen_selected = 1;
   menu_action("video_screen_selected", MENU_ACTION_RIGHT);
   CHECK(menu_st->video_screen_selected == 2u);
   window_test_end();
}

/* images_test_set()'s map with Bottom UPRIGHT and the VMU the core's
 * inset over it; @swap has Bottom's view above Top's */
static bool upright_test_set(bool swap)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_screen_image dsi;
   struct retro_video_views map;
   screens_test_dsi_small(&map, views, screens, &dsi);
   views[0].y           = swap ? 1 : 0;
   views[1].y           = swap ? 0 : 1;
   screens[1].flags     = RETRO_VIDEO_SCREEN_FLAG_UPRIGHT;
   screens[2].image     = &images_test_image;
   screens[2].show      = RETRO_VIDEO_SCREEN_SHOW_OVER;
   screens[2].base      = 1;
   images_test_left_out = 0xA5A5A5A5;
   map.screens_left_out = &images_test_left_out;
   return video_driver_set_views(&map);
}

/* The frame just drawn placed Top alone: Bottom and the VMU over it are
 * out everywhere, by no rule of the map's; with @windows, Bottom's
 * window too */
static void upright_test_out(bool windows)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   if (windows)
   {
      CHECK(!window_test_seen.window_screens[1]);
      CHECK(!(video_st->windows_wanted & 2u));
   }
   CHECK(video_st->views_core.left_out == 0x6);
   CHECK(window_test_seen_views.left_out == 0x6);
   CHECK(!window_test_seen_views.rules_out);
   CHECK(window_test_seen_placed == 1 && layer_test_view_placed(0));
   CHECK(string_is_equal(video_st->screens_routed[1],
            VIDEO_WINDOW_DISPLAY_OFF));
   CHECK(string_is_equal(video_st->screens_routed[2],
            VIDEO_WINDOW_DISPLAY_OFF));
}

/* An UPRIGHT screen is left out while the core is turned, with its bit
 * when the map arrives turned; a rotation changed with no new map counts
 * from the next frame and leaves the bit */
static void test_screens_upright_turned(void)
{
   runloop_state_t *runloop_st    = runloop_state_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   unsigned core_rotation         = runloop_st->system.rotation;
   video_views_layout_t layout;
   unsigned n;
   images_test_frames_begin();
   config_get_ptr()->bools.video_windows_enable = true;
   /* The desktop's, without a list */
   video_driver_publish_window_displays(NULL, 0);
   images_test_picture(screens_test_dsi_pixels, 1);

   runloop_st->system.rotation = 1;
   CHECK(upright_test_set(false) && images_test_left_out == 0x2);
   CHECK(!video_st->views.rules_out && video_st->views.upright == 0x2);
   window_test_run();
   upright_test_out(true);

   /* Bottom's window, the VMU in it */
   runloop_st->system.rotation = 0;
   window_test_run();
   CHECK(!video_st->views_core.left_out);
   CHECK(window_test_seen_placed == 1 && layer_test_view_placed(0));
   CHECK(window_test_seen.plan.separate_mask == 2u);
   CHECK(window_test_seen.window_screens[1] == 0x6u);
   video_driver_window_layout_screens(&window_test_seen,
         &window_test_settings, window_test_seen.window_screens[1],
         VIDEO_SCALE_PACK(480, 320), &layout);
   CHECK(layout.num_placements == 2);
   CHECK(   layout.placements[0].view == 1
         && layout.placements[1].view == 2
         && (layout.placements[1].flags & VIDEO_VIEWS_PLACEMENT_IMAGE));
   CHECK(!*video_st->screens_routed[1] && !*video_st->screens_routed[2]);
   CHECK(images_test_left_out == 0x2);

   runloop_st->system.rotation = 1;
   window_test_run();
   upright_test_out(true);
   for (n = 0; n < 3; n++)
   {
      images_test_repeat();
      upright_test_out(true);
   }
   CHECK(images_test_left_out == 0x2);
   /* Back on a refresh: a place, with no pixels drawn for it */
   runloop_st->system.rotation = 0;
   images_test_repeat();
   CHECK(!video_st->views_core.left_out);
   CHECK(video_st->views_core.blank == 0x2);

   CHECK(upright_test_set(false) && !images_test_left_out);
   runloop_st->system.rotation = core_rotation;
   window_test_end();
}

/* The user's Off under a turned core: Top hidden with no bit of its own,
 * beside UPRIGHT Bottom's */
static void test_screens_user_off_turned(void)
{
   runloop_state_t *runloop_st    = runloop_state_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   unsigned core_rotation         = runloop_st->system.rotation;
   images_test_frames_begin();
   images_test_picture(screens_test_dsi_pixels, 1);
   strlcpy(settings->arrays.video_screen_display[0],
         VIDEO_WINDOW_DISPLAY_OFF,
         sizeof(settings->arrays.video_screen_display[0]));

   runloop_st->system.rotation = 1;
   CHECK(upright_test_set(false) && images_test_left_out == 0x2);
   CHECK(!video_st->views.rules_out);
   window_test_run();
   CHECK(video_st->views_core.left_out == 0x7);
   CHECK(!window_test_seen_views.rules_out && !window_test_seen_placed);

   /* Bottom and the VMU over it */
   runloop_st->system.rotation = 0;
   window_test_run();
   CHECK(images_test_left_out == 0x2);
   CHECK(video_st->views_core.left_out == 0x1);
   CHECK(window_test_seen_placed == 2 && !layer_test_view_placed(0));
   CHECK(layer_test_view_placed(1) && screens_test_image_placed(2, 0) == 1);

   CHECK(upright_test_set(false) && !images_test_left_out);
   window_test_run();
   CHECK(video_st->views_core.left_out == 0x1);
   CHECK(window_test_seen_placed == 2 && !layer_test_view_placed(0));

   settings->arrays.video_screen_display[0][0] = '\0';
   runloop_st->system.rotation = core_rotation;
   window_test_end();
}

/* An image screen is never turned: lent, taken and placed while the core
 * is, UPRIGHT or not */
static void test_screens_image_turned(void)
{
   struct retro_video_screen_buffer buf;
   runloop_state_t *runloop_st    = runloop_state_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   unsigned core_rotation         = runloop_st->system.rotation;
   images_test_frames_begin();
   runloop_st->system.rotation = 1;
   CHECK(images_test_get(&buf, 2, 48, 32, RETRO_PIXEL_FORMAT_XRGB8888));
   images_test_fill(&buf, 0x5a);
   CHECK(images_test_hand(buf.data, 1) && !images_test_left_out);
   window_test_run();
   CHECK(images_test_loads == 1 && images_test_pixels == buf.data);
   CHECK(screens_test_image_placed(2, 0) == 1);
   CHECK(!video_st->views_core.left_out);

   images_test_screen_flags = RETRO_VIDEO_SCREEN_FLAG_UPRIGHT;
   CHECK(images_test_hand(NULL, 1) && !images_test_left_out);
   CHECK(!video_st->views.upright);
   window_test_run();
   CHECK(screens_test_image_placed(2, 0) == 1);
   CHECK(!video_st->views_core.left_out);
   images_test_screen_flags    = 0;
   runloop_st->system.rotation = core_rotation;
   window_test_end();
}

static void upright_test_set_rotation(void *data, unsigned rotation)
{
   (void)data;
   upright_test_rotation = rotation;
}

/* SET_ROTATION and the map for it in one retro_run(): the next frame is
 * turned, with that map's views and its UPRIGHT screen left out; back the
 * same way */
static void test_screens_rotation_with_map(void)
{
   runloop_state_t *runloop_st    = runloop_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   unsigned core_rotation         = runloop_st->system.rotation;
   unsigned asked_rotation        = runloop_st->system.core_requested_rotation;
   bool allow_rotate              = settings->bools.video_allow_rotate;
   unsigned rotation              = 1;
   images_test_frames_begin();
   window_test_driver.set_rotation     = upright_test_set_rotation;
   settings->bools.video_allow_rotate  = true;
   images_test_picture(screens_test_dsi_pixels, 1);
   CHECK(upright_test_set(false) && !images_test_left_out);
   window_test_run();
   CHECK(window_test_seen_placed == 3 && !window_test_settings.rotation);

   CHECK(runloop_environment_cb(RETRO_ENVIRONMENT_SET_ROTATION, &rotation));
   CHECK(upright_test_set(true) && images_test_left_out == 0x2);
   window_test_run();
   CHECK(retroarch_get_rotation() == 1 && upright_test_rotation == 1);
   CHECK(window_test_settings.rotation == 1);
   CHECK(   window_test_seen_views.views[0].y == 1
         && window_test_seen_views.views[1].y == 0);
   upright_test_out(false);

   rotation = 0;
   CHECK(runloop_environment_cb(RETRO_ENVIRONMENT_SET_ROTATION, &rotation));
   CHECK(upright_test_set(false) && !images_test_left_out);
   window_test_run();
   CHECK(!window_test_settings.rotation && !window_test_seen_views.views[0].y);
   CHECK(window_test_seen_placed == 3);

   settings->bools.video_allow_rotate          = allow_rotate;
   runloop_st->system.rotation                 = core_rotation;
   runloop_st->system.core_requested_rotation  = asked_rotation;
   window_test_end();
}

/* An image screen in its own window: the window's map is the frame's,
 * with the picture landed, and the main window lays out the rest */
static void test_window_image_frame(void)
{
   settings_t *settings = config_get_ptr();
   video_views_layout_t layout;
   uint8_t gen;
   images_test_frames_begin();
   settings->bools.video_windows_enable = true;
   strlcpy(settings->arrays.video_screen_display[1],
         VIDEO_WINDOW_DISPLAY_MAIN,
         sizeof(settings->arrays.video_screen_display[1]));
   settings->arrays.video_screen_display[2][0] = '\0';
   /* The desktop's, without a list */
   video_driver_publish_window_displays(NULL, 0);
   images_test_pattern(1);
   CHECK(images_test_hand(screens_test_dsi_pixels, 1));
   window_test_run();
   CHECK(window_test_handed != NULL);
   CHECK(window_test_seen.plan.separate_mask == 0x4u);
   CHECK(window_test_seen.window_screens[2] == 0x4u);
   CHECK(window_test_seen.core.image & 0x4u);
   CHECK(window_test_seen.core.image_tex[2] == 101);
   CHECK(window_test_seen_views.image_tex[2] == 101);
   CHECK(window_test_seen_placed == 2);
   CHECK(!screens_test_image_placed(2, 0));
   video_driver_window_layout_screens(&window_test_seen,
         &window_test_settings, window_test_seen.window_screens[2],
         VIDEO_SCALE_PACK(480, 320), &layout);
   CHECK(layout.num_placements == 1);
   CHECK(layout.placements[0].view == 2);
   CHECK(layout.placements[0].flags & VIDEO_VIEWS_PLACEMENT_IMAGE);
   /* A new picture: the window's map has its landing */
   gen = window_test_seen.core.image_gen[2];
   images_test_pattern(2);
   CHECK(images_test_hand(screens_test_dsi_pixels, 2));
   window_test_run();
   CHECK(window_test_seen.core.image_tex[2] == 101);
   CHECK(window_test_seen.core.image_gen[2] != gen);
   settings->arrays.video_screen_display[1][0] = '\0';
   memset(screens_test_dsi_pixels, 0, sizeof(screens_test_dsi_pixels));
   window_test_end();
}

/* The screens' own files, beside the store */
static video_screen_shaders_t *screens_shaders(void)
{
   return &video_state_get_ptr()->screen_shaders;
}

/* As a core load leaves the store: empty, and the core's */
static void screens_test_core(void)
{
   video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   memset(prefs, 0, sizeof(*prefs));
   memset(&video_state_get_ptr()->views_emphasis, 0,
         sizeof(video_state_get_ptr()->views_emphasis));
   video_screen_shaders_unload(screens_shaders());
   prefs->core_loaded = true;
}

static void screens_test_core_done(void)
{
   video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   memset(prefs, 0, sizeof(*prefs));
   video_screen_shaders_unload(screens_shaders());
}

/* screens_test_full() in window_test_run()'s 8x2 frame, without the
 * VMU, screen 1 as given, placed by number */
static void screens_test_map(struct retro_video_views *map,
      struct retro_video_view *views, struct retro_video_screen *screens,
      unsigned show, unsigned state)
{
   screens_test_full(map, views, screens);
   views[0].width   = views[1].width  = 8;
   views[0].height  = views[1].height = 1;
   views[1].y       = 1;
   screens[0].order = 1;
   screens[1].order = 2;
   screens[1].show  = show;
   screens[1].state = state;
   map->num_screens = 2;
}

static void screens_test_monitors(void)
{
   video_window_display_t displays[2];
   screens_test_kept_count = window_test_displays(screens_test_kept,
         VIDEO_WINDOW_DISPLAYS_MAX);
   window_test_display(&displays[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "DP-1");
   window_test_display(&displays[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "HDMI-A-1");
   displays[0].monitor = displays[1].monitor = true;
   video_driver_publish_window_displays(displays, 2);
}

static void screens_test_monitors_done(void)
{
   video_driver_publish_window_displays(
         screens_test_kept_count ? screens_test_kept : NULL,
         screens_test_kept_count);
   window_test_run();
}

/* A core's Hidden and Absent leave its screen out of what the driver
 * draws; Over draws it over its base; Blank keeps the place, flagged */
static void test_screens_core_show(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   static const unsigned show[2]  = {
      RETRO_VIDEO_SCREEN_SHOW_HIDDEN, RETRO_VIDEO_SCREEN_SHOW_SHOWN };
   static const unsigned state[2] = {
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ABSENT };
   struct retro_video_views map;
   const video_views_layout_t *layout;
   unsigned i;
   screens_test_core();
   window_test_begin();
   config_get_ptr()->bools.video_windows_enable = false;
   for (i = 0; i < 2; i++)
   {
      screens_test_map(&map, views, screens, show[i], state[i]);
      CHECK(video_driver_set_views(&map));
      window_test_run();
      layout = video_driver_get_views_layout();
      CHECK(window_test_placements() == 1);
      CHECK(layout && layout->placements[0].view == 0);
      CHECK(window_test_seen_views.left_out == 0x2u);
      CHECK(window_test_seen_views.blank == 0u);
   }
   screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_OVER,
         RETRO_VIDEO_SCREEN_STATE_ACTIVE);
   CHECK(video_driver_set_views(&map));
   window_test_run();
   layout = video_driver_get_views_layout();
   CHECK(window_test_placements() == 2);
   CHECK(layout && !layout->placements[0].flags
         && layout->placements[1].view == 1
         && layout->placements[1].flags == VIDEO_VIEWS_PLACEMENT_INSET);
   CHECK(window_test_seen_views.over == 0x2u);
   CHECK(window_test_seen_views.left_out == 0u);
   screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
         RETRO_VIDEO_SCREEN_STATE_BLANK);
   CHECK(video_driver_set_views(&map));
   window_test_run();
   layout = video_driver_get_views_layout();
   CHECK(window_test_placements() == 2);
   CHECK(layout && !layout->placements[0].flags
         && layout->placements[1].view == 1
         && layout->placements[1].flags == VIDEO_VIEWS_PLACEMENT_BLANK);
   CHECK(window_test_seen_views.blank == 0x2u);
   CHECK(window_test_seen_views.left_out == 0u);
   window_test_end();
   screens_test_core_done();
}

/* The driver drew screen 0, and screen 1 over its bottom-right corner
 * at a quarter of its height */
static bool screens_test_inset(void)
{
   const video_views_layout_t *l = &window_test_seen_layout;
   const video_views_rect_t *b   = &l->placements[0].dst;
   const video_views_rect_t *in  = &l->placements[1].dst;
   return l->num_placements == 2
      && l->placements[0].view == 0 && !l->placements[0].flags
      && l->placements[1].view == 1
      && l->placements[1].flags == VIDEO_VIEWS_PLACEMENT_INSET
      && VIDEO_SCALE_H(in->dims) * 4 == VIDEO_SCALE_H(b->dims)
      &&    VIDEO_POS_X(in->pos) + (int)VIDEO_SCALE_W(in->dims)
         == VIDEO_POS_X(b->pos)  + (int)VIDEO_SCALE_W(b->dims)
      &&    VIDEO_POS_Y(in->pos) + (int)VIDEO_SCALE_H(in->dims)
         == VIDEO_POS_Y(b->pos)  + (int)VIDEO_SCALE_H(b->dims);
}

/* A core's Over with no size, anchor or opacity of its own */
static void test_screens_core_over_inset(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   screens_test_core();
   window_test_begin();
   config_get_ptr()->bools.video_windows_enable = false;
   screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_OVER,
         RETRO_VIDEO_SCREEN_STATE_ACTIVE);
   screens[1].size = 0.0f;
   CHECK(video_driver_set_views(&map));
   window_test_run();
   CHECK(screens_test_inset());
   CHECK(window_test_seen_views.left_out == 0u);
   window_test_end();
   screens_test_core_done();
}

/* The user's Over Screen 1 on a shown screen; Over itself is no inset */
static void test_screens_user_over(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   settings_t *settings = config_get_ptr();
   screens_test_core();
   window_test_begin();
   settings->bools.video_windows_enable = false;
   strlcpy(settings->arrays.video_screen_display[1], "over:1",
         sizeof(settings->arrays.video_screen_display[1]));
   screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
         RETRO_VIDEO_SCREEN_STATE_ACTIVE);
   screens[1].size = 0.0f;
   CHECK(video_driver_set_views(&map));
   window_test_run();
   CHECK(screens_test_inset());
   CHECK(window_test_seen_views.left_out == 0u);
   strlcpy(settings->arrays.video_screen_display[1], "over:2",
         sizeof(settings->arrays.video_screen_display[1]));
   window_test_run();
   CHECK(window_test_seen_layout.num_placements == 2);
   CHECK(!window_test_seen_layout.placements[0].flags
         && !window_test_seen_layout.placements[1].flags);
   CHECK(!window_test_seen_views.over);
   settings->arrays.video_screen_display[1][0] = '\0';
   window_test_end();
   screens_test_core_done();
}

/* A core's Over goes with its hidden base */
static void test_screens_over_base_hidden(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   screens_test_core();
   window_test_begin();
   config_get_ptr()->bools.video_windows_enable = false;
   screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_OVER,
         RETRO_VIDEO_SCREEN_STATE_ACTIVE);
   screens[0].show = RETRO_VIDEO_SCREEN_SHOW_HIDDEN;
   CHECK(video_driver_set_views(&map));
   window_test_run();
   CHECK(window_test_placements() == 0);
   CHECK(window_test_seen_views.left_out == 0x3u);
   window_test_end();
   screens_test_core_done();
}

/* The user's Off leaves its screen out with the screens' windows off,
 * and on a driver that has none */
static void test_screens_user_off_windows_off(void)
{
   settings_t *settings = config_get_ptr();
   window_test_begin();
   settings->bools.video_windows_enable = false;
   strlcpy(settings->arrays.video_screen_display[1],
         VIDEO_WINDOW_DISPLAY_OFF,
         sizeof(settings->arrays.video_screen_display[1]));
   window_test_run();
   CHECK(window_test_placements() == 1);
   CHECK(window_test_seen_views.left_out == 0x2u);
   settings->bools.video_windows_enable = true;
   window_test_flags = 1u << GFX_CTX_FLAGS_VIDEO_VIEWS;
   window_test_run();
   CHECK(window_test_placements() == 1);
   CHECK(window_test_seen_views.left_out == 0x2u);
   settings->arrays.video_screen_display[1][0] = '\0';
   window_test_end();
}

/* No screen placed: the main window shows none, and a pointer on it
 * reads off-screen */
static void test_screens_none_placed_pointer(void)
{
   struct video_viewport vp;
   uint32_t pos        = 0;
   uint32_t screen_pos = 0;
   settings_t *settings = config_get_ptr();
   window_test_begin();
   settings->bools.video_windows_enable = false;
   strlcpy(settings->arrays.video_screen_display[0],
         VIDEO_WINDOW_DISPLAY_OFF,
         sizeof(settings->arrays.video_screen_display[0]));
   strlcpy(settings->arrays.video_screen_display[1],
         VIDEO_WINDOW_DISPLAY_OFF,
         sizeof(settings->arrays.video_screen_display[1]));
   window_test_run();
   CHECK(video_driver_get_views_layout() != NULL);
   CHECK(window_test_placements() == 0);
   CHECK(window_test_seen_views.left_out == 0x3u);
   CHECK(video_driver_get_viewport_info(&vp));
   CHECK(video_driver_translate_coord_viewport(&vp, 400, 240, &pos,
            &screen_pos, true));
   CHECK(pos == VIDEO_POS_PACK(-0x8000, -0x8000));
   settings->arrays.video_screen_display[0][0] = '\0';
   settings->arrays.video_screen_display[1][0] = '\0';
   window_test_end();
}

/* A frame repeated: the last one's dimensions, with NULL data */
static void window_test_repeat(void)
{
   window_test_frames = 0;
   window_test_handed = NULL;
   video_driver_frame(NULL, 8, 2, 0);
   CHECK(window_test_frames == 1);
}

/* screens_test_map()'s screens both shown, drawn from a frame with data
 * in the main window */
static void null_refresh_begin(struct retro_video_views *map,
      struct retro_video_view *views, struct retro_video_screen *screens)
{
   screens_test_core();
   window_test_begin();
   config_get_ptr()->bools.video_windows_enable = false;
   screens_test_map(map, views, screens, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
         RETRO_VIDEO_SCREEN_STATE_ACTIVE);
   screens[1].flags = 0;
   screens[1].size  = 0.0f;
   CHECK(video_driver_set_views(map));
   window_test_run();
   CHECK(window_test_seen_placed == 2);
}

static void null_refresh_end(void)
{
   window_test_end();
   screens_test_core_done();
}

/* A core's NO_INPUT sent with a NULL refresh applies to it */
static void test_null_refresh_no_input(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   const uint32_t oob = VIDEO_POS_PACK(-0x8000, -0x8000);
   struct retro_video_views map;
   struct video_viewport vp;
   video_views_rect_t bottom;
   uint32_t pos, screen_pos;
   int x, y;
   null_refresh_begin(&map, views, screens);
   CHECK(window_test_seen_layout.placements[1].view == 1);
   bottom = window_test_seen_layout.placements[1].dst;
   x      = VIDEO_POS_X(bottom.pos) + (int)VIDEO_SCALE_W(bottom.dims) / 2;
   y      = VIDEO_POS_Y(bottom.pos) + (int)VIDEO_SCALE_H(bottom.dims) / 2;
   CHECK(video_driver_get_viewport_info(&vp));
   pos = oob;
   CHECK(video_driver_translate_coord_viewport(&vp, x, y, &pos,
            &screen_pos, true));
   CHECK(pos != oob);
   screens[1].flags = RETRO_VIDEO_SCREEN_FLAG_NO_INPUT;
   CHECK(video_driver_set_views(&map));
   window_test_repeat();
   CHECK(window_test_seen_views.no_input == 0x2u);
   pos = 0;
   CHECK(video_driver_translate_coord_viewport(&vp, x, y, &pos,
            &screen_pos, true));
   CHECK(pos == oob);
   null_refresh_end();
}

/* A core's HIDDEN sent with a NULL refresh leaves its screen out */
static void test_null_refresh_hidden(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   null_refresh_begin(&map, views, screens);
   screens[1].show = RETRO_VIDEO_SCREEN_SHOW_HIDDEN;
   CHECK(video_driver_set_views(&map));
   window_test_repeat();
   CHECK(window_test_seen_placed == 1);
   CHECK(window_test_seen_layout.placements[0].view == 0);
   CHECK(window_test_seen_views.left_out == 0x2u);
   null_refresh_end();
}

/* A core's BLANK sent with a NULL refresh draws its screen black */
static void test_null_refresh_blank(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   null_refresh_begin(&map, views, screens);
   screens[1].state = RETRO_VIDEO_SCREEN_STATE_BLANK;
   CHECK(video_driver_set_views(&map));
   window_test_repeat();
   CHECK(window_test_seen_placed == 2);
   CHECK(window_test_seen_layout.placements[1].view == 1);
   CHECK(window_test_seen_layout.placements[1].flags
         == VIDEO_VIEWS_PLACEMENT_BLANK);
   CHECK(window_test_seen_views.blank == 0x2u);
   null_refresh_end();
}

/* A screen shown on a NULL refresh had no pixels in the frame repeated:
 * black until a frame with data */
static void test_null_refresh_shown_blank(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   unsigned i;
   null_refresh_begin(&map, views, screens);
   screens[1].show = RETRO_VIDEO_SCREEN_SHOW_HIDDEN;
   CHECK(video_driver_set_views(&map));
   window_test_run();
   CHECK(window_test_seen_placed == 1);
   screens[1].show = RETRO_VIDEO_SCREEN_SHOW_SHOWN;
   CHECK(video_driver_set_views(&map));
   for (i = 0; i < 2; i++)
   {
      window_test_repeat();
      CHECK(window_test_seen_placed == 2);
      CHECK(window_test_seen_layout.placements[1].view == 1);
      CHECK(window_test_seen_layout.placements[1].flags
            == VIDEO_VIEWS_PLACEMENT_BLANK);
      CHECK(window_test_seen_views.blank == 0x2u);
   }
   window_test_run();
   CHECK(window_test_seen_placed == 2);
   CHECK(!window_test_seen_layout.placements[1].flags);
   CHECK(!window_test_seen_views.blank);
   null_refresh_end();
}

/* The user's Over set before a NULL refresh draws the inset on it, with
 * the pixels the repeated frame drew it with */
static void test_null_refresh_inset(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   settings_t *settings = config_get_ptr();
   null_refresh_begin(&map, views, screens);
   strlcpy(settings->arrays.video_screen_display[1], "over:1",
         sizeof(settings->arrays.video_screen_display[1]));
   window_test_repeat();
   CHECK(screens_test_inset());
   CHECK(window_test_seen_views.over == 0x2u);
   CHECK(!window_test_seen_views.blank);
   settings->arrays.video_screen_display[1][0] = '\0';
   null_refresh_end();
}

/* A screen in its own window was drawn: a NULL refresh keeps it */
static void test_null_refresh_own_window(void)
{
   window_test_begin();
   window_test_run();
   CHECK(window_test_seen.plan.separate_mask == 2u);
   CHECK(window_test_seen_placed == 1);
   window_test_repeat();
   CHECK(window_test_seen.plan.separate_mask == 2u);
   CHECK(!window_test_seen.core.blank);
   CHECK(!video_state_get_ptr()->views_core.blank);
   window_test_end();
}

/* A map whose rectangles changed waits for a frame with data */
static void test_null_refresh_views_changed(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   static video_views_layout_t drawn;
   struct retro_video_views map;
   null_refresh_begin(&map, views, screens);
   drawn = window_test_seen_layout;
   views[0].width   = views[1].width = 4;
   screens[1].show  = RETRO_VIDEO_SCREEN_SHOW_HIDDEN;
   screens[1].flags = RETRO_VIDEO_SCREEN_FLAG_NO_INPUT;
   CHECK(video_driver_set_views(&map));
   window_test_repeat();
   CHECK(window_test_seen_placed == 2);
   CHECK(!memcmp(window_test_seen_layout.placements, drawn.placements,
         2 * sizeof(drawn.placements[0])));
   CHECK(!window_test_seen_views.left_out);
   CHECK(!window_test_seen_views.no_input);
   CHECK(window_test_seen_views.views[1].width == 8);
   window_test_run();
   CHECK(window_test_seen_placed == 1);
   CHECK(window_test_seen_views.left_out == 0x2u);
   CHECK(window_test_seen_views.no_input == 0x2u);
   null_refresh_end();
}

/* Writes go to the global settings until a views core runs, then to
 * its store; clearing an entry brings the global value back */
static void test_screens_writes_per_core(void)
{
   video_screen_values_t values, got;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   const unsigned display         =
      VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY);
   memset(&values, 0, sizeof(values));
   video_driver_clear_views();
   screens_test_core();
   strlcpy(values.display, VIDEO_WINDOW_DISPLAY_OFF, sizeof(values.display));
   settings->flags &= ~SETTINGS_FLG_MODIFIED;
   video_driver_screen_set(1, display, &values);
   CHECK(string_is_equal(settings->arrays.video_screen_display[1],
            VIDEO_WINDOW_DISPLAY_OFF));
   CHECK(settings->flags & SETTINGS_FLG_MODIFIED);
   CHECK(!video_st->screen_prefs.in_use && !video_st->screen_prefs.set[1]);
   window_test_views();
   CHECK(video_st->screen_prefs.in_use);
   values.display[0] = '\0';
   settings->flags  &= ~SETTINGS_FLG_MODIFIED;
   video_driver_screen_set(1, display, &values);
   CHECK(string_is_equal(settings->arrays.video_screen_display[1],
            VIDEO_WINDOW_DISPLAY_OFF));
   CHECK(!(settings->flags & SETTINGS_FLG_MODIFIED));
   CHECK(video_driver_screen_get(1, &got) == 0);
   CHECK(!*got.display);
   CHECK(video_st->screen_prefs.set[1] == display);
   CHECK(video_st->screen_prefs.dirty);
   video_driver_screen_set(1, display, NULL);
   CHECK(!video_st->screen_prefs.set[1]);
   CHECK(video_driver_screen_get(1, &got) == 0);
   CHECK(string_is_equal(got.display, VIDEO_WINDOW_DISPLAY_OFF));
   CHECK(!(settings->flags & SETTINGS_FLG_MODIFIED));
   settings->arrays.video_screen_display[1][0] = '\0';
   video_driver_clear_views();
   screens_test_core_done();
}

/* Default for a views core's Corner, Size or Opacity clears its entry,
 * so the global value shows through; with none running it is the
 * global 0 */
static void test_screen_set_default_clears(void)
{
   video_screen_values_t values, got;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   const unsigned corner          =
      VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_CORNER);
   const unsigned size            =
      VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SIZE);
   video_driver_clear_views();
   screens_test_core();
   video_st->screen_prefs.in_use        = true;
   settings->uints.video_screen_size[1] = 30;
   memset(&values, 0, sizeof(values));
   values.corner = 2;
   values.size   = 60;
   video_driver_screen_set(1, corner | size, &values);
   CHECK(video_st->screen_prefs.set[1] == (corner | size));
   video_driver_screen_get(1, &got);
   CHECK(got.size == 60);
   values.size = 0;
   video_driver_screen_set(1, size, &values);
   CHECK(video_st->screen_prefs.set[1] == corner);
   video_driver_screen_get(1, &got);
   CHECK(got.size == 30 && got.corner == 2);
   CHECK(settings->uints.video_screen_size[1] == 30);
   video_st->screen_prefs.in_use = false;
   video_driver_screen_set(1, size, &values);
   CHECK(settings->uints.video_screen_size[1] == 0);
   screens_test_core_done();
}

/* A core's Hidden is Display's default, and says so */
static void test_screens_core_default_bits(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   video_screen_values_t got;
   screens_test_core();
   screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_HIDDEN,
         RETRO_VIDEO_SCREEN_STATE_ACTIVE);
   CHECK(video_driver_set_views(&map));
   CHECK(video_driver_screen_get(1, &got)
         == (  VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY)
             | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SIZE)
             | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_FILTER)
             | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_INTEGER)));
   CHECK(string_is_equal(got.display, VIDEO_WINDOW_DISPLAY_OFF));
   CHECK(got.size == 50);
   CHECK(video_driver_screen_get(0, &got) == 0);
   CHECK(!*got.display);
   video_driver_clear_views();
   screens_test_core_done();
}

static void screens_file_path(const char *name, char *path, size_t len)
{
   char dir[2048];
   char file_name[256];
   fill_pathname_join(dir, screens_config_dir, name, sizeof(dir));
   strlcpy(file_name, name, sizeof(file_name));
   strlcat(file_name, ".screens.cfg", sizeof(file_name));
   fill_pathname_join(path, dir, file_name, len);
}

/* $CONFIG pointed at screens_config_dir, @name's file not there */
static void screens_file_begin(const char *name, char *path, size_t len)
{
   settings_t *settings = config_get_ptr();
   strlcpy(screens_kept_config_dir, settings->paths.directory_menu_config,
         sizeof(screens_kept_config_dir));
   strlcpy(settings->paths.directory_menu_config, screens_config_dir,
         sizeof(settings->paths.directory_menu_config));
   path_mkdir(screens_config_dir);
   screens_file_path(name, path, len);
   filestream_delete(path);
}

static void screens_file_end(void)
{
   settings_t *settings = config_get_ptr();
   strlcpy(settings->paths.directory_menu_config, screens_kept_config_dir,
         sizeof(settings->paths.directory_menu_config));
}

static void screens_file_write(const char *path, const char *text)
{
   char dir[2048];
   fill_pathname_basedir(dir, path, sizeof(dir));
   path_mkdir(dir);
   write_config(path, text);
}

/* The file's video_screenN keys */
static unsigned screens_file_keys(config_file_t *conf)
{
   unsigned keys = 0;
   const struct config_entry_list *entry;
   for (entry = conf->entries; entry; entry = entry->next)
      if (     string_starts_with(entry->key, "video_screen")
            && !string_starts_with(entry->key, "video_screen_"))
         keys++;
   return keys;
}

/* The file's layout keys */
static unsigned screens_file_layout_keys(config_file_t *conf)
{
   unsigned keys = 0;
   const struct config_entry_list *entry;
   for (entry = conf->entries; entry; entry = entry->next)
      if (string_starts_with(entry->key, "video_screen_"))
         keys++;
   return keys;
}

/* The file's keys of the displays' own layouts */
static unsigned screens_file_display_keys(config_file_t *conf)
{
   unsigned keys = 0;
   const struct config_entry_list *entry;
   for (entry = conf->entries; entry; entry = entry->next)
      if (string_starts_with(entry->key, "video_layout_display"))
         keys++;
   return keys;
}

/* Whether @path still holds @text, as the test wrote it */
static bool screens_file_holds(const char *path, const char *text)
{
   void *buf    = NULL;
   int64_t len  = 0;
   bool same    = false;
   if (filestream_read_file(path, &buf, &len))
      same = len == (int64_t)strlen(text) && !memcmp(buf, text, (size_t)len);
   free(buf);
   return same;
}

/* A core's choices to its own file and back */
static void test_screen_prefs_file_roundtrip(void)
{
   static video_screen_prefs_t prefs, got;
   video_screen_values_t values;
   config_file_t *conf;
   char path[PATH_MAX_LENGTH];
   char text[64];
   int pos         = 0;
   float scale     = 0.0f;
   bool flag       = false;
   unsigned i;
   screens_file_begin("video_views test", path, sizeof(path));
   memset(&prefs, 0, sizeof(prefs));
   memset(&values, 0, sizeof(values));
   prefs.core_loaded = prefs.in_use = true;
   strlcpy(values.display, VIDEO_WINDOW_DISPLAY_OFF, sizeof(values.display));
   video_screen_prefs_set(&prefs, 1,
         VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY), &values);
   values.window_pos     = VIDEO_POS_PACK(10, 20);
   values.window_pos_set = true;
   values.xr.scale       = 2.0f;
   video_screen_prefs_set(&prefs, 2,
           VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_X)
         | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_Y)
         | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_POS_SET)
         | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_XR_SCALE), &values);
   values.xr.visible = false;
   video_screen_prefs_set(&prefs, 0,
         VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_XR_VISIBLE), &values);
   CHECK(prefs.dirty);
   CHECK(config_save_video_screen_prefs("video_views test", &prefs, NULL));
   CHECK(!prefs.dirty);
   conf = config_file_new_from_path_to_string(path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(screens_file_keys(conf) == 6);
      CHECK(!screens_file_layout_keys(conf));
      CHECK(config_get_array(conf, "video_screen2_display", text, sizeof(text)));
      CHECK(string_is_equal(text, VIDEO_WINDOW_DISPLAY_OFF));
      CHECK(config_get_int(conf, "video_screen3_window_x", &pos) && pos == 10);
      CHECK(config_get_int(conf, "video_screen3_window_y", &pos) && pos == 20);
      CHECK(config_get_bool(conf, "video_screen3_window_pos_set", &flag) && flag);
      CHECK(config_get_float(conf, "video_screen3_xr_scale", &scale) && scale == 2.0f);
      CHECK(config_get_bool(conf, "video_screen1_xr_visible", &flag) && !flag);
      config_file_free(conf);
   }
   memset(&got, 0, sizeof(got));
   CHECK(config_load_video_screen_prefs("video_views test", &got, NULL));
   CHECK(got.in_use && !got.dirty);
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      CHECK(got.set[i] == prefs.set[i]);
   CHECK(string_is_equal(got.values[1].display, VIDEO_WINDOW_DISPLAY_OFF));
   CHECK(got.values[2].window_pos == VIDEO_POS_PACK(10, 20));
   CHECK(got.values[2].window_pos_set);
   CHECK(got.values[2].xr.scale == 2.0f);
   CHECK(!got.values[0].xr.visible);
   screens_file_end();
}

/* One core's choice is not another's */
static void test_screen_prefs_two_cores(void)
{
   static video_screen_prefs_t prefs;
   video_screen_values_t values;
   char path[PATH_MAX_LENGTH];
   unsigned i;
   screens_file_begin("Core A", path, sizeof(path));
   screens_file_path("Core B", path, sizeof(path));
   filestream_delete(path);
   memset(&prefs, 0, sizeof(prefs));
   memset(&values, 0, sizeof(values));
   prefs.core_loaded = prefs.in_use = true;
   strlcpy(values.display, VIDEO_WINDOW_DISPLAY_OFF, sizeof(values.display));
   video_screen_prefs_set(&prefs, 1,
         VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY), &values);
   CHECK(config_save_video_screen_prefs("Core A", &prefs, NULL));
   memset(&prefs, 0, sizeof(prefs));
   CHECK(!config_load_video_screen_prefs("Core B", &prefs, NULL));
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      CHECK(!prefs.set[i]);
   CHECK(!prefs.in_use && !prefs.dirty);
   CHECK(!config_save_video_screen_prefs("Core B", &prefs, NULL));
   CHECK(!path_is_valid(path));
   memset(&prefs, 0, sizeof(prefs));
   CHECK(config_load_video_screen_prefs("Core A", &prefs, NULL));
   CHECK(prefs.set[1] == VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY));
   CHECK(string_is_equal(prefs.values[1].display, VIDEO_WINDOW_DISPLAY_OFF));
   screens_file_end();
}

/* Nothing changed, nothing written */
static void test_screen_prefs_clean_not_written(void)
{
   static const char sentinel[] = "# sentinel\n";
   static video_screen_prefs_t prefs;
   char path[PATH_MAX_LENGTH];
   screens_file_begin("video_views test", path, sizeof(path));
   memset(&prefs, 0, sizeof(prefs));
   CHECK(!config_load_video_screen_prefs("video_views test", &prefs, NULL));
   config_save_video_screen_prefs("video_views test", &prefs, NULL);
   CHECK(!path_is_valid(path));
   screens_file_write(path, "video_screen2_display = \"off\"\n");
   memset(&prefs, 0, sizeof(prefs));
   CHECK(config_load_video_screen_prefs("video_views test", &prefs, NULL));
   write_config(path, sentinel);
   config_save_video_screen_prefs("video_views test", &prefs, NULL);
   CHECK(screens_file_holds(path, sentinel));
   screens_file_end();
}

/* With every entry cleared the file goes */
static void test_screen_prefs_all_unset_removes(void)
{
   static video_screen_prefs_t prefs;
   char path[PATH_MAX_LENGTH];
   unsigned i;
   screens_file_begin("video_views test", path, sizeof(path));
   screens_file_write(path,
         "video_screen1_xr_scale = \"2\"\n"
         "video_screen2_display = \"off\"\n");
   memset(&prefs, 0, sizeof(prefs));
   CHECK(config_load_video_screen_prefs("video_views test", &prefs, NULL));
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      video_screen_prefs_set(&prefs, i, prefs.set[i], NULL);
   CHECK(prefs.dirty);
   CHECK(config_save_video_screen_prefs("video_views test", &prefs, NULL));
   CHECK(!prefs.dirty);
   CHECK(!path_is_valid(path));
   screens_file_end();
}

/* A layout store of each setting off its default */
static void screens_layout_values(video_layout_values_t *values)
{
   memset(values, 0, sizeof(*values));
   values->layout         = VIDEO_SCREEN_LAYOUT_HYBRID;
   values->swap           = true;
   values->ratio          = 2.5f;
   values->gap            = 12;
   values->small_position = VIDEO_SMALL_POSITION_LEFT_BOTTOM;
   values->small_size     = 65;
}

static bool screens_layout_is(const video_layout_values_t *a,
      const video_layout_values_t *b)
{
   return     a->layout         == b->layout
           && a->swap           == b->swap
           && a->ratio          == b->ratio
           && a->gap            == b->gap
           && a->small_position == b->small_position
           && a->small_size     == b->small_size;
}

/* @name's own layout at @slot */
static void screens_layout_display(video_layout_set_t *set, int slot,
      const char *name, unsigned bits, const video_layout_values_t *values)
{
   strlcpy(set->display[slot].name, name, sizeof(set->display[slot].name));
   video_layout_set_put(set, slot, bits, values);
}

/* A core's layout choices to its file under the global keys and back;
 * a setting it leaves alone has no key */
static void test_layout_prefs_file(void)
{
   static const char *const keys[VIDEO_LAYOUT_PREF_COUNT][2] = {
      { "video_screen_layout",         "4" },
      { "video_screen_swap",           "true" },
      { "video_screen_ratio",          "2.500000" },
      { "video_screen_gap",            "12" },
      { "video_screen_small_position", "5" },
      { "video_screen_small_size",     "65" }
   };
   static video_screen_prefs_t prefs, got;
   const unsigned all = VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_COUNT) - 1;
   video_layout_values_t values;
   config_file_t *conf;
   char path[PATH_MAX_LENGTH];
   char text[64];
   unsigned i;
   screens_file_begin("video_views test", path, sizeof(path));
   screens_layout_values(&values);
   memset(&prefs, 0, sizeof(prefs));
   prefs.core_loaded = prefs.in_use = true;
   video_layout_set_put(&prefs.layouts, -1, all, &values);
   CHECK(config_save_video_screen_prefs("video_views test", &prefs, NULL));
   CHECK(!prefs.dirty);
   conf = config_file_new_from_path_to_string(path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(screens_file_layout_keys(conf) == VIDEO_LAYOUT_PREF_COUNT);
      CHECK(!screens_file_keys(conf));
      for (i = 0; i < VIDEO_LAYOUT_PREF_COUNT; i++)
         CHECK(config_get_array(conf, keys[i][0], text, sizeof(text))
               && string_is_equal(text, keys[i][1]));
      config_file_free(conf);
   }
   memset(&got, 0, sizeof(got));
   CHECK(config_load_video_screen_prefs("video_views test", &got, NULL));
   CHECK(!got.in_use && got.layouts_in_use && !got.dirty);
   CHECK(got.layouts.set == all);
   CHECK(screens_layout_is(&got.layouts.values, &values));

   video_layout_set_put(&prefs.layouts, -1,
         all & ~VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_GAP), NULL);
   CHECK(config_save_video_screen_prefs("video_views test", &prefs, NULL));
   conf = config_file_new_from_path_to_string(path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(screens_file_layout_keys(conf) == 1);
      CHECK(config_get_entry(conf, "video_screen_gap") != NULL);
      config_file_free(conf);
   }
   video_layout_set_put(&prefs.layouts, -1, all, NULL);
   CHECK(config_save_video_screen_prefs("video_views test", &prefs, NULL));
   CHECK(!path_is_valid(path));
   screens_file_end();
}

/* Out of range entries are left unset, a good one beside them kept */
static void test_layout_prefs_bad_values(void)
{
   static video_screen_prefs_t prefs;
   char path[PATH_MAX_LENGTH];
   screens_file_begin("video_views test", path, sizeof(path));
   screens_file_write(path,
         "video_screen_layout = \"9\"\n"
         "video_screen_ratio = \"0\"\n"
         "video_screen_gap = \"9999\"\n"
         "video_screen_small_position = \"8\"\n"
         "video_screen_small_size = \"-5\"\n"
         "video_screen_swap = \"true\"\n");
   memset(&prefs, 0, sizeof(prefs));
   CHECK(config_load_video_screen_prefs("video_views test", &prefs, NULL));
   CHECK(prefs.layouts.set == VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_SWAP));
   CHECK(prefs.layouts.values.swap);
   CHECK(!prefs.dirty);
   screens_file_end();
}

/* Each value a display's own if set, else the default's, else the global
 * one */
static void test_layout_set_resolve(void)
{
   static video_layout_set_t set;
   const unsigned all  = VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_COUNT) - 1;
   const unsigned swap = VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_SWAP);
   video_layout_values_t global, values, own, want, got;
   unsigned p;
   screens_layout_values(&values);
   global.layout         = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
   global.swap           = false;
   global.ratio          = 2.0f;
   global.gap            = 4;
   global.small_position = VIDEO_SMALL_POSITION_RIGHT;
   global.small_size     = 100;
   own.layout            = VIDEO_SCREEN_LAYOUT_SINGLE;
   own.swap              = false;
   own.ratio             = 4.0f;
   own.gap               = 30;
   own.small_position    = VIDEO_SMALL_POSITION_ABOVE;
   own.small_size        = 80;
   memset(&set, 0, sizeof(set));
   video_layout_set_resolve(NULL, 2, &global, &got);
   CHECK(screens_layout_is(&got, &global));
   video_layout_set_resolve(&set, 2, &global, &got);
   CHECK(screens_layout_is(&got, &global));
   for (p = 0; p < VIDEO_LAYOUT_PREF_COUNT; p++)
   {
      memset(&set, 0, sizeof(set));
      video_layout_set_put(&set, 2, VIDEO_LAYOUT_PREF_BIT(p), &own);
      want = global;
      if (p != VIDEO_LAYOUT_PREF_SWAP)
         video_layout_prefs_take(&want, &own, p);
      video_layout_set_resolve(&set, 2, &global, &got);
      CHECK(screens_layout_is(&got, &want));
      /* The default's own, which slot 2's stays over */
      video_layout_set_put(&set, -1, VIDEO_LAYOUT_PREF_BIT(p), &values);
      if (p == VIDEO_LAYOUT_PREF_SWAP)
         want.swap = values.swap;
      video_layout_set_resolve(&set, 2, &global, &got);
      CHECK(screens_layout_is(&got, &want));
      want = global;
      video_layout_prefs_take(&want, &values, p);
      video_layout_set_resolve(&set, -1, &global, &got);
      CHECK(screens_layout_is(&got, &want));
      video_layout_set_resolve(&set, 3, &global, &got);
      CHECK(screens_layout_is(&got, &want));
   }

   /* Only a Gap of its own: the rest from the default, in place too */
   memset(&set, 0, sizeof(set));
   video_layout_set_put(&set, -1, all, &values);
   video_layout_set_put(&set, 2,
         VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_GAP), &own);
   want     = values;
   want.gap = own.gap;
   got      = global;
   video_layout_set_resolve(&set, 2, &got, &got);
   CHECK(screens_layout_is(&got, &want));

   /* Swap is the default's, whatever a slot holds */
   set.display[2].values.swap = true;
   set.display[2].set        |= swap;
   video_layout_set_put(&set, -1, swap, &own);
   video_layout_set_resolve(&set, 2, &global, &got);
   CHECK(!got.swap);
}

/* What a write changes, and that only a change marks the set */
static void test_layout_set_put(void)
{
   static video_layout_set_t set;
   const unsigned all  = VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_COUNT) - 1;
   const unsigned swap = VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_SWAP);
   const unsigned gap  = VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_GAP);
   video_layout_values_t values;
   screens_layout_values(&values);
   memset(&set, 0, sizeof(set));
   screens_layout_display(&set, 2, "DP Screen", all, &values);
   CHECK(set.dirty && !set.set);
   CHECK(set.display[2].set == VIDEO_LAYOUT_DISPLAY_PREFS);
   CHECK(!set.display[2].values.swap);
   CHECK(set.display[2].values.small_size == values.small_size);
   set.dirty = false;
   video_layout_set_put(&set, 2, all, &values);
   video_layout_set_put(&set, 2, swap, &values);
   video_layout_set_put(&set, 2, swap, NULL);
   video_layout_set_put(&set, VIDEO_LAYOUT_DISPLAYS_MAX, all, &values);
   CHECK(!set.dirty && !set.set);
   values.gap++;
   video_layout_set_put(&set, 2, gap, &values);
   CHECK(set.dirty && set.display[2].values.gap == values.gap);
   set.dirty = false;
   video_layout_set_put(&set, 2, gap, NULL);
   CHECK(set.dirty);
   CHECK(set.display[2].set == (VIDEO_LAYOUT_DISPLAY_PREFS & ~gap));
   set.dirty = false;
   video_layout_set_put(&set, 2, gap, NULL);
   CHECK(!set.dirty);

   screens_layout_display(&set, 3, "Built-in Screen", gap, &values);
   set.dirty = false;
   video_layout_set_free(&set, 4);
   video_layout_set_free(&set, -1);
   video_layout_set_free(&set, VIDEO_LAYOUT_DISPLAYS_MAX);
   CHECK(!set.dirty);
   video_layout_set_free(&set, 2);
   CHECK(set.dirty && !*set.display[2].name && !set.display[2].set);
   CHECK(string_is_equal(set.display[3].name, "Built-in Screen"));
   CHECK(set.display[3].set == gap);
}

/* The displays' own layouts to the core's file and back, each under its
 * slot's number, beside the default and the screens' choices */
static void test_layout_displays_file(void)
{
   static const char *const keys[][2] = {
      { "video_layout_display1_name",           "DP Screen" },
      { "video_layout_display1_layout",         "4" },
      { "video_layout_display1_ratio",          "3.000000" },
      { "video_layout_display1_gap",            "16" },
      { "video_layout_display1_small_position", "4" },
      { "video_layout_display1_small_size",     "75" },
      { "video_layout_display2_name",           "Built-in Screen" },
      { "video_layout_display2_layout",         "5" }
   };
   static video_screen_prefs_t prefs, got;
   const unsigned all    = VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_COUNT) - 1;
   const unsigned layout = VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_LAYOUT);
   const video_layout_display_t *slot;
   video_layout_values_t values, dp, single;
   video_screen_values_t screen;
   config_file_t *conf;
   char path[PATH_MAX_LENGTH];
   char text[64];
   unsigned i;
   screens_file_begin("video_views test", path, sizeof(path));
   screens_layout_values(&values);
   memset(&dp, 0, sizeof(dp));
   dp.layout         = VIDEO_SCREEN_LAYOUT_HYBRID;
   dp.ratio          = 3.0f;
   dp.gap            = 16;
   dp.small_position = VIDEO_SMALL_POSITION_LEFT;
   dp.small_size     = 75;
   memset(&single, 0, sizeof(single));
   single.layout     = VIDEO_SCREEN_LAYOUT_SINGLE;
   memset(&prefs, 0, sizeof(prefs));
   prefs.core_loaded = prefs.in_use = true;
   video_layout_set_put(&prefs.layouts, -1, all, &values);
   screens_layout_display(&prefs.layouts, 0, "DP Screen", all, &dp);
   screens_layout_display(&prefs.layouts, 1, "Built-in Screen", layout,
         &single);
   CHECK(prefs.layouts.dirty && !prefs.dirty);
   CHECK(config_save_video_screen_prefs("video_views test", &prefs, NULL));
   CHECK(!prefs.layouts.dirty && !prefs.dirty);
   CHECK(!config_save_video_screen_prefs("video_views test", &prefs, NULL));
   conf = config_file_new_from_path_to_string(path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(screens_file_layout_keys(conf) == VIDEO_LAYOUT_PREF_COUNT);
      CHECK(screens_file_display_keys(conf) == ARRAY_SIZE(keys));
      for (i = 0; i < ARRAY_SIZE(keys); i++)
         CHECK(config_get_array(conf, keys[i][0], text, sizeof(text))
               && string_is_equal(text, keys[i][1]));
      config_file_free(conf);
   }
   memset(&got, 0, sizeof(got));
   CHECK(config_load_video_screen_prefs("video_views test", &got, NULL));
   CHECK(!got.in_use && got.layouts_in_use);
   CHECK(!got.dirty && !got.layouts.dirty);
   CHECK(got.layouts.set == all);
   CHECK(screens_layout_is(&got.layouts.values, &values));
   slot = got.layouts.display;
   CHECK(string_is_equal(slot[0].name, "DP Screen"));
   CHECK(slot[0].set == VIDEO_LAYOUT_DISPLAY_PREFS);
   CHECK(screens_layout_is(&slot[0].values, &dp));
   CHECK(string_is_equal(slot[1].name, "Built-in Screen"));
   CHECK(slot[1].set == layout);
   CHECK(slot[1].values.layout == VIDEO_SCREEN_LAYOUT_SINGLE);
   for (i = 2; i < VIDEO_LAYOUT_DISPLAYS_MAX; i++)
      CHECK(!*slot[i].name && !slot[i].set);

   /* A screen's choice alone changed: the layouts are written with it */
   memset(&screen, 0, sizeof(screen));
   screen.size = 50;
   video_screen_prefs_set(&got, 1,
         VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SIZE), &screen);
   CHECK(got.dirty && !got.layouts.dirty);
   CHECK(config_save_video_screen_prefs("video_views test", &got, NULL));
   CHECK(!got.dirty);
   conf = config_file_new_from_path_to_string(path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(screens_file_keys(conf) != 0);
      CHECK(screens_file_layout_keys(conf) == VIDEO_LAYOUT_PREF_COUNT);
      CHECK(screens_file_display_keys(conf) == ARRAY_SIZE(keys));
      for (i = 0; i < ARRAY_SIZE(keys); i++)
         CHECK(config_get_array(conf, keys[i][0], text, sizeof(text))
               && string_is_equal(text, keys[i][1]));
      config_file_free(conf);
   }
   /* The first slot freed, the second keeps its number, and alone keeps
    * the file */
   video_layout_set_free(&got.layouts, 0);
   video_layout_set_put(&got.layouts, -1, all, NULL);
   video_screen_prefs_set(&got, 1, got.set[1], NULL);
   CHECK(config_save_video_screen_prefs("video_views test", &got, NULL));
   CHECK(!got.dirty && !got.layouts.dirty);
   conf = config_file_new_from_path_to_string(path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(!screens_file_layout_keys(conf) && !screens_file_keys(conf));
      CHECK(screens_file_display_keys(conf) == 2);
      CHECK(config_get_entry(conf, keys[6][0]) != NULL);
      CHECK(config_get_entry(conf, keys[7][0]) != NULL);
      config_file_free(conf);
   }
   video_layout_set_free(&got.layouts, 1);
   CHECK(config_save_video_screen_prefs("video_views test", &got, NULL));
   CHECK(!path_is_valid(path));

   /* A directory where the file goes: not written, so still to write */
   screens_file_path("video_views blocked", path, sizeof(path));
   path_mkdir(path);
   prefs.dirty = prefs.layouts.dirty = true;
   CHECK(!config_save_video_screen_prefs("video_views blocked", &prefs,
            NULL));
   CHECK(prefs.dirty && prefs.layouts.dirty);
   screens_file_end();
}

/* Each bad entry goes alone; a slot goes with its name, or with its last
 * value */
static void test_layout_displays_file_bad(void)
{
   static video_screen_prefs_t prefs;
   static char text[2048];
   const unsigned layout = VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_LAYOUT);
   const video_layout_display_t *slot = prefs.layouts.display;
   char path[PATH_MAX_LENGTH];
   char name[VIDEO_WINDOW_DISPLAY_NAME_SIZE + 1];
   screens_file_begin("video_views test", path, sizeof(path));
   strlcpy(text,
         "video_screen_gap = \"8\"\n"
         "video_layout_display1_name = \"DP Screen\"\n"
         "video_layout_display1_layout = \"9\"\n"
         "video_layout_display1_gap = \"16\"\n"
         "video_layout_display2_name = \"Built-in Screen\"\n"
         "video_layout_display2_layout = \"5\"\n"
         "video_layout_display2_ratio = \"0\"\n"
         "video_layout_display3_layout = \"3\"\n"
         "video_layout_display4_name = \"DP Screen\"\n"
         "video_layout_display4_layout = \"3\"\n", sizeof(text));
   strlcat(text,
         "video_layout_display5_layout = \"3\"\n"
         "video_layout_display6_name = \"HDMI\"\n"
         "video_layout_display6_layout = \"9\"\n"
         "video_layout_display6_swap = \"true\"\n"
         "video_layout_display7_layout = \"3\"\n"
         "video_layout_display8_name = \"Last\"\n"
         "video_layout_display8_small_size = \"50\"\n", sizeof(text));
   /* As long as a key gets, and longer than any */
   memset(name, 'a', sizeof(name));
   name[0]                = 'b';
   name[sizeof(name) - 1] = '\0';
   strlcat(text, "video_layout_display7_name = \"", sizeof(text));
   strlcat(text, name, sizeof(text));
   name[0]                = 'a';
   name[sizeof(name) - 2] = '\0';
   strlcat(text, "\"\nvideo_layout_display5_name = \"", sizeof(text));
   strlcat(text, name, sizeof(text));
   strlcat(text, "\"\n", sizeof(text));
   screens_file_write(path, text);
   memset(&prefs, 0, sizeof(prefs));
   CHECK(config_load_video_screen_prefs("video_views test", &prefs, NULL));
   CHECK(!prefs.dirty && !prefs.layouts.dirty);
   CHECK(prefs.layouts.set == VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_GAP));
   CHECK(prefs.layouts.values.gap == 8);
   CHECK(string_is_equal(slot[0].name, "DP Screen"));
   CHECK(slot[0].set == VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_GAP));
   CHECK(slot[0].values.gap == 16);
   CHECK(string_is_equal(slot[1].name, "Built-in Screen"));
   CHECK(slot[1].set == layout);
   CHECK(slot[1].values.layout == VIDEO_SCREEN_LAYOUT_SINGLE);
   CHECK(!*slot[2].name && !slot[2].set);
   CHECK(!*slot[3].name && !slot[3].set);
   CHECK(strlen(name) == 63 && string_is_equal(slot[4].name, name));
   CHECK(slot[4].set == layout);
   CHECK(!*slot[5].name && !slot[5].set);
   CHECK(!*slot[6].name && !slot[6].set);
   CHECK(string_is_equal(slot[7].name, "Last"));
   CHECK(slot[7].set == VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_SMALL_SIZE));
   screens_file_end();
}

/* A file from before displays had layouts: its default and no slot, not
 * written until a change, and then the same text */
static void test_layout_file_pr1(void)
{
   static const char text[] =
      "video_screen2_size = \"50\"\n"
      "video_screen_gap = \"12\"\n"
      "video_screen_layout = \"4\"\n"
      "video_screen_ratio = \"2.500000\"\n"
      "video_screen_small_position = \"5\"\n"
      "video_screen_small_size = \"65\"\n"
      "video_screen_swap = \"true\"\n";
   static video_screen_prefs_t prefs;
   video_layout_values_t values;
   char path[PATH_MAX_LENGTH];
   unsigned i;
   screens_file_begin("video_views test", path, sizeof(path));
   screens_file_write(path, text);
   screens_layout_values(&values);
   memset(&prefs, 0, sizeof(prefs));
   CHECK(config_load_video_screen_prefs("video_views test", &prefs, NULL));
   CHECK(prefs.in_use && !prefs.dirty && !prefs.layouts.dirty);
   CHECK(prefs.layouts.set
         == VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_COUNT) - 1);
   CHECK(screens_layout_is(&prefs.layouts.values, &values));
   CHECK(prefs.set[1] == VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SIZE));
   for (i = 0; i < VIDEO_LAYOUT_DISPLAYS_MAX; i++)
      CHECK(!*prefs.layouts.display[i].name && !prefs.layouts.display[i].set);
   CHECK(!config_save_video_screen_prefs("video_views test", &prefs, NULL));
   CHECK(screens_file_holds(path, text));
   prefs.dirty = true;
   CHECK(config_save_video_screen_prefs("video_views test", &prefs, NULL));
   CHECK(screens_file_holds(path, text));
   screens_file_end();
}

/* The store as a load of @name's core leaves it, once it sent a map */
static void screens_layout_load(const char *name)
{
   video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   screens_test_core();
   strlcpy(prefs->library_name, name, sizeof(prefs->library_name));
   config_load_video_screen_prefs(prefs->library_name, prefs,
         screens_shaders());
   window_test_views();
   CHECK(prefs->in_use);
}

/* Core A's Hybrid is not core B's, which keeps the global Vertical */
static void test_layout_per_core(void)
{
   video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   settings_t *settings        = config_get_ptr();
   video_layout_values_t values;
   char path[PATH_MAX_LENGTH];
   load_fixture("");
   screens_file_begin("Core B", path, sizeof(path));
   screens_file_path("Core A", path, sizeof(path));
   filestream_delete(path);
   screens_layout_load("Core A");
   video_driver_screen_layout_get(NULL, &values);
   CHECK(values.layout == VIDEO_SCREEN_LAYOUT_VERTICAL);
   settings->flags &= ~SETTINGS_FLG_MODIFIED;
   values.layout    = VIDEO_SCREEN_LAYOUT_HYBRID;
   video_driver_screen_layout_set(NULL,
         VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_LAYOUT), &values);
   CHECK(settings->uints.video_screen_layout
         == VIDEO_SCREEN_LAYOUT_VERTICAL);
   CHECK(!(settings->flags & SETTINGS_FLG_MODIFIED));
   CHECK(config_save_video_screen_prefs(prefs->library_name, prefs, NULL));
   screens_layout_load("Core B");
   video_driver_screen_layout_get(NULL, &values);
   CHECK(values.layout == VIDEO_SCREEN_LAYOUT_VERTICAL);
   screens_layout_load("Core A");
   video_driver_screen_layout_get(NULL, &values);
   CHECK(values.layout == VIDEO_SCREEN_LAYOUT_HYBRID);
   /* Cleared, the global value shows */
   video_driver_screen_layout_set(NULL,
         VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_LAYOUT), NULL);
   video_driver_screen_layout_get(NULL, &values);
   CHECK(values.layout == VIDEO_SCREEN_LAYOUT_VERTICAL);
   video_driver_clear_views();
   screens_test_core_done();
   screens_file_end();
}

/* A global value out of range reads as its default, a core without one of
 * its own included; a good one beside it is kept */
static void test_layout_global_bad_values(void)
{
   static const struct
   {
      const char *text;
      unsigned pref;
   } bad[] = {
      { "video_screen_layout = \"9\"\n",         VIDEO_LAYOUT_PREF_LAYOUT },
      { "video_screen_ratio = \"0\"\n",          VIDEO_LAYOUT_PREF_RATIO },
      { "video_screen_gap = \"9999\"\n",         VIDEO_LAYOUT_PREF_GAP },
      { "video_screen_small_position = \"8\"\n",
         VIDEO_LAYOUT_PREF_SMALL_POSITION },
      { "video_screen_small_size = \"0\"\n",
         VIDEO_LAYOUT_PREF_SMALL_SIZE }
   };
   video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   settings_t *settings        = config_get_ptr();
   video_layout_values_t defaults, values, got;
   unsigned i;
   load_fixture("");
   screens_test_core();
   video_driver_screen_layout_get(NULL, &defaults);
   for (i = 0; i < ARRAY_SIZE(bad); i++)
   {
      load_fixture(bad[i].text);
      memset(&values, 0, sizeof(values));
      values.layout         = settings->uints.video_screen_layout;
      values.ratio          = settings->floats.video_screen_ratio;
      values.gap            = settings->uints.video_screen_gap;
      values.small_position = settings->uints.video_screen_small_position;
      values.small_size     = settings->uints.video_screen_small_size;
      CHECK(!video_layout_pref_valid(&values, bad[i].pref));
      settings->bools.video_screen_swap = true;
      for (prefs->in_use = false; ; prefs->in_use = true)
      {
         video_driver_screen_layout_get(NULL, &got);
         CHECK(got.swap);
         got.swap = false;
         CHECK(screens_layout_is(&got, &defaults));
         if (prefs->in_use)
            break;
      }
   }
   screens_test_core_done();
   load_fixture("");
}

/* With no views core a write is the global setting's, and a clear its
 * default */
static void test_layout_global(void)
{
   settings_t *settings = config_get_ptr();
   const unsigned all   = VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_COUNT) - 1;
   video_layout_values_t defaults, values, got;
   load_fixture("");
   screens_test_core();
   video_driver_screen_layout_get(NULL, &defaults);
   CHECK(defaults.layout == VIDEO_SCREEN_LAYOUT_VERTICAL);
   CHECK(!defaults.swap && defaults.ratio == 2.0f && !defaults.gap);
   CHECK(defaults.small_position == VIDEO_SMALL_POSITION_RIGHT);
   CHECK(defaults.small_size == 100);
   settings->flags &= ~SETTINGS_FLG_MODIFIED;
   screens_layout_values(&values);
   video_driver_screen_layout_set(NULL, all, &values);
   CHECK(settings->flags & SETTINGS_FLG_MODIFIED);
   CHECK(!video_state_get_ptr()->screen_prefs.layouts.set);
   CHECK(settings->uints.video_screen_layout == values.layout);
   CHECK(settings->bools.video_screen_swap);
   CHECK(settings->floats.video_screen_ratio == values.ratio);
   CHECK(settings->uints.video_screen_gap == values.gap);
   CHECK(settings->uints.video_screen_small_position
         == values.small_position);
   CHECK(settings->uints.video_screen_small_size == values.small_size);
   settings->flags &= ~SETTINGS_FLG_MODIFIED;
   video_driver_screen_layout_set(NULL, all, NULL);
   CHECK(settings->flags & SETTINGS_FLG_MODIFIED);
   video_driver_screen_layout_get(NULL, &got);
   CHECK(screens_layout_is(&got, &defaults));
   screens_test_core_done();
}

/* Auto keeps its number, so a saved one stays Auto */
static void test_layout_auto_kept(void)
{
   settings_t *settings = config_get_ptr();
   config_file_t *conf;
   unsigned value       = 0;
   load_fixture("video_screen_layout = \"2\"\n");
   CHECK(settings->uints.video_screen_layout == VIDEO_SCREEN_LAYOUT_AUTO);
   CHECK(config_save_file(saved_path));
   conf = config_file_new_from_path_to_string(saved_path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(config_get_uint(conf, "video_screen_layout", &value)
            && value == 2);
      config_file_free(conf);
   }
   load_fixture("");
}

/* Bad entries are left unset, good ones kept */
static void test_screen_prefs_invalid_entries(void)
{
   static video_screen_prefs_t prefs;
   video_screen_values_t global, out;
   char path[PATH_MAX_LENGTH];
   unsigned i;
   screens_file_begin("video_views test", path, sizeof(path));
   screens_file_write(path,
         "video_screen2_window_width = \"0\"\n"
         "video_screen9_display = \"off\"\n"
         "video_screen1_xr_scale = \"nan\"\n"
         "video_screen3_window_x = \"999999\"\n"
         "video_screen2_display = \"off\"\n"
         "video_screen4_window_width = \"320\"\n");
   memset(&prefs, 0, sizeof(prefs));
   CHECK(config_load_video_screen_prefs("video_views test", &prefs, NULL));
   CHECK(prefs.set[1] == VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY));
   CHECK(string_is_equal(prefs.values[1].display, VIDEO_WINDOW_DISPLAY_OFF));
   /* A width alone is kept, and resolves to an automatic size */
   CHECK(prefs.set[3] == VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_WIDTH));
   memset(&global, 0, sizeof(global));
   video_screen_prefs_resolve(&prefs, NULL, &global, 3, &out);
   CHECK(out.window_dims == 0);
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      if (i != 1 && i != 3)
         CHECK(!prefs.set[i]);
   CHECK(!prefs.dirty);
   screens_file_end();
}

/* Window entries survive a save, whatever the build */
static void test_screen_prefs_window_keys_kept(void)
{
   static video_screen_prefs_t prefs;
   video_screen_values_t values;
   config_file_t *conf;
   char path[PATH_MAX_LENGTH];
   unsigned size = 0;
   screens_file_begin("video_views test", path, sizeof(path));
   screens_file_write(path,
         "video_screen2_window_width = \"320\"\n"
         "video_screen2_window_height = \"240\"\n");
   memset(&prefs, 0, sizeof(prefs));
   memset(&values, 0, sizeof(values));
   CHECK(config_load_video_screen_prefs("video_views test", &prefs, NULL));
   strlcpy(values.display, VIDEO_WINDOW_DISPLAY_OFF, sizeof(values.display));
   video_screen_prefs_set(&prefs, 0,
         VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY), &values);
   CHECK(config_save_video_screen_prefs("video_views test", &prefs, NULL));
   conf = config_file_new_from_path_to_string(path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(screens_file_keys(conf) == 3);
      CHECK(config_get_uint(conf, "video_screen2_window_width", &size)
            && size == 320);
      CHECK(config_get_uint(conf, "video_screen2_window_height", &size)
            && size == 240);
      CHECK(config_get_entry(conf, "video_screen1_display") != NULL);
      config_file_free(conf);
   }
   screens_file_end();
}

/* Save Core Overrides leaves a views core's own choices out */
static void test_screen_prefs_not_in_override(void)
{
   static rarch_system_info_t system_info;
   settings_t *settings = config_get_ptr();
   video_screen_values_t values, got;
   video_layout_values_t layout;
   config_file_t *conf;
   char path[PATH_MAX_LENGTH];
   char text[64];
   unsigned gap         = 0;
   load_fixture("");
   screens_file_begin("video_views override", path, sizeof(path));
   memset(&system_info, 0, sizeof(system_info));
   system_info.info.library_name = "video_views override";
   memset(&values, 0, sizeof(values));
   screens_test_core();
   video_state_get_ptr()->screen_prefs.in_use = true;
   strlcpy(values.display, VIDEO_WINDOW_DISPLAY_OFF, sizeof(values.display));
   video_driver_screen_set(1,
         VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY), &values);
   video_driver_screen_get(1, &got);
   CHECK(string_is_equal(got.display, VIDEO_WINDOW_DISPLAY_OFF));
   screens_layout_values(&layout);
   video_driver_screen_layout_set(NULL,
         VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_LAYOUT), &layout);
   /* A global change is captured, the core's own is not */
   strlcpy(settings->arrays.video_screen_display[2], VIDEO_WINDOW_DISPLAY_OFF,
         sizeof(settings->arrays.video_screen_display[2]));
   settings->uints.video_screen_gap = 6;
   CHECK(config_save_overrides(OVERRIDE_CORE, &system_info, false, NULL) == 1);
   strlcpy(generated_path, path_get(RARCH_PATH_CONFIG_OVERRIDE),
         sizeof(generated_path));
   conf = config_file_new_from_path_to_string(generated_path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(screens_file_keys(conf) == 1);
      CHECK(config_get_array(conf, "video_screen3_display", text, sizeof(text)));
      CHECK(string_is_equal(text, VIDEO_WINDOW_DISPLAY_OFF));
      CHECK(config_get_uint(conf, "video_screen_gap", &gap) && gap == 6);
      CHECK(!config_get_entry(conf, "video_screen_layout"));
      config_file_free(conf);
   }
   CHECK(config_unload_override());
   filestream_delete(generated_path);
   screens_test_core_done();
   screens_file_end();
}

/* The file is the loaded core's, whatever the system info says later
 * (Load Core rewrites it while content is still loaded) */
static void test_screen_prefs_saved_for_loaded_core(void)
{
   static const char sentinel[] = "# sentinel\n";
   settings_t *settings        = config_get_ptr();
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   const char *kept_name       = runloop_st->system.info.library_name;
   bool kept_save_on_exit      = settings->bools.config_save_on_exit;
   video_screen_values_t values;
   char path[PATH_MAX_LENGTH];
   char text[64];
   config_file_t *conf;
   screens_file_begin("Core B", path, sizeof(path));
   screens_file_write(path, sentinel);
   screens_file_path("Core A", path, sizeof(path));
   filestream_delete(path);
   screens_test_core();
   strlcpy(prefs->library_name, "Core A", sizeof(prefs->library_name));
   prefs->in_use = true;
   memset(&values, 0, sizeof(values));
   strlcpy(values.display, VIDEO_WINDOW_DISPLAY_OFF, sizeof(values.display));
   video_driver_screen_set(1,
         VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY), &values);
   runloop_st->system.info.library_name   = "Core B";
   settings->bools.config_save_on_exit   = false;
   retroarch_save_for_suspend();
   CHECK(!prefs->dirty);
   conf = config_file_new_from_path_to_string(path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(config_get_array(conf, "video_screen2_display", text, sizeof(text)));
      CHECK(string_is_equal(text, VIDEO_WINDOW_DISPLAY_OFF));
      config_file_free(conf);
   }
   screens_file_path("Core B", path, sizeof(path));
   CHECK(screens_file_holds(path, sentinel));
   runloop_st->system.info.library_name = kept_name;
   settings->bools.config_save_on_exit  = kept_save_on_exit;
   screens_test_core_done();
   screens_file_end();
}

/* A core's Corner, Size and Opacity from its file, and back */
static void test_screen_prefs_inset_keys(void)
{
   video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   const unsigned inset        =
        VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_CORNER)
      | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SIZE)
      | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_OPACITY);
   video_screen_values_t values;
   config_file_t *conf;
   char path[PATH_MAX_LENGTH];
   unsigned value = 0;
   unsigned i;
   screens_file_begin("video_views inset", path, sizeof(path));
   screens_file_write(path,
         "video_screen2_corner = \"3\"\n"
         "video_screen2_size = \"40\"\n"
         "video_screen2_opacity = \"50\"\n");
   screens_test_core();
   strlcpy(prefs->library_name, "video_views inset",
         sizeof(prefs->library_name));
   CHECK(config_load_video_screen_prefs(prefs->library_name, prefs,
         screens_shaders()));
   CHECK(prefs->set[1] == inset);
   CHECK(prefs->values[1].corner == 3);
   CHECK(prefs->values[1].size == 40);
   CHECK(prefs->values[1].opacity == 50);
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      if (i != 1)
         CHECK(!prefs->set[i]);
   /* A Size change, then the unload's save */
   memset(&values, 0, sizeof(values));
   values.size = 60;
   video_driver_screen_set(1, VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SIZE),
         &values);
   CHECK(prefs->dirty);
   CHECK(config_save_video_screen_prefs(prefs->library_name, prefs,
         screens_shaders()));
   conf = config_file_new_from_path_to_string(path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(screens_file_keys(conf) == 3);
      CHECK(config_get_uint(conf, "video_screen2_corner", &value)
            && value == 3);
      CHECK(config_get_uint(conf, "video_screen2_size", &value)
            && value == 60);
      CHECK(config_get_uint(conf, "video_screen2_opacity", &value)
            && value == 50);
      config_file_free(conf);
   }
   screens_test_core_done();
   filestream_delete(path);
   screens_file_end();
}

/* Out of range, they are ignored; a stale Over value is kept as
 * written, its screen laid out as on Auto */
static void test_screen_prefs_inset_invalid(void)
{
   static const char *over[2] = { "over:9", "over:x" };
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   video_screen_values_t values;
   config_file_t *conf;
   char path[PATH_MAX_LENGTH];
   char text[256];
   char display[64];
   unsigned i;
   screens_file_begin("video_views inset", path, sizeof(path));
   for (i = 0; i < 2; i++)
   {
      snprintf(text, sizeof(text),
            "video_screen2_display = \"%s\"\n"
            "video_screen2_corner = \"9\"\n"
            "video_screen2_size = \"5\"\n"
            "video_screen2_opacity = \"x\"\n"
            "video_screen3_size = \"150\"\n", over[i]);
      screens_file_write(path, text);
      screens_test_core();
      CHECK(config_load_video_screen_prefs("video_views inset", prefs,
            screens_shaders()));
      CHECK(prefs->set[1] == VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY));
      CHECK(!prefs->set[2]);
      window_test_begin();
      config_get_ptr()->bools.video_windows_enable = false;
      screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
            RETRO_VIDEO_SCREEN_STATE_ACTIVE);
      screens[1].size = 0.0f;
      CHECK(video_driver_set_views(&map));
      window_test_run();
      CHECK(window_test_seen_layout.num_placements == 2);
      CHECK(   window_test_seen_layout.placements[1].view == 1
            && !window_test_seen_layout.placements[1].flags);
      CHECK(!window_test_seen_views.over);
      /* Another change rewrites the file */
      memset(&values, 0, sizeof(values));
      values.size = 30;
      video_driver_screen_set(0, VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SIZE),
            &values);
      CHECK(config_save_video_screen_prefs("video_views inset", prefs,
            screens_shaders()));
      conf = config_file_new_from_path_to_string(path);
      CHECK(conf != NULL);
      if (conf)
      {
         CHECK(screens_file_keys(conf) == 2);
         CHECK(config_get_array(conf, "video_screen2_display", display,
                  sizeof(display)));
         CHECK(string_is_equal(display, over[i]));
         config_file_free(conf);
      }
      window_test_end();
      screens_test_core_done();
   }
   filestream_delete(path);
   screens_file_end();
}

/* The keys of Shader, Filter and Integer Scale in @conf, any screen */
static unsigned screens_file_shader_keys(config_file_t *conf)
{
   static const unsigned prefs[3] = {
      VIDEO_SCREEN_PREF_SHADER, VIDEO_SCREEN_PREF_FILTER,
      VIDEO_SCREEN_PREF_INTEGER
   };
   char key[64];
   unsigned i, p;
   unsigned keys = 0;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      for (p = 0; p < 3; p++)
      {
         video_screen_prefs_key(i, prefs[p], key, sizeof(key));
         if (config_get_entry(conf, key))
            keys++;
      }
   return keys;
}

/* A views core's Shader, Filter and Integer Scale go to its own file
 * only; with no views core they change nothing */
static void test_screen_shader_keys(void)
{
   static settings_t kept;
   video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   settings_t *settings        = config_get_ptr();
   const unsigned shader       =
      VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SHADER);
   const unsigned filter       =
      VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_FILTER);
   const unsigned integer      =
      VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_INTEGER);
   const unsigned size         =
      VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SIZE);
   video_screen_values_t values;
   config_file_t *conf;
   char path[PATH_MAX_LENGTH];
   char text[64];
   unsigned i;
   load_fixture("");
   screens_file_begin("video_views shader", path, sizeof(path));
   screens_test_core();
   prefs->in_use = true;
   memset(&values, 0, sizeof(values));
   values.filter  = VIDEO_SCREEN_FILTER_SHARP;
   values.integer = VIDEO_SCREEN_INTEGER_OFF;
   values.shader  = VIDEO_SCREEN_SHADER_NONE;
   values.size    = 40;
   video_driver_screen_set(0, filter, &values);
   video_driver_screen_set(1, integer, &values);
   video_driver_screen_set(0, shader, &values);
   video_driver_screen_set(2, size, &values);
   CHECK(prefs->set[0] == (shader | filter));
   CHECK(prefs->set[1] == integer && prefs->set[2] == size);
   CHECK(config_save_video_screen_prefs("video_views shader", prefs,
         screens_shaders()));
   conf = config_file_new_from_path_to_string(path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(screens_file_shader_keys(conf) == 3);
      CHECK(config_get_array(conf, "video_screen1_filter", text, sizeof(text))
            && string_is_equal(text, "sharp"));
      CHECK(config_get_array(conf, "video_screen2_integer", text, sizeof(text))
            && string_is_equal(text, "false"));
      CHECK(config_get_array(conf, "video_screen1_shader", text, sizeof(text))
            && string_is_equal(text, "none"));
      config_file_free(conf);
   }
   /* The global config has none, a views core's entries set or not */
   settings->bools.config_save_minimal = false;
   CHECK(config_save_file(saved_path));
   conf = config_file_new_from_path_to_string(saved_path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(screens_file_shader_keys(conf) == 0);
      config_file_free(conf);
   }
   screens_test_core();
   CHECK(config_load_video_screen_prefs("video_views shader", prefs,
         screens_shaders()));
   CHECK(prefs->set[0] == (shader | filter));
   CHECK(prefs->set[1] == integer && prefs->set[2] == size);
   for (i = 3; i < RETRO_VIDEO_VIEWS_MAX; i++)
      CHECK(!prefs->set[i]);
   CHECK(prefs->values[0].filter == VIDEO_SCREEN_FILTER_SHARP);
   CHECK(prefs->values[0].shader == VIDEO_SCREEN_SHADER_NONE);
   CHECK(prefs->values[1].integer == VIDEO_SCREEN_INTEGER_OFF);
   CHECK(!prefs->dirty);
   /* Start clears them: none written */
   video_driver_screen_set(0, shader | filter, NULL);
   video_driver_screen_set(1, integer, NULL);
   CHECK(prefs->dirty);
   CHECK(config_save_video_screen_prefs("video_views shader", prefs,
         screens_shaders()));
   conf = config_file_new_from_path_to_string(path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(screens_file_shader_keys(conf) == 0);
      CHECK(screens_file_keys(conf) == 1);
      config_file_free(conf);
   }
   /* No global layer */
   screens_test_core();
   settings->flags &= ~SETTINGS_FLG_MODIFIED;
   memcpy(&kept, settings, sizeof(kept));
   video_driver_screen_set(0, shader | filter | integer, &values);
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      CHECK(!prefs->set[i]);
   CHECK(!prefs->dirty);
   CHECK(!(settings->flags & SETTINGS_FLG_MODIFIED));
   CHECK(!memcmp(&kept, settings, sizeof(kept)));
   screens_test_core_done();
   filestream_delete(path);
   screens_file_end();
}

/* Junk is no entry: the core's hint or the global shows through, and
 * the file stays as written */
static void test_screen_shader_keys_junk(void)
{
   static const char junk[] =
         "video_screen1_filter = \"blurry\"\n"
         "video_screen1_integer = \"maybe\"\n"
         "video_screen1_shader = \"\"\n";
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   settings_t *settings        = config_get_ptr();
   const unsigned all          =
        VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SHADER)
      | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_FILTER)
      | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_INTEGER);
   bool kept_smooth            = settings->bools.video_smooth;
   bool kept_integer           = settings->bools.video_scale_integer;
   video_screen_values_t got;
   char path[PATH_MAX_LENGTH];
   char *text;
   size_t len;
   unsigned i;
   screens_file_begin("video_views junk", path, sizeof(path));
   screens_file_write(path, junk);
   screens_test_core();
   CHECK(config_load_video_screen_prefs("video_views junk", prefs,
         screens_shaders()));
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      CHECK(!prefs->set[i]);
   CHECK(prefs->in_use && !prefs->dirty);
   CHECK(screens_file_holds(path, junk));
   settings->bools.video_smooth        = false;
   settings->bools.video_scale_integer = true;
   CHECK(video_driver_screen_get(0, &got) == 0);
   CHECK(got.shader == VIDEO_SCREEN_SHADER_GAME);
   CHECK(got.filter == VIDEO_SCREEN_FILTER_SHARP);
   CHECK(got.integer == VIDEO_SCREEN_INTEGER_ON);
   settings->bools.video_smooth        = true;
   settings->bools.video_scale_integer = false;
   CHECK(video_driver_screen_get(0, &got) == 0);
   CHECK(got.filter == VIDEO_SCREEN_FILTER_SMOOTH);
   CHECK(got.integer == VIDEO_SCREEN_INTEGER_OFF);
   screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
         RETRO_VIDEO_SCREEN_STATE_ACTIVE);
   screens[0].flags |= RETRO_VIDEO_SCREEN_FLAG_NO_SHADER
                     | RETRO_VIDEO_SCREEN_FLAG_SHARP
                     | RETRO_VIDEO_SCREEN_FLAG_INTEGER;
   CHECK(video_driver_set_views(&map));
   CHECK(video_driver_screen_get(0, &got) == all);
   CHECK(got.shader == VIDEO_SCREEN_SHADER_NONE);
   CHECK(got.filter == VIDEO_SCREEN_FILTER_SHARP);
   CHECK(got.integer == VIDEO_SCREEN_INTEGER_ON);
   video_driver_clear_views();
   config_save_video_screen_prefs("video_views junk", prefs,
         screens_shaders());
   CHECK(screens_file_holds(path, junk));
   /* A path with nowhere to keep it, or too long for one, is none */
   screens_file_write(path, "video_screen1_shader = \"/x/crt.slangp\"\n");
   screens_test_core();
   CHECK(config_load_video_screen_prefs("video_views junk", prefs, NULL));
   CHECK(!prefs->set[0]);
   if ((text = (char*)malloc(PATH_MAX_LENGTH + 32)))
   {
      len = strlcpy(text, "video_screen1_shader = \"", PATH_MAX_LENGTH + 32);
      memset(text + len, 'a', PATH_MAX_LENGTH);
      strlcpy(text + len + PATH_MAX_LENGTH, "\"\n", 3);
      screens_file_write(path, text);
      screens_test_core();
      CHECK(config_load_video_screen_prefs("video_views junk", prefs,
            screens_shaders()));
      CHECK(!prefs->set[0] && !*screens_shaders()->path[0]);
      config_save_video_screen_prefs("video_views junk", prefs,
            screens_shaders());
      CHECK(screens_file_holds(path, text));
      free(text);
   }
   settings->bools.video_smooth        = kept_smooth;
   settings->bools.video_scale_integer = kept_integer;
   screens_test_core_done();
   filestream_delete(path);
   screens_file_end();
}

/* A screen's own file goes to the core's file as written and comes back
 * as File with its path; Start clears the entry and keeps the path */
static void test_screen_shader_path_keys(void)
{
   static const char name[] = "video_views shader path";
   video_screen_prefs_t *prefs   = &video_state_get_ptr()->screen_prefs;
   video_screen_shaders_t *store = screens_shaders();
   const unsigned shader         =
      VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SHADER);
   video_screen_values_t values;
   config_file_t *conf;
   char path[PATH_MAX_LENGTH];
   char text[64];
   unsigned i;
   load_fixture("");
   screens_file_begin(name, path, sizeof(path));
   screens_file_write(path, "video_screen4_shader = \"crt/a.slangp\"\n");
   screens_test_core();
   CHECK(config_load_video_screen_prefs(name, prefs, store));
   CHECK(prefs->set[3] == shader);
   CHECK(prefs->values[3].shader == VIDEO_SCREEN_SHADER_FILE);
   CHECK(string_is_equal(store->path[3], "crt/a.slangp"));
   memset(&values, 0, sizeof(values));
   video_driver_screen_set(0, shader, &values);
   video_driver_screen_set_shader(1, "/x/crt.slangp");
   values.shader = VIDEO_SCREEN_SHADER_NONE;
   video_driver_screen_set(2, shader, &values);
   CHECK(config_save_video_screen_prefs(name, prefs, store));
   conf = config_file_new_from_path_to_string(path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(screens_file_shader_keys(conf) == 4);
      CHECK(config_get_array(conf, "video_screen1_shader", text, sizeof(text))
            && string_is_equal(text, "game"));
      CHECK(config_get_array(conf, "video_screen2_shader", text, sizeof(text))
            && string_is_equal(text, "/x/crt.slangp"));
      CHECK(config_get_array(conf, "video_screen3_shader", text, sizeof(text))
            && string_is_equal(text, "none"));
      CHECK(config_get_array(conf, "video_screen4_shader", text, sizeof(text))
            && string_is_equal(text, "crt/a.slangp"));
      config_file_free(conf);
   }
   screens_test_core();
   CHECK(config_load_video_screen_prefs(name, prefs, store));
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      CHECK(prefs->set[i] == (i < 4 ? shader : 0));
   CHECK(prefs->values[0].shader == VIDEO_SCREEN_SHADER_GAME);
   CHECK(prefs->values[1].shader == VIDEO_SCREEN_SHADER_FILE);
   CHECK(prefs->values[2].shader == VIDEO_SCREEN_SHADER_NONE);
   CHECK(prefs->values[3].shader == VIDEO_SCREEN_SHADER_FILE);
   CHECK(string_is_equal(store->path[1], "/x/crt.slangp"));
   CHECK(string_is_equal(store->path[3], "crt/a.slangp"));
   CHECK(!*store->path[0] && !*store->path[2]);
   CHECK(!prefs->dirty);
   /* Start */
   video_driver_screen_set(1, shader, NULL);
   CHECK(!prefs->set[1] && prefs->dirty);
   CHECK(string_is_equal(store->path[1], "/x/crt.slangp"));
   CHECK(config_save_video_screen_prefs(name, prefs, store));
   conf = config_file_new_from_path_to_string(path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(screens_file_shader_keys(conf) == 3);
      CHECK(!config_get_entry(conf, "video_screen2_shader"));
      CHECK(config_get_array(conf, "video_screen4_shader", text, sizeof(text))
            && string_is_equal(text, "crt/a.slangp"));
      config_file_free(conf);
   }
   screens_test_core_done();
   filestream_delete(path);
   screens_file_end();
}

/* A file picked for a screen: File, its path, dirty; with no views core,
 * nothing */
static void test_screen_shader_set(void)
{
   video_screen_prefs_t *prefs   = &video_state_get_ptr()->screen_prefs;
   video_screen_shaders_t *store = screens_shaders();
   video_screen_values_t got;
   screens_test_core();
   video_driver_screen_set_shader(1, "/x/crt.slangp");
   CHECK(!prefs->set[1] && !prefs->dirty && !*store->path[1]);
   prefs->in_use = true;
   video_driver_screen_set_shader(1, "/x/crt.slangp");
   CHECK(prefs->set[1] == VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SHADER));
   CHECK(prefs->values[1].shader == VIDEO_SCREEN_SHADER_FILE);
   CHECK(string_is_equal(store->path[1], "/x/crt.slangp"));
   CHECK(prefs->dirty);
   CHECK(video_driver_screen_get(1, &got) == 0);
   CHECK(got.shader == VIDEO_SCREEN_SHADER_FILE);
   /* Another file is a change, the same one is not */
   prefs->dirty = false;
   video_driver_screen_set_shader(1, "/x/lcd.slangp");
   CHECK(prefs->dirty && string_is_equal(store->path[1], "/x/lcd.slangp"));
   prefs->dirty = false;
   video_driver_screen_set_shader(1, "/x/lcd.slangp");
   CHECK(!prefs->dirty);
   screens_test_core_done();
}

/* Content unload saves the core's file, then clears the paths */
static void test_screen_shader_unload_paths(void)
{
   static const char name[] = "video_views shader unload";
   video_screen_prefs_t *prefs   = &video_state_get_ptr()->screen_prefs;
   video_screen_shaders_t *store = screens_shaders();
   config_file_t *conf;
   char path[PATH_MAX_LENGTH];
   char text[64];
   unsigned i;
   load_fixture("");
   screens_file_begin(name, path, sizeof(path));
   screens_test_core();
   strlcpy(prefs->library_name, name, sizeof(prefs->library_name));
   prefs->in_use = true;
   video_driver_screen_set_shader(1, "/x/crt.slangp");
   /* Kept for Left and Right, not written */
   strlcpy(store->path[2], "/x/lcd.slangp", sizeof(store->path[2]));
   runloop_event_deinit_core();
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
      CHECK(!*store->path[i]);
   CHECK(!prefs->in_use && !prefs->set[1]);
   conf = config_file_new_from_path_to_string(path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(screens_file_keys(conf) == 1);
      CHECK(config_get_array(conf, "video_screen2_shader", text, sizeof(text))
            && string_is_equal(text, "/x/crt.slangp"));
      config_file_free(conf);
   }
   screens_test_core_done();
   filestream_delete(path);
   screens_file_end();
}

static void screens_presets_write(void)
{
   static const char *const files[][2] = {
      {"a.slangp", "shaders = 1\nshader0 = a.slang\n"},
      {"b.slangp", "shaders = 1\nshader0 = b.slang\n"},
      {"a.glslp", "shaders = 1\nshader0 = a.glsl\n"},
      {"main.slangp", "shaders = 1\nshader0 = main.slang\n"},
      {"a.slang", "#version 450\n#pragma parameter TINT \"Tint\" 0.5 0.0 1.0 0.1\n"},
      {"b.slang", "#version 450\n#pragma parameter TINT \"Tint\" 0.5 0.0 1.0 0.1\n"},
      {"a.glsl", "#pragma parameter TINT \"Tint\" 0.5 0.0 1.0 0.1\n"},
      {"main.slang", "#version 450\n"}
   };
   char dir[PATH_MAX_LENGTH];
   char path[PATH_MAX_LENGTH];
   unsigned i;
   fill_pathname_basedir(dir, fixture_path, sizeof(dir));
   fill_pathname_join(screens_preset_dir, dir, "presets",
         sizeof(screens_preset_dir));
   path_mkdir(screens_preset_dir);
   for (i = 0; i < ARRAY_SIZE(files); i++)
   {
      fill_pathname_join(path, screens_preset_dir, files[i][0], sizeof(path));
      write_config(path, files[i][1]);
   }
}

static unsigned screens_shaders_frame(const video_screen_values_t *values,
      unsigned num_screens, unsigned types, bool shaders_on,
      video_views_map_t *map)
{
   video_screen_shaders_prepare(screens_shaders(), values, num_screens,
         screens_preset_dir);
   return video_screen_shaders_frame(screens_shaders(), values, num_screens,
         types, shaders_on, map);
}

/* The slot screen @s's file is in, or VIDEO_SCREEN_SHADERS_SLOTS */
static unsigned screens_shaders_slot(unsigned s)
{
   unsigned i;
   for (i = 0; i < VIDEO_SCREEN_SHADERS_SLOTS; i++)
      if (screens_shaders()->slot[i].screens & (1u << s))
         break;
   return i;
}

/* A frame with no screens retires every slot; the driver gone frees
 * them */
static void screens_shaders_done(void)
{
   video_views_map_t map;
   unsigned i;
   screens_shaders_frame(NULL, 0, 0, true, &map);
   for (i = 0; i < VIDEO_SCREEN_SHADERS_SLOTS; i++)
      CHECK(!*screens_shaders()->slot[i].path
            && !screens_shaders()->slot[i].preset);
   video_screen_shaders_driver_gone(screens_shaders());
   CHECK(!screens_shaders()->retired);
   screens_test_core_done();
}

/* The presets alive: the slots' and the retired list's */
static unsigned screens_shaders_alive(void)
{
   const video_screen_shaders_t *store = screens_shaders();
   const video_screen_shaders_retired_t *retired;
   unsigned i, n = 0;
   for (i = 0; i < VIDEO_SCREEN_SHADERS_SLOTS; i++)
      if (store->slot[i].preset)
         n++;
   for (retired = store->retired; retired; retired = retired->next)
      n++;
   return n;
}

static void screens_shaders_release(unsigned slot, int gen)
{
   if (slot < VIDEO_SCREEN_SHADERS_SLOTS)
      retro_atomic_store_release_int(
            &screens_shaders()->report.released[slot], gen);
}

/* Two screens on one file share a slot, parsed with its parameters */
static void test_screen_shader_slots(void)
{
   video_screen_shaders_t *store = screens_shaders();
   const unsigned slang          = 1u << RARCH_SHADER_SLANG;
   video_screen_values_t values[3];
   video_views_map_t map;
   const struct video_shader *preset;
   unsigned slot, other;
   int gen;
   screens_presets_write();
   screens_test_core();
   memset(values, 0, sizeof(values));
   values[0].shader = values[1].shader = values[2].shader =
      VIDEO_SCREEN_SHADER_FILE;
   strlcpy(store->path[0], "a.slangp", sizeof(store->path[0]));
   fill_pathname_join(store->path[1], screens_preset_dir, "a.slangp",
         sizeof(store->path[1]));
   strlcpy(store->path[2], "b.slangp", sizeof(store->path[2]));
   memset(&map, 0, sizeof(map));
   CHECK(!screens_shaders_frame(values, 3, slang, true, &map));
   CHECK(map.own == 0x7 && !map.unshaded);
   slot  = VIDEO_VIEWS_NIBBLE(map.own_slot, 0);
   other = VIDEO_VIEWS_NIBBLE(map.own_slot, 2);
   CHECK(slot < VIDEO_SCREEN_SHADERS_SLOTS);
   CHECK(other < VIDEO_SCREEN_SHADERS_SLOTS && other != slot);
   CHECK(VIDEO_VIEWS_NIBBLE(map.own_slot, 1) == slot);
   preset = slot < VIDEO_SCREEN_SHADERS_SLOTS ? map.own_preset[slot] : NULL;
   CHECK(preset != NULL);
   if (preset)
   {
      CHECK(preset->passes == 1);
      CHECK(preset->num_parameters == 1);
      CHECK(string_is_equal(preset->parameters[0].id, "TINT"));
      CHECK(video_shader_param_get(&preset->parameters[0]) == 0.5f);
   }
   gen = slot < VIDEO_SCREEN_SHADERS_SLOTS ? map.own_gen[slot] : 0;
   CHECK(gen > 0);
   if (other < VIDEO_SCREEN_SHADERS_SLOTS)
   {
      CHECK(map.own_preset[other] && map.own_preset[other] != preset);
      CHECK(map.own_gen[other] > 0 && map.own_gen[other] != gen);
   }
   CHECK(map.own_report == &store->report);
   /* The next frame lends the same preset, not parsed again */
   CHECK(!screens_shaders_frame(values, 3, slang, true, &map));
   if (slot < VIDEO_SCREEN_SHADERS_SLOTS)
      CHECK(map.own_preset[slot] == preset && map.own_gen[slot] == gen);
   screens_shaders_done();
}

/* Filling a slot leaves the main preset's file watch as it was */
static void test_screen_shader_watch_kept(void)
{
   settings_t *settings        = config_get_ptr();
   bool watch                  = settings->bools.video_shader_watch_files;
   const unsigned slang        = 1u << RARCH_SHADER_SLANG;
   struct video_shader *shader =
      (struct video_shader*)calloc(1, sizeof(*shader));
   video_screen_values_t values[1];
   video_views_map_t map;
   char path[PATH_MAX_LENGTH];
   screens_presets_write();
   screens_test_core();
   settings->bools.video_shader_watch_files = true;
   fill_pathname_join(path, screens_preset_dir, "main.slangp", sizeof(path));
   CHECK(shader && video_shader_load_preset_into_shader(path, shader));
   memset(values, 0, sizeof(values));
   values[0].shader = VIDEO_SCREEN_SHADER_FILE;
   strlcpy(screens_shaders()->path[0], "a.slangp",
         sizeof(screens_shaders()->path[0]));
   screens_shaders_frame(values, 1, slang, true, &map);
   CHECK(map.own == 0x1);
#if defined(__linux__)
   /* inotify reports an edit before the write returns; other backends
    * report it later */
   fill_pathname_join(path, screens_preset_dir, "a.slangp", sizeof(path));
   write_config(path, "shaders = 1\nshader0 = a.slang\n");
   CHECK(!video_shader_check_for_changes());
   fill_pathname_join(path, screens_preset_dir, "main.slangp", sizeof(path));
   write_config(path, "shaders = 1\nshader0 = main.slang\n");
   CHECK(video_shader_check_for_changes());
#endif
   settings->bools.video_shader_watch_files = watch;
   free(shader);
   screens_shaders_done();
}

/* A type the driver does not run: None, posted once, kept parsed; it
 * runs when the types change */
static void test_screen_shader_types(void)
{
   video_screen_shaders_t *store = screens_shaders();
   const unsigned slang          = 1u << RARCH_SHADER_SLANG;
   const unsigned glsl           = 1u << RARCH_SHADER_GLSL;
   video_screen_values_t values[1];
   video_views_map_t map;
   const struct video_shader *preset = NULL;
   unsigned slot, i;
   screens_presets_write();
   screens_test_core();
   memset(values, 0, sizeof(values));
   values[0].shader = VIDEO_SCREEN_SHADER_FILE;
   strlcpy(store->path[0], "a.slangp", sizeof(store->path[0]));
   CHECK(screens_shaders_frame(values, 1, glsl, true, &map) == 0x1);
   CHECK(map.unshaded == 0x1 && !map.own);
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
      CHECK(!map.own_preset[i] && !map.own_gen[i]);
   CHECK(!screens_shaders_frame(values, 1, glsl, true, &map));
   CHECK(map.unshaded == 0x1 && !map.own);
   slot = screens_shaders_slot(0);
   CHECK(slot < VIDEO_SCREEN_SHADERS_SLOTS);
   if (slot < VIDEO_SCREEN_SHADERS_SLOTS)
      preset = store->slot[slot].preset;
   CHECK(preset != NULL);
   CHECK(!screens_shaders_frame(values, 1, glsl | slang, true, &map));
   CHECK(map.own == 0x1 && !map.unshaded);
   CHECK(VIDEO_VIEWS_NIBBLE(map.own_slot, 0) == slot);
   if (slot < VIDEO_SCREEN_SHADERS_SLOTS)
      CHECK(map.own_preset[slot] == preset);
   screens_shaders_done();
}

/* A missing file: None, posted once, and the core's file keeps its
 * line */
static void test_screen_shader_missing_kept(void)
{
   static const char name[] = "video_views shader missing";
   video_screen_prefs_t *prefs   = &video_state_get_ptr()->screen_prefs;
   video_screen_shaders_t *store = screens_shaders();
   const unsigned shader         =
      VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SHADER);
   const unsigned slang          = 1u << RARCH_SHADER_SLANG;
   video_screen_values_t values[1];
   video_views_map_t map;
   config_file_t *conf;
   char path[PATH_MAX_LENGTH];
   char text[64];
   load_fixture("");
   screens_presets_write();
   screens_file_begin(name, path, sizeof(path));
   screens_file_write(path, "video_screen1_shader = \"missing.slangp\"\n");
   screens_test_core();
   strlcpy(prefs->library_name, name, sizeof(prefs->library_name));
   prefs->in_use = true;
   CHECK(config_load_video_screen_prefs(name, prefs, store));
   CHECK(video_driver_screen_get(0, values) == 0);
   CHECK(values[0].shader == VIDEO_SCREEN_SHADER_FILE);
   CHECK(screens_shaders_frame(values, 1, slang, true, &map) == 0x1);
   CHECK(map.unshaded == 0x1 && !map.own);
   CHECK(!screens_shaders_frame(values, 1, slang, true, &map));
   CHECK(map.unshaded == 0x1 && !map.own);
   /* Posted once again after the next core load */
   screens_test_core();
   strlcpy(prefs->library_name, name, sizeof(prefs->library_name));
   prefs->in_use = true;
   CHECK(config_load_video_screen_prefs(name, prefs, store));
   CHECK(video_driver_screen_get(0, values) == 0);
   CHECK(screens_shaders_frame(values, 1, slang, true, &map) == 0x1);
   CHECK(map.unshaded == 0x1 && !map.own);
   CHECK(!screens_shaders_frame(values, 1, slang, true, &map));
   /* Not again when the driver restarts */
   video_screen_shaders_driver_gone(store);
   CHECK(!screens_shaders_frame(values, 1, slang, true, &map));
   CHECK(map.unshaded == 0x1 && !map.own);
   CHECK(!prefs->dirty);
   CHECK(prefs->set[0] == shader);
   CHECK(prefs->values[0].shader == VIDEO_SCREEN_SHADER_FILE);
   CHECK(string_is_equal(store->path[0], "missing.slangp"));
   prefs->dirty = true;
   CHECK(config_save_video_screen_prefs(name, prefs, store));
   conf = config_file_new_from_path_to_string(path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(screens_file_shader_keys(conf) == 1);
      CHECK(config_get_array(conf, "video_screen1_shader", text, sizeof(text))
            && string_is_equal(text, "missing.slangp"));
      config_file_free(conf);
   }
   screens_shaders_done();
   filestream_delete(path);
   screens_file_end();
}

/* Video Shaders off: own files drawn as None, Same as Game neither; on
 * again, the same generation */
static void test_screen_shader_off(void)
{
   video_screen_shaders_t *store = screens_shaders();
   const unsigned slang          = 1u << RARCH_SHADER_SLANG;
   video_screen_values_t values[3];
   video_views_map_t map;
   unsigned slot, i;
   int gen;
   screens_presets_write();
   screens_test_core();
   memset(values, 0, sizeof(values));
   values[0].shader = VIDEO_SCREEN_SHADER_FILE;
   values[1].shader = VIDEO_SCREEN_SHADER_GAME;
   values[2].shader = VIDEO_SCREEN_SHADER_NONE;
   strlcpy(store->path[0], "a.slangp", sizeof(store->path[0]));
   CHECK(!screens_shaders_frame(values, 3, slang, true, &map));
   CHECK(map.own == 0x1 && map.unshaded == 0x4);
   slot = VIDEO_VIEWS_NIBBLE(map.own_slot, 0);
   gen  = slot < VIDEO_SCREEN_SHADERS_SLOTS ? map.own_gen[slot] : 0;
   CHECK(gen > 0);
   CHECK(!screens_shaders_frame(values, 3, slang, false, &map));
   CHECK(!map.own && map.unshaded == 0x5);
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
      CHECK(!map.own_preset[i]);
   CHECK(!screens_shaders_frame(values, 3, slang, true, &map));
   CHECK(map.own == 0x1 && map.unshaded == 0x4);
   CHECK(VIDEO_VIEWS_NIBBLE(map.own_slot, 0) == slot);
   if (slot < VIDEO_SCREEN_SHADERS_SLOTS)
      CHECK(map.own_gen[slot] == gen);
   screens_shaders_done();
}

/* A retired preset waits for the driver's release; one no map named
 * goes on the frame it is retired, one named and never drawn once the
 * release passes it */
static void test_screen_shader_release(void)
{
   video_screen_shaders_t *store = screens_shaders();
   const unsigned slang          = 1u << RARCH_SHADER_SLANG;
   video_screen_values_t values[1];
   video_views_map_t map;
   unsigned slot, other;
   int gen;
   screens_presets_write();
   screens_test_core();
   memset(values, 0, sizeof(values));
   values[0].shader = VIDEO_SCREEN_SHADER_FILE;
   strlcpy(store->path[0], "a.slangp", sizeof(store->path[0]));
   screens_shaders_frame(values, 1, slang, true, &map);
   CHECK(map.own == 0x1);
   slot = VIDEO_VIEWS_NIBBLE(map.own_slot, 0);
   gen  = slot < VIDEO_SCREEN_SHADERS_SLOTS ? map.own_gen[slot] : 0;
   screens_shaders_release(slot, gen - 1);
   values[0].shader = VIDEO_SCREEN_SHADER_NONE;
   screens_shaders_frame(values, 1, slang, true, &map);
   CHECK(store->retired && !store->retired->next);
   CHECK(store->retired && store->retired->gen == gen);
   /* Released through the next drawn frame */
   CHECK(slot < VIDEO_SCREEN_SHADERS_SLOTS && !map.own_preset[slot]
         && map.own_gen[slot] == gen);
   screens_shaders_frame(values, 1, slang, true, &map);
   CHECK(store->retired != NULL);
   CHECK(slot < VIDEO_SCREEN_SHADERS_SLOTS && map.own_gen[slot] == gen);
   screens_shaders_release(slot, gen);
   screens_shaders_frame(values, 1, slang, true, &map);
   CHECK(!store->retired);
   CHECK(slot < VIDEO_SCREEN_SHADERS_SLOTS && !map.own_gen[slot]);

   /* Never named: shaders off */
   values[0].shader = VIDEO_SCREEN_SHADER_FILE;
   screens_shaders_frame(values, 1, slang, false, &map);
   CHECK(!map.own && screens_shaders_alive() == 1);
   values[0].shader = VIDEO_SCREEN_SHADER_NONE;
   screens_shaders_frame(values, 1, slang, false, &map);
   CHECK(!store->retired && !screens_shaders_alive());

   /* Named, never drawn: b.slangp's generation passes it */
   values[0].shader = VIDEO_SCREEN_SHADER_FILE;
   screens_shaders_frame(values, 1, slang, true, &map);
   slot = VIDEO_VIEWS_NIBBLE(map.own_slot, 0);
   gen  = slot < VIDEO_SCREEN_SHADERS_SLOTS ? map.own_gen[slot] : 0;
   CHECK(gen > 0);
   screens_shaders_release(slot, gen - 1);
   strlcpy(store->path[0], "b.slangp", sizeof(store->path[0]));
   screens_shaders_frame(values, 1, slang, true, &map);
   other = VIDEO_VIEWS_NIBBLE(map.own_slot, 0);
   CHECK(store->retired && store->retired->gen == gen);
   if (other < VIDEO_SCREEN_SHADERS_SLOTS)
   {
      CHECK(map.own_gen[other] > gen);
      screens_shaders_release(slot, map.own_gen[other]);
   }
   screens_shaders_frame(values, 1, slang, true, &map);
   CHECK(!store->retired && screens_shaders_alive() == 1);
   screens_shaders_done();
}

/* Two retired generations of one slot: the frame names the newer, so
 * one release frees both */
static void test_screen_shader_retired_gen(void)
{
   video_screen_shaders_t *store = screens_shaders();
   const unsigned slang          = 1u << RARCH_SHADER_SLANG;
   video_screen_values_t values[1];
   video_views_map_t map;
   unsigned slot;
   int gen;
   screens_presets_write();
   screens_test_core();
   memset(values, 0, sizeof(values));
   values[0].shader = VIDEO_SCREEN_SHADER_FILE;
   strlcpy(store->path[0], "a.slangp", sizeof(store->path[0]));
   screens_shaders_frame(values, 1, slang, true, &map);
   slot = VIDEO_VIEWS_NIBBLE(map.own_slot, 0);
   strlcpy(store->path[0], "b.slangp", sizeof(store->path[0]));
   screens_shaders_frame(values, 1, slang, true, &map);
   CHECK(VIDEO_VIEWS_NIBBLE(map.own_slot, 0) == slot);
   gen = slot < VIDEO_SCREEN_SHADERS_SLOTS ? map.own_gen[slot] : 0;
   CHECK(gen > 0);
   values[0].shader = VIDEO_SCREEN_SHADER_NONE;
   screens_shaders_frame(values, 1, slang, true, &map);
   CHECK(screens_shaders_alive() == 2);
   CHECK(slot < VIDEO_SCREEN_SHADERS_SLOTS && !map.own_preset[slot]
         && map.own_gen[slot] == gen);
   screens_shaders_release(slot, gen);
   screens_shaders_frame(values, 1, slang, true, &map);
   CHECK(!store->retired && !screens_shaders_alive());
   screens_shaders_done();
}

/* A new file on a screen: the old preset stays while the driver holds
 * a chain from it, though no map names it */
static void test_screen_shader_old_chain_kept(void)
{
   video_screen_shaders_t *store = screens_shaders();
   const unsigned slang          = 1u << RARCH_SHADER_SLANG;
   video_screen_values_t values[1];
   video_views_map_t map;
   const struct video_shader *old;
   unsigned slot, i, j;
   int gen;
   screens_presets_write();
   screens_test_core();
   memset(values, 0, sizeof(values));
   values[0].shader = VIDEO_SCREEN_SHADER_FILE;
   strlcpy(store->path[0], "a.slangp", sizeof(store->path[0]));
   screens_shaders_frame(values, 1, slang, true, &map);
   slot = VIDEO_VIEWS_NIBBLE(map.own_slot, 0);
   CHECK(map.own == 0x1 && slot < VIDEO_SCREEN_SHADERS_SLOTS);
   if (slot >= VIDEO_SCREEN_SHADERS_SLOTS)
   {
      screens_shaders_done();
      return;
   }
   old = map.own_preset[slot];
   gen = map.own_gen[slot];
   screens_shaders_release(slot, gen - 1);
   strlcpy(store->path[0], "b.slangp", sizeof(store->path[0]));
   for (i = 0; i < 3; i++)
   {
      screens_shaders_frame(values, 1, slang, true, &map);
      CHECK(map.own == 0x1);
      for (j = 0; j < RETRO_VIDEO_SCREENS_MAX; j++)
         CHECK(map.own_preset[j] != old);
      CHECK(store->retired && store->retired->preset == old);
      CHECK(screens_shaders_alive() == 2);
   }
   screens_shaders_release(slot, gen);
   screens_shaders_frame(values, 1, slang, true, &map);
   CHECK(!store->retired && screens_shaders_alive() == 1);
   screens_shaders_done();
}

/* A file the driver refuses: None, posted once; a change of the main
 * preset runs it again at a new generation, not parsed again */
static void test_screen_shader_refused(void)
{
   video_screen_shaders_t *store = screens_shaders();
   const unsigned glsl           = 1u << RARCH_SHADER_GLSL;
   video_screen_values_t values[1];
   video_views_map_t map;
   const struct video_shader *preset;
   unsigned slot;
   int gen;
   screens_presets_write();
   screens_test_core();
   memset(values, 0, sizeof(values));
   values[0].shader = VIDEO_SCREEN_SHADER_FILE;
   strlcpy(store->path[0], "a.glslp", sizeof(store->path[0]));
   CHECK(!screens_shaders_frame(values, 1, glsl, true, &map));
   slot = VIDEO_VIEWS_NIBBLE(map.own_slot, 0);
   CHECK(map.own == 0x1 && slot < VIDEO_SCREEN_SHADERS_SLOTS);
   if (slot >= VIDEO_SCREEN_SHADERS_SLOTS)
   {
      screens_shaders_done();
      return;
   }
   preset = map.own_preset[slot];
   gen    = map.own_gen[slot];
   CHECK(preset != NULL);
   retro_atomic_store_release_int(&store->report.refused[slot], gen);
   CHECK(screens_shaders_frame(values, 1, glsl, true, &map) == 0x1);
   CHECK(map.unshaded == 0x1 && !map.own);
   CHECK(!screens_shaders_frame(values, 1, glsl, true, &map));
   CHECK(map.unshaded == 0x1 && !map.own);
   CHECK(video_screen_shaders_state(store, 0)
         == VIDEO_SCREEN_SHADER_STATE_FAILED);
   video_screen_shaders_main_changed(store);
   CHECK(!screens_shaders_frame(values, 1, glsl, true, &map));
   CHECK(map.own == 0x1 && !map.unshaded);
   CHECK(VIDEO_VIEWS_NIBBLE(map.own_slot, 0) == slot);
   CHECK(map.own_preset[slot] == preset && map.own_gen[slot] > gen);
   /* A running slot keeps its generation */
   gen = map.own_gen[slot];
   video_screen_shaders_main_changed(store);
   CHECK(!screens_shaders_frame(values, 1, glsl, true, &map));
   CHECK(map.own == 0x1 && map.own_gen[slot] == gen);
   /* Refused at the new generation: not posted again */
   retro_atomic_store_release_int(&store->report.refused[slot], gen);
   CHECK(!screens_shaders_frame(values, 1, glsl, true, &map));
   CHECK(map.unshaded == 0x1 && !map.own);
   /* A build that failed stays failed when the main preset changes */
   video_screen_shaders_main_changed(store);
   CHECK(!screens_shaders_frame(values, 1, glsl, true, &map));
   CHECK(map.own == 0x1);
   gen = map.own_gen[slot];
   retro_atomic_store_release_int(&store->report.failed[slot], gen);
   CHECK(!screens_shaders_frame(values, 1, glsl, true, &map));
   CHECK(map.unshaded == 0x1 && !map.own);
   video_screen_shaders_main_changed(store);
   CHECK(!screens_shaders_frame(values, 1, glsl, true, &map));
   CHECK(map.unshaded == 0x1 && !map.own);
   CHECK(store->slot[slot].gen == gen);
   CHECK(video_screen_shaders_state(store, 0)
         == VIDEO_SCREEN_SHADER_STATE_FAILED);
   screens_shaders_done();
}

/* One notification a screen's pick of a file: a driver restart or a
 * change of the main preset posts nothing again for a file that does
 * not run here, is refused or failed to build; picked again, it posts.
 * Video Shaders off, it posts all the same, and not again once on. */
static void test_screen_shader_posted_once(void)
{
   video_screen_shaders_t *store = screens_shaders();
   const unsigned glsl           = 1u << RARCH_SHADER_GLSL;
   video_screen_values_t values[3];
   video_views_map_t map;
   unsigned i, slot;
   screens_presets_write();
   screens_test_core();
   memset(values, 0, sizeof(values));
   for (i = 0; i < 3; i++)
      values[i].shader = VIDEO_SCREEN_SHADER_FILE;
   strlcpy(store->path[0], "a.slangp", sizeof(store->path[0]));
   strlcpy(store->path[1], "a.glslp", sizeof(store->path[1]));
   strlcpy(store->path[2], "a.slangp", sizeof(store->path[2]));
   CHECK(screens_shaders_frame(values, 3, glsl, true, &map) == 0x5);
   slot = VIDEO_VIEWS_NIBBLE(map.own_slot, 1);
   CHECK(map.own == 0x2 && slot < VIDEO_SCREEN_SHADERS_SLOTS);
   if (slot >= VIDEO_SCREEN_SHADERS_SLOTS)
   {
      screens_shaders_done();
      return;
   }
   retro_atomic_store_release_int(&store->report.refused[slot],
         map.own_gen[slot]);
   CHECK(screens_shaders_frame(values, 3, glsl, true, &map) == 0x2);
   video_screen_shaders_main_changed(store);
   CHECK(!screens_shaders_frame(values, 3, glsl, true, &map));
   CHECK(map.own == 0x2);
   retro_atomic_store_release_int(&store->report.refused[slot],
         map.own_gen[slot]);
   CHECK(!screens_shaders_frame(values, 3, glsl, true, &map));
   CHECK(map.unshaded == 0x7 && !map.own);
   /* Two restarts: refused, then failed again */
   for (i = 0; i < 2; i++)
   {
      video_screen_shaders_driver_gone(store);
      CHECK(!screens_shaders_frame(values, 3, glsl, true, &map));
      CHECK(map.own == 0x2);
      retro_atomic_store_release_int(i ? &store->report.failed[slot]
            : &store->report.refused[slot], map.own_gen[slot]);
      CHECK(!screens_shaders_frame(values, 3, glsl, true, &map));
      CHECK(map.unshaded == 0x7 && !map.own);
   }
   /* The first screen picks None and the file again, the third keeping
    * it */
   values[0].shader = VIDEO_SCREEN_SHADER_NONE;
   CHECK(!screens_shaders_frame(values, 3, glsl, true, &map));
   values[0].shader = VIDEO_SCREEN_SHADER_FILE;
   CHECK(screens_shaders_frame(values, 3, glsl, true, &map) == 0x1);
   CHECK(!screens_shaders_frame(values, 3, glsl, true, &map));
   screens_shaders_done();

   screens_test_core();
   strlcpy(store->path[0], "missing.slangp", sizeof(store->path[0]));
   CHECK(screens_shaders_frame(values, 1, glsl, false, &map) == 0x1);
   CHECK(!screens_shaders_frame(values, 1, glsl, true, &map));
   CHECK(map.unshaded == 0x1);
   screens_shaders_done();
}

/* Holding Left or Right on a Shader row: each retired preset waits
 * for its release, two frames on, and goes then */
static void test_screen_shader_pick_churn(void)
{
   static const enum video_screen_shader picks[] = {
      VIDEO_SCREEN_SHADER_NONE, VIDEO_SCREEN_SHADER_GAME,
      VIDEO_SCREEN_SHADER_FILE
   };
   video_screen_shaders_t *store = screens_shaders();
   const unsigned slang          = 1u << RARCH_SHADER_SLANG;
   video_screen_values_t values[1];
   video_views_map_t map;
   unsigned frame, slot = 0, retired = 0;
   int gen = 0, pending = -1;
   screens_presets_write();
   screens_test_core();
   memset(values, 0, sizeof(values));
   strlcpy(store->path[0], "a.slangp", sizeof(store->path[0]));
   for (frame = 0; frame < 34; frame++)
   {
      values[0].shader = frame < 30 ? picks[(frame / 2) % 3]
         : VIDEO_SCREEN_SHADER_NONE;
      if (pending >= 0 && frame == (unsigned)pending + 2)
      {
         screens_shaders_release(slot, gen);
         pending = -1;
      }
      else if (pending >= 0)
         CHECK(store->retired != NULL);
      screens_shaders_frame(values, 1, slang, true, &map);
      CHECK(screens_shaders_alive() <= 3);
      if (map.own & 0x1)
      {
         slot = VIDEO_VIEWS_NIBBLE(map.own_slot, 0);
         gen  = slot < VIDEO_SCREEN_SHADERS_SLOTS ? map.own_gen[slot] : 0;
      }
      else if (gen && pending < 0 && store->retired)
      {
         CHECK(store->retired->gen == gen);
         pending = (int)frame;
         retired++;
      }
   }
   CHECK(retired == 5);
   CHECK(!store->retired && !screens_shaders_alive());
   screens_shaders_done();
}

/* Unload retires every slot; the driver gone frees what is left, clears
 * the report and gives each slot a new generation */
static void test_screen_shader_unload(void)
{
   video_screen_shaders_t *store = screens_shaders();
   const unsigned slang          = 1u << RARCH_SHADER_SLANG;
   video_screen_values_t values[2];
   video_views_map_t map;
   const struct video_shader *preset;
   unsigned slot, other, i;
   int gen, other_gen;
   screens_presets_write();
   screens_test_core();
   memset(values, 0, sizeof(values));
   values[0].shader = values[1].shader = VIDEO_SCREEN_SHADER_FILE;
   strlcpy(store->path[0], "a.slangp", sizeof(store->path[0]));
   strlcpy(store->path[1], "b.slangp", sizeof(store->path[1]));
   screens_shaders_frame(values, 2, slang, true, &map);
   CHECK(map.own == 0x3);
   slot      = VIDEO_VIEWS_NIBBLE(map.own_slot, 0);
   other     = VIDEO_VIEWS_NIBBLE(map.own_slot, 1);
   CHECK(slot < VIDEO_SCREEN_SHADERS_SLOTS
         && other < VIDEO_SCREEN_SHADERS_SLOTS);
   if (     slot >= VIDEO_SCREEN_SHADERS_SLOTS
         || other >= VIDEO_SCREEN_SHADERS_SLOTS)
   {
      screens_shaders_done();
      return;
   }
   gen       = map.own_gen[slot];
   other_gen = map.own_gen[other];
   screens_shaders_release(slot, gen - 1);
   screens_shaders_release(other, other_gen - 1);
   video_screen_shaders_unload(store);
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
      CHECK(!*store->path[i]);
   for (i = 0; i < VIDEO_SCREEN_SHADERS_SLOTS; i++)
      CHECK(!*store->slot[i].path && !store->slot[i].preset);
   CHECK(screens_shaders_alive() == 2);
   screens_shaders_frame(values, 2, slang, true, &map);
   CHECK(!map.own && screens_shaders_alive() == 2);
   screens_shaders_release(slot, gen);
   screens_shaders_release(other, other_gen);
   screens_shaders_frame(values, 2, slang, true, &map);
   CHECK(!store->retired && !screens_shaders_alive());

   /* The driver gone */
   strlcpy(store->path[0], "a.slangp", sizeof(store->path[0]));
   strlcpy(store->path[1], "b.slangp", sizeof(store->path[1]));
   screens_shaders_frame(values, 2, slang, true, &map);
   slot   = VIDEO_VIEWS_NIBBLE(map.own_slot, 0);
   CHECK(map.own == 0x3 && slot < VIDEO_SCREEN_SHADERS_SLOTS);
   if (slot >= VIDEO_SCREEN_SHADERS_SLOTS)
   {
      screens_shaders_done();
      return;
   }
   preset = map.own_preset[slot];
   gen    = map.own_gen[slot];
   retro_atomic_store_release_int(&store->report.built[slot], gen);
   retro_atomic_store_release_int(&store->report.wanted[slot], 1);
   values[1].shader = VIDEO_SCREEN_SHADER_NONE;
   screens_shaders_frame(values, 2, slang, true, &map);
   CHECK(video_screen_shaders_state(store, 0)
         == VIDEO_SCREEN_SHADER_STATE_RUNNING);
   CHECK(store->retired != NULL);
   video_screen_shaders_driver_gone(store);
   CHECK(!store->retired && screens_shaders_alive() == 1);
   for (i = 0; i < VIDEO_SCREEN_SHADERS_SLOTS; i++)
   {
      CHECK(!retro_atomic_load_acquire_int(&store->report.built[i]));
      CHECK(!retro_atomic_load_acquire_int(&store->report.failed[i]));
      CHECK(!retro_atomic_load_acquire_int(&store->report.refused[i]));
      CHECK(!retro_atomic_load_acquire_int(&store->report.released[i]));
      CHECK(!retro_atomic_load_acquire_int(&store->report.wanted[i]));
   }
   CHECK(store->slot[slot].preset == preset
         && store->slot[slot].gen > gen);
   CHECK(video_screen_shaders_state(store, 0)
         == VIDEO_SCREEN_SHADER_STATE_LOADING);
   screens_shaders_frame(values, 2, slang, true, &map);
   CHECK(map.own == 0x1 && map.own_preset[slot] == preset);
   CHECK(map.own_gen[slot] == store->slot[slot].gen);
   screens_shaders_done();
}

/* The global values: used where the core gives none, out of range
 * read as Default, and Default not written */
static void test_config_inset_globals(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   settings_t *settings = config_get_ptr();
   config_file_t *conf;
   unsigned value       = 0;
   load_fixture(
         "video_screen2_size = \"30\"\n"
         "video_screen3_corner = \"9\"\n"
         "video_screen3_opacity = \"5\"\n");
   CHECK(settings->uints.video_screen_size[1] == 30);
   CHECK(!settings->uints.video_screen_corner[1]);
   CHECK(!settings->uints.video_screen_opacity[1]);
   CHECK(!settings->uints.video_screen_corner[2]);
   CHECK(!settings->uints.video_screen_opacity[2]);
   screens_test_core();
   window_test_begin();
   settings->bools.video_windows_enable = false;
   screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_OVER,
         RETRO_VIDEO_SCREEN_STATE_ACTIVE);
   screens[1].size = 0.0f;
   CHECK(video_driver_set_views(&map));
   window_test_run();
   CHECK(window_test_seen_views.over == 0x2u);
   CHECK(window_test_seen_views.size[1] == 0.30f);
   window_test_end();
   screens_test_core_done();
   settings->bools.config_save_minimal = false;
   CHECK(config_save_file(saved_path));
   conf = config_file_new_from_path_to_string(saved_path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(config_get_uint(conf, "video_screen2_size", &value)
            && value == 30);
      CHECK(config_get_entry(conf, "video_screen2_corner") == NULL);
      CHECK(config_get_entry(conf, "video_screen2_opacity") == NULL);
      CHECK(config_get_entry(conf, "video_screen1_size") == NULL);
      CHECK(config_get_entry(conf, "video_screen3_corner") == NULL);
      config_file_free(conf);
   }
   settings->uints.video_screen_size[1] = 0;
}

/* An absent screen's window goes, and comes back where it was; nothing
 * of the user's is written */
static void test_window_absent_back(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   video_window_display_t displays[2];
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   unsigned saved_pos             = settings->uints.video_screen_window_pos[1];
   unsigned saved_dims            = settings->uints.video_screen_window_dims[1];
   bool saved_pos_set             = settings->bools.video_screen_window_pos_set[1];
   unsigned i;
   screens_test_core();
   window_test_begin();
   screens_test_monitors();
   settings->uints.video_screen_window_pos[1]     = VIDEO_POS_PACK(40, 50);
   settings->uints.video_screen_window_dims[1]    = VIDEO_SCALE_PACK(320, 240);
   settings->bools.video_screen_window_pos_set[1] = true;
   for (i = 0; i < 3; i++)
   {
      screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
            i == 1 ? RETRO_VIDEO_SCREEN_STATE_ABSENT
            : RETRO_VIDEO_SCREEN_STATE_ACTIVE);
      CHECK(video_driver_set_views(&map));
      window_test_run();
      if (i == 1)
      {
         CHECK(!window_test_seen.window_screens[1]);
         CHECK(!(video_st->windows_wanted & 2u));
         CHECK(window_test_placements() == 1);
         CHECK(string_is_equal(video_st->screens_routed[1],
                  VIDEO_WINDOW_DISPLAY_OFF));
      }
      else
      {
         CHECK(window_test_seen.window_screens[1] == 2u);
         CHECK(window_test_seen.settings[1].pos == VIDEO_POS_PACK(40, 50));
         CHECK(window_test_seen.settings[1].dims
               == VIDEO_SCALE_PACK(320, 240));
         CHECK(window_test_seen.settings[1].pos_set);
         CHECK(window_test_placements() == 1);
      }
      CHECK(settings->uints.video_screen_window_pos[1]
            == VIDEO_POS_PACK(40, 50));
      CHECK(settings->uints.video_screen_window_dims[1]
            == VIDEO_SCALE_PACK(320, 240));
      CHECK(settings->bools.video_screen_window_pos_set[1]);
      CHECK(!*settings->arrays.video_screen_display[1]);
      CHECK(!video_st->screen_prefs.set[1] && !video_st->screen_prefs.dirty);
      CHECK(video_st->windows_closed_attached == 0);
   }
   /* On a display list: no Presentation while it is absent */
   window_test_display(&displays[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "Built-in Screen");
   window_test_display(&displays[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "Screen-2");
   video_driver_publish_window_displays(displays, 2);
   for (i = 0; i < 2; i++)
   {
      screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
            i ? RETRO_VIDEO_SCREEN_STATE_ABSENT
            : RETRO_VIDEO_SCREEN_STATE_ACTIVE);
      CHECK(video_driver_set_views(&map));
      window_test_run();
      CHECK(i ? !window_test_seen.display : window_test_seen.display != 0);
      CHECK(window_test_seen.window_screens[VIDEO_WINDOWS_PRESENTATION]
            == (i ? 0u : 2u));
   }
   /* Its map cleared, the core hides nothing it left out before */
   map.num_views = 0;
   CHECK(video_driver_set_views(&map));
   window_test_run();
   CHECK(!*video_st->screens_routed[1]);
   screens_test_monitors_done();
   window_test_end();
   settings->uints.video_screen_window_pos[1]     = saved_pos;
   settings->uints.video_screen_window_dims[1]    = saved_dims;
   settings->bools.video_screen_window_pos_set[1] = saved_pos_set;
   screens_test_core_done();
}

/* Screen 0 left out: the main window shows nothing, screen 1 keeps its
 * own window, and screen 0 is routed nowhere */
static void test_window_screen0_left_out(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   video_driver_state_t *video_st = video_state_get_ptr();
   screens_test_core();
   window_test_begin();
   screens_test_monitors();
   screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
         RETRO_VIDEO_SCREEN_STATE_ACTIVE);
   screens[0].show = RETRO_VIDEO_SCREEN_SHOW_HIDDEN;
   CHECK(video_driver_set_views(&map));
   window_test_run();
   CHECK(window_test_placements() == 0);
   CHECK(window_test_seen.plan.main_mask == 0u);
   CHECK(window_test_seen.plan.hidden_mask & 1u);
   CHECK(window_test_seen.window_screens[1] == 2u);
   CHECK(string_is_equal(video_st->screens_routed[0],
            VIDEO_WINDOW_DISPLAY_OFF));
   CHECK(!*video_st->screens_routed[1]);
   screens_test_monitors_done();
   window_test_end();
   screens_test_core_done();
}

/* Three 4x1 screens in window_test_run()'s 8x2 frame: 0 and 1 side by
 * side, 2 under 0 */
static void screens_test_three(struct retro_video_views *map,
      struct retro_video_view *views, struct retro_video_screen *screens)
{
   unsigned i;
   memset(views, 0, 3 * sizeof(*views));
   memset(screens, 0, 3 * sizeof(*screens));
   for (i = 0; i < 3; i++)
   {
      views[i].x      = (i & 1) * 4;
      views[i].y      = i / 2;
      views[i].width  = 4;
      views[i].height = 1;
      views[i].screen = i;
   }
   memset(map, 0, sizeof(*map));
   map->views       = views;
   map->num_views   = 3;
   map->flags       = RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   map->screens     = screens;
   map->num_screens = 3;
}

/* An inset goes in its base's window, after it, and has none of its
 * own */
static void test_window_inset_with_base(void)
{
   static struct retro_video_view views[3];
   static struct retro_video_screen screens[3];
   static video_views_layout_t layout;
   struct retro_video_views map;
   settings_t *settings = config_get_ptr();
   screens_test_core();
   window_test_begin();
   screens_test_monitors();
   strlcpy(settings->arrays.video_screen_display[2], "over:2",
         sizeof(settings->arrays.video_screen_display[2]));
   screens_test_three(&map, views, screens);
   CHECK(video_driver_set_views(&map));
   window_test_run();
   CHECK(window_test_seen.plan.separate_mask == 0x2u);
   CHECK(window_test_seen.window_screens[1] == 0x6u);
   CHECK(!window_test_seen.window_screens[2]);
   video_driver_window_layout_screens(&window_test_seen,
         &window_test_settings, window_test_seen.window_screens[1],
         VIDEO_SCALE_PACK(800, 480), &layout);
   CHECK(layout.num_placements == 2);
   CHECK(layout.placements[0].view == 1 && !layout.placements[0].flags);
   CHECK(   layout.placements[1].view  == 2
         && layout.placements[1].flags == VIDEO_VIEWS_PLACEMENT_INSET);
   CHECK(window_test_placements() == 1);
   CHECK(window_test_seen_layout.placements[0].view == 0);
   settings->arrays.video_screen_display[2][0] = '\0';
   screens_test_monitors_done();
   window_test_end();
   screens_test_core_done();
}

/* Screen 0 an inset of a windowed screen: the main window shows none,
 * and its base's window shows both, as its base's */
static void test_window_screen0_inset(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   static video_views_layout_t layout;
   struct retro_video_views map;
   unsigned gen;
   video_driver_state_t *video_st    = video_state_get_ptr();
   settings_t *settings              = config_get_ptr();
   const video_screen_prefs_t *prefs = &video_st->screen_prefs;
   screens_test_core();
   window_test_begin();
   screens_test_monitors();
   strlcpy(settings->arrays.video_screen_display[0], "over:2",
         sizeof(settings->arrays.video_screen_display[0]));
   strlcpy(settings->arrays.video_screen_display[1], "HDMI-A-1",
         sizeof(settings->arrays.video_screen_display[1]));
   screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
         RETRO_VIDEO_SCREEN_STATE_ACTIVE);
   screens[1].size = 0.0f;
   CHECK(video_driver_set_views(&map));
   window_test_run();
   CHECK(window_test_placements() == 0);
   CHECK(window_test_seen.plan.main_mask == 0u);
   CHECK(window_test_seen.window_screens[1] == 0x3u);
   video_driver_window_layout_screens(&window_test_seen,
         &window_test_settings, window_test_seen.window_screens[1],
         VIDEO_SCALE_PACK(800, 480), &layout);
   CHECK(   layout.num_placements == 2 && layout.placements[0].view == 1
         && layout.placements[1].view  == 0
         && layout.placements[1].flags == VIDEO_VIEWS_PLACEMENT_INSET);
   CHECK(string_is_equal(video_st->screens_routed[0],
            video_st->screens_routed[1]));
   CHECK(string_is_equal(video_st->screens_routed[0], "HDMI-A-1"));
   /* The fullscreen hotkey flips its base's */
   window_test_driver.focus = window_test_focus;
   window_test_has_focus    = true;
   gen = video_driver_window_generation();
   video_driver_publish_window_focus(1, gen, true);
   window_test_draw_window(1, gen);
   CHECK(video_driver_window_fullscreen_toggle());
   CHECK(prefs->values[1].window_fullscreen);
   CHECK(!prefs->values[0].window_fullscreen);
   video_driver_publish_window_layout(1, 0, 0, NULL, NULL, 0, 0);
   settings->arrays.video_screen_display[0][0] = '\0';
   settings->arrays.video_screen_display[1][0] = '\0';
   screens_test_monitors_done();
   input_driver_hold_clear();
   window_test_end();
   screens_test_core_done();
}

/* On a platform's display list an inset is routed as its base, and
 * goes on its base's Presentation */
static void test_route_inset_as_base(void)
{
   static struct retro_video_view views[3];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   video_window_display_t displays[2];
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   screens_test_core();
   window_test_begin();
   screens_test_kept_count = window_test_displays(screens_test_kept,
         VIDEO_WINDOW_DISPLAYS_MAX);
   window_test_display(&displays[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "Built-in Screen");
   window_test_display(&displays[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "Screen-2");
   video_driver_publish_window_displays(displays, 2);
   strlcpy(settings->arrays.video_screen_display[1], "Screen-2",
         sizeof(settings->arrays.video_screen_display[1]));
   strlcpy(settings->arrays.video_screen_display[2], "over:2",
         sizeof(settings->arrays.video_screen_display[2]));
   screens_test_three(&map, views, screens);
   CHECK(video_driver_set_views(&map));
   window_test_run();
   CHECK(string_is_equal(video_st->screens_routed[2], "Screen-2"));
   CHECK(window_test_seen.display == 2);
   CHECK(window_test_seen.window_screens[VIDEO_WINDOWS_PRESENTATION]
         == 0x6u);
   CHECK(window_test_placements() == 1);
   settings->arrays.video_screen_display[1][0] = '\0';
   settings->arrays.video_screen_display[2][0] = '\0';
   screens_test_monitors_done();
   window_test_end();
   screens_test_core_done();
}

/* The core's OVER on two panels, both screens on Auto: no Presentation
 * for the inset, which stays with its base */
static void test_route_core_over_auto(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   video_window_display_t displays[2];
   video_driver_state_t *video_st = video_state_get_ptr();
   screens_test_core();
   window_test_begin();
   screens_test_kept_count = window_test_displays(screens_test_kept,
         VIDEO_WINDOW_DISPLAYS_MAX);
   window_test_display(&displays[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "Built-in Screen");
   window_test_display(&displays[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "Screen-2");
   video_driver_publish_window_displays(displays, 2);
   screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_OVER,
         RETRO_VIDEO_SCREEN_STATE_ACTIVE);
   screens[1].size = 0.0f;
   CHECK(video_driver_set_views(&map));
   window_test_run();
   CHECK(video_st->views_core.over == 0x2u);
   CHECK(window_test_seen.display == 0);
   CHECK(window_test_seen.plan.main_mask == 0x1u);
   CHECK(window_test_placements() == 2);
   screens_test_monitors_done();
   window_test_end();
   screens_test_core_done();
}

/* In its base's window a point on the inset is the inset's, or with
 * the inset NO_INPUT its base's */
static void test_window_pointer_inset(void)
{
   static struct retro_video_view views[3];
   static struct retro_video_screen screens[3];
   static video_views_layout_t layout;
   struct retro_video_views map;
   const video_views_rect_t *in = &layout.placements[1].dst;
   settings_t *settings         = config_get_ptr();
   uint32_t pos;
   unsigned i, gen;
   screens_test_core();
   window_test_begin();
   screens_test_monitors();
   strlcpy(settings->arrays.video_screen_display[2], "over:2",
         sizeof(settings->arrays.video_screen_display[2]));
   gen = video_driver_window_generation();
   for (i = 0; i < 2; i++)
   {
      screens_test_three(&map, views, screens);
      if (i)
         screens[2].flags = RETRO_VIDEO_SCREEN_FLAG_NO_INPUT;
      CHECK(video_driver_set_views(&map));
      window_test_run();
      CHECK(window_test_seen.window_screens[1] == 0x6u);
      video_driver_window_layout_screens(&window_test_seen,
            &window_test_settings, window_test_seen.window_screens[1],
            VIDEO_SCALE_PACK(800, 480), &layout);
      CHECK(layout.num_placements == 2);
      video_driver_publish_window_layout(1, gen, window_test_seen.display,
            &layout, &window_test_seen.core, window_test_seen.core_dims,
            VIDEO_SCALE_PACK(800, 480));
      pos = 0;
      CHECK(video_driver_translate_window_point(1, gen,
               VIDEO_POS_X(in->pos) + (int)VIDEO_SCALE_W(in->dims) / 2,
               VIDEO_POS_Y(in->pos) + (int)VIDEO_SCALE_H(in->dims) / 2,
               true, &pos));
      CHECK(window_test_pixel(VIDEO_POS_Y(pos), 2) == (i ? 0 : 1));
   }
   video_driver_publish_window_layout(1, 0, 0, NULL, NULL, 0, 0);
   settings->arrays.video_screen_display[2][0] = '\0';
   screens_test_monitors_done();
   window_test_end();
   screens_test_core_done();
}

/* A views core's window bounds go to its store, not the settings */
static void test_window_bounds_per_core(void)
{
   video_driver_state_t *video_st     = video_state_get_ptr();
   settings_t *settings               = config_get_ptr();
   const video_screen_prefs_t *prefs  = &video_st->screen_prefs;
   unsigned saved_pos                 = settings->uints.video_screen_window_pos[1];
   unsigned saved_dims                = settings->uints.video_screen_window_dims[1];
   bool saved_pos_set                 = settings->bools.video_screen_window_pos_set[1];
   const unsigned moved               =
        VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_X)
      | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_Y)
      | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_POS_SET)
      | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_WIDTH)
      | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_HEIGHT);
   screens_test_core();
   window_test_begin();
   CHECK(prefs->in_use);
   window_test_run();
   CHECK(window_test_seen.window_screens[1] == 2u);
   settings->flags &= ~SETTINGS_FLG_MODIFIED;
   video_driver_publish_window_bounds(1, 2u, video_st->windows_edit[1],
         VIDEO_POS_PACK(300, 200), VIDEO_SCALE_PACK(500, 400), true);
   window_test_run();
   CHECK(prefs->set[1] == moved);
   CHECK(prefs->values[1].window_pos == VIDEO_POS_PACK(300, 200));
   CHECK(prefs->values[1].window_dims == VIDEO_SCALE_PACK(500, 400));
   CHECK(prefs->values[1].window_pos_set);
   CHECK(prefs->dirty);
   CHECK(window_test_seen.settings[1].pos == VIDEO_POS_PACK(300, 200));
   CHECK(window_test_seen.settings[1].dims == VIDEO_SCALE_PACK(500, 400));
   CHECK(window_test_seen.settings[1].pos_set);
   /* Resized only: the position stays */
   video_driver_publish_window_bounds(1, 2u, video_st->windows_edit[1],
         VIDEO_POS_PACK(9, 9), VIDEO_SCALE_PACK(600, 450), false);
   window_test_run();
   CHECK(prefs->values[1].window_dims == VIDEO_SCALE_PACK(600, 450));
   CHECK(prefs->values[1].window_pos == VIDEO_POS_PACK(300, 200));
   CHECK(settings->uints.video_screen_window_pos[1] == saved_pos);
   CHECK(settings->uints.video_screen_window_dims[1] == saved_dims);
   CHECK(settings->bools.video_screen_window_pos_set[1] == saved_pos_set);
   CHECK(!(settings->flags & SETTINGS_FLG_MODIFIED));
   window_test_end();
   screens_test_core_done();
}

static video_window_common_t *screens_test_window_at(unsigned screen)
{
   return screen == 1 ? &screens_test_window : NULL;
}

/* A geometry change of that window as a context reports it: judged by
 * video_window_moved(), drained, and its bounds published as the
 * drivers publish them; then a frame */
static void screens_test_geometry(unsigned pos, unsigned dims,
      retro_time_t now)
{
   video_window_event_t events[4];
   unsigned i, count;
   video_window_moved(&screens_test_window, pos, true, dims, true, now);
   screens_test_window.pos      = pos;
   screens_test_native.dims     = dims;
   screens_test_window.pending |= VIDEO_WINDOW_EVENT_BIT(GEOMETRY);
   count = video_windows_drain(&screens_test_window, screens_test_window_at,
         events, sizeof(events) / sizeof(events[0]));
   for (i = 0; i < count; i++)
      if (     events[i].kind == VIDEO_WINDOW_EVENT_GEOMETRY
            && events[i].save_dims)
         video_driver_publish_window_bounds(1, 2u,
               video_state_get_ptr()->windows_edit[1], events[i].save_pos,
               events[i].save_dims, events[i].save_moved);
   window_test_run();
}

/* Where RetroArch and the window manager put a views core's window is
 * not the user's choice: quitting leaves no window entry in the core's
 * file. A resize by the user is one. */
static void test_window_placement_not_per_core(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   video_screen_prefs_t *prefs    = &video_st->screen_prefs;
   unsigned kept_pos              = settings->uints.video_screen_window_pos[1];
   unsigned kept_dims             = settings->uints.video_screen_window_dims[1];
   bool kept_pos_set              = settings->bools.video_screen_window_pos_set[1];
   bool kept_save_on_exit         = settings->bools.config_save_on_exit;
   const retro_time_t opened      = 10000000;
   const retro_time_t settled     = opened + VIDEO_WINDOW_SETTLE_USEC + 1000;
   const unsigned window_bits     =
        VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_X)
      | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_Y)
      | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_WIDTH)
      | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_HEIGHT)
      | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_POS_SET);
   char path[PATH_MAX_LENGTH];
   unsigned size = 0;
   int x         = 0;
   config_file_t *conf;
   screens_file_begin("video_views window", path, sizeof(path));
   settings->uints.video_screen_window_pos[1]     = 0;
   settings->uints.video_screen_window_dims[1]    = 0;
   settings->bools.video_screen_window_pos_set[1] = false;
   settings->bools.config_save_on_exit            = false;
   screens_test_core();
   strlcpy(prefs->library_name, "video_views window",
         sizeof(prefs->library_name));
   window_test_begin();
   window_test_run();
   CHECK(prefs->in_use);
   CHECK(window_test_seen.window_screens[1] == 2u);
   /* Opened at the automatic size; the window manager decorates and
    * confirms it, then repeats it once settled */
   memset(&screens_test_window, 0, sizeof(screens_test_window));
   memset(&screens_test_native, 0, sizeof(screens_test_native));
   screens_test_window.owner          = &screens_test_window;
   screens_test_window.native         = &screens_test_native;
   screens_test_window.request.screen = 1;
   video_window_placed(&screens_test_window, VIDEO_POS_PACK(100, 80),
         VIDEO_SCALE_PACK(640, 480), opened);
   screens_test_geometry(VIDEO_POS_PACK(102, 110),
         VIDEO_SCALE_PACK(640, 480), opened + 1000);
   screens_test_geometry(VIDEO_POS_PACK(102, 110),
         VIDEO_SCALE_PACK(640, 480), settled);
   /* Quit: the bounds are taken, then the core's file is saved */
   video_driver_take_window_bounds();
   retroarch_save_for_suspend();
   CHECK(!(prefs->set[1] & window_bits));
   CHECK(!path_is_valid(path));
   /* The user resizes it */
   screens_test_geometry(VIDEO_POS_PACK(102, 110),
         VIDEO_SCALE_PACK(800, 600), settled + 1000);
   video_driver_take_window_bounds();
   retroarch_save_for_suspend();
   conf = config_file_new_from_path_to_string(path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(config_get_uint(conf, "video_screen2_window_width", &size)
            && size == 800);
      CHECK(config_get_uint(conf, "video_screen2_window_height", &size)
            && size == 600);
      CHECK(!config_get_int(conf, "video_screen2_window_x", &x));
      config_file_free(conf);
   }
   CHECK(settings->uints.video_screen_window_dims[1] == 0);
   window_test_end();
   screens_test_core_done();
   filestream_delete(path);
   settings->uints.video_screen_window_pos[1]     = kept_pos;
   settings->uints.video_screen_window_dims[1]    = kept_dims;
   settings->bools.video_screen_window_pos_set[1] = kept_pos_set;
   settings->bools.config_save_on_exit            = kept_save_on_exit;
   screens_file_end();
}

/* The fullscreen hotkey on a views core's screen window flips the
 * core's choice */
static void test_window_fullscreen_hotkey_per_core(void)
{
   unsigned gen;
   video_driver_state_t *video_st    = video_state_get_ptr();
   settings_t *settings              = config_get_ptr();
   const video_screen_prefs_t *prefs = &video_st->screen_prefs;
   bool *fullscreen                  =
      settings->bools.video_screen_window_fullscreen;
   fullscreen[1] = false;
   screens_test_core();
   window_test_begin();
   window_test_driver.focus = window_test_focus;
   window_test_has_focus    = true;
   screens_test_monitors();
   window_test_run();
   CHECK(window_test_seen.window_screens[1] == 2u);
   gen = video_driver_window_generation();
   video_driver_publish_window_focus(1, gen, true);
   window_test_draw_window(1, gen);
   settings->flags &= ~SETTINGS_FLG_MODIFIED;
   CHECK(video_driver_window_fullscreen_toggle());
   CHECK(prefs->set[1]
         == VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_FULLSCREEN));
   CHECK(prefs->values[1].window_fullscreen);
   CHECK(!fullscreen[1]);
   CHECK(!(settings->flags & SETTINGS_FLG_MODIFIED));
   window_test_run();
   CHECK(window_test_seen.settings[1].fullscreen);
   CHECK(video_driver_window_fullscreen_toggle());
   CHECK(!prefs->values[1].window_fullscreen && !fullscreen[1]);
   video_driver_publish_window_layout(1, 0, 0, NULL, NULL, 0, 0);
   screens_test_monitors_done();
   input_driver_hold_clear();
   window_test_end();
   screens_test_core_done();
}

#ifdef HAVE_OPENXR
/* video_views_xr_reset()'s values */
static bool xr_is_default(const video_screen_xr_t *xr)
{
   return xr->x == 0.0f && xr->y == 0.0f && xr->z == 0.0f
      && xr->yaw == 0.0f && xr->pitch == 0.0f && xr->roll == 0.0f
      && xr->scale == 1.0f && xr->visible;
}

/* Edit mode's place for a views core's screen goes to its store; its
 * reset stores the built-in placement and Visible there */
static void test_xr_edit_per_core(void)
{
   video_screen_values_t values;
   video_screen_xr_t moved, got;
   video_driver_state_t *video_st    = video_state_get_ptr();
   settings_t *settings              = config_get_ptr();
   const video_screen_prefs_t *prefs = &video_st->screen_prefs;
   load_fixture("video_driver = \"glcore\"\n");
   xr_edit_screen2_moved(settings);
   config_get_video_screen_xr(1, &moved);
   config_set_video_screen_xr(1, NULL);
   screens_test_core();
   window_test_views();
   CHECK(prefs->in_use);
   settings->flags &= ~SETTINGS_FLG_MODIFIED;
   config_set_video_screen_xr(1, &moved);
   CHECK(prefs->set[1] == VIDEO_SCREEN_PREF_XR_PLACE);
   CHECK(prefs->dirty);
   CHECK(!(settings->flags & SETTINGS_FLG_MODIFIED));
   CHECK(settings->floats.video_screen_xr_x[1] == 0.0f);
   CHECK(settings->floats.video_screen_xr_z[1] == 0.0f);
   CHECK(settings->floats.video_screen_xr_yaw[1] == 0.0f);
   CHECK(settings->floats.video_screen_xr_scale[1] == 1.0f);
   CHECK(settings->bools.video_screen_xr_visible[1]);
   config_get_video_screen_xr(1, &got);
   CHECK(got.x == moved.x && got.y == moved.y && got.z == moved.z
         && got.yaw == moved.yaw && got.pitch == moved.pitch
         && got.roll == moved.roll && got.scale == moved.scale);
   CHECK(got.visible);
   /* Reset covers Visible too, and beats a global placement */
   memset(&values, 0, sizeof(values));
   video_driver_screen_set(1,
         VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_XR_VISIBLE), &values);
   config_get_video_screen_xr(1, &got);
   CHECK(!got.visible);
   settings->floats.video_screen_xr_x[1] = 0.5f;
   config_set_video_screen_xr(1, NULL);
   CHECK(prefs->set[1] == VIDEO_SCREEN_PREF_XR_ALL);
   config_get_video_screen_xr(1, &got);
   CHECK(xr_is_default(&got));
   CHECK(settings->floats.video_screen_xr_x[1] == 0.5f);
   CHECK(!(settings->flags & SETTINGS_FLG_MODIFIED));
   video_driver_clear_views();
   screens_test_core_done();
}
#endif

/* Device @i's left button and motion, and the touches down in a list */
#define WINDOW_TEST_LEFT(i) input_driver_device_state(i, RETRO_DEVICE_MOUSE, \
      0, RETRO_DEVICE_ID_MOUSE_LEFT)
#define WINDOW_TEST_MOTION(i) input_driver_device_state(i, \
      RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_X)
#define WINDOW_TEST_TOUCHES(device) input_driver_device_state(0, device, \
      0, RETRO_DEVICE_ID_POINTER_COUNT)

/* Input from a screen's window that goes is let go; the main window's
 * is kept */
static void test_window_pointer_release(void)
{
   settings_t *settings           = config_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   input_pointer_frame_t frames[2];
   input_video_window_t windows[2];
   uint32_t touches[2];
   unsigned off;

   memset(frames, 0, sizeof(frames));
   memset(windows, 0, sizeof(windows));
   frames[0].pos         = VIDEO_POS_PACK(10, 10);
   frames[0].rel         = VIDEO_POS_PACK(3, -4);
   frames[0].buttons     = INPUT_POINTER_LEFT;
   frames[1]             = frames[0];
   windows[1].window     = 1;
   touches[0]            = VIDEO_POS_PACK(10, 10);
   touches[1]            = VIDEO_POS_PACK(10, 10);

   window_test_begin();
   /* Display Off for Screen 2, then the windows off */
   for (off = 0; off < 2; off++)
   {
      settings->arrays.video_screen_display[1][0] = '\0';
      settings->bools.video_windows_enable        = true;
      window_test_run();
      CHECK(video_st->windows_wanted == 2u);
      windows[1].generation = video_driver_window_generation();
      window_test_draw_window(1, windows[1].generation);
      input_driver_publish_window_pointers(frames, windows, 2,
            INPUT_POINTERS_WINDOWS_SECOND);
      input_driver_publish_window_touches(touches, windows, 2, 3u, 3u);
      CHECK(WINDOW_TEST_LEFT(1) == 1);
      CHECK(WINDOW_TEST_MOTION(1) == 3);
      CHECK(WINDOW_TEST_TOUCHES(RARCH_DEVICE_POINTER_SECOND) == 1);

      if (off)
         settings->bools.video_windows_enable = false;
      else
         strlcpy(settings->arrays.video_screen_display[1],
               VIDEO_WINDOW_DISPLAY_OFF,
               sizeof(settings->arrays.video_screen_display[1]));
      window_test_run();
      CHECK(video_st->windows_wanted == 0);
      CHECK(WINDOW_TEST_LEFT(1) == 0);
      CHECK(WINDOW_TEST_MOTION(1) == 0);
      CHECK(WINDOW_TEST_TOUCHES(RARCH_DEVICE_POINTER_SECOND) == 0);
      CHECK(WINDOW_TEST_LEFT(0) == 1);
      CHECK(WINDOW_TEST_MOTION(0) == 3);
      CHECK(WINDOW_TEST_TOUCHES(RETRO_DEVICE_POINTER) == 1);
      /* Its renderer lets it go; a driver still holding the press there
       * publishes it again, and it stays let go */
      video_driver_publish_window_layout(1, 0, 0, NULL, NULL, 0, 0);
      input_driver_publish_window_pointers(frames, windows, 2,
            INPUT_POINTERS_WINDOWS_SECOND);
      input_driver_publish_window_touches(touches, windows, 2, 3u, 3u);
      CHECK(WINDOW_TEST_LEFT(1) == 0);
      CHECK(WINDOW_TEST_TOUCHES(RARCH_DEVICE_POINTER_SECOND) == 0);
      CHECK(WINDOW_TEST_LEFT(0) == 1);
      CHECK(WINDOW_TEST_TOUCHES(RETRO_DEVICE_POINTER) == 1);
   }
   settings->arrays.video_screen_display[1][0] = '\0';
   input_driver_publish_pointers(frames, 0, 0);
   input_driver_publish_touches(touches, 0, 0, 0);
   window_test_end();
}

/* The menu up in the main window, a finger resting on Screen 2's own
 * window and a tap on the main window: the menu reads the tap */
static void test_window_menu_main_touch(void)
{
   static input_driver_t driver;
   struct video_viewport vp;
   input_pointer_frame_t frame;
   input_video_window_t windows[2];
   uint32_t touches[2];
   const input_pointer_view_t *view;
   uint32_t pos                   = 0;
   uint32_t screen_pos            = 0;
   video_driver_state_t *video_st = video_state_get_ptr();
   input_driver_state_t *input_st = input_state_get_ptr();
   struct menu_state *menu_st     = menu_state_get_ptr();
   input_driver_t *saved_driver   = input_st->current_driver;
   uint16_t saved_menu_flags      = menu_st->flags;
   video_window_ui_target_t saved_ui =
      video_st->windows_ui[VIDEO_WINDOW_UI_MENU];

   memset(&driver, 0, sizeof(driver));
   driver.input_state    = menu_test_input_state;
   driver.ident          = "menu_main_touch_test";
   memset(&frame, 0, sizeof(frame));
   memset(&vp, 0, sizeof(vp));
   windows[0].window     = 1;
   windows[0].generation = video_driver_window_generation();
   windows[1].window     = 0;
   windows[1].generation = 0;
   touches[0]            = VIDEO_POS_PACK(10, 10);
   touches[1]            = VIDEO_POS_PACK(600, 120);

   window_test_begin();
   window_test_run();
   CHECK(video_st->windows_wanted == 2u);
   window_test_draw_window(1, windows[0].generation);
   input_st->current_driver = &driver;
   video_st->windows_ui[VIDEO_WINDOW_UI_MENU].window = 0;
   menu_st->flags          |= MENU_ST_FLAG_ALIVE;
   input_driver_publish_window_pointers(&frame, NULL, 1, 0);
   input_driver_publish_window_touches(touches, windows, 2, 3u, 3u);
   input_driver_poll_devices();
   view = input_driver_pointer_view();
   CHECK(video_driver_get_viewport_info(&vp));
   CHECK(video_driver_translate_coord_viewport(&vp, 600, 120, &pos,
            &screen_pos, false));
   CHECK(view->flags & INPUT_PTR_VIEW_SCR_PRESSED);
   CHECK(view->scr_pos == screen_pos);
   CHECK(view->flags & INPUT_PTR_VIEW_PTR_PRESSED);
   CHECK(view->ptr_pos == pos);

   menu_st->flags           = saved_menu_flags;
   video_st->windows_ui[VIDEO_WINDOW_UI_MENU] = saved_ui;
   input_st->current_driver = saved_driver;
   input_driver_publish_window_pointers(&frame, NULL, 0, 0);
   input_driver_publish_window_touches(touches, NULL, 0, 0, 0);
   input_driver_poll_devices();
   window_test_end();
}

/* Game Screen 2's window turned: drawn again at the swapped size, the menu
 * lays out at that size */
static void test_window_turned(void)
{
   video_window_display_t displays[2];
   video_views_layout_t layout;
   unsigned dims;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   struct menu_state *menu_st     = menu_state_get_ptr();
   uint16_t saved_menu            = menu_st->flags;
   window_test_display(&displays[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "Built-in Screen");
   window_test_display(&displays[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "Screen-2");
   displays[1].dims = VIDEO_SCALE_PACK(1240, 1080);
   window_test_begin();
   video_driver_publish_window_displays(displays, 2);
   /* The menu open in Game Screen 2's window, drawn at 1240x1080 */
   video_driver_clear_views();
   settings->uints.video_menu_follows = 1;
   menu_st->flags |= MENU_ST_FLAG_ALIVE;
   window_test_run();
   CHECK(window_test_seen.display == 2);
   video_driver_window_layout_screens(&window_test_seen,
         &window_test_settings, 0, VIDEO_SCALE_PACK(1240, 1080), &layout);
   video_driver_publish_window_layout(VIDEO_WINDOWS_PRESENTATION, 7, 2,
         &layout, &window_test_seen.core, window_test_seen.core_dims,
         VIDEO_SCALE_PACK(1240, 1080));
   window_test_run();
   CHECK(video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_MENU)
         == VIDEO_SCALE_PACK(1240, 1080));
   /* Turned: the same window drawn at 1080x1240 */
   video_driver_window_layout_screens(&window_test_seen,
         &window_test_settings, 0, VIDEO_SCALE_PACK(1080, 1240), &layout);
   video_driver_publish_window_layout(VIDEO_WINDOWS_PRESENTATION, 7, 2,
         &layout, &window_test_seen.core, window_test_seen.core_dims,
         VIDEO_SCALE_PACK(1080, 1240));
   CHECK(video_driver_window_shown(VIDEO_WINDOWS_PRESENTATION, &dims)
         == 2);
   CHECK(dims == VIDEO_SCALE_PACK(1080, 1240));
   window_test_run();
   CHECK(video_driver_get_ui_layer_window(VIDEO_WINDOW_UI_MENU)
         == VIDEO_WINDOWS_PRESENTATION);
   CHECK(video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_MENU)
         == VIDEO_SCALE_PACK(1080, 1240));
   CHECK(!video_st->windows_ui[VIDEO_WINDOW_UI_MENU].wait);
   /* The next frame is laid out at it */
   window_test_run();
   CHECK(window_test_seen.ui[VIDEO_WINDOW_UI_MENU].dims
         == VIDEO_SCALE_PACK(1080, 1240));
   settings->uints.video_menu_follows = 0;
   menu_st->flags                     = saved_menu;
   video_driver_publish_window_layout(VIDEO_WINDOWS_PRESENTATION, 0, 0,
         NULL, NULL, 0, 0);
   window_test_end();
}

/* A touch on a turned window maps through the layout drawn at the new
 * size, from the first read after it was published */
static void test_window_turned_touch(void)
{
   const uint32_t oob = VIDEO_POS_PACK(-0x8000, -0x8000);
   video_windows_frame_t snap;
   video_views_layout_settings_t layout_settings;
   struct retro_video_view v[3];
   video_views_layout_t wide;
   video_views_layout_t tall;
   const video_views_rect_t *dst = &tall.placements[0].dst;
   uint32_t pos;
   unsigned gen;
   int x, y;
   memset(&snap, 0, sizeof(snap));
   memset(&layout_settings, 0, sizeof(layout_settings));
   memset(v, 0, sizeof(v));
   /* The 3DS map of test_window_pointer_mapping(): the lower screen,
    * 320x240 at (240, 240) of an 800x480 frame */
   v[0].width = v[1].width = 400;
   v[0].height = v[1].height = 240;
   v[1].x      = 400;
   v[0].eye    = RETRO_VIDEO_VIEW_EYE_LEFT;
   v[1].eye    = RETRO_VIDEO_VIEW_EYE_RIGHT;
   v[2].x      = 240;
   v[2].y      = 240;
   v[2].width  = 320;
   v[2].height = 240;
   v[2].screen = 1;
   CHECK(video_views_validate(v, 3, &snap.core));
   snap.core_dims = VIDEO_SCALE_PACK(800, 480);
   video_driver_window_layout_screens(&snap, &layout_settings, 2u,
         VIDEO_SCALE_PACK(1240, 1080), &wide);
   video_driver_window_layout_screens(&snap, &layout_settings, 2u,
         VIDEO_SCALE_PACK(1080, 1240), &tall);
   CHECK(wide.num_placements == 1 && tall.num_placements == 1);
   /* Above the tall layout's screen, on the wide one's */
   x = (int)VIDEO_SCALE_W(dst->dims) / 2;
   y = VIDEO_POS_Y(dst->pos) / 2;
   CHECK(y > VIDEO_POS_Y(wide.placements[0].dst.pos));
   gen = video_driver_window_generation();
   video_driver_publish_window_layout(1, gen, 2, &wide, &snap.core,
         snap.core_dims, VIDEO_SCALE_PACK(1240, 1080));
   /* Drawn there, and seen by a frame */
   CHECK(video_driver_window_shown(1, NULL) == 2);
   CHECK(video_driver_translate_window_point(1, gen, x, y, true, &pos));
   CHECK(pos != oob);
   /* Turned, and read before any frame looks */
   video_driver_publish_window_layout(1, gen, 2, &tall, &snap.core,
         snap.core_dims, VIDEO_SCALE_PACK(1080, 1240));
   CHECK(video_driver_translate_window_point(1, gen, x, y, true, &pos));
   CHECK(pos == oob);
   x = VIDEO_POS_X(dst->pos) + (int)VIDEO_SCALE_W(dst->dims) / 2;
   y = VIDEO_POS_Y(dst->pos) + (int)VIDEO_SCALE_H(dst->dims) / 2;
   CHECK(video_driver_translate_window_point(1, gen, x, y, true, &pos));
   CHECK(window_test_pixel(VIDEO_POS_X(pos), 800) == 400);
   CHECK(window_test_pixel(VIDEO_POS_Y(pos), 480) == 360);
   video_driver_publish_window_layout(1, gen, 0, NULL, NULL, 0, 0);
   CHECK(!video_driver_translate_window_point(1, gen, x, y, true, &pos));
}

/* A display turned: the list again with its size swapped, the names
 * the same. Placement goes by name, so nothing moves, and a move
 * RetroArch gave up is not asked again. Cocoon's start on the bottom
 * panel, as in test_window_moves(). */
static void test_window_turned_display(void)
{
   video_window_display_t displays[2];
   video_views_layout_t layout;
   unsigned display, separate, main_mask, host;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   window_test_display(&displays[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "Built-in Screen");
   window_test_display(&displays[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "Screen-2");
   displays[0].dims = VIDEO_SCALE_PACK(1920, 1080);
   displays[1].dims = VIDEO_SCALE_PACK(1240, 1080);
   settings->uints.video_menu_follows = 1;
   window_test_begin();
   video_driver_publish_window_displays(displays, 2);
   window_test_run();
   video_driver_window_layout_screens(&window_test_seen,
         &window_test_settings, 2u, VIDEO_SCALE_PACK(1240, 1080), &layout);
   video_driver_publish_window_layout(VIDEO_WINDOWS_PRESENTATION, 1, 2,
         &layout, &window_test_seen.core, window_test_seen.core_dims,
         VIDEO_SCALE_PACK(1240, 1080));
   window_test_run();
   CHECK(video_st->windows_host.moving == 1);
   /* The move never lands and is given up */
   video_st->windows_host.asked -= VIDEO_WINDOWS_MOVE_USEC;
   window_test_run();
   CHECK(!video_st->windows_host.moving);
   display   = window_test_seen.display;
   separate  = window_test_seen.plan.separate_mask;
   main_mask = window_test_seen.plan.main_mask;
   host      = video_st->windows_host.host;
   /* The top panel turns */
   displays[0].dims = VIDEO_SCALE_PACK(1080, 1920);
   video_driver_publish_window_displays(displays, 2);
   window_test_run();
   CHECK(!video_st->windows_host.moving);
   CHECK(video_st->windows_host.host == host);
   CHECK(window_test_seen.display == display);
   CHECK(window_test_seen.plan.separate_mask == separate);
   CHECK(window_test_seen.plan.main_mask == main_mask);
   settings->uints.video_menu_follows = 0;
   video_driver_publish_window_layout(VIDEO_WINDOWS_PRESENTATION, 0, 0,
         NULL, NULL, 0, 0);
   window_test_end();
   /* The list the later tests expect */
   window_test_display(&displays[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "Built-in Screen");
   window_test_display(&displays[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "Screen-2");
   displays[1].dims = VIDEO_SCALE_PACK(1240, 1080);
   video_driver_publish_window_displays(displays, 2);
}

/* Game Screen 2's display turned while the menu waits for its window: the
 * menu lays out at the size listed now */
static void test_window_turned_waiting(void)
{
   video_window_display_t displays[2];
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   struct menu_state *menu_st     = menu_state_get_ptr();
   uint16_t saved_menu            = menu_st->flags;
   window_test_display(&displays[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "Built-in Screen");
   window_test_display(&displays[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "Screen-2");
   displays[1].dims = VIDEO_SCALE_PACK(1240, 1080);
   window_test_begin();
   video_driver_publish_window_displays(displays, 2);
   /* The menu opens for Game Screen 2, whose window has not drawn */
   video_driver_clear_views();
   settings->uints.video_menu_follows = 1;
   menu_st->flags &= ~MENU_ST_FLAG_ALIVE;
   window_test_run();
   CHECK(!video_st->windows_ui_asked);
   menu_st->flags |= MENU_ST_FLAG_ALIVE;
   window_test_run();
   CHECK(window_test_seen.display == 2);
   CHECK(!video_driver_window_shown(VIDEO_WINDOWS_PRESENTATION, NULL));
   CHECK(video_st->windows_ui[VIDEO_WINDOW_UI_MENU].wait);
   CHECK(video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_MENU)
         == VIDEO_SCALE_PACK(1240, 1080));
   /* Game Screen 2 turns while the menu waits; the test restamps the wait,
    * so the clock cannot run it out */
   displays[1].dims = VIDEO_SCALE_PACK(1080, 1240);
   video_driver_publish_window_displays(displays, 2);
   video_st->windows_ui_asked = 0;
   window_test_run();
   CHECK(window_test_seen.display == 2);
   CHECK(video_st->windows_ui[VIDEO_WINDOW_UI_MENU].wait);
   CHECK(video_driver_get_ui_layer_window(VIDEO_WINDOW_UI_MENU)
         == VIDEO_WINDOWS_PRESENTATION);
   CHECK(video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_MENU)
         == VIDEO_SCALE_PACK(1080, 1240));
   /* The next frame is laid out at it */
   window_test_run();
   CHECK(window_test_seen.ui[VIDEO_WINDOW_UI_MENU].dims
         == VIDEO_SCALE_PACK(1080, 1240));
   /* The list the later tests expect, taken while windows are on */
   displays[1].dims = VIDEO_SCALE_PACK(1240, 1080);
   video_driver_publish_window_displays(displays, 2);
   window_test_run();
   CHECK(!retro_atomic_load_acquire_int(
         &video_st->window_displays.published));
   /* Windows off, so the tests after start afresh */
   settings->bools.video_windows_enable = false;
   window_test_run();
   CHECK(!video_st->windows_ui_asked);
   settings->uints.video_menu_follows = 0;
   menu_st->flags                     = saved_menu;
   window_test_end();
}

#ifdef HAVE_THREADS
#define WINDOW_TEST_GENERATIONS 50000
static unsigned window_test_gens[2 * WINDOW_TEST_GENERATIONS];

static void window_test_allocate(void *data)
{
   unsigned *out = (unsigned*)data;
   unsigned i;
   for (i = 0; i < WINDOW_TEST_GENERATIONS; i++)
      out[i] = video_driver_window_generation();
}

static int window_test_compare(const void *a, const void *b)
{
   unsigned x = *(const unsigned*)a;
   unsigned y = *(const unsigned*)b;
   return (x > y) - (x < y);
}
#endif

static void test_window_generation(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   int saved;
#ifdef HAVE_THREADS
   {
      unsigned i, repeats = 0;
      sthread_t *thread = sthread_create(window_test_allocate,
            window_test_gens + WINDOW_TEST_GENERATIONS);
      CHECK(thread != NULL);
      window_test_allocate(window_test_gens);
      if (thread)
         sthread_join(thread);
      qsort(window_test_gens, 2 * WINDOW_TEST_GENERATIONS,
            sizeof(window_test_gens[0]), window_test_compare);
      for (i = 0; i < 2 * WINDOW_TEST_GENERATIONS; i++)
         if (!window_test_gens[i]
               || (i && window_test_gens[i] == window_test_gens[i - 1]))
            repeats++;
      CHECK(repeats == 0);
   }
#else
   {
      unsigned a = video_driver_window_generation();
      unsigned b = video_driver_window_generation();
      CHECK(a && b && a != b);
   }
#endif
   saved = retro_atomic_load_acquire_int(&video_st->window_generation);
   retro_atomic_store_release_int(&video_st->window_generation, INT_MAX - 1);
   CHECK(video_driver_window_generation() == 0);
   CHECK(video_driver_window_generation() == 0);
   CHECK(retro_atomic_load_acquire_int(&video_st->window_generation) > 0);
   retro_atomic_store_release_int(&video_st->window_generation, saved);
}

static video_window_common_t *window_test_kept;

static video_window_common_t *window_test_kept_at(unsigned screen)
{
   return screen == 1 ? window_test_kept : NULL;
}

/* A close and a move no poll had drained when the window was kept
 * reach the driver that takes it; focus the window system gave it
 * meanwhile does not */
static void test_window_kept_pending(void)
{
   video_window_event_t events[8];
   video_window_common_t common;
   video_window_native_t native, taken;
   unsigned i, count;
   unsigned seen = 0;
   int owner     = 0;
   memset(&common, 0, sizeof(common));
   memset(&native, 0, sizeof(native));
   memset(&taken, 0, sizeof(taken));
   common.owner              = &owner;
   common.native             = &native;
   common.request.screen     = 1;
   common.request.generation = 1;
   native.state              = &common;
   native.focused            = true;
   native.presentable        = true;
   common.pending           |= VIDEO_WINDOW_EVENT_BIT(GEOMETRY);
   video_window_mark_closed_by_user(&common);
   video_window_hold(&common, &native);
   common.pending           |= VIDEO_WINDOW_EVENT_BIT(FOCUS_GAIN);
   video_window_adopt(&common, &owner, &taken);
   window_test_kept          = &common;
   count = video_windows_drain(&owner, window_test_kept_at, events,
         ARRAY_SIZE(events));
   window_test_kept          = NULL;
   for (i = 0; i < count; i++)
      seen |= 1u << events[i].kind;
   CHECK(seen & VIDEO_WINDOW_EVENT_BIT(CLOSE));
   CHECK(seen & VIDEO_WINDOW_EVENT_BIT(GEOMETRY));
   CHECK(!(seen & VIDEO_WINDOW_EVENT_BIT(FOCUS_GAIN)));
   CHECK(taken.state == &common && !taken.focused);
}

/* The Display rows replaced the mode and monitor rows */
static void test_window_menu_settings(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   rarch_setting_t *enable;
   unsigned i, restore;
   char name[64];
   load_fixture("");
   for (i = 1; i <= RETRO_VIDEO_VIEWS_MAX; i++)
   {
      snprintf(name, sizeof(name), "video_screen%u_window_mode", i);
      CHECK(menu_setting_find(name) == NULL);
      snprintf(name, sizeof(name), "video_screen%u_window_monitor", i);
      CHECK(menu_setting_find(name) == NULL);
      snprintf(name, sizeof(name), "video_screen%u_display", i);
      CHECK(menu_setting_find(name) != NULL);
   }
   enable = menu_setting_find_enum(MENU_ENUM_LABEL_VIDEO_WINDOWS_ENABLE);
   CHECK(enable != NULL);
   if (!enable)
      return;
   /* A change brings failed and closed windows back */
   video_st->windows_forced_attached = 2u;
   video_st->windows_closed_attached = 2u;
   enable->actions->change(enable);
   CHECK(video_st->windows_forced_attached == 0u);
   CHECK(video_st->windows_closed_attached == 0u);
   /* So does Restore Screen Windows */
   restore = video_st->windows_restore;
   video_st->windows_closed_attached = 2u;
   menu_action("video_screen_windows_restore", MENU_ACTION_OK);
   CHECK(video_st->windows_closed_attached == 0u);
   CHECK(video_st->windows_restore == restore + 1u);
}

static void window_test_named(video_window_display_t *d, unsigned ordinal,
      bool own, const char *name, const char *model, unsigned dims)
{
   window_test_display(d, ordinal, VIDEO_WINDOW_CONNECTION_UNKNOWN, own,
         name);
   strlcpy(d->model, model, sizeof(d->model));
   d->dims = dims;
}

/* The display row: Auto, each display by name, then Off */
static void test_window_menu_display(void)
{
   static video_window_display_t displays[3];
   settings_t *settings           = config_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   char *picked                   = settings->arrays.video_screen_display[1];
   rarch_setting_t *row;
   rarch_setting_t *first;
   char s[128];
   load_fixture("");
   row   = menu_setting_find_enum((enum msg_hash_enums)
         (MENU_ENUM_LABEL_VIDEO_SCREEN_DISPLAY + 1));
   first = menu_setting_find_enum(MENU_ENUM_LABEL_VIDEO_SCREEN_DISPLAY);
   CHECK(row != NULL);
   CHECK(first != NULL);
   CHECK(menu_setting_find_enum((enum msg_hash_enums)
            (MENU_ENUM_LABEL_VIDEO_SCREEN_DISPLAY + RETRO_VIDEO_VIEWS_MAX - 1)) != NULL);
   if (!row || !first)
      return;
   CHECK(string_is_equal(row->name, "video_screen2_display"));
   CHECK(string_is_equal(row->short_description, "Game Screen 2 Display"));
   CHECK(string_is_equal(first->name, "video_screen1_display"));
   CHECK(row->type == ST_STRING_OPTIONS);
   /* The row steps a copy */
   CHECK(row->value.target.string != picked);
   window_test_begin();

   /* Nothing published on the desktop: Auto, Main Window, Both, Over
    * Screen 1 and Off */
   video_driver_publish_window_displays(displays, 0);
   menu_setting_video_screen_display_values();
   CHECK(string_is_equal(row->aux.values, "|main|both|over:1|off"));
   row->actions->repr(row, s, sizeof(s));
   CHECK(string_is_equal(s, "Auto"));
   CHECK(row->actions->right(row, 0, false) == 0);
   CHECK(string_is_equal(picked, VIDEO_WINDOW_DISPLAY_MAIN));
   row->actions->repr(row, s, sizeof(s));
   CHECK(string_is_equal(s, "Main Window"));
   CHECK(row->actions->right(row, 0, false) == 0);
   CHECK(string_is_equal(picked, VIDEO_WINDOW_DISPLAY_BOTH));
   row->actions->repr(row, s, sizeof(s));
   CHECK(string_is_equal(s, "Both"));
   CHECK(row->actions->right(row, 0, false) == 0);
   CHECK(string_is_equal(picked, "over:1"));
   CHECK(row->actions->right(row, 0, false) == 0);
   CHECK(string_is_equal(picked, VIDEO_WINDOW_DISPLAY_OFF));
   row->actions->repr(row, s, sizeof(s));
   CHECK(string_is_equal(s, "OFF"));
   CHECK(row->actions->right(row, 0, false) == 0);
   CHECK(!picked[0]);

   /* The Thor, with a monitor on DP */
   window_test_named(&displays[0], 1, true, "Built-in Screen", "",
         VIDEO_SCALE_PACK(1920, 1080));
   window_test_named(&displays[1], 2, false, "Screen-2", "AYN",
         VIDEO_SCALE_PACK(1240, 1080));
   window_test_named(&displays[2], 3, false, "DP Screen", "DELL U2720Q", 0);
   video_driver_publish_window_displays(displays, 3);
   menu_setting_video_screen_display_values();
   CHECK(string_is_equal(row->aux.values,
            "|Built-in Screen|Screen-2|DP Screen|both|over:1|off"));
   CHECK(row->actions->right(row, 0, false) == 0);
   CHECK(string_is_equal(picked, "Built-in Screen"));
   row->actions->repr(row, s, sizeof(s));
   CHECK(string_is_equal(s, "Display: Built-in Screen (1920x1080)"));
   CHECK(row->actions->right(row, 0, false) == 0);
   row->actions->repr(row, s, sizeof(s));
   CHECK(string_is_equal(s, "Display: Screen-2 (AYN 1240x1080)"));
   /* A short buffer: cut, and nothing written past it */
   memset(s, 'x', sizeof(s) - 1);
   s[sizeof(s) - 1] = '\0';
   CHECK(row->actions->repr(row, s, 12) == strlen("Display: Screen-2"));
   CHECK(string_is_equal(s, "Display: Sc"));
   CHECK(strspn(s + 12, "x") == sizeof(s) - 13);
   CHECK(row->actions->right(row, 0, false) == 0);
   row->actions->repr(row, s, sizeof(s));
   CHECK(string_is_equal(s, "Display: DP Screen (DELL U2720Q)"));
   CHECK(row->actions->right(row, 0, false) == 0);
   CHECK(string_is_equal(picked, VIDEO_WINDOW_DISPLAY_BOTH));
   CHECK(row->actions->right(row, 0, false) == 0);
   CHECK(string_is_equal(picked, "over:1"));
   CHECK(row->actions->right(row, 0, false) == 0);
   CHECK(string_is_equal(picked, VIDEO_WINDOW_DISPLAY_OFF));
   CHECK(row->actions->right(row, 0, false) == 0);
   CHECK(!picked[0]);
   CHECK(row->actions->left(row, 0, false) == 0);
   CHECK(string_is_equal(picked, VIDEO_WINDOW_DISPLAY_OFF));
   CHECK(row->actions->left(row, 0, false) == 0);
   CHECK(string_is_equal(picked, "over:1"));
   CHECK(row->actions->left(row, 0, false) == 0);
   CHECK(string_is_equal(picked, VIDEO_WINDOW_DISPLAY_BOTH));
   CHECK(row->actions->left(row, 0, false) == 0);
   CHECK(string_is_equal(picked, "DP Screen"));

   /* Unplugged: shown as saved; right goes to Auto, left to Off */
   video_driver_publish_window_displays(displays, 2);
   row->actions->repr(row, s, sizeof(s));
   CHECK(string_is_equal(s, "Display: DP Screen"));
   CHECK(row->actions->right(row, 0, false) == 0);
   CHECK(!picked[0]);
   strlcpy(picked, "DP Screen", 64);
   CHECK(row->actions->left(row, 0, false) == 0);
   CHECK(string_is_equal(picked, VIDEO_WINDOW_DISPLAY_OFF));

   /* A repeated name: the second is offered and saved with " 2" */
   strlcpy(displays[2].name, "Screen-2", sizeof(displays[2].name));
   video_driver_publish_window_displays(displays, 3);
   menu_setting_video_screen_display_values();
   CHECK(string_is_equal(row->aux.values,
            "|Built-in Screen|Screen-2|Screen-2 2|both|over:1|off"));
   strlcpy(picked, "Screen-2", 64);
   CHECK(row->actions->right(row, 0, false) == 0);
   CHECK(string_is_equal(picked, "Screen-2 2"));

   /* A change gives failed windows another try, and brings back its
    * own screen's closed window only */
   video_st->windows_forced_attached = 2u;
   video_st->windows_closed_attached = 6u;
   row->actions->change(row);
   CHECK(video_st->windows_forced_attached == 0u);
   CHECK(video_st->windows_closed_attached == 4u);
   video_st->windows_closed_attached = 0u;
   picked[0] = '\0';
   video_driver_publish_window_displays(displays, 0);
   window_test_end();
}

/* Desktop monitors: Auto, Main Window, each monitor, Over Screen 1,
 * then Off; the menu's row gets the monitors only */
static void test_window_menu_monitors(void)
{
   static video_window_display_t displays[2];
   struct menu_state *menu_st = menu_state_get_ptr();
   char *picked = config_get_ptr()->arrays.video_screen_display[1];
   rarch_setting_t *row;
   rarch_setting_t *menu;
   char s[128];
   load_fixture("");
   row  = menu_setting_find_enum((enum msg_hash_enums)
         (MENU_ENUM_LABEL_VIDEO_SCREEN_DISPLAY + 1));
   menu = menu_setting_find_enum(MENU_ENUM_LABEL_VIDEO_MENU_DISPLAY);
   CHECK(row != NULL);
   CHECK(menu != NULL);
   if (!row || !menu)
      return;
   window_test_begin();
   window_test_named(&displays[0], 1, true, "DP-1", "DELL U2720Q",
         VIDEO_SCALE_PACK(2560, 1440));
   window_test_named(&displays[1], 2, false, "", "", 0);
   displays[0].monitor = displays[1].monitor = true;
   video_driver_publish_window_displays(displays, 2);
   menu_setting_video_screen_display_values();
   CHECK(string_is_equal(row->aux.values,
            "|main|DP-1|Monitor 2|both|over:1|off"));
   CHECK(string_is_equal(menu->aux.values, "|DP-1|Monitor 2"));
   picked[0] = '\0';
   menu_st->flags &= ~(MENU_ST_FLAG_PREVENT_POPULATE
         | MENU_ST_FLAG_ENTRIES_NEED_REFRESH);
   CHECK(row->actions->right(row, 0, false) == 0);
   CHECK(string_is_equal(picked, VIDEO_WINDOW_DISPLAY_MAIN));
   /* The rows under it follow the choice */
   CHECK(menu_st->flags & MENU_ST_FLAG_ENTRIES_NEED_REFRESH);
   CHECK(menu_st->flags & MENU_ST_FLAG_PREVENT_POPULATE);
   row->actions->repr(row, s, sizeof(s));
   CHECK(string_is_equal(s, "Main Window"));
   CHECK(row->actions->right(row, 0, false) == 0);
   CHECK(string_is_equal(picked, "DP-1"));
   row->actions->repr(row, s, sizeof(s));
   CHECK(string_is_equal(s, "Display: DP-1 (DELL U2720Q 2560x1440)"));
   CHECK(row->actions->right(row, 0, false) == 0);
   CHECK(string_is_equal(picked, "Monitor 2"));
   CHECK(row->actions->right(row, 0, false) == 0);
   CHECK(string_is_equal(picked, VIDEO_WINDOW_DISPLAY_BOTH));
   CHECK(row->actions->right(row, 0, false) == 0);
   CHECK(string_is_equal(picked, "over:1"));
   CHECK(row->actions->right(row, 0, false) == 0);
   CHECK(string_is_equal(picked, VIDEO_WINDOW_DISPLAY_OFF));
   CHECK(row->actions->right(row, 0, false) == 0);
   CHECK(!picked[0]);
   CHECK(row->actions->left(row, 0, false) == 0);
   CHECK(string_is_equal(picked, VIDEO_WINDOW_DISPLAY_OFF));
   strlcpy(picked, "DP-1", 64);
   CHECK(row->actions->left(row, 0, false) == 0);
   CHECK(string_is_equal(picked, VIDEO_WINDOW_DISPLAY_MAIN));
   CHECK(row->actions->left(row, 0, false) == 0);
   CHECK(!picked[0]);
   /* The menu's row steps through the monitors alone */
   CHECK(menu->actions->right(menu, 0, false) == 0);
   CHECK(string_is_equal(menu->value.target.string, "DP-1"));
   menu->value.target.string[0] = '\0';
   /* None listed on the desktop: Auto, Main Window, Both, Over Screen 1,
    * Off */
   video_driver_publish_window_displays(displays, 0);
   menu_setting_video_screen_display_values();
   CHECK(string_is_equal(row->aux.values, "|main|both|over:1|off"));
   CHECK(string_is_equal(menu->aux.values, "|"));
   /* A monitor literally named "main" is not offered */
   strlcpy(displays[1].name, VIDEO_WINDOW_DISPLAY_MAIN,
         sizeof(displays[1].name));
   video_driver_publish_window_displays(displays, 2);
   menu_setting_video_screen_display_values();
   CHECK(string_is_equal(row->aux.values, "|main|DP-1|both|over:1|off"));
   CHECK(string_is_equal(menu->aux.values, "|DP-1"));
   /* Every slot listed and the one chosen gone: left is Off, right is
    * Auto, not the last monitor */
   {
      static video_window_display_t many[VIDEO_WINDOW_DISPLAYS_MAX];
      char name[16];
      unsigned i;
      for (i = 0; i < VIDEO_WINDOW_DISPLAYS_MAX; i++)
      {
         snprintf(name, sizeof(name), "DP-%u", i + 1);
         window_test_named(&many[i], i + 1, !i, name, "", 0);
         many[i].monitor = true;
      }
      video_driver_publish_window_displays(many, VIDEO_WINDOW_DISPLAYS_MAX);
      strlcpy(picked, "HDMI-9", 64);
      CHECK(row->actions->left(row, 0, false) == 0);
      CHECK(string_is_equal(picked, VIDEO_WINDOW_DISPLAY_OFF));
      strlcpy(picked, "HDMI-9", 64);
      CHECK(row->actions->right(row, 0, false) == 0);
      CHECK(!picked[0]);
   }
   video_driver_publish_window_displays(NULL, 0);
   picked[0] = '\0';
   window_test_end();
}

/* A display named as an Over value is not offered */
static void test_display_offered_over(void)
{
   static video_window_display_t displays[2];
   rarch_setting_t *row;
   rarch_setting_t *menu;
   load_fixture("");
   row  = menu_setting_find_enum(MENU_ENUM_LABEL_VIDEO_SCREEN_DISPLAY);
   menu = menu_setting_find_enum(MENU_ENUM_LABEL_VIDEO_MENU_DISPLAY);
   CHECK(row != NULL);
   CHECK(menu != NULL);
   if (!row || !menu)
      return;
   window_test_begin();
   window_test_named(&displays[0], 1, true, "DP-1", "", 0);
   window_test_named(&displays[1], 2, false, "over:1", "", 0);
   displays[0].monitor = displays[1].monitor = true;
   video_driver_publish_window_displays(displays, 2);
   menu_setting_video_screen_display_values();
   CHECK(string_is_equal(row->aux.values, "|main|DP-1|both|over:2|off"));
   CHECK(string_is_equal(menu->aux.values, "|DP-1"));
   video_driver_publish_window_displays(NULL, 0);
   window_test_end();
}

/* OK on a row, as menu_action_handle_setting() presses it */
static int window_display_ok(rarch_setting_t *row)
{
   CHECK(row->actions->ok != NULL);
   if (!row->actions->ok)
      return -1;
   return row->actions->ok(row, 0, false);
}

/* The list OK opens, which the menu builds from the path OK pushes:
 * the row's enum */
static size_t window_display_dropdown(menu_rows_t *list,
      const rarch_setting_t *row)
{
   menu_displaylist_info_t info;
   char path[16];
   snprintf(path, sizeof(path), "%d", (int)row->enum_idx);
   memset(list, 0, sizeof(*list));
   menu_displaylist_info_init(&info);
   info.list = list;
   info.path = strdup(path);
   menu_displaylist_ctl(DISPLAYLIST_DROPDOWN_LIST, &info, config_get_ptr());
   menu_displaylist_info_free(&info);
   return list->size;
}

/* A dropdown entry pressed, bound as under the menu's dropdown, which
 * this harness has no stack for */
static void window_display_pick(menu_rows_t *list, size_t i)
{
   const char *dropdown      = msg_hash_to_str(
         MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST);
   menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)
         list->list[i].actiondata;
   CHECK(cbs != NULL);
   if (!cbs)
      return;
   menu_cbs_init_bind_ok(cbs, list->list[i].path, list->list[i].label,
         list->list[i].type, i,
         dropdown, strlen(dropdown));
   CHECK(cbs->action_ok != NULL);
   if (cbs->action_ok)
      cbs->action_ok(list->list[i].path, list->list[i].label,
            list->list[i].type, i, list->list[i].entry_idx);
}

/* OK on a display row: Auto, each display listed now, Over Screen 1,
 * then Off; the menu's row has neither */
static void test_window_menu_display_dropdown(void)
{
   static video_window_display_t displays[2];
   settings_t *settings       = config_get_ptr();
   struct menu_state *menu_st = menu_state_get_ptr();
   char *picked               = settings->arrays.video_screen_display[1];
   menu_file_list_cbs_t *cbs;
   rarch_setting_t *row;
   rarch_setting_t *menu;
   menu_rows_t list;
   unsigned i;
   load_fixture("");
   row  = menu_setting_find_enum((enum msg_hash_enums)
         (MENU_ENUM_LABEL_VIDEO_SCREEN_DISPLAY + 1));
   menu = menu_setting_find_enum(MENU_ENUM_LABEL_VIDEO_MENU_DISPLAY);
   CHECK(row != NULL);
   CHECK(menu != NULL);
   if (!row || !menu)
      return;
   /* menu_entries_clear() wants a menu driver: the null one */
   for (i = 0; menu_ctx_drivers[i]; i++)
      if (string_is_equal(menu_ctx_drivers[i]->ident, "null"))
         menu_st->driver_ctx = menu_ctx_drivers[i];
   CHECK(menu_st->driver_ctx != NULL);
   if (!menu_st->driver_ctx)
      return;
   window_test_begin();

   /* Nothing published on the desktop: Auto, Main Window, Both, Over
    * Screen 1 and Off */
   video_driver_publish_window_displays(displays, 0);
   CHECK(window_display_ok(row) == 1);
   CHECK(window_display_dropdown(&list, row) == 5);
   if (list.size == 5)
   {
      CHECK(string_is_equal(list.list[0].path, "Auto"));
      CHECK(string_is_equal(list.list[1].path, "Main Window"));
      CHECK(string_is_equal(list.list[2].path, "Both"));
      CHECK(string_is_equal(list.list[3].path, "Over Screen 1"));
      CHECK(string_is_equal(list.list[4].path, "OFF"));
      window_display_pick(&list, 3);
      CHECK(string_is_equal(picked, "over:1"));
      window_display_pick(&list, 1);
      CHECK(string_is_equal(picked, VIDEO_WINDOW_DISPLAY_MAIN));
      picked[0] = '\0';
   }
   menu_rows_deinitialize(&list);
   /* The menu's row never offers Main Window */
   CHECK(window_display_ok(menu) == 1);
   CHECK(window_display_dropdown(&list, menu) == 1);
   menu_rows_deinitialize(&list);

   /* Published since the Game Screens list was built */
   window_test_named(&displays[0], 1, true, "Built-in Screen", "",
         VIDEO_SCALE_PACK(1920, 1080));
   window_test_named(&displays[1], 2, false, "Screen-2", "AYN",
         VIDEO_SCALE_PACK(1240, 1080));
   video_driver_publish_window_displays(displays, 2);
   strlcpy(picked, "Screen-2", 64);
   CHECK(window_display_ok(row) == 1);
   CHECK(window_display_dropdown(&list, row) == 6);
   if (list.size == 6)
   {
      CHECK(string_is_equal(list.list[0].path, "Auto"));
      CHECK(string_is_equal(list.list[1].path,
               "Display: Built-in Screen (1920x1080)"));
      CHECK(string_is_equal(list.list[2].path,
               "Display: Screen-2 (AYN 1240x1080)"));
      CHECK(string_is_equal(list.list[3].path, "Both"));
      CHECK(string_is_equal(list.list[4].path, "Over Screen 1"));
      CHECK(string_is_equal(list.list[5].path, "OFF"));
      cbs = (menu_file_list_cbs_t*)list.list[2].actiondata;
      CHECK(cbs && cbs->checked);
      CHECK(string_is_equal(picked, "Screen-2"));
      window_display_pick(&list, 1);
      CHECK(string_is_equal(picked, "Built-in Screen"));
      window_display_pick(&list, 3);
      CHECK(string_is_equal(picked, VIDEO_WINDOW_DISPLAY_BOTH));
      window_display_pick(&list, 5);
      CHECK(string_is_equal(picked, VIDEO_WINDOW_DISPLAY_OFF));
      window_display_pick(&list, 0);
      CHECK(!picked[0]);
      window_display_pick(&list, 2);
      CHECK(string_is_equal(picked, "Screen-2"));
   }
   menu_rows_deinitialize(&list);

   /* Menu Display: the same displays, no Off */
   CHECK(window_display_ok(menu) == 1);
   CHECK(window_display_dropdown(&list, menu) == 3);
   if (list.size == 3)
   {
      CHECK(string_is_equal(list.list[0].path, "Auto"));
      CHECK(string_is_equal(list.list[2].path,
               "Display: Screen-2 (AYN 1240x1080)"));
      window_display_pick(&list, 2);
      CHECK(string_is_equal(settings->arrays.video_menu_display,
               "Screen-2"));
   }
   menu_rows_deinitialize(&list);
   menu_st->driver_ctx = NULL;
   picked[0] = '\0';
   settings->arrays.video_menu_display[0] = '\0';
   video_driver_publish_window_displays(displays, 0);
   window_test_end();
}

/* Menu Follows, Menu Display and Notifications */
static void test_window_menu_rows(void)
{
   static video_window_display_t displays[2];
   settings_t *settings           = config_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   struct menu_state *menu_st     = menu_state_get_ptr();
   char *picked                   = settings->arrays.video_menu_display;
   rarch_setting_t *follows;
   rarch_setting_t *menu;
   rarch_setting_t *notes;
   char s[128];
   load_fixture("");
   follows = menu_setting_find_enum(MENU_ENUM_LABEL_VIDEO_MENU_FOLLOWS);
   menu    = menu_setting_find_enum(MENU_ENUM_LABEL_VIDEO_MENU_DISPLAY);
   notes   = menu_setting_find_enum(MENU_ENUM_LABEL_VIDEO_NOTIFICATIONS_WINDOW);
   CHECK(follows != NULL);
   CHECK(menu != NULL);
   CHECK(notes != NULL);
   if (!follows || !menu || !notes)
      return;

   CHECK(string_is_equal(follows->name, "video_menu_follows"));
   CHECK(string_is_equal(follows->short_description, "Menu Follows"));
   CHECK(follows->value.target.unsigned_integer
         == &settings->uints.video_menu_follows);
   CHECK(follows->aux.range.max == (float)VIDEO_MENU_FOLLOWS_SEPARATE);
   follows->actions->repr(follows, s, sizeof(s));
   CHECK(string_is_equal(s, "Game Screen 1"));
   /* The list shows or hides Menu Display */
   menu_st->flags &= ~MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   CHECK(follows->actions->right(follows, 0, false) == 0);
   CHECK(settings->uints.video_menu_follows == 1);
   CHECK(menu_st->flags & MENU_ST_FLAG_ENTRIES_NEED_REFRESH);
   menu_st->flags &= ~(MENU_ST_FLAG_ENTRIES_NEED_REFRESH
         | MENU_ST_FLAG_PREVENT_POPULATE);
   follows->actions->repr(follows, s, sizeof(s));
   CHECK(string_is_equal(s, "Game Screen 2"));
   settings->uints.video_menu_follows = VIDEO_MENU_FOLLOWS_SEPARATE;
   follows->actions->repr(follows, s, sizeof(s));
   CHECK(string_is_equal(s, "Separate"));

   CHECK(string_is_equal(notes->name, "video_notifications_window"));
   CHECK(string_is_equal(notes->short_description, "Notifications"));
   CHECK(notes->aux.range.max == 1.0f);
   notes->actions->repr(notes, s, sizeof(s));
   CHECK(string_is_equal(s, "With the Game"));
   settings->uints.video_notifications_window = VIDEO_NOTIFICATIONS_WITH_MENU;
   notes->actions->repr(notes, s, sizeof(s));
   CHECK(string_is_equal(s, "With the Menu"));

   CHECK(string_is_equal(menu->name, "video_menu_display"));
   CHECK(string_is_equal(menu->short_description, "Menu Display"));
   CHECK(menu->type == ST_STRING_OPTIONS);
   CHECK(menu->value.target.string == picked);

   /* Auto and each display; never Off */
   video_driver_publish_window_displays(displays, 0);
   menu_setting_video_screen_display_values();
   CHECK(string_is_equal(menu->aux.values, "|"));
   window_test_named(&displays[0], 1, true, "Built-in Screen", "",
         VIDEO_SCALE_PACK(1920, 1080));
   window_test_named(&displays[1], 2, false, "Screen-2", "AYN",
         VIDEO_SCALE_PACK(1240, 1080));
   video_driver_publish_window_displays(displays, 2);
   menu_setting_video_screen_display_values();
   CHECK(string_is_equal(menu->aux.values, "|Built-in Screen|Screen-2"));
   CHECK(menu->actions->right(menu, 0, false) == 0);
   CHECK(string_is_equal(picked, "Built-in Screen"));
   CHECK(menu->actions->right(menu, 0, false) == 0);
   menu->actions->repr(menu, s, sizeof(s));
   CHECK(string_is_equal(s, "Display: Screen-2 (AYN 1240x1080)"));
   CHECK(menu->actions->right(menu, 0, false) == 0);
   CHECK(!picked[0]);
   CHECK(menu->actions->left(menu, 0, false) == 0);
   CHECK(string_is_equal(picked, "Screen-2"));
   /* "off" here is Auto */
   strlcpy(picked, VIDEO_WINDOW_DISPLAY_OFF, 64);
   menu->actions->repr(menu, s, sizeof(s));
   CHECK(string_is_equal(s, "Auto"));
   CHECK(menu->actions->right(menu, 0, false) == 0);
   CHECK(!picked[0]);
   /* A display whose key is "off" is never offered */
   strlcpy(displays[1].name, VIDEO_WINDOW_DISPLAY_OFF,
         sizeof(displays[1].name));
   video_driver_publish_window_displays(displays, 2);
   menu_setting_video_screen_display_values();
   CHECK(string_is_equal(menu->aux.values, "|Built-in Screen"));

   /* A change to any of them gives failed windows another try, and
    * leaves closed ones closed */
   video_st->windows_closed_attached = 2u;
   video_st->windows_forced_attached = 2u;
   follows->actions->change(follows);
   CHECK(video_st->windows_forced_attached == 0u);
   video_st->windows_forced_attached = 2u;
   menu->actions->change(menu);
   CHECK(video_st->windows_forced_attached == 0u);
   video_st->windows_forced_attached = 2u;
   notes->actions->change(notes);
   CHECK(video_st->windows_forced_attached == 0u);
   CHECK(video_st->windows_closed_attached == 2u);
   video_st->windows_closed_attached = 0u;

   picked[0] = '\0';
   video_driver_publish_window_displays(displays, 0);
   load_fixture("");
}

/* Menu Follows offers the screens the Display rows list, then Separate;
 * one chosen beyond them stays until moved off */
static void test_window_menu_follows_screens(void)
{
   settings_t *settings       = config_get_ptr();
   struct menu_state *menu_st = menu_state_get_ptr();
   unsigned *follows          = &settings->uints.video_menu_follows;
   menu_file_list_cbs_t *cbs;
   rarch_setting_t *row;
   menu_rows_t list;
   char s[128];
   unsigned i;
   load_fixture("");
   row = menu_setting_find_enum(MENU_ENUM_LABEL_VIDEO_MENU_FOLLOWS);
   CHECK(row != NULL);
   if (!row)
      return;
   for (i = 0; menu_ctx_drivers[i]; i++)
      if (string_is_equal(menu_ctx_drivers[i]->ident, "null"))
         menu_st->driver_ctx = menu_ctx_drivers[i];
   CHECK(menu_st->driver_ctx != NULL);
   if (!menu_st->driver_ctx)
      return;
   settings->bools.menu_navigation_wraparound_enable = true;

   /* No game: Game Screen 1, Game Screen 2, Separate */
   set_menu_map(0);
   CHECK(window_display_ok(row) == 1);
   CHECK(window_display_dropdown(&list, row) == 3);
   if (list.size == 3)
   {
      CHECK(string_is_equal(list.list[0].path, "Game Screen 1"));
      CHECK(string_is_equal(list.list[1].path, "Game Screen 2"));
      CHECK(string_is_equal(list.list[2].path, "Separate"));
      window_display_pick(&list, 2);
      CHECK(*follows == VIDEO_MENU_FOLLOWS_SEPARATE);
      window_display_pick(&list, 1);
      CHECK(*follows == 1);
   }
   menu_rows_deinitialize(&list);
   *follows = 1;
   CHECK(row->actions->right(row, 0, false) == 0);
   CHECK(*follows == VIDEO_MENU_FOLLOWS_SEPARATE);
   CHECK(row->actions->right(row, 0, false) == 0);
   CHECK(*follows == 0);
   CHECK(row->actions->left(row, 0, false) == 0);
   CHECK(*follows == VIDEO_MENU_FOLLOWS_SEPARATE);
   CHECK(row->actions->left(row, 0, false) == 0);
   CHECK(*follows == 1);

   /* A DS game: the same */
   set_menu_map(2);
   CHECK(window_display_dropdown(&list, row) == 3);
   menu_rows_deinitialize(&list);

   /* Game Screen 4, from a 4-screen core: listed and kept, gone once left */
   *follows = 3;
   row->actions->repr(row, s, sizeof(s));
   CHECK(string_is_equal(s, "Game Screen 4"));
   CHECK(window_display_dropdown(&list, row) == 4);
   CHECK(*follows == 3);
   if (list.size == 4)
   {
      cbs = (menu_file_list_cbs_t*)list.list[2].actiondata;
      CHECK(string_is_equal(list.list[2].path, "Game Screen 4"));
      CHECK(cbs && cbs->checked);
      CHECK(string_is_equal(list.list[3].path, "Separate"));
      window_display_pick(&list, 2);
      CHECK(*follows == 3);
      window_display_pick(&list, 3);
      CHECK(*follows == VIDEO_MENU_FOLLOWS_SEPARATE);
   }
   menu_rows_deinitialize(&list);
   *follows = 3;
   CHECK(row->actions->right(row, 0, false) == 0);
   CHECK(*follows == VIDEO_MENU_FOLLOWS_SEPARATE);
   *follows = 3;
   CHECK(row->actions->left(row, 0, false) == 0);
   CHECK(*follows == 1);
   CHECK(window_display_dropdown(&list, row) == 3);
   menu_rows_deinitialize(&list);
   *follows = 3;
   CHECK(row->actions->start(row) == 0);
   CHECK(*follows == 0);

   /* A 4-screen core: Game Screens 1 to 4 */
   set_menu_map(4);
   CHECK(window_display_dropdown(&list, row) == 5);
   if (list.size == 5)
   {
      CHECK(string_is_equal(list.list[3].path, "Game Screen 4"));
      window_display_pick(&list, 4);
      CHECK(*follows == VIDEO_MENU_FOLLOWS_SEPARATE);
   }
   menu_rows_deinitialize(&list);
   *follows = 2;
   CHECK(row->actions->right(row, 0, false) == 0);
   CHECK(*follows == 3);
   CHECK(row->actions->right(row, 0, false) == 0);
   CHECK(*follows == VIDEO_MENU_FOLLOWS_SEPARATE);

   /* No more than the screens there are rows for */
   video_state_get_ptr()->views_core.num_screens = RETRO_VIDEO_VIEWS_MAX + 1;
   CHECK(menu_setting_video_screens() == RETRO_VIDEO_VIEWS_MAX);

   set_menu_map(0);
   menu_st->driver_ctx = NULL;
   load_fixture("");
}

static bool window_menu_has(const menu_rows_t *list, const char *label)
{
   size_t i;
   for (i = 0; i < list->size; i++)
      if (string_is_equal(list->list[i].label, label))
         return true;
   return false;
}

/* Where @label is listed, or the list's size */
static size_t window_menu_index(const menu_rows_t *list, const char *label)
{
   size_t i;
   for (i = 0; i < list->size; i++)
      if (string_is_equal(list->list[i].label, label))
         break;
   return i;
}

/* Screen @screen + 1's page, built as its deferred push builds it */
static void window_menu_page_build(menu_rows_t *list, unsigned screen)
{
   static menu_ctx_driver_t page_ctx;
   struct menu_state *menu_st   = menu_state_get_ptr();
   const menu_ctx_driver_t *ctx = menu_st->driver_ctx;
   menu_displaylist_info_t info;
   char path[64];
   snprintf(path, sizeof(path), msg_hash_to_str(
            MENU_ENUM_LABEL_VIDEO_SCREEN_SETTINGS), screen + 1);
   menu_displaylist_info_init(&info);
   info.list = list;
   info.path = strdup(path);
   if (!ctx)
   {
      page_ctx.ident      = "window_menu_page";
      menu_st->driver_ctx = &page_ctx;
   }
   menu_displaylist_ctl(DISPLAYLIST_VIDEO_SCREEN_SETTINGS_LIST, &info,
         config_get_ptr());
   menu_st->driver_ctx = ctx;
   menu_displaylist_info_free(&info);
}

/* Whether @label is listed right after Game Screen @screen's rows */
static bool window_menu_after_screen(const menu_rows_t *list,
      const char *label, unsigned screen)
{
   char prefix[32];
   size_t i;
   snprintf(prefix, sizeof(prefix), "video_screen%u_", screen);
   for (i = 1; i < list->size; i++)
      if (     string_is_equal(list->list[i].label, label)
            && list->list[i - 1].label
            && string_starts_with(list->list[i - 1].label, prefix))
         return true;
   return false;
}

/* The switch sits in Game Screens where the driver has windows,
 * with a row a screen (Android's Display rows, the desktop's Screen
 * N) and, on the desktop, Restore Screen Windows; the menu's rows are
 * Android's */
static void test_window_menu_list(void)
{
   settings_t *settings = config_get_ptr();
   menu_rows_t list;
   size_t gs, hs;
   char s[256];
   load_fixture("");
   memset(&list, 0, sizeof(list));
   menu_displaylist_build_list(&list, settings,
         DISPLAYLIST_VIDEO_GAME_SCREENS_SETTINGS_LIST, false);
   CHECK(!window_menu_has(&list, "video_windows_enable"));
   CHECK(!window_menu_has(&list, "video_screen2_window_mode"));
   CHECK(!window_menu_has(&list, "video_screen_windows_restore"));
   menu_rows_deinitialize(&list);

   window_test_begin();
   window_test_run();
   memset(&list, 0, sizeof(list));
   menu_displaylist_build_list(&list, settings,
         DISPLAYLIST_VIDEO_GAME_SCREENS_SETTINGS_LIST, false);
   CHECK(window_menu_has(&list, "video_windows_enable"));
   CHECK(!window_menu_has(&list, "video_screen1_window_mode"));
   CHECK(!window_menu_has(&list, "video_screen2_window_mode"));
   CHECK(!window_menu_has(&list, "video_screen2_window_monitor"));
#ifdef ANDROID
   CHECK(window_menu_has(&list, "video_screen1_display"));
   CHECK(window_menu_has(&list, "video_screen2_display"));
   CHECK(!window_menu_has(&list, "video_screen3_display"));
#else
   CHECK(window_menu_has(&list, "video_screen1_settings"));
   CHECK(window_menu_has(&list, "video_screen2_settings"));
   CHECK(!window_menu_has(&list, "video_screen3_settings"));
   CHECK(!window_menu_has(&list, "video_screen1_display"));
   CHECK(!window_menu_has(&list, "video_screen2_display"));
#endif
   /* The menu's and notifications' rows are Android's */
   CHECK(!window_menu_has(&list, "video_menu_follows"));
   CHECK(!window_menu_has(&list, "video_menu_display"));
   CHECK(!window_menu_has(&list, "video_notifications_window"));
   CHECK(!window_menu_has(&list, "video_blank_unused_screens"));
   CHECK(!window_menu_has(&list, "video_screen2_window_x"));
#ifdef ANDROID
   CHECK(!window_menu_has(&list, "video_screen_windows_restore"));
#else
   CHECK(window_menu_after_screen(&list, "video_screen_windows_restore",
            2));
#endif
   menu_rows_deinitialize(&list);
   /* Stereo 3D keeps only the eyes' rows; Video lists Game Screens,
    * Headset when it is listed, then Stereo 3D */
   memset(&list, 0, sizeof(list));
   menu_displaylist_build_list(&list, settings,
         DISPLAYLIST_VIDEO_STEREO_SETTINGS_LIST, false);
   CHECK(window_menu_has(&list, "video_stereo_swap_eyes"));
   CHECK(!window_menu_has(&list, "video_screen_layout"));
   CHECK(!window_menu_has(&list, "video_windows_enable"));
   CHECK(!window_menu_has(&list, "video_screen2_display"));
   menu_rows_deinitialize(&list);
   memset(&list, 0, sizeof(list));
   menu_displaylist_build_list(&list, settings,
         DISPLAYLIST_VIDEO_SETTINGS_LIST, false);
   gs = window_menu_index(&list, "video_game_screens_settings");
   hs = window_menu_index(&list, "video_headset_settings");
   CHECK(gs < list.size);
   CHECK(hs == list.size || hs == gs + 1);
   CHECK(window_menu_index(&list, "video_stereo_settings")
         == (hs < list.size ? hs : gs) + 1);
   menu_rows_deinitialize(&list);
   /* With the screens' windows a Display row says where its screen
    * goes */
#ifdef ANDROID
   menu_cbs_sublabel_for_enum((enum msg_hash_enums)
         (MENU_ENUM_LABEL_VIDEO_SCREEN_DISPLAY + 7), 0, 0, s, sizeof(s));
   CHECK(string_is_equal(s,
            msg_hash_to_str(MENU_ENUM_SUBLABEL_VIDEO_SCREEN_DISPLAY)));
#else
   menu_cbs_sublabel_for_enum((enum msg_hash_enums)
         (MENU_ENUM_LABEL_VIDEO_SCREEN_DISPLAY + 7), 0, 0, s, sizeof(s));
   CHECK(string_is_equal(s, msg_hash_to_str(
            MENU_ENUM_SUBLABEL_VIDEO_SCREEN_DISPLAY_DESKTOP)));
   menu_cbs_sublabel_for_enum((enum msg_hash_enums)
         (MENU_ENUM_LABEL_VIDEO_SCREEN_DISPLAY + 1), 0, 0, s, sizeof(s));
   CHECK(string_is_equal(s, msg_hash_to_str(
            MENU_ENUM_SUBLABEL_VIDEO_SCREEN_DISPLAY_DESKTOP)));
#endif

   /* The switch off: the Display rows alone */
   settings->bools.video_windows_enable = false;
   memset(&list, 0, sizeof(list));
   menu_displaylist_build_list(&list, settings,
         DISPLAYLIST_VIDEO_GAME_SCREENS_SETTINGS_LIST, false);
   CHECK(window_menu_has(&list, "video_windows_enable"));
   CHECK(!window_menu_has(&list, "video_screen2_window_mode"));
   CHECK(window_menu_has(&list, "video_screen2_display"));
   CHECK(!window_menu_has(&list, "video_screen2_settings"));
   CHECK(!window_menu_has(&list, "video_screen_windows_restore"));
   CHECK(!window_menu_has(&list, "video_blank_unused_screens"));
   menu_rows_deinitialize(&list);
   window_test_end();

   menu_cbs_sublabel_for_enum(MENU_ENUM_LABEL_VIDEO_MENU_FOLLOWS,
         0, 0, s, sizeof(s));
   CHECK(string_is_equal(s,
            msg_hash_to_str(MENU_ENUM_SUBLABEL_VIDEO_MENU_FOLLOWS)));
   menu_cbs_sublabel_for_enum(MENU_ENUM_LABEL_VIDEO_MENU_DISPLAY,
         0, 0, s, sizeof(s));
   CHECK(string_is_equal(s,
            msg_hash_to_str(MENU_ENUM_SUBLABEL_VIDEO_MENU_DISPLAY)));
   menu_cbs_sublabel_for_enum(MENU_ENUM_LABEL_VIDEO_NOTIFICATIONS_WINDOW,
         0, 0, s, sizeof(s));
   CHECK(string_is_equal(s,
            msg_hash_to_str(MENU_ENUM_SUBLABEL_VIDEO_NOTIFICATIONS_WINDOW)));
   menu_cbs_sublabel_for_enum((enum msg_hash_enums)
         (MENU_ENUM_LABEL_VIDEO_SCREEN_DISPLAY + 7), 0, 0, s, sizeof(s));
   CHECK(string_is_equal(s, msg_hash_to_str(
            MENU_ENUM_SUBLABEL_VIDEO_SCREEN_DISPLAY_SHOWN)));
#ifndef ANDROID
   menu_cbs_sublabel_for_enum((enum msg_hash_enums)
         (MENU_ENUM_LABEL_VIDEO_SCREEN_SETTINGS + 7), 0, 0, s, sizeof(s));
   CHECK(string_is_equal(s, msg_hash_to_str(
            MENU_ENUM_SUBLABEL_VIDEO_SCREEN_SETTINGS)));
#endif
   menu_cbs_sublabel_for_enum(MENU_ENUM_LABEL_VIDEO_WINDOWS_ENABLE,
         0, 0, s, sizeof(s));
   CHECK(string_is_equal(s,
            msg_hash_to_str(MENU_ENUM_SUBLABEL_VIDEO_WINDOWS_ENABLE)));
   menu_cbs_sublabel_for_enum(MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOWS_RESTORE,
         0, 0, s, sizeof(s));
   CHECK(string_is_equal(s,
            msg_hash_to_str(MENU_ENUM_SUBLABEL_VIDEO_SCREEN_WINDOWS_RESTORE)));
}

/* A screen with its own window gets its window rows; X and Y once it
 * has a size */
static void test_window_menu_window_rows(void)
{
   settings_t *settings           = config_get_ptr();
   struct menu_state *menu_st     = menu_state_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   menu_rows_t list;
   rarch_setting_t *width, *x, *y, *fullscreen, *display;
   unsigned restore, edit, edit2;
   char s[64];

   /* The rows step a copy; only the settings are saved */
   load_fixture("video_screen2_window_x = \"-1200\"\n"
         "video_screen2_window_width = \"640\"\n"
         "video_screen2_window_height = \"480\"\n");
   CHECK(menu_setting_find_enum((enum msg_hash_enums)
            (MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_X + 1)) != NULL);
   CHECK(menu_setting_find_enum((enum msg_hash_enums)
            (MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_WIDTH + 1)) != NULL);
   settings->uints.video_screen_window_pos[1]  = VIDEO_POS_PACK(-1100, 20);
   settings->uints.video_screen_window_dims[1] = VIDEO_SCALE_PACK(800, 600);
   settings->bools.config_save_minimal         = false;
   CHECK(config_save_file(saved_path));
   path_set(RARCH_PATH_CONFIG, saved_path);
   config_load();
   CHECK(settings->uints.video_screen_window_pos[1]
         == VIDEO_POS_PACK(-1100, 20));
   CHECK(settings->uints.video_screen_window_dims[1]
         == VIDEO_SCALE_PACK(800, 600));

   load_fixture("");
   window_test_begin();
   window_test_run();
   /* Game Screen 1: the main window, no rows; 2: Auto, its own */
   memset(&list, 0, sizeof(list));
   window_menu_page_build(&list, 0);
   CHECK(window_menu_has(&list, "video_screen1_display"));
   CHECK(!window_menu_has(&list, "video_screen1_window_fullscreen"));
   menu_rows_deinitialize(&list);
   memset(&list, 0, sizeof(list));
   window_menu_page_build(&list, 1);
   CHECK(window_menu_has(&list, "video_screen2_window_fullscreen"));
   CHECK(window_menu_has(&list, "video_screen2_window_width"));
   CHECK(window_menu_has(&list, "video_screen2_window_height"));
   CHECK(!window_menu_has(&list, "video_screen2_window_x"));
   CHECK(!window_menu_has(&list, "video_screen2_window_y"));
   menu_rows_deinitialize(&list);

   /* Game Screen 1 on a monitor: rows while it is listed; one that is
    * not leaves it in the main window */
   {
      static video_window_display_t displays[1];
      window_test_named(&displays[0], 1, false, "DP-1", "", 0);
      displays[0].monitor = true;
      video_driver_publish_window_displays(displays, 1);
      strlcpy(settings->arrays.video_screen_display[0], "DP-1",
            sizeof(settings->arrays.video_screen_display[0]));
      memset(&list, 0, sizeof(list));
      window_menu_page_build(&list, 0);
      CHECK(window_menu_has(&list, "video_screen1_window_fullscreen"));
      CHECK(window_menu_has(&list, "video_screen1_window_width"));
      menu_rows_deinitialize(&list);
      strlcpy(settings->arrays.video_screen_display[0], "DP-2",
            sizeof(settings->arrays.video_screen_display[0]));
      strlcpy(settings->arrays.video_screen_display[1], "DP-2",
            sizeof(settings->arrays.video_screen_display[1]));
      memset(&list, 0, sizeof(list));
      window_menu_page_build(&list, 0);
      CHECK(window_menu_has(&list, "video_screen1_display"));
      CHECK(!window_menu_has(&list, "video_screen1_window_fullscreen"));
      CHECK(!window_menu_has(&list, "video_screen1_window_width"));
      menu_rows_deinitialize(&list);
      /* Game Screen 2 on it: its own window, on Auto's monitor */
      memset(&list, 0, sizeof(list));
      window_menu_page_build(&list, 1);
      CHECK(window_menu_has(&list, "video_screen2_window_fullscreen"));
      menu_rows_deinitialize(&list);
      settings->arrays.video_screen_display[1][0] = '\0';
      video_driver_publish_window_displays(NULL, 0);
      memset(&list, 0, sizeof(list));
      window_menu_page_build(&list, 0);
      CHECK(!window_menu_has(&list, "video_screen1_window_fullscreen"));
      menu_rows_deinitialize(&list);
      settings->arrays.video_screen_display[0][0] = '\0';
   }

   width = menu_setting_find_enum((enum msg_hash_enums)
         (MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_WIDTH + 1));
   x     = menu_setting_find_enum((enum msg_hash_enums)
         (MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_X + 1));
   y     = menu_setting_find_enum((enum msg_hash_enums)
         (MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_Y + 1));
   CHECK(width != NULL && x != NULL && y != NULL);
   if (width && x && y)
   {
      CHECK(string_is_equal(width->short_description,
               "Game Screen 2 Window Width"));
      CHECK(width->actions->read != NULL && width->actions->change != NULL);
      CHECK(x->actions->read != NULL && x->actions->change != NULL);
      width->actions->read(width);
      width->actions->repr(width, s, sizeof(s));
      CHECK(string_is_equal(s, "Auto"));
      /* A step moves the copy; the change handler stores it, as
       * menu_setting_generic() does after a step */
      menu_st->flags &= ~(MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                        | MENU_ST_FLAG_PREVENT_POPULATE);
      CHECK(width->actions->right(width, 0, false) == 0);
      width->actions->change(width);
      CHECK(settings->uints.video_screen_window_dims[1]
            == VIDEO_SCALE_PACK(640, 480));
      /* X and Y come in with a size */
      CHECK(menu_st->flags & MENU_ST_FLAG_ENTRIES_NEED_REFRESH);
      CHECK(menu_st->flags & MENU_ST_FLAG_PREVENT_POPULATE);
      menu_st->flags &= ~(MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                        | MENU_ST_FLAG_PREVENT_POPULATE);
      CHECK(width->actions->right(width, 0, false) == 0);
      width->actions->change(width);
      CHECK(VIDEO_SCALE_W(settings->uints.video_screen_window_dims[1]) == 650);
      CHECK(VIDEO_SCALE_H(settings->uints.video_screen_window_dims[1]) == 480);
      CHECK(!(menu_st->flags & MENU_ST_FLAG_ENTRIES_NEED_REFRESH));

      settings->uints.video_screen_window_pos[1] = VIDEO_POS_PACK(-20, 30);
      x->actions->read(x);
      CHECK(!settings->bools.video_screen_window_pos_set[1]);
      /* Not placed: the rows show what is applied, not the position */
      x->actions->repr(x, s, sizeof(s));
      CHECK(string_is_equal(s, "Auto"));
      y->actions->repr(y, s, sizeof(s));
      CHECK(string_is_equal(s, "Auto"));
      CHECK(x->actions->left(x, 0, false) == 0);
      x->actions->change(x);
      CHECK(VIDEO_POS_X(settings->uints.video_screen_window_pos[1]) == -30);
      CHECK(VIDEO_POS_Y(settings->uints.video_screen_window_pos[1]) == 30);
      /* A position set from the menu is the window's */
      CHECK(settings->bools.video_screen_window_pos_set[1]);
      x->actions->repr(x, s, sizeof(s));
      CHECK(string_is_equal(s, "-30"));
      y->actions->repr(y, s, sizeof(s));
      CHECK(string_is_equal(s, "30"));

      /* A row change gives a window that could not be made another
       * try, and brings back its own screen's closed one, as the Display
       * row does */
      fullscreen = menu_setting_find_enum((enum msg_hash_enums)
            (MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_FULLSCREEN + 1));
      display    = menu_setting_find_enum((enum msg_hash_enums)
            (MENU_ENUM_LABEL_VIDEO_SCREEN_DISPLAY + 1));
      CHECK(fullscreen != NULL && display != NULL);
      /* Each row counts an edit of its own screen's window, which the
       * next frame carries */
      edit2                             = video_st->windows_edit[2];
      restore                           = video_st->windows_restore;
      edit                              = video_st->windows_edit[1];
      video_st->windows_forced_attached = 2u;
      video_st->windows_closed_attached = 6u;
      CHECK(width->actions->right(width, 0, false) == 0);
      width->actions->change(width);
      CHECK(video_st->windows_forced_attached == 0u);
      CHECK(video_st->windows_closed_attached == 4u);
      CHECK(video_st->windows_restore == restore);
      CHECK(video_st->windows_edit[1] == edit + 1);
      video_st->windows_closed_attached = 0u;
      window_test_run();
      CHECK(window_test_seen.settings[1].edit == video_st->windows_edit[1]);
      restore                           = video_st->windows_restore;
      edit                              = video_st->windows_edit[1];
      video_st->windows_forced_attached = 2u;
      video_st->windows_closed_attached = 6u;
      CHECK(x->actions->right(x, 0, false) == 0);
      x->actions->change(x);
      CHECK(video_st->windows_forced_attached == 0u);
      CHECK(video_st->windows_closed_attached == 4u);
      CHECK(video_st->windows_restore == restore);
      CHECK(video_st->windows_edit[1] == edit + 1);
      video_st->windows_closed_attached = 0u;
      window_test_run();
      CHECK(window_test_seen.settings[1].edit == video_st->windows_edit[1]);
      if (fullscreen)
      {
         restore                           = video_st->windows_restore;
         edit                              = video_st->windows_edit[1];
         video_st->windows_forced_attached = 2u;
         video_st->windows_closed_attached = 6u;
         menu_action_handle_setting(fullscreen, 0, MENU_ACTION_RIGHT, false);
         CHECK(settings->bools.video_screen_window_fullscreen[1]);
         CHECK(video_st->windows_forced_attached == 0u);
         CHECK(video_st->windows_closed_attached == 4u);
         CHECK(video_st->windows_restore == restore);
         video_st->windows_closed_attached = 0u;
         /* Not by 1: the menu runs a toggle's change handler twice */
         CHECK(video_st->windows_edit[1] != edit);
         window_test_run();
         CHECK(window_test_seen.settings[1].edit
               == video_st->windows_edit[1]);
         settings->bools.video_screen_window_fullscreen[1] = false;
      }
      if (display)
      {
         edit                              = video_st->windows_edit[1];
         video_st->windows_closed_attached = 6u;
         menu_action_handle_setting(display, 0, MENU_ACTION_RIGHT, false);
         CHECK(string_is_equal(settings->arrays.video_screen_display[1],
                  VIDEO_WINDOW_DISPLAY_MAIN));
         CHECK(video_st->windows_edit[1] == edit + 1);
         CHECK(video_st->windows_closed_attached == 4u);
         video_st->windows_closed_attached = 0u;
         window_test_run();
         CHECK(window_test_seen.settings[1].edit
               == video_st->windows_edit[1]);
         settings->arrays.video_screen_display[1][0] = '\0';
         menu_st->flags &= ~(MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                           | MENU_ST_FLAG_PREVENT_POPULATE);
      }
      CHECK(video_st->windows_edit[2] == edit2);
      /* Game Screen 1's spare id carries its edits */
      {
         static video_window_display_t displays[1];
         window_test_named(&displays[0], 1, false, "DP-1", "", 0);
         displays[0].monitor = true;
         video_driver_publish_window_displays(displays, 1);
         strlcpy(settings->arrays.video_screen_display[0], "DP-1",
               sizeof(settings->arrays.video_screen_display[0]));
         video_driver_edit_window(0);
         video_driver_edit_window(0);
         CHECK(video_st->windows_edit[0] != video_st->windows_edit[2]);
         window_test_run();
         CHECK(window_test_seen.window_screens[2] == 1u);
         CHECK(window_test_seen.settings[2].edit
               == video_st->windows_edit[0]);
         settings->arrays.video_screen_display[0][0] = '\0';
         video_driver_publish_window_displays(NULL, 0);
         window_test_run();
      }
      settings->uints.video_screen_window_dims[1] = VIDEO_SCALE_PACK(650, 480);
      settings->uints.video_screen_window_pos[1]  = VIDEO_POS_PACK(-30, 30);
      x->actions->read(x);

      /* With a size, X and Y are listed */
      memset(&list, 0, sizeof(list));
      window_menu_page_build(&list, 1);
      CHECK(window_menu_has(&list, "video_screen2_window_x"));
      CHECK(window_menu_has(&list, "video_screen2_window_y"));
      menu_rows_deinitialize(&list);

      /* Start on X or Y: placed automatically again, as the menu runs
       * it (the change handler twice) */
      CHECK(menu_action_handle_setting(x, 0, MENU_ACTION_START, false) == 0);
      CHECK(!settings->bools.video_screen_window_pos_set[1]);
      x->actions->repr(x, s, sizeof(s));
      CHECK(string_is_equal(s, "Auto"));
      y->actions->repr(y, s, sizeof(s));
      CHECK(string_is_equal(s, "Auto"));
      /* and a step places it again */
      CHECK(menu_action_handle_setting(y, 0, MENU_ACTION_RIGHT, false) == 0);
      CHECK(settings->bools.video_screen_window_pos_set[1]);
      CHECK(settings->uints.video_screen_window_pos[1]
            == VIDEO_POS_PACK(0, 40));
      y->actions->repr(y, s, sizeof(s));
      CHECK(string_is_equal(s, "40"));
      CHECK(menu_action_handle_setting(y, 0, MENU_ACTION_START, false) == 0);
      CHECK(!settings->bools.video_screen_window_pos_set[1]);
      menu_st->flags &= ~(MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                        | MENU_ST_FLAG_PREVENT_POPULATE);

      /* Back to Auto, as the row's reset does: the position goes too */
      *width->value.target.unsigned_integer = 0;
      width->actions->change(width);
      CHECK(settings->uints.video_screen_window_dims[1] == 0);
      CHECK(!settings->bools.video_screen_window_pos_set[1]);
      CHECK(menu_st->flags & MENU_ST_FLAG_ENTRIES_NEED_REFRESH);
      menu_st->flags &= ~(MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                        | MENU_ST_FLAG_PREVENT_POPULATE);
   }
   /* Main Window: no rows */
   strlcpy(settings->arrays.video_screen_display[1],
         VIDEO_WINDOW_DISPLAY_MAIN,
         sizeof(settings->arrays.video_screen_display[1]));
   memset(&list, 0, sizeof(list));
   window_menu_page_build(&list, 1);
   CHECK(window_menu_has(&list, "video_screen2_display"));
   CHECK(!window_menu_has(&list, "video_screen2_window_fullscreen"));
   CHECK(!window_menu_has(&list, "video_screen2_window_width"));
   menu_rows_deinitialize(&list);
   settings->arrays.video_screen_display[1][0] = '\0';
   settings->uints.video_screen_window_dims[1] = 0;
   settings->uints.video_screen_window_pos[1]  = 0;
   window_test_end();
   {
      char sub[256];
      menu_cbs_sublabel_for_enum((enum msg_hash_enums)
            (MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_WIDTH + 1),
            0, 0, sub, sizeof(sub));
      CHECK(string_is_equal(sub, msg_hash_to_str(
                  MENU_ENUM_SUBLABEL_VIDEO_SCREEN_WINDOW_WIDTH)));
      menu_cbs_sublabel_for_enum((enum msg_hash_enums)
            (MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_Y + 7),
            0, 0, sub, sizeof(sub));
      CHECK(string_is_equal(sub, msg_hash_to_str(
                  MENU_ENUM_SUBLABEL_VIDEO_SCREEN_WINDOW_Y)));
      menu_cbs_sublabel_for_enum((enum msg_hash_enums)
            (MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_FULLSCREEN + 1),
            0, 0, sub, sizeof(sub));
      CHECK(string_is_equal(sub, msg_hash_to_str(
                  MENU_ENUM_SUBLABEL_VIDEO_SCREEN_WINDOW_FULLSCREEN)));
   }
}

/* A window dragged with its rows' list open: they step, reset and show
 * what the drag left */
static void test_window_menu_rows_moved(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   rarch_setting_t *width, *height, *x, *y;
   char s[64];
   load_fixture("");
   settings->uints.video_screen_window_pos[1]     = VIDEO_POS_PACK(100, 50);
   settings->uints.video_screen_window_dims[1]    = VIDEO_SCALE_PACK(640, 480);
   settings->bools.video_screen_window_pos_set[1] = true;
   window_test_begin();
   window_test_run();
   /* Found as the list is built */
   width  = menu_setting_find_enum((enum msg_hash_enums)
         (MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_WIDTH + 1));
   height = menu_setting_find_enum((enum msg_hash_enums)
         (MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_HEIGHT + 1));
   x      = menu_setting_find_enum((enum msg_hash_enums)
         (MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_X + 1));
   y      = menu_setting_find_enum((enum msg_hash_enums)
         (MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_Y + 1));
   CHECK(width && height && x && y);
   if (width && height && x && y)
   {
      video_driver_publish_window_bounds(1, 2u, video_st->windows_edit[1],
            VIDEO_POS_PACK(300, 200), VIDEO_SCALE_PACK(800, 600), true);
      window_test_run();
      CHECK(settings->uints.video_screen_window_pos[1]
            == VIDEO_POS_PACK(300, 200));
      x->actions->repr(x, s, sizeof(s));
      CHECK(string_is_equal(s, "300"));
      y->actions->repr(y, s, sizeof(s));
      CHECK(string_is_equal(s, "200"));
      width->actions->repr(width, s, sizeof(s));
      CHECK(string_is_equal(s, "800"));
      height->actions->repr(height, s, sizeof(s));
      CHECK(string_is_equal(s, "600"));
      CHECK(menu_action_handle_setting(x, 0, MENU_ACTION_RIGHT, false) == 0);
      CHECK(settings->uints.video_screen_window_pos[1]
            == VIDEO_POS_PACK(310, 200));
      CHECK(settings->uints.video_screen_window_dims[1]
            == VIDEO_SCALE_PACK(800, 600));
      CHECK(settings->bools.video_screen_window_pos_set[1]);

      video_driver_publish_window_bounds(1, 2u, video_st->windows_edit[1],
            VIDEO_POS_PACK(320, 220), VIDEO_SCALE_PACK(700, 500), true);
      window_test_run();
      CHECK(menu_action_handle_setting(width, 0, MENU_ACTION_RIGHT, false)
            == 0);
      CHECK(settings->uints.video_screen_window_dims[1]
            == VIDEO_SCALE_PACK(710, 500));
      CHECK(settings->uints.video_screen_window_pos[1]
            == VIDEO_POS_PACK(320, 220));
      video_driver_publish_window_bounds(1, 2u, video_st->windows_edit[1],
            VIDEO_POS_PACK(320, 220), VIDEO_SCALE_PACK(730, 530), false);
      window_test_run();
      CHECK(menu_action_handle_setting(height, 0, MENU_ACTION_LEFT, false)
            == 0);
      CHECK(settings->uints.video_screen_window_dims[1]
            == VIDEO_SCALE_PACK(730, 520));

      /* Start puts X alone back to Auto */
      video_driver_publish_window_bounds(1, 2u, video_st->windows_edit[1],
            VIDEO_POS_PACK(330, 230), VIDEO_SCALE_PACK(720, 520), true);
      window_test_run();
      CHECK(menu_action_handle_setting(x, 0, MENU_ACTION_START, false) == 0);
      CHECK(settings->uints.video_screen_window_pos[1]
            == VIDEO_POS_PACK(0, 230));
      CHECK(settings->uints.video_screen_window_dims[1]
            == VIDEO_SCALE_PACK(720, 520));
      CHECK(!settings->bools.video_screen_window_pos_set[1]);
   }
   window_test_end();
   settings->uints.video_screen_window_pos[1]     = 0;
   settings->uints.video_screen_window_dims[1]    = 0;
   settings->bools.video_screen_window_pos_set[1] = false;
   menu_state_get_ptr()->flags &= ~(MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                  | MENU_ST_FLAG_PREVENT_POPULATE);
}

/* A menu the rows' tests drive as the menu runs: a driver that is not
 * the null one, so lists can be pushed, and a stack of its own */
static menu_ctx_driver_t window_menu_ctx;
static menu_handle_t window_menu_handle;
static menu_rows_t window_menu_stack;
static menu_rows_t window_menu_shown;
static menu_rows_t *window_menu_stacks[1];
static menu_rows_t *window_menu_selections[1];
static menu_list_t window_menu_list;

/* One press as the menu iterates it: the action on the row under the
 * cursor, then the rebuild it or the frame asked for */
static void window_menu_press(unsigned action)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   size_t i                   = menu_st->selection_ptr;
   char entry_path_text[NAME_MAX_LENGTH];
   struct menu_row_view entry;
   MENU_ENTRY_INITIALIZE(entry);
   entry.path_buffer = entry_path_text;
   entry.flags |= MENU_ENTRY_FLAG_PATH_ENABLED
                | MENU_ENTRY_FLAG_LABEL_ENABLED;
   menu_entry_get(&entry, 0, i, NULL, false);
   generic_menu_entry_action(NULL, &entry, i, (enum menu_action)action);
}

/* The list on top of the menu's stack is @label's */
static bool window_menu_top(enum msg_hash_enums label)
{
   return window_menu_stack.size && string_is_equal(
         window_menu_stack.list[window_menu_stack.size - 1].label,
         msg_hash_to_str(label));
}

/* The cursor is on @label */
static bool window_menu_on(const char *label)
{
   size_t i = menu_state_get_ptr()->selection_ptr;
   return i < window_menu_shown.size
      && string_is_equal(window_menu_shown.list[i].label, label);
}

/* The row @label of the list shown, as a menu driver reads it */
static void window_menu_entry(const char *label, struct menu_row_view *entry,
      char title[MENU_LABEL_MAX_LENGTH], struct menu_row_text *fields)
{
   MENU_ENTRY_INITIALIZE((*entry));
   entry->path_buffer = fields->path;
   entry->value_buffer = fields->value;
   entry->rich_label = title;
   entry->flags |= MENU_ENTRY_FLAG_PATH_ENABLED
                 | MENU_ENTRY_FLAG_VALUE_ENABLED;
   menu_entry_get(entry, 0, window_menu_index(&window_menu_shown, label),
         NULL, true);
}

/* The cursor put on @label, as navigation puts it */
static void window_menu_go(const char *label)
{
   menu_state_get_ptr()->selection_ptr = window_menu_index(
         &window_menu_shown, label);
   CHECK(window_menu_on(label));
}

/* The list for @label, built as the menu builds it. */
static void window_menu_open(enum msg_hash_enums label)
{
   struct menu_state *menu_st          = menu_state_get_ptr();
   memset(&window_menu_ctx, 0, sizeof(window_menu_ctx));
   window_menu_ctx.ident               = "window_menu_test";
   memset(&window_menu_handle, 0, sizeof(window_menu_handle));
   window_menu_stacks[0]               = &window_menu_stack;
   window_menu_selections[0]           = &window_menu_shown;
   window_menu_list.menu_stack         = window_menu_stacks;
   window_menu_list.menu_stack_size    = 1;
   window_menu_list.selection_buf      = window_menu_selections;
   window_menu_list.selection_buf_size = 1;
   menu_st->driver_ctx                 = &window_menu_ctx;
   menu_st->driver_data                = &window_menu_handle;
   menu_st->entries.list               = &window_menu_list;
   menu_entries_append(&window_menu_stack, "", msg_hash_to_str(label),
         label, 0, 0, 0, NULL);
   /* A refresh wants a list shown */
   menu_rows_append(&window_menu_shown, "", "", 0, 0, 0);
   menu_st->selection_ptr              = 0;
   menu_st->flags                     |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   window_menu_press(MENU_ACTION_NOOP);
   CHECK(window_menu_top(label));
}

static void window_menu_refresh(void)
{
   menu_state_get_ptr()->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   window_menu_press(MENU_ACTION_NOOP);
}

static void window_menu_check_game_screens(enum msg_hash_enums parent)
{
   const char *label = "video_game_screens_settings";
   CHECK(window_menu_has(&window_menu_shown, label));
   if (!window_menu_has(&window_menu_shown, label))
      return;
   window_menu_go(label);
   window_menu_press(MENU_ACTION_OK);
   CHECK(window_menu_top(
            MENU_ENUM_LABEL_DEFERRED_VIDEO_GAME_SCREENS_SETTINGS_LIST));
   CHECK(window_menu_has(&window_menu_shown, "video_split_screens"));
   window_menu_press(MENU_ACTION_CANCEL);
   CHECK(window_menu_top(parent));
   CHECK(window_menu_on(label));
}

static void test_window_menu_game_screens_route(void)
{
   static gfx_thumbnail_path_data_t paths;
   static const char game_screens[] = "video_game_screens_settings";
   static const char controls[] = "core_input_remapping_options";
   static const char visibility[] = "quick_menu_show_game_screens";
   static const char content[] = "game_screens_test.rom";
   settings_t *settings = config_get_ptr();
   struct menu_state *menu_st = menu_state_get_ptr();
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   gfx_thumbnail_path_data_t *saved_paths = menu_st->thumbnail_path_data;
   const menu_ctx_driver_t *saved_ctx = menu_st->driver_ctx;
   menu_handle_t *saved_menu = menu_st->driver_data;
   menu_list_t *saved_list = menu_st->entries.list;
   size_t saved_selection = menu_st->selection_ptr;
   uint16_t saved_menu_flags = menu_st->flags;
   uint32_t saved_runloop_flags = runloop_st->flags;
   enum rarch_core_type saved_core = runloop_st->current_core_type;
   char saved_content[PATH_MAX_LENGTH];
   menu_rows_t *shown = &window_menu_shown;
   size_t i, count;

   load_fixture("video_split_screens = \"0\"\n");
   runloop_st->current_core_type = CORE_TYPE_DUMMY;
   runloop_st->flags &= ~RUNLOOP_FLAG_CORE_RUNNING;
   window_menu_open(MENU_ENUM_LABEL_CONTENT_SETTINGS);
   CHECK(!window_menu_has(shown, game_screens));
   /* Without content Video still opens the page */
   window_menu_open(MENU_ENUM_LABEL_DEFERRED_VIDEO_SETTINGS_LIST);
   window_menu_check_game_screens(MENU_ENUM_LABEL_DEFERRED_VIDEO_SETTINGS_LIST);
   window_menu_open(MENU_ENUM_LABEL_CONTENT_SETTINGS);

   runloop_st->current_core_type = CORE_TYPE_PLAIN;
   runloop_st->flags |= RUNLOOP_FLAG_CORE_RUNNING;
   video_driver_clear_views();
   window_menu_refresh();
   count = 0;
   for (i = 0; i < shown->size; i++)
      if (string_is_equal(shown->list[i].label, game_screens))
         count++;
   CHECK(count == 1);
   CHECK(window_menu_has(shown, controls) && window_menu_has(shown, game_screens)
         && window_menu_index(shown, game_screens)
         == window_menu_index(shown, controls) + 1);
   window_menu_check_game_screens(MENU_ENUM_LABEL_CONTENT_SETTINGS);

   settings->bools.kiosk_mode_enable = true;
   window_menu_refresh();
   CHECK(!window_menu_has(shown, game_screens));
   settings->bools.kiosk_mode_enable = false;

   settings->bools.quick_menu_show_controls = false;
   window_menu_refresh();
   CHECK(!window_menu_has(shown, controls));
   CHECK(window_menu_has(shown, game_screens));

   load_fixture("quick_menu_show_game_screens = \"false\"\n");
   window_menu_refresh();
   CHECK(window_menu_has(shown, controls));
   CHECK(!window_menu_has(shown, game_screens));
   load_fixture("quick_menu_show_game_screens = \"true\"\n");
   window_menu_refresh();
   CHECK(window_menu_has(shown, game_screens));

   CHECK(generic_action_ok_displaylist_push("", NULL, "", 0,
            menu_st->selection_ptr, 0,
            ACTION_OK_DL_QUICK_MENU_VIEWS_SETTINGS_LIST) == 0);
   window_menu_press(MENU_ACTION_NOOP);
   CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_QUICK_MENU_VIEWS_SETTINGS_LIST));
   CHECK(window_menu_has(shown, visibility));
   window_menu_press(MENU_ACTION_CANCEL);
   CHECK(window_menu_top(MENU_ENUM_LABEL_CONTENT_SETTINGS));

   strlcpy(saved_content, path_get(RARCH_PATH_CONTENT), sizeof(saved_content));
   path_set(RARCH_PATH_CONTENT, content);
   menu_st->thumbnail_path_data = &paths;
   CHECK(generic_action_ok_displaylist_push("", NULL, "other.rom", 0,
            menu_st->selection_ptr, 0, ACTION_OK_DL_RPL_ENTRY) == 0);
   window_menu_press(MENU_ACTION_NOOP);
   CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS));
   CHECK(window_menu_has(shown, msg_hash_to_str(MENU_ENUM_LABEL_RUN)));
   CHECK(!window_menu_has(shown, game_screens));
   window_menu_press(MENU_ACTION_CANCEL);

   CHECK(generic_action_ok_displaylist_push("", NULL, content, 0,
            menu_st->selection_ptr, 0, ACTION_OK_DL_RPL_ENTRY) == 0);
   window_menu_press(MENU_ACTION_NOOP);
   CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS));
   window_menu_check_game_screens(MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS);
   menu_st->thumbnail_path_data = saved_paths;
   path_set(RARCH_PATH_CONTENT, saved_content);

   menu_rows_deinitialize(&window_menu_stack);
   menu_rows_deinitialize(shown);
   memset(&window_menu_stack, 0, sizeof(window_menu_stack));
   memset(shown, 0, sizeof(*shown));
   menu_st->driver_ctx = saved_ctx;
   menu_st->driver_data = saved_menu;
   menu_st->entries.list = saved_list;
   menu_st->selection_ptr = saved_selection;
   menu_st->flags = saved_menu_flags;
   runloop_st->flags = saved_runloop_flags;
   runloop_st->current_core_type = saved_core;
}

/* Game Screen 2's page built again as a refresh builds it, with the
 * screens in @mask at Auto size */
static void window_menu_rows_build(unsigned mask)
{
   settings_t *settings       = config_get_ptr();
   struct menu_state *menu_st = menu_state_get_ptr();
   unsigned s;
   for (s = 0; s < 2; s++)
      if (mask & (1u << s))
      {
         settings->uints.video_screen_window_dims[s]    = 0;
         settings->bools.video_screen_window_pos_set[s] = false;
      }
   menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                   | MENU_ST_FLAG_PREVENT_POPULATE;
   window_menu_press(MENU_ACTION_NOOP);
   CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SETTINGS_LIST));
}

/* A key window_menu_rows_drag()'s frame presses on the row under the
 * cursor, after the drag is taken */
static unsigned window_menu_rows_key = MENU_ACTION_NOOP;

/* A frame's take, Game Screen 2 dragged by @step: what it asks the
 * menu for */
static void window_menu_rows_take(unsigned step, bool *redraw,
      bool *refresh)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   struct menu_state *menu_st     = menu_state_get_ptr();
   gfx_display_t *p_disp          = disp_get_ptr();
   p_disp->flags                 &= ~GFX_DISP_FLAG_FB_DIRTY;
   menu_st->flags                &= ~(MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                    | MENU_ST_FLAG_PREVENT_POPULATE);
   if (step)
      video_driver_publish_window_bounds(1, 2u, video_st->windows_edit[1],
            VIDEO_POS_PACK(100 + step, 50), VIDEO_SCALE_PACK(640, 480 + step),
            true);
   window_test_run();
   menu_setting_video_screen_windows_moved();
   *redraw  = (p_disp->flags & GFX_DISP_FLAG_FB_DIRTY) != 0;
   *refresh = (menu_st->flags & (MENU_ST_FLAG_ENTRIES_NEED_REFRESH
            | MENU_ST_FLAG_PREVENT_POPULATE))
      == (MENU_ST_FLAG_ENTRIES_NEED_REFRESH | MENU_ST_FLAG_PREVENT_POPULATE);
}

/* A frame with the cursor on @label of Game Screen 2's page: the take,
 * then the frame's key and any rebuild. The cursor must be on @label in
 * the page after. */
static void window_menu_rows_drag(const char *label, unsigned step,
      bool *redraw, bool *refresh)
{
   window_menu_go(label);
   window_menu_rows_take(step, redraw, refresh);
   window_menu_press(window_menu_rows_key);
   window_menu_rows_key = MENU_ACTION_NOOP;
   CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SETTINGS_LIST));
   CHECK(window_menu_on(label));
}

/* A move redraws a page's rows; an Auto-size screen's first one lists
 * X and Y too, and the cursor stays on its row whatever builds the
 * page */
static void test_window_menu_rows_redraw(void)
{
   settings_t *settings          = config_get_ptr();
   struct menu_state *menu_st    = menu_state_get_ptr();
   gfx_display_t *p_disp         = disp_get_ptr();
   const menu_ctx_driver_t *saved_ctx = menu_st->driver_ctx;
   menu_handle_t *saved_menu     = menu_st->driver_data;
   menu_list_t *saved_list       = menu_st->entries.list;
   size_t saved_selection        = menu_st->selection_ptr;
   uint16_t saved_menu_flags     = menu_st->flags;
   uint8_t saved_disp_flags      = p_disp->flags;
   const char *screen_row        = "video_screen2_settings";
   menu_rows_t *shown            = &window_menu_shown;
   size_t display, height;
   bool redraw, refresh;
   load_fixture("");
   window_test_begin();
   window_test_run();
   /* What earlier tests' takes left */
   menu_setting_video_screen_windows_moved();

   /* Entered from Game Screens with Game Screen 2 sized: the cursor on
    * top */
   settings->uints.video_screen_window_dims[1] = VIDEO_SCALE_PACK(640, 480);
   window_menu_open(MENU_ENUM_LABEL_CONTENT_SETTINGS);
   window_menu_go(msg_hash_to_str(
            MENU_ENUM_LABEL_VIDEO_GAME_SCREENS_SETTINGS));
   window_menu_press(MENU_ACTION_OK);
   CHECK(window_menu_top(
            MENU_ENUM_LABEL_DEFERRED_VIDEO_GAME_SCREENS_SETTINGS_LIST));
   window_menu_go(screen_row);
   window_menu_press(MENU_ACTION_OK);
   CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SETTINGS_LIST));
   CHECK(menu_st->selection_ptr == 0);
   CHECK(window_menu_has(shown, "video_screen2_window_x"));

   window_menu_rows_build(2u);
   display = window_menu_index(shown, "video_screen2_display");
   height  = window_menu_index(shown, "video_screen2_window_height");
   CHECK(display == 0 && display < height && height + 1 == shown->size);
   CHECK(!window_menu_has(shown, "video_screen2_window_x"));

   /* No move, nothing asked */
   window_menu_rows_drag("video_screen2_display", 0, &redraw, &refresh);
   CHECK(!redraw && !refresh);
   /* Auto size, the cursor above Height: one refresh */
   window_menu_rows_drag("video_screen2_display", 1, &redraw, &refresh);
   CHECK(redraw && refresh);
   CHECK(window_menu_has(shown, "video_screen2_window_x"));
   /* The rest of that drag, sized now: a redraw alone */
   window_menu_rows_drag("video_screen2_display", 2, &redraw, &refresh);
   CHECK(redraw && !refresh);
   /* Bounds as saved: nothing changed */
   window_menu_rows_drag("video_screen2_display", 2, &redraw, &refresh);
   CHECK(!redraw && !refresh);

   /* The cursor on Height: X and Y go in below it */
   window_menu_rows_build(2u);
   window_menu_rows_drag("video_screen2_window_height", 3, &redraw,
         &refresh);
   CHECK(redraw && refresh);
   CHECK(window_menu_has(shown, "video_screen2_window_x"));
   /* The cursor on Window Y, Game Screen 2 Off from elsewhere: a
    * refresh drops its window rows, the cursor onto Display */
   window_menu_go("video_screen2_window_y");
   strlcpy(settings->arrays.video_screen_display[1],
         VIDEO_WINDOW_DISPLAY_OFF,
         sizeof(settings->arrays.video_screen_display[1]));
   menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                   | MENU_ST_FLAG_PREVENT_POPULATE;
   window_menu_press(MENU_ACTION_NOOP);
   CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SETTINGS_LIST));
   CHECK(window_menu_on("video_screen2_display"));
   CHECK(!window_menu_has(shown, "video_screen2_window_fullscreen"));
   settings->arrays.video_screen_display[1][0] = '\0';
   /* Its Display list open: a redraw alone; the return lists them */
   window_menu_rows_build(2u);
   window_menu_go("video_screen2_display");
   window_menu_press(MENU_ACTION_OK);
   CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST));
   window_menu_rows_take(5, &redraw, &refresh);
   CHECK(redraw && !refresh);
   window_menu_press(MENU_ACTION_CANCEL);
   CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SETTINGS_LIST));
   CHECK(window_menu_on("video_screen2_display"));
   CHECK(window_menu_has(shown, "video_screen2_window_x"));

   /* Game Screen 1 on a monitor, its rows on its own page; window 2
    * shows it */
   {
      static video_window_display_t displays[1];
      video_driver_state_t *video_st = video_state_get_ptr();
      window_test_named(&displays[0], 1, false, "DP-1", "", 0);
      displays[0].monitor = true;
      video_driver_publish_window_displays(displays, 1);
      strlcpy(settings->arrays.video_screen_display[0], "DP-1",
            sizeof(settings->arrays.video_screen_display[0]));
      window_menu_rows_build(3u);
      CHECK(!window_menu_has(shown, "video_screen1_display"));
      CHECK(window_menu_index(shown, "video_screen2_window_height") + 1
            == shown->size);
      /* Game Screen 1 sized by a move: a redraw alone, page 2
       * unchanged */
      video_driver_publish_window_bounds(2, 1u, video_st->windows_edit[0],
            VIDEO_POS_PACK(60, 40), VIDEO_SCALE_PACK(320, 240), true);
      window_menu_rows_drag("video_screen2_display", 0, &redraw, &refresh);
      CHECK(redraw && !refresh);
      CHECK(!window_menu_has(shown, "video_screen1_window_x"));
      CHECK(!window_menu_has(shown, "video_screen2_window_x"));
      /* Both sized in one take: Game Screen 2's X and Y alone go in */
      window_menu_rows_build(3u);
      video_driver_publish_window_bounds(2, 1u, video_st->windows_edit[0],
            VIDEO_POS_PACK(62, 40), VIDEO_SCALE_PACK(320, 242), true);
      window_menu_rows_drag("video_screen2_display", 6, &redraw, &refresh);
      CHECK(redraw && refresh);
      CHECK(settings->uints.video_screen_window_dims[0]
            == VIDEO_SCALE_PACK(320, 242));
      CHECK(settings->uints.video_screen_window_dims[1]
            == VIDEO_SCALE_PACK(640, 486));
      CHECK(!window_menu_has(shown, "video_screen1_window_x"));
      CHECK(window_menu_has(shown, "video_screen2_window_x"));
      /* A Display step on Game Screen 2 in the drag's frame */
      window_menu_rows_build(3u);
      video_driver_publish_window_bounds(2, 1u, video_st->windows_edit[0],
            VIDEO_POS_PACK(65, 40), VIDEO_SCALE_PACK(320, 245), true);
      window_menu_rows_key = MENU_ACTION_RIGHT;
      window_menu_rows_drag("video_screen2_display", 0, &redraw, &refresh);
      CHECK(redraw && !refresh);
      CHECK(settings->arrays.video_screen_display[1][0] != '\0');
      CHECK(!window_menu_has(shown, "video_screen1_window_x"));
      settings->arrays.video_screen_display[1][0] = '\0';
      /* The same in the next frame */
      window_menu_rows_build(3u);
      video_driver_publish_window_bounds(2, 1u, video_st->windows_edit[0],
            VIDEO_POS_PACK(66, 40), VIDEO_SCALE_PACK(320, 246), true);
      window_menu_rows_drag("video_screen2_display", 0, &redraw, &refresh);
      CHECK(redraw && !refresh);
      window_menu_rows_key = MENU_ACTION_RIGHT;
      window_menu_rows_drag("video_screen2_display", 0, &redraw, &refresh);
      CHECK(!redraw && !refresh);
      CHECK(settings->arrays.video_screen_display[1][0] != '\0');
      settings->arrays.video_screen_display[1][0] = '\0';
      /* A Size-from-Auto edit on Game Screen 2 in the drag's frame */
      window_menu_rows_build(3u);
      video_driver_publish_window_bounds(2, 1u, video_st->windows_edit[0],
            VIDEO_POS_PACK(67, 40), VIDEO_SCALE_PACK(320, 247), true);
      window_menu_rows_key = MENU_ACTION_RIGHT;
      window_menu_rows_drag("video_screen2_window_width", 0, &redraw,
            &refresh);
      CHECK(redraw && !refresh);
      CHECK(settings->uints.video_screen_window_dims[1]
            == VIDEO_SCALE_PACK(640, 480));
      CHECK(!window_menu_has(shown, "video_screen1_window_x"));
      CHECK(window_menu_has(shown, "video_screen2_window_x"));
      /* The same in the next frame */
      window_menu_rows_build(3u);
      video_driver_publish_window_bounds(2, 1u, video_st->windows_edit[0],
            VIDEO_POS_PACK(68, 40), VIDEO_SCALE_PACK(320, 248), true);
      window_menu_rows_drag("video_screen2_window_width", 0, &redraw,
            &refresh);
      CHECK(redraw && !refresh);
      window_menu_rows_key = MENU_ACTION_RIGHT;
      window_menu_rows_drag("video_screen2_window_width", 0, &redraw,
            &refresh);
      CHECK(!redraw && !refresh);
      CHECK(settings->uints.video_screen_window_dims[1]
            == VIDEO_SCALE_PACK(640, 480));
      /* OK in the drag's frame, after a repeat: it acts, on its row */
      window_menu_rows_build(3u);
      settings->bools.video_screen_window_fullscreen[1] = false;
      window_menu_rows_key = MENU_ACTION_RIGHT;
      window_menu_rows_drag("video_screen2_window_fullscreen", 0, &redraw,
            &refresh);
      CHECK(settings->bools.video_screen_window_fullscreen[1]);
      video_driver_publish_window_bounds(2, 1u, video_st->windows_edit[0],
            VIDEO_POS_PACK(69, 40), VIDEO_SCALE_PACK(320, 249), true);
      window_menu_rows_key = MENU_ACTION_OK;
      window_menu_rows_drag("video_screen2_window_fullscreen", 0, &redraw,
            &refresh);
      CHECK(redraw && !refresh);
      CHECK(!settings->bools.video_screen_window_fullscreen[1]);

      /* OK on Game Screen 2's Display in the drag's frame opens its
       * list; a pick returns to the Display row */
      window_menu_rows_build(3u);
      video_driver_publish_window_bounds(2, 1u, video_st->windows_edit[0],
            VIDEO_POS_PACK(70, 40), VIDEO_SCALE_PACK(320, 250), true);
      window_menu_go("video_screen2_display");
      window_menu_rows_take(0, &redraw, &refresh);
      CHECK(redraw && !refresh);
      window_menu_press(MENU_ACTION_OK);
      CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST));
      /* Auto, its value now */
      menu_st->selection_ptr = 0;
      window_menu_press(MENU_ACTION_OK);
      CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SETTINGS_LIST));
      CHECK(window_menu_on("video_screen2_display"));
      CHECK(!window_menu_has(shown, "video_screen1_window_x"));
      CHECK(!settings->arrays.video_screen_display[1][0]);
      /* The same, closed with Cancel */
      window_menu_rows_build(1u);
      video_driver_publish_window_bounds(2, 1u, video_st->windows_edit[0],
            VIDEO_POS_PACK(71, 40), VIDEO_SCALE_PACK(320, 251), true);
      window_menu_go("video_screen2_display");
      window_menu_rows_take(0, &redraw, &refresh);
      CHECK(redraw && !refresh);
      window_menu_press(MENU_ACTION_OK);
      CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST));
      window_menu_press(MENU_ACTION_CANCEL);
      CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SETTINGS_LIST));
      CHECK(window_menu_on("video_screen2_display"));
      /* Game Screen 1 first sized while that list is open: a redraw
       * alone, and the return to the Display row */
      window_menu_rows_build(1u);
      window_menu_go("video_screen2_display");
      window_menu_press(MENU_ACTION_OK);
      CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST));
      video_driver_publish_window_bounds(2, 1u, video_st->windows_edit[0],
            VIDEO_POS_PACK(72, 40), VIDEO_SCALE_PACK(320, 252), true);
      window_menu_rows_take(0, &redraw, &refresh);
      CHECK(redraw && !refresh);
      window_menu_press(MENU_ACTION_CANCEL);
      CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SETTINGS_LIST));
      CHECK(window_menu_on("video_screen2_display"));
      CHECK(!window_menu_has(shown, "video_screen1_window_x"));
      /* Left for Game Screens and entered again, Game Screen 2 sized
       * since: the cursor on top */
      window_menu_rows_build(2u);
      window_menu_go("video_screen2_window_height");
      window_menu_press(MENU_ACTION_CANCEL);
      CHECK(window_menu_top(
               MENU_ENUM_LABEL_DEFERRED_VIDEO_GAME_SCREENS_SETTINGS_LIST));
      CHECK(window_menu_on(screen_row));
      settings->uints.video_screen_window_dims[1] = VIDEO_SCALE_PACK(640,
            480);
      window_menu_press(MENU_ACTION_OK);
      CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SETTINGS_LIST));
      CHECK(menu_st->selection_ptr == 0);
      CHECK(window_menu_has(shown, "video_screen2_window_x"));
      video_driver_publish_window_displays(NULL, 0);
      settings->arrays.video_screen_display[0][0]    = '\0';
      settings->uints.video_screen_window_pos[0]     = 0;
      settings->uints.video_screen_window_dims[0]    = 0;
      settings->bools.video_screen_window_pos_set[0] = false;
   }

   menu_rows_deinitialize(&window_menu_stack);
   menu_rows_deinitialize(&window_menu_shown);
   memset(&window_menu_stack, 0, sizeof(window_menu_stack));
   memset(&window_menu_shown, 0, sizeof(window_menu_shown));
   window_test_end();
   menu_st->driver_ctx    = saved_ctx;
   menu_st->driver_data   = saved_menu;
   menu_st->entries.list  = saved_list;
   menu_st->selection_ptr = saved_selection;
   menu_st->flags         = saved_menu_flags;
   p_disp->flags          = saved_disp_flags;
   settings->uints.video_screen_window_pos[1]     = 0;
   settings->uints.video_screen_window_dims[1]    = 0;
   settings->bools.video_screen_window_pos_set[1] = false;
}

/* A views core's page lists its draw rows above the window rows; a
 * first size still lists X and Y */
static void test_window_menu_rows_core(void)
{
   struct menu_state *menu_st         = menu_state_get_ptr();
   gfx_display_t *p_disp              = disp_get_ptr();
   const menu_ctx_driver_t *saved_ctx = menu_st->driver_ctx;
   menu_handle_t *saved_menu          = menu_st->driver_data;
   menu_list_t *saved_list            = menu_st->entries.list;
   size_t saved_selection             = menu_st->selection_ptr;
   uint16_t saved_menu_flags          = menu_st->flags;
   uint8_t saved_disp_flags           = p_disp->flags;
   const video_screen_prefs_t *prefs  = &video_state_get_ptr()->screen_prefs;
   menu_rows_t *shown                 = &window_menu_shown;
   bool redraw, refresh;
   load_fixture("");
   screens_test_core();
   window_test_begin();
   window_test_run();
   CHECK(prefs->in_use);
   menu_setting_video_screen_windows_moved();

   window_menu_open(MENU_ENUM_LABEL_CONTENT_SETTINGS);
   window_menu_go(msg_hash_to_str(
            MENU_ENUM_LABEL_VIDEO_GAME_SCREENS_SETTINGS));
   window_menu_press(MENU_ACTION_OK);
   window_menu_go("video_screen2_settings");
   window_menu_press(MENU_ACTION_OK);
   CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SETTINGS_LIST));
   CHECK(window_menu_index(shown, "video_screen2_filter")
         < window_menu_index(shown, "video_screen2_window_fullscreen"));
   CHECK(window_menu_has(shown, "video_screen2_window_height"));
   CHECK(!window_menu_has(shown, "video_screen2_window_x"));

   window_menu_rows_drag("video_screen2_display", 1, &redraw, &refresh);
   CHECK(redraw && refresh);
   CHECK(prefs->values[1].window_dims == VIDEO_SCALE_PACK(640, 481));
   CHECK(window_menu_has(shown, "video_screen2_window_x"));

   menu_rows_deinitialize(&window_menu_stack);
   menu_rows_deinitialize(&window_menu_shown);
   memset(&window_menu_stack, 0, sizeof(window_menu_stack));
   memset(&window_menu_shown, 0, sizeof(window_menu_shown));
   window_test_end();
   screens_test_core_done();
   menu_st->driver_ctx    = saved_ctx;
   menu_st->driver_data   = saved_menu;
   menu_st->entries.list  = saved_list;
   menu_st->selection_ptr = saved_selection;
   menu_st->flags         = saved_menu_flags;
   p_disp->flags          = saved_disp_flags;
}

/* Game Screens lists a row a screen, Screen N, showing its Display; OK
 * opens the screen's page: its Display, and its window rows under short
 * labels while it has a window of its own; a page past the core's
 * screens lists none */
static void test_window_menu_screen_page(void)
{
#ifndef ANDROID
   static video_window_display_t displays[1];
   settings_t *settings               = config_get_ptr();
   struct menu_state *menu_st         = menu_state_get_ptr();
   const menu_ctx_driver_t *saved_ctx = menu_st->driver_ctx;
   menu_handle_t *saved_menu          = menu_st->driver_data;
   menu_list_t *saved_list            = menu_st->entries.list;
   size_t saved_selection             = menu_st->selection_ptr;
   uint16_t saved_menu_flags          = menu_st->flags;
   menu_rows_t *shown                 = &window_menu_shown;
   struct menu_row_text fields;
   char title_text[MENU_LABEL_MAX_LENGTH];
   struct menu_row_view entry;
   char s[64];
   unsigned tries;
   load_fixture("");
   window_test_begin();
   window_test_run();
   window_menu_open(MENU_ENUM_LABEL_CONTENT_SETTINGS);
   window_menu_go(msg_hash_to_str(
            MENU_ENUM_LABEL_VIDEO_GAME_SCREENS_SETTINGS));
   window_menu_press(MENU_ACTION_OK);
   CHECK(window_menu_top(
            MENU_ENUM_LABEL_DEFERRED_VIDEO_GAME_SCREENS_SETTINGS_LIST));

   /* A row a screen, then Restore; the Display rows are on the pages */
   CHECK(window_menu_index(shown, "video_screen1_settings") + 1
         == window_menu_index(shown, "video_screen2_settings"));
   CHECK(window_menu_index(shown, "video_screen2_settings") + 1
         == window_menu_index(shown, "video_screen_windows_restore"));
   CHECK(!window_menu_has(shown, "video_screen3_settings"));
   CHECK(!window_menu_has(shown, "video_screen1_display"));
   CHECK(!window_menu_has(shown, "video_screen2_window_fullscreen"));

   /* Called Screen N, its value its Display's */
   window_menu_entry("video_screen2_settings", &entry, title_text, &fields);
   CHECK(string_is_equal(entry.path, "Screen 2"));
   CHECK(string_is_equal(entry.value,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_AUTO)));

   /* OK opens Screen 2's page, under that title */
   window_menu_go("video_screen2_settings");
   window_menu_press(MENU_ACTION_OK);
   CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SETTINGS_LIST));
   menu_entries_get_title(s, sizeof(s));
   CHECK(string_is_equal(s, "Screen 2"));
   CHECK(menu_st->selection_ptr == 0);
   CHECK(window_menu_index(shown, "video_screen2_display") == 0);
   CHECK(window_menu_index(shown, "video_screen2_window_fullscreen") == 1);
   CHECK(window_menu_index(shown, "video_screen2_window_width") == 2);
   CHECK(window_menu_index(shown, "video_screen2_window_height") == 3);
   CHECK(!window_menu_has(shown, "video_screen2_window_x"));
   CHECK(!window_menu_has(shown, "video_screen1_display"));
   CHECK(!window_menu_has(shown, "video_screen_windows_restore"));
   /* Short labels on the page */
   window_menu_entry("video_screen2_display", &entry, title_text, &fields);
   CHECK(string_is_equal(entry.rich_label, "Display"));
   window_menu_entry("video_screen2_window_fullscreen", &entry, title_text, &fields);
   CHECK(string_is_equal(entry.rich_label, "Fullscreen"));
   window_menu_entry("video_screen2_window_width", &entry, title_text, &fields);
   CHECK(string_is_equal(entry.rich_label, "Window Width"));
   window_menu_entry("video_screen2_window_height", &entry, title_text, &fields);
   CHECK(string_is_equal(entry.rich_label, "Window Height"));
   /* X and Y once it has a size */
   settings->uints.video_screen_window_dims[1] = VIDEO_SCALE_PACK(640, 480);
   menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                   | MENU_ST_FLAG_PREVENT_POPULATE;
   window_menu_press(MENU_ACTION_NOOP);
   CHECK(window_menu_index(shown, "video_screen2_window_x") == 4);
   CHECK(window_menu_index(shown, "video_screen2_window_y") == 5);
   if (     window_menu_has(shown, "video_screen2_window_x")
         && window_menu_has(shown, "video_screen2_window_y"))
   {
      window_menu_entry("video_screen2_window_x", &entry, title_text, &fields);
      CHECK(string_is_equal(entry.rich_label, "Window X"));
      window_menu_entry("video_screen2_window_y", &entry, title_text, &fields);
      CHECK(string_is_equal(entry.rich_label, "Window Y"));
   }
   settings->uints.video_screen_window_dims[1] = 0;
   menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                   | MENU_ST_FLAG_PREVENT_POPULATE;
   window_menu_press(MENU_ACTION_NOOP);
   CHECK(!window_menu_has(shown, "video_screen2_window_x"));
   /* The Display list keeps the long name */
   window_menu_go("video_screen2_display");
   window_menu_press(MENU_ACTION_OK);
   CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST));
   menu_entries_get_title(s, sizeof(s));
   CHECK(string_is_equal(s, "Game Screen 2 Display"));
   window_menu_press(MENU_ACTION_CANCEL);
   CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SETTINGS_LIST));
   window_menu_press(MENU_ACTION_CANCEL);
   CHECK(window_menu_top(
            MENU_ENUM_LABEL_DEFERRED_VIDEO_GAME_SCREENS_SETTINGS_LIST));

   /* Game Screen 1 in the main window: its page is Display alone; a
    * step to a monitor lists its window rows at once */
   window_test_named(&displays[0], 1, false, "DP-1", "", 0);
   displays[0].monitor = true;
   video_driver_publish_window_displays(displays, 1);
   window_menu_go("video_screen1_settings");
   window_menu_press(MENU_ACTION_OK);
   CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SETTINGS_LIST));
   CHECK(shown->size == 1);
   window_menu_go("video_screen1_display");
   for (tries = 0; tries < 4
         && !string_is_equal(settings->arrays.video_screen_display[0], "DP-1");
         tries++)
      window_menu_press(MENU_ACTION_RIGHT);
   CHECK(string_is_equal(settings->arrays.video_screen_display[0], "DP-1"));
   CHECK(window_menu_on("video_screen1_display"));
   CHECK(window_menu_has(shown, "video_screen1_window_fullscreen"));
   CHECK(!window_menu_has(shown, "video_screen2_display"));
   /* Start puts it back on Auto, the main window: they go at once */
   window_menu_press(MENU_ACTION_START);
   CHECK(!settings->arrays.video_screen_display[0][0]);
   CHECK(shown->size == 1
         && window_menu_has(shown, "video_screen1_display"));

   /* Screen 3's page while the core has 4 screens; once it has 2, a
    * refresh lists none of Screen 3's rows (D9) */
   window_menu_press(MENU_ACTION_CANCEL);
   CHECK(window_menu_top(
            MENU_ENUM_LABEL_DEFERRED_VIDEO_GAME_SCREENS_SETTINGS_LIST));
   set_menu_map(4);
   menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                   | MENU_ST_FLAG_PREVENT_POPULATE;
   window_menu_press(MENU_ACTION_NOOP);
   CHECK(window_menu_has(shown, "video_screen4_settings"));
   window_menu_go("video_screen3_settings");
   window_menu_press(MENU_ACTION_OK);
   CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SETTINGS_LIST));
   CHECK(window_menu_has(shown, "video_screen3_display"));
   set_menu_map(2);
   menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                   | MENU_ST_FLAG_PREVENT_POPULATE;
   window_menu_press(MENU_ACTION_NOOP);
   CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SETTINGS_LIST));
   CHECK(!window_menu_has(shown, "video_screen3_display"));
   CHECK(!window_menu_has(shown, "video_screen3_window_fullscreen"));
   CHECK(shown->size == 1 && window_menu_has(shown,
            msg_hash_to_str(MENU_ENUM_LABEL_NO_SETTINGS_FOUND)));
   menu_entries_get_title(s, sizeof(s));
   CHECK(string_is_equal(s, "Screen 3"));
   set_menu_map(0);

   video_driver_publish_window_displays(NULL, 0);
   settings->arrays.video_screen_display[0][0] = '\0';
   menu_rows_deinitialize(&window_menu_stack);
   menu_rows_deinitialize(&window_menu_shown);
   memset(&window_menu_stack, 0, sizeof(window_menu_stack));
   memset(&window_menu_shown, 0, sizeof(window_menu_shown));
   window_test_end();
   menu_st->driver_ctx    = saved_ctx;
   menu_st->driver_data   = saved_menu;
   menu_st->entries.list  = saved_list;
   menu_st->selection_ptr = saved_selection;
   menu_st->flags         = saved_menu_flags;
#endif
}

/* Screen @screen's row in Game Screens, labelled as the list draws it */
static void window_menu_screen_row(unsigned screen, char *s, size_t len)
{
#ifdef ANDROID
   enum msg_hash_enums row = MENU_ENUM_LABEL_VIDEO_SCREEN_DISPLAY;
#else
   enum msg_hash_enums row = MENU_ENUM_LABEL_VIDEO_SCREEN_SETTINGS;
#endif
   menu_file_list_cbs_t cbs;
   struct menu_row item;
   menu_rows_t list;
   memset(&cbs, 0, sizeof(cbs));
   memset(&item, 0, sizeof(item));
   memset(&list, 0, sizeof(list));
   cbs.enum_idx    = (enum msg_hash_enums)(row + screen);
   item.actiondata = &cbs;
   list.list       = &item;
   list.capacity   = 1;
   list.size       = 1;
   *s              = '\0';
   menu_cbs_init_bind_label(&cbs, "", "", 0, 0);
   CHECK(cbs.action_label != NULL);
   if (cbs.action_label)
      cbs.action_label(&list, 0, 0, "", "", s, len);
}

#ifndef ANDROID
/* The title of screen @screen's page */
static void window_menu_page_title(unsigned screen, char *s, size_t len)
{
   const char *label = msg_hash_to_str(
         MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SETTINGS_LIST);
   menu_file_list_cbs_t cbs;
   char path[64];
   snprintf(path, sizeof(path), msg_hash_to_str(
            MENU_ENUM_LABEL_VIDEO_SCREEN_SETTINGS), screen + 1);
   memset(&cbs, 0, sizeof(cbs));
   *s = '\0';
   menu_cbs_init_bind_title(&cbs, path, label, 0, 0);
   CHECK(cbs.action_get_title != NULL);
   if (cbs.action_get_title)
      cbs.action_get_title(path, label, 0, s, len);
}
#endif

/* The rows, a page's title and Menu Follows name the screens as the
 * core does, and as RetroArch does once content closes */
static void test_window_menu_screen_names(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   settings_t *settings = config_get_ptr();
   struct retro_video_views map;
   rarch_setting_t *follows;
   char s[64];

   load_fixture("");
   follows = menu_setting_find_enum(MENU_ENUM_LABEL_VIDEO_MENU_FOLLOWS);
   CHECK(follows != NULL);
   if (!follows)
      return;
   screens_test_full(&map, views, screens);
   CHECK(video_driver_set_views(&map));
   window_menu_screen_row(2, s, sizeof(s));
   CHECK(string_is_equal(s, "VMU A1"));
   window_menu_screen_row(0, s, sizeof(s));
   CHECK(string_is_equal(s, "Top"));
#ifndef ANDROID
   window_menu_page_title(2, s, sizeof(s));
   CHECK(string_is_equal(s, "VMU A1"));
#endif
   settings->uints.video_menu_follows = 1;
   follows->actions->repr(follows, s, sizeof(s));
   CHECK(string_is_equal(s, "Bottom"));

   video_driver_clear_views();
   window_menu_screen_row(2, s, sizeof(s));
   CHECK(string_is_equal(s, "Screen 3"));
#ifndef ANDROID
   window_menu_page_title(2, s, sizeof(s));
   CHECK(string_is_equal(s, "Screen 3"));
#endif
   follows->actions->repr(follows, s, sizeof(s));
   CHECK(string_is_equal(s, "Game Screen 2"));
   settings->uints.video_menu_follows = 0;
}

/* The label screen @screen's row @first draws */
static void screen_menu_row_label(enum msg_hash_enums first, unsigned screen,
      char *s, size_t len)
{
   menu_file_list_cbs_t cbs;
   struct menu_row item;
   menu_rows_t list;
   memset(&cbs, 0, sizeof(cbs));
   memset(&item, 0, sizeof(item));
   memset(&list, 0, sizeof(list));
   cbs.enum_idx    = (enum msg_hash_enums)(first + screen);
   item.actiondata = &cbs;
   list.list       = &item;
   list.capacity   = 1;
   list.size       = 1;
   *s              = '\0';
   menu_cbs_init_bind_label(&cbs, "", "", 0, 0);
   CHECK(cbs.action_label != NULL);
   if (cbs.action_label)
      cbs.action_label(&list, 0, 0, "", "", s, len);
}

/* A screen's Display row, labelled as a list draws it */
static void screen_menu_display_label(unsigned screen, char *s, size_t len)
{
   screen_menu_row_label(MENU_ENUM_LABEL_VIDEO_SCREEN_DISPLAY, screen, s,
         len);
}

/* The value @row draws in a list, found before any candidate went in:
 * a lookup reads the row again */
static void screen_menu_row_value(rarch_setting_t *row, char *s, size_t len)
{
   menu_file_list_cbs_t cbs;
   struct menu_row item;
   menu_rows_t list;
   char s2[64];
   unsigned w = 0;
   memset(&cbs, 0, sizeof(cbs));
   memset(&item, 0, sizeof(item));
   memset(&list, 0, sizeof(list));
   cbs.enum_idx    = row->enum_idx;
   cbs.setting     = row;
   item.actiondata = &cbs;
   list.list       = &item;
   list.capacity   = 1;
   list.size       = 1;
   *s              = '\0';
   menu_cbs_init_bind_get_string_representation(&cbs, "", "", 0, 0);
   CHECK(cbs.action_get_value != NULL);
   if (cbs.action_get_value)
      cbs.action_get_value(&list, &w, 0, 0, "", s, len, "", s2,
            sizeof(s2));
}

/* Game Screens, as the menu lists it */
static void screen_menu_list(menu_rows_t *list)
{
   memset(list, 0, sizeof(*list));
   menu_displaylist_build_list(list, config_get_ptr(),
         DISPLAYLIST_VIDEO_GAME_SCREENS_SETTINGS_LIST, false);
}

/* A views core drawn by the test driver with the screens' windows off:
 * "Top", and "VMU A1", which the core hides */
static void screen_menu_begin(struct retro_video_views *map,
      struct retro_video_view *views, struct retro_video_screen *screens)
{
   load_fixture("");
   screens_test_core();
   window_test_begin();
   config_get_ptr()->bools.video_windows_enable = false;
   screens_test_map(map, views, screens, RETRO_VIDEO_SCREEN_SHOW_HIDDEN,
         RETRO_VIDEO_SCREEN_STATE_ACTIVE);
   screens[1].name = "VMU A1";
   CHECK(video_driver_set_views(map));
   window_test_run();
}

static void screen_menu_end(void)
{
   window_test_end();
   screens_test_core_done();
}

/* With the screens' windows off Game Screens lists a Display row a
 * screen: Auto, Over the other screen and Off, named as the core names
 * the screen, and a choice is this core's alone */
static void test_screen_menu_basic_rows(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   menu_rows_t list;
   rarch_setting_t *row;
   char s[256];
   settings_t *settings              = config_get_ptr();
   const video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   const unsigned display            =
      VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY);
   screen_menu_begin(&map, views, screens);
   screen_menu_list(&list);
   CHECK(window_menu_has(&list, "video_windows_enable"));
   CHECK(window_menu_index(&list, "video_screen1_integer") + 1
         == window_menu_index(&list, "video_screen2_display"));
   CHECK(window_menu_has(&list, "video_screen2_display"));
   CHECK(!window_menu_has(&list, "video_screen3_display"));
   CHECK(!window_menu_has(&list, "video_screen1_settings"));
   menu_rows_deinitialize(&list);
   screen_menu_display_label(0, s, sizeof(s));
   CHECK(string_is_equal(s, "Top"));
   screen_menu_display_label(1, s, sizeof(s));
   CHECK(string_is_equal(s, "VMU A1"));
   menu_value("video_screen1_display", "Auto");
   menu_value("video_screen2_display", "OFF (core default)");
   row = menu_setting_find("video_screen2_display");
   CHECK(row != NULL);
   if (row)
   {
      CHECK(string_is_equal(row->aux.values, "|over:1|off"));
      /* A candidate a dropdown writes in is not what a list draws */
      strlcpy(row->value.target.string, "over:1", row->size);
      menu_setting_video_screen_display_repr(1, s, sizeof(s));
      CHECK(string_is_equal(s, "OFF (core default)"));
      screen_menu_row_value(row, s, sizeof(s));
      CHECK(string_is_equal(s, "OFF (core default)"));
      strlcpy(row->value.target.string, VIDEO_WINDOW_DISPLAY_OFF,
            row->size);
   }
   menu_cbs_sublabel_for_enum((enum msg_hash_enums)
         (MENU_ENUM_LABEL_VIDEO_SCREEN_DISPLAY + 1), 0, 0, s, sizeof(s));
   CHECK(string_is_equal(s, "Off leaves this game screen out. Over draws "
            "it in a corner of another game screen. Auto shows it; until "
            "you choose, a core can hide it. Chosen while a core runs, it "
            "is kept for that core."));

   settings->flags &= ~SETTINGS_FLG_MODIFIED;
   menu_action("video_screen1_display", MENU_ACTION_RIGHT);
   menu_value("video_screen1_display", "Over VMU A1");
   menu_action("video_screen1_display", MENU_ACTION_RIGHT);
   menu_value("video_screen1_display", "OFF");
   CHECK(prefs->set[0] == display);
   CHECK(string_is_equal(prefs->values[0].display,
            VIDEO_WINDOW_DISPLAY_OFF));
   CHECK(!settings->arrays.video_screen_display[0][0]);
   CHECK(!(settings->flags & SETTINGS_FLG_MODIFIED));
   window_test_run();
   CHECK(window_test_placements() == 0);
   CHECK(window_test_seen_views.left_out == 0x3u);
   menu_action("video_screen1_display", MENU_ACTION_RIGHT);
   menu_value("video_screen1_display", "Auto");
   CHECK(prefs->set[0] == display && !prefs->values[0].display[0]);
   window_test_run();
   CHECK(window_test_placements() == 1);
   /* Left from Auto is Off too */
   menu_action("video_screen1_display", MENU_ACTION_LEFT);
   menu_value("video_screen1_display", "OFF");
   screen_menu_end();
}

/* A choice beats the core's default, and Start brings the default back */
static void test_screen_menu_core_default_start(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   settings_t *settings              = config_get_ptr();
   const video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   screen_menu_begin(&map, views, screens);
   CHECK(window_test_placements() == 1);
   menu_action("video_screen2_display", MENU_ACTION_RIGHT);
   menu_value("video_screen2_display", "Auto");
   CHECK(prefs->set[1] == VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY));
   CHECK(!prefs->values[1].display[0]);
   window_test_run();
   CHECK(window_test_placements() == 2);
   CHECK(window_test_seen_views.left_out == 0u);
   menu_action("video_screen2_display", MENU_ACTION_START);
   menu_value("video_screen2_display", "OFF (core default)");
   CHECK(!prefs->set[1]);
   CHECK(!settings->arrays.video_screen_display[1][0]);
   window_test_run();
   CHECK(window_test_placements() == 1);
   screen_menu_end();
}

/* The list OK opens: Auto, Over Top and Off, the core's default marked;
 * a pick is this core's, and picking the default it already has is no
 * choice */
static void test_screen_menu_dropdown(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   video_screen_values_t values;
   menu_rows_t list;
   menu_file_list_cbs_t *cbs;
   rarch_setting_t *row;
   unsigned i;
   settings_t *settings              = config_get_ptr();
   struct menu_state *menu_st        = menu_state_get_ptr();
   const video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   const unsigned display            =
      VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY);
   screen_menu_begin(&map, views, screens);
   /* menu_entries_clear() wants a menu driver: the null one */
   for (i = 0; menu_ctx_drivers[i]; i++)
      if (string_is_equal(menu_ctx_drivers[i]->ident, "null"))
         menu_st->driver_ctx = menu_ctx_drivers[i];
   row = menu_setting_find("video_screen2_display");
   CHECK(row != NULL && menu_st->driver_ctx != NULL);
   if (row && menu_st->driver_ctx)
   {
      CHECK(window_display_ok(row) == 1);
      CHECK(window_display_dropdown(&list, row) == 3);
      if (list.size == 3)
      {
         CHECK(string_is_equal(list.list[0].path, "Auto"));
         CHECK(string_is_equal(list.list[1].path, "Over Top"));
         CHECK(string_is_equal(list.list[2].path, "OFF (core default)"));
         cbs = (menu_file_list_cbs_t*)list.list[2].actiondata;
         CHECK(cbs && cbs->checked);
         window_display_pick(&list, 2);
         CHECK(!prefs->set[1]);
         window_display_pick(&list, 0);
         CHECK(prefs->set[1] == display && !prefs->values[1].display[0]);
      }
      menu_rows_deinitialize(&list);
      CHECK(window_display_dropdown(&list, row) == 3);
      if (list.size == 3)
      {
         CHECK(string_is_equal(list.list[2].path, "OFF"));
         cbs = (menu_file_list_cbs_t*)list.list[0].actiondata;
         CHECK(cbs && cbs->checked);
         window_display_pick(&list, 2);
         CHECK(prefs->set[1] == display);
         CHECK(string_is_equal(prefs->values[1].display,
                  VIDEO_WINDOW_DISPLAY_OFF));
      }
      menu_rows_deinitialize(&list);
      menu_value("video_screen2_display", "OFF");
      CHECK(!settings->arrays.video_screen_display[1][0]);
      /* A value changed since the row was drawn: OK lists from it */
      memset(&values, 0, sizeof(values));
      video_driver_screen_set(1, display, &values);
      CHECK(window_display_ok(row) == 1);
      CHECK(window_display_dropdown(&list, row) == 3);
      if (list.size == 3)
      {
         CHECK(string_is_equal(list.list[0].path, "Auto"));
         CHECK(string_is_equal(list.list[2].path, "OFF"));
         cbs = (menu_file_list_cbs_t*)list.list[0].actiondata;
         CHECK(cbs && cbs->checked);
      }
      menu_rows_deinitialize(&list);
      menu_value("video_screen2_display", "Auto");
   }
   menu_st->driver_ctx = NULL;
   screen_menu_end();
}

/* A Display row left listed follows a core's default as it comes and
 * goes, as the menu iterates; a candidate value put in the row is
 * labelled as itself */
static void test_screen_menu_row_follows(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   video_screen_values_t values;
   rarch_setting_t *row;
   char s[64];
   screen_menu_begin(&map, views, screens);
   row = menu_setting_find("video_screen2_display");
   CHECK(row != NULL && row->actions->repr != NULL);
   if (row && row->actions->repr)
   {
      row->actions->repr(row, s, sizeof(s));
      CHECK(string_is_equal(s, "OFF (core default)"));
      screens[1].show = RETRO_VIDEO_SCREEN_SHOW_SHOWN;
      CHECK(video_driver_set_views(&map));
      window_test_run();
      menu_setting_video_screens_shown();
      row->actions->repr(row, s, sizeof(s));
      CHECK(string_is_equal(s, "Auto"));
      screens[1].show = RETRO_VIDEO_SCREEN_SHOW_HIDDEN;
      CHECK(video_driver_set_views(&map));
      window_test_run();
      menu_setting_video_screens_shown();
      row->actions->repr(row, s, sizeof(s));
      CHECK(string_is_equal(s, "OFF (core default)"));
      row->value.target.string[0] = '\0';
      row->actions->repr(row, s, sizeof(s));
      CHECK(string_is_equal(s, "Auto"));
      CHECK(!row->value.target.string[0]);
      strlcpy(row->value.target.string, VIDEO_WINDOW_DISPLAY_OFF, row->size);
      row->actions->repr(row, s, sizeof(s));
      CHECK(string_is_equal(s, "OFF (core default)"));
      /* A row the user stepped follows a later write too */
      menu_action("video_screen2_display", MENU_ACTION_RIGHT);
      row->actions->repr(row, s, sizeof(s));
      CHECK(string_is_equal(s, "Auto"));
      memset(&values, 0, sizeof(values));
      strlcpy(values.display, VIDEO_WINDOW_DISPLAY_OFF,
            sizeof(values.display));
      video_driver_screen_set(1,
            VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY), &values);
      menu_setting_video_screens_shown();
      row->actions->repr(row, s, sizeof(s));
      CHECK(string_is_equal(s, "OFF"));
   }
   screen_menu_end();
}

/* With no content the rows are listed too, and edit the global values */
static void test_screen_menu_no_content_rows(void)
{
   menu_rows_t list;
   rarch_setting_t *row;
   settings_t *settings              = config_get_ptr();
   const video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   load_fixture("");
   screens_test_core_done();
   screen_menu_list(&list);
   CHECK(window_menu_has(&list, "video_screen1_display"));
   CHECK(window_menu_has(&list, "video_screen2_display"));
   CHECK(!window_menu_has(&list, "video_screen3_display"));
   menu_rows_deinitialize(&list);
   row = menu_setting_find("video_screen2_display");
   CHECK(row != NULL);
   if (row)
      CHECK(string_is_equal(row->aux.values, "|over:1|off"));
   settings->flags &= ~SETTINGS_FLG_MODIFIED;
   menu_action("video_screen2_display", MENU_ACTION_LEFT);
   CHECK(string_is_equal(settings->arrays.video_screen_display[1],
            VIDEO_WINDOW_DISPLAY_OFF));
   CHECK(settings->flags & SETTINGS_FLG_MODIFIED);
   CHECK(!prefs->set[1] && !prefs->dirty);
   menu_value("video_screen2_display", "OFF");
   menu_action("video_screen2_display", MENU_ACTION_START);
   CHECK(!settings->arrays.video_screen_display[1][0]);
   CHECK(!prefs->set[1] && !prefs->dirty);
   menu_value("video_screen2_display", "Auto");
   /* A value from the screens' windows: right is Auto, left is Off */
   strlcpy(settings->arrays.video_screen_display[1], "DP-1",
         sizeof(settings->arrays.video_screen_display[1]));
   menu_value("video_screen2_display", "Display: DP-1");
   menu_action("video_screen2_display", MENU_ACTION_LEFT);
   CHECK(string_is_equal(settings->arrays.video_screen_display[1],
            VIDEO_WINDOW_DISPLAY_OFF));
   strlcpy(settings->arrays.video_screen_display[1],
         VIDEO_WINDOW_DISPLAY_MAIN,
         sizeof(settings->arrays.video_screen_display[1]));
   menu_action("video_screen2_display", MENU_ACTION_RIGHT);
   CHECK(!settings->arrays.video_screen_display[1][0]);
}

/* A core that sends no views has no screens to list */
static void test_screen_menu_no_views_core(void)
{
   menu_rows_t list;
   load_fixture("");
   screens_test_core();
   screen_menu_list(&list);
   CHECK(window_menu_has(&list, "video_screen_layout"));
   CHECK(!window_menu_has(&list, "video_screen1_display"));
   CHECK(!window_menu_has(&list, "video_screen2_display"));
   menu_rows_deinitialize(&list);
   screens_test_core_done();
}

/* A views core's window rows write its store, and Start clears its
 * entries */
static void test_screen_menu_window_rows_per_core(void)
{
#ifndef ANDROID
   menu_rows_t list;
   unsigned tries;
   settings_t *settings              = config_get_ptr();
   const video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   const unsigned size               =
        VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_WIDTH)
      | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_HEIGHT);
   const unsigned place              =
        VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_X)
      | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_POS_SET);
   const unsigned y                  =
      VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_Y);
   const unsigned fullscreen         =
      VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_FULLSCREEN);
   load_fixture("");
   screens_test_core();
   window_test_begin();
   window_test_run();
   CHECK(prefs->in_use);
   memset(&list, 0, sizeof(list));
   window_menu_page_build(&list, 1);
   CHECK(window_menu_has(&list, "video_screen2_window_width"));
   menu_rows_deinitialize(&list);
   settings->flags &= ~SETTINGS_FLG_MODIFIED;

   menu_action("video_screen2_window_width", MENU_ACTION_RIGHT);
   CHECK(prefs->set[1] == size);
   CHECK(prefs->values[1].window_dims == VIDEO_SCALE_PACK(640, 480));
   CHECK(settings->uints.video_screen_window_dims[1] == 0);
   menu_value("video_screen2_window_width", "640");
   menu_value("video_screen2_window_height", "480");
   memset(&list, 0, sizeof(list));
   window_menu_page_build(&list, 1);
   CHECK(window_menu_has(&list, "video_screen2_window_x"));
   menu_rows_deinitialize(&list);

   menu_action("video_screen2_window_x", MENU_ACTION_RIGHT);
   CHECK(prefs->set[1] == (size | place));
   CHECK(VIDEO_POS_X(prefs->values[1].window_pos) == 10);
   CHECK(prefs->values[1].window_pos_set);
   CHECK(settings->uints.video_screen_window_pos[1] == 0);
   CHECK(!settings->bools.video_screen_window_pos_set[1]);
   menu_value("video_screen2_window_x", "10");
   menu_action("video_screen2_window_y", MENU_ACTION_RIGHT);
   CHECK(prefs->set[1] == (size | place | y));
   menu_action("video_screen2_window_x", MENU_ACTION_START);
   CHECK(prefs->set[1] == size);
   menu_value("video_screen2_window_x", "Auto");

   menu_action("video_screen2_window_fullscreen", MENU_ACTION_OK);
   CHECK(prefs->set[1] == (size | fullscreen));
   CHECK(prefs->values[1].window_fullscreen);
   CHECK(!settings->bools.video_screen_window_fullscreen[1]);
   menu_value("video_screen2_window_fullscreen", "ON");
   menu_action("video_screen2_window_fullscreen", MENU_ACTION_START);
   CHECK(prefs->set[1] == size);
   menu_value("video_screen2_window_fullscreen", "OFF");
   menu_action("video_screen2_window_height", MENU_ACTION_START);
   CHECK(!prefs->set[1]);
   menu_value("video_screen2_window_width", "Auto");

   /* The page follows this core's Display: none for the main window */
   for (tries = 0; tries < 4 && !string_is_equal(prefs->values[1].display,
            VIDEO_WINDOW_DISPLAY_MAIN); tries++)
      menu_action("video_screen2_display", MENU_ACTION_RIGHT);
   CHECK(string_is_equal(prefs->values[1].display,
            VIDEO_WINDOW_DISPLAY_MAIN));
   CHECK(!settings->arrays.video_screen_display[1][0]);
   memset(&list, 0, sizeof(list));
   window_menu_page_build(&list, 1);
   CHECK(window_menu_has(&list, "video_screen2_display"));
   CHECK(!window_menu_has(&list, "video_screen2_window_fullscreen"));
   menu_rows_deinitialize(&list);
   CHECK(!(settings->flags & SETTINGS_FLG_MODIFIED));
   window_test_end();
   screens_test_core_done();
#endif
}

/* The Display row is "Display" on a screen's page and the screen
 * itself in Game Screens */
static void test_screen_menu_page_label(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   char s[64];
   load_fixture("");
   window_test_begin();
#ifndef ANDROID
   screen_menu_display_label(1, s, sizeof(s));
   CHECK(string_is_equal(s, "Display"));
#endif
   config_get_ptr()->bools.video_windows_enable = false;
   screen_menu_display_label(1, s, sizeof(s));
   CHECK(string_is_equal(s, "Screen 2"));
   screens_test_full(&map, views, screens);
   CHECK(video_driver_set_views(&map));
   screen_menu_display_label(1, s, sizeof(s));
   CHECK(string_is_equal(s, "Bottom"));
   window_test_end();
}

/* Screen 1's row offers Over Top between Auto and Off: a pick is this
 * core's, and the next frame draws the inset */
static void test_screen_menu_over_values(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   rarch_setting_t *row;
   const video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   const unsigned display            =
      VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY);
   load_fixture("");
   screens_test_core();
   window_test_begin();
   config_get_ptr()->bools.video_windows_enable = false;
   screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
         RETRO_VIDEO_SCREEN_STATE_ACTIVE);
   screens[1].size = 0.0f;
   CHECK(video_driver_set_views(&map));
   window_test_run();
   CHECK(prefs->in_use);
   menu_setting_video_screen_display_values();
   row = menu_setting_find("video_screen2_display");
   CHECK(row != NULL);
   if (row)
      CHECK(string_is_equal(row->aux.values, "|over:1|off"));
   menu_action("video_screen2_display", MENU_ACTION_RIGHT);
   menu_value("video_screen2_display", "Over Top");
   CHECK(prefs->set[1] == display);
   CHECK(string_is_equal(prefs->values[1].display, "over:1"));
   window_test_run();
   CHECK(screens_test_inset());
   CHECK(window_test_seen_views.over == 0x2u);
   /* Now an inset, screen 1 is no base for screen 0 */
   menu_setting_video_screen_display_values();
   row = menu_setting_find("video_screen1_display");
   CHECK(row != NULL);
   if (row)
      CHECK(string_is_equal(row->aux.values, "|off"));
   menu_action("video_screen2_display", MENU_ACTION_RIGHT);
   menu_value("video_screen2_display", "OFF");
   menu_action("video_screen2_display", MENU_ACTION_LEFT);
   menu_value("video_screen2_display", "Over Top");
   menu_action("video_screen2_display", MENU_ACTION_LEFT);
   menu_value("video_screen2_display", "Auto");
   CHECK(prefs->set[1] == display && !prefs->values[1].display[0]);
   screen_menu_end();
}

/* A core's Over reads as the Over value it resolves to, marked as the
 * core's; a choice reads unmarked, and Start brings the mark back */
static void test_screen_menu_over_core_default(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   load_fixture("");
   screens_test_core();
   window_test_begin();
   config_get_ptr()->bools.video_windows_enable = false;
   screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_OVER,
         RETRO_VIDEO_SCREEN_STATE_ACTIVE);
   CHECK(video_driver_set_views(&map));
   window_test_run();
   menu_value("video_screen2_display", "Over Top (core default)");
   menu_action("video_screen2_display", MENU_ACTION_RIGHT);
   menu_value("video_screen2_display", "OFF");
   menu_action("video_screen2_display", MENU_ACTION_LEFT);
   menu_value("video_screen2_display", "Over Top");
   menu_action("video_screen2_display", MENU_ACTION_START);
   menu_value("video_screen2_display", "Over Top (core default)");
   screen_menu_end();
}

/* A screen drawn over another is no base to offer */
static void test_screen_menu_over_offer(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   rarch_setting_t *row;
   load_fixture("");
   screens_test_core();
   window_test_begin();
   config_get_ptr()->bools.video_windows_enable = false;
   screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_OVER,
         RETRO_VIDEO_SCREEN_STATE_ACTIVE);
   CHECK(video_driver_set_views(&map));
   window_test_run();
   CHECK(video_state_get_ptr()->views_core.over == 0x2u);
   menu_setting_video_screen_display_values();
   row = menu_setting_find("video_screen1_display");
   CHECK(row != NULL);
   if (row)
      CHECK(string_is_equal(row->aux.values, "|off"));
   row = menu_setting_find("video_screen2_display");
   CHECK(row != NULL);
   if (row)
      CHECK(string_is_equal(row->aux.values, "|over:1|off"));
   screen_menu_end();
}

/* With no content each row offers every other screen, and edits the
 * global value */
static void test_screen_menu_over_no_content(void)
{
   rarch_setting_t *row;
   settings_t *settings              = config_get_ptr();
   const video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   load_fixture("");
   screens_test_core_done();
   video_driver_clear_views();
   menu_setting_video_screen_display_values();
   row = menu_setting_find("video_screen1_display");
   CHECK(row != NULL);
   if (row)
      CHECK(string_is_equal(row->aux.values, "|over:2|off"));
   row = menu_setting_find("video_screen2_display");
   CHECK(row != NULL);
   if (row)
      CHECK(string_is_equal(row->aux.values, "|over:1|off"));
   menu_action("video_screen2_display", MENU_ACTION_RIGHT);
   CHECK(string_is_equal(settings->arrays.video_screen_display[1],
            "over:1"));
   CHECK(!prefs->set[1] && !prefs->dirty);
   menu_value("video_screen2_display", "Over Screen 1");
   menu_action("video_screen2_display", MENU_ACTION_START);
   CHECK(!settings->arrays.video_screen_display[1][0]);
}

/* How many of Corner, Size and Opacity follow Game Screen @screen + 1's
 * Display row in @list, in that order; -1 for one listed elsewhere */
static int screen_menu_inset_rows(const menu_rows_t *list, unsigned screen)
{
   static const char *const rows[] = { "corner", "size", "opacity" };
   char name[64];
   size_t at;
   unsigned r;
   int count = 0;
   snprintf(name, sizeof(name), "video_screen%u_display", screen + 1);
   at = window_menu_index(list, name);
   for (r = 0; r < ARRAY_SIZE(rows); r++)
   {
      size_t i;
      snprintf(name, sizeof(name), "video_screen%u_%s", screen + 1, rows[r]);
      i = window_menu_index(list, name);
      if (i == list->size)
         continue;
      if (at == list->size || i != at + 1 + r)
         return -1;
      count++;
   }
   return count;
}

/* The inset the last frame drew is @size of its base's height, to the
 * pixel */
static bool screens_test_inset_size(float size)
{
   const video_views_layout_t *l = &window_test_seen_layout;
   float want;
   float got;
   if (l->num_placements != 2)
      return false;
   want = size * (float)VIDEO_SCALE_H(l->placements[0].dst.dims);
   got  = (float)VIDEO_SCALE_H(l->placements[1].dst.dims);
   return l->placements[1].flags == VIDEO_VIEWS_PLACEMENT_INSET
      && got > want - 1.0f && got < want + 1.0f;
}

/* Screen 1 drawn over screen 0: its Corner, Size and Opacity follow its
 * Display row, the core's values marked; a step is this core's and sizes
 * the next frame's inset, and Start brings the core's value back */
static void test_screen_menu_inset_rows(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   menu_rows_t list;
   settings_t *settings              = config_get_ptr();
   const video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   load_fixture("");
   screens_test_core();
   window_test_begin();
   settings->bools.video_windows_enable = false;
   screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_OVER,
         RETRO_VIDEO_SCREEN_STATE_ACTIVE);
   screens[1].anchor = RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT;
   screens[1].size   = 0.25f;
   CHECK(video_driver_set_views(&map));
   window_test_run();
   CHECK(prefs->in_use);
   CHECK(video_state_get_ptr()->views_core.over == 0x2u);
   screen_menu_list(&list);
   CHECK(screen_menu_inset_rows(&list, 1) == 3);
   CHECK(screen_menu_inset_rows(&list, 0) == 0);
   menu_rows_deinitialize(&list);
   menu_value("video_screen2_corner", "Bottom Right (core default)");
   menu_value("video_screen2_size", "25% (core default)");
   menu_value("video_screen2_opacity", "Default (100%)");
   menu_action("video_screen2_size", MENU_ACTION_RIGHT);
   menu_value("video_screen2_size", "30%");
   CHECK(prefs->set[1] == VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SIZE));
   CHECK(prefs->values[1].size == 30);
   CHECK(settings->uints.video_screen_size[1] == 0);
   window_test_run();
   CHECK(window_test_seen_views.over == 0x2u);
   CHECK(window_test_seen_views.size[1] == 0.30f);
   CHECK(screens_test_inset_size(0.30f));
   menu_action("video_screen2_size", MENU_ACTION_START);
   menu_value("video_screen2_size", "25% (core default)");
   CHECK(!prefs->set[1]);
   screen_menu_end();
}

/* An image screen's Display row has its name and it is offered as a
 * base; drawn over Top it has Corner, Size and Opacity rows, which stay
 * while IMAGES is unset */
static void test_screen_menu_image_rows(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   static struct retro_video_screen_image image;
   video_driver_state_t *video_st = video_state_get_ptr();
   struct retro_video_views map;
   menu_rows_t list;
   rarch_setting_t *row;
   char s[256];
   load_fixture("");
   screens_test_core();
   window_test_begin();
   config_get_ptr()->bools.video_windows_enable = false;
   video_st->views_images = true;
   screens_test_dsi_small(&map, views, screens, &image);
   CHECK(video_driver_set_views(&map));
   window_test_run();
   screen_menu_display_label(2, s, sizeof(s));
   CHECK(string_is_equal(s, "VMU"));
   menu_setting_video_screen_display_values();
   row = menu_setting_find("video_screen1_display");
   CHECK(row != NULL);
   if (row)
      CHECK(string_is_equal(row->aux.values, "|over:2|over:3|off"));
   menu_action("video_screen3_display", MENU_ACTION_RIGHT);
   menu_value("video_screen3_display", "Over Top");
   screen_menu_list(&list);
   CHECK(window_menu_has(&list, "video_screen3_display"));
   CHECK(screen_menu_inset_rows(&list, 2) == 3);
   menu_rows_deinitialize(&list);
   window_test_run();
   CHECK(screens_test_image_placed(2, VIDEO_VIEWS_PLACEMENT_INSET) == 1);

   video_st->views_images = false;
   window_test_run();
   CHECK(!screens_test_image_placed(2, 0));
   screen_menu_list(&list);
   CHECK(window_menu_has(&list, "video_screen3_display"));
   CHECK(screen_menu_inset_rows(&list, 2) == 3);
   menu_rows_deinitialize(&list);
   screen_menu_end();
}

/* test_screen_menu_image_rows()'s map plus "Gel", screen 3, drawn from a
 * view of its own: a LAYER on Top, or SHOWN without @layer */
static bool screen_menu_layer_set(bool layer)
{
   static struct retro_video_view views[3];
   static struct retro_video_screen screens[4];
   static struct retro_video_screen_image image;
   struct retro_video_views map;
   screens_test_dsi_small(&map, views, screens, &image);
   memset(&screens[3], 0, sizeof(screens[3]));
   screens[3].name = "Gel";
   if (layer)
   {
      screens[3].show  = RETRO_VIDEO_SCREEN_SHOW_LAYER;
      screens[3].blend = RETRO_VIDEO_SCREEN_BLEND_MULTIPLY;
      screens[3].z     = 1;
      screens[3].flags = RETRO_VIDEO_SCREEN_FLAG_LAYER_OFF;
   }
   views[2]        = views[0];
   views[2].screen = 3;
   map.num_views   = 3;
   map.num_screens = 4;
   return video_driver_set_views(&map);
}

/* Gel's Display row offers @values, listed afresh */
static bool screen_menu_layer_offers(const char *values)
{
   rarch_setting_t *row;
   menu_setting_video_screen_display_values();
   row = menu_setting_find("video_screen4_display");
   return row && string_is_equal(row->aux.values, values);
}

/* A LAYER's Display row offers Auto and Off with the screens' windows
 * off or on, and it has no inset or window rows; an Over value stored
 * for its screen shows as Auto and is kept until the row is stepped */
static void test_screen_menu_layer_rows(void)
{
   static const char stored[]     = "video_screen4_display = \"over:1\"\n";
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   video_screen_prefs_t *prefs    = &video_st->screen_prefs;
   const unsigned display         =
      VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY);
   config_file_t *conf;
   menu_rows_t list;
   video_screen_values_t values;
   char path[PATH_MAX_LENGTH];
   char text[64];
   unsigned windows;
   bool default_off, explicit_auto_visible, saved_auto_visible;
   load_fixture("");
   screens_file_begin("video_views layer", path, sizeof(path));
   screens_file_write(path, stored);
   screens_test_core();
   strlcpy(prefs->library_name, "video_views layer",
         sizeof(prefs->library_name));
   CHECK(config_load_video_screen_prefs(prefs->library_name, prefs,
         screens_shaders()));
   CHECK(prefs->set[3] == display);
   window_test_begin();
   settings->bools.video_windows_enable = false;
   video_st->views_images               = true;

   /* SHOWN, the stored choice applies */
   CHECK(screen_menu_layer_set(false));
   window_test_run();
   menu_value("video_screen4_display", "Over Top");
   CHECK(screen_menu_layer_offers("|over:1|over:2|over:3|off"));

   CHECK(screen_menu_layer_set(true));
   for (windows = 0; windows < 2; windows++)
   {
      settings->bools.video_windows_enable = windows != 0;
      window_test_run();
      CHECK(screen_menu_layer_offers("|off"));
      menu_value("video_screen4_display", "Auto");
      memset(&list, 0, sizeof(list));
      menu_displaylist_build_list(&list, settings,
            DISPLAYLIST_VIDEO_GAME_SCREENS_SETTINGS_LIST, true);
      CHECK(window_menu_has(&list, "video_screen4_display"));
      CHECK(screen_menu_inset_rows(&list, 3) == 0);
      CHECK(!window_menu_has(&list, "video_screen4_window_fullscreen"));
      CHECK(!window_menu_has(&list, "video_screen4_window_width"));
      menu_rows_deinitialize(&list);
   }
   CHECK(prefs->set[3] == display && !prefs->dirty);
   CHECK(string_is_equal(prefs->values[3].display, "over:1"));
   /* The unload's save */
   config_save_video_screen_prefs(prefs->library_name, prefs,
         screens_shaders());
   CHECK(screens_file_holds(path, stored));

   menu_action("video_screen4_display", MENU_ACTION_RIGHT);
   menu_value("video_screen4_display", "OFF");
   CHECK(prefs->set[3] == display);
   CHECK(string_is_equal(prefs->values[3].display,
            VIDEO_WINDOW_DISPLAY_OFF));
   CHECK(config_save_video_screen_prefs(prefs->library_name, prefs,
         screens_shaders()));
   conf = config_file_new_from_path_to_string(path);
   CHECK(conf != NULL);
   if (conf)
   {
      CHECK(screens_file_keys(conf) == 1);
      CHECK(config_get_array(conf, "video_screen4_display", text,
               sizeof(text)));
      CHECK(string_is_equal(text, VIDEO_WINDOW_DISPLAY_OFF));
      config_file_free(conf);
   }
   video_driver_screen_set(3, display, NULL);
   video_driver_screen_get(3, &values);
   default_off = !prefs->set[3]
      && string_is_equal(values.display, VIDEO_WINDOW_DISPLAY_OFF);
   strlcpy(values.display, VIDEO_WINDOW_DISPLAY_OFF, sizeof(values.display));
   video_driver_screen_set(3, display, &values);
   menu_action("video_screen4_display", MENU_ACTION_LEFT);
   menu_value("video_screen4_display", "Auto");
   video_driver_screen_get(3, &values);
   explicit_auto_visible = prefs->set[3] == display && !values.display[0];
   CHECK(config_save_video_screen_prefs(prefs->library_name, prefs,
         screens_shaders()));
   video_driver_screen_set(3, display, NULL);
   CHECK(config_load_video_screen_prefs("video_views layer", prefs,
         screens_shaders()));
   video_driver_screen_get(3, &values);
   saved_auto_visible = prefs->set[3] == display && !values.display[0];
   CHECK(default_off && explicit_auto_visible && saved_auto_visible);
   /* On Auto with the windows on: no window of its own to set up */
   window_test_run();
   memset(&list, 0, sizeof(list));
   menu_displaylist_build_list(&list, settings,
         DISPLAYLIST_VIDEO_GAME_SCREENS_SETTINGS_LIST, true);
   CHECK(window_menu_has(&list, "video_screen4_display"));
   CHECK(screen_menu_inset_rows(&list, 3) == 0);
#ifndef ANDROID
   CHECK(window_menu_has(&list, "video_screen2_window_width"));
#endif
   CHECK(!window_menu_has(&list, "video_screen4_window_fullscreen"));
   CHECK(!window_menu_has(&list, "video_screen4_window_width"));
   menu_rows_deinitialize(&list);

   /* SHOWN again: the usual values and rows */
   CHECK(screen_menu_layer_set(false));
   window_test_run();
#ifndef ANDROID
   memset(&list, 0, sizeof(list));
   menu_displaylist_build_list(&list, settings,
         DISPLAYLIST_VIDEO_GAME_SCREENS_SETTINGS_LIST, true);
   CHECK(window_menu_has(&list, "video_screen4_window_width"));
   menu_rows_deinitialize(&list);
#endif
   settings->bools.video_windows_enable = false;
   window_test_run();
   CHECK(screen_menu_layer_offers("|over:1|over:2|over:3|off"));
   window_test_end();
   screens_test_core_done();
   filestream_delete(path);
   screens_file_end();
}

/* Screens drawn side by side have no Corner, Size or Opacity rows */
static void test_screen_menu_inset_rows_shown(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   menu_rows_t list;
   load_fixture("");
   screens_test_core();
   window_test_begin();
   config_get_ptr()->bools.video_windows_enable = false;
   screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
         RETRO_VIDEO_SCREEN_STATE_ACTIVE);
   CHECK(video_driver_set_views(&map));
   window_test_run();
   screen_menu_list(&list);
   CHECK(window_menu_has(&list, "video_screen2_display"));
   CHECK(screen_menu_inset_rows(&list, 0) == 0);
   CHECK(screen_menu_inset_rows(&list, 1) == 0);
   menu_rows_deinitialize(&list);
   screen_menu_end();
}

/* The rows come with an Over value chosen on the Display row, before
 * the next frame draws it, and go with Off */
static void test_screen_menu_inset_rows_follow_display(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   menu_rows_t list;
   struct menu_state *menu_st        = menu_state_get_ptr();
   const video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   load_fixture("");
   screens_test_core();
   window_test_begin();
   config_get_ptr()->bools.video_windows_enable = false;
   screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
         RETRO_VIDEO_SCREEN_STATE_ACTIVE);
   screens[1].size = 0.0f;
   CHECK(video_driver_set_views(&map));
   window_test_run();
   screen_menu_list(&list);
   CHECK(screen_menu_inset_rows(&list, 1) == 0);
   menu_rows_deinitialize(&list);
   menu_st->flags &= ~MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   menu_action("video_screen2_display", MENU_ACTION_RIGHT);
   CHECK(string_is_equal(prefs->values[1].display, "over:1"));
   CHECK(menu_st->flags & MENU_ST_FLAG_ENTRIES_NEED_REFRESH);
   screen_menu_list(&list);
   CHECK(screen_menu_inset_rows(&list, 1) == 3);
   CHECK(screen_menu_inset_rows(&list, 0) == 0);
   menu_rows_deinitialize(&list);
   menu_value("video_screen2_corner", "Default (Bottom Right)");
   menu_value("video_screen2_size", "Default (25%)");
   menu_value("video_screen2_opacity", "Default (100%)");
   menu_st->flags &= ~MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   menu_action("video_screen2_display", MENU_ACTION_RIGHT);
   CHECK(string_is_equal(prefs->values[1].display, VIDEO_WINDOW_DISPLAY_OFF));
   CHECK(menu_st->flags & MENU_ST_FLAG_ENTRIES_NEED_REFRESH);
   menu_st->flags &= ~(MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                     | MENU_ST_FLAG_PREVENT_POPULATE);
   screen_menu_list(&list);
   CHECK(screen_menu_inset_rows(&list, 1) == 0);
   menu_rows_deinitialize(&list);
   screen_menu_end();
}

/* With the screens' windows on, an inset's page and the companion's
 * list have its Display, the three rows, Shader, Filter and Integer
 * Scale and none of its window rows; its saved window size stays */
static void test_screen_menu_inset_window_rows(void)
{
#ifndef ANDROID
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   video_screen_values_t values;
   menu_rows_t list;
   char s[64];
   const video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   const unsigned size               =
        VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_WIDTH)
      | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_HEIGHT);
   load_fixture("");
   screens_test_core();
   window_test_begin();
   screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_OVER,
         RETRO_VIDEO_SCREEN_STATE_ACTIVE);
   CHECK(video_driver_set_views(&map));
   window_test_run();
   CHECK(config_get_ptr()->bools.video_windows_enable);
   CHECK(video_state_get_ptr()->views_core.over == 0x2u);
   video_driver_screen_get(1, &values);
   values.window_dims = VIDEO_SCALE_PACK(640, 480);
   video_driver_screen_set(1, size, &values);
   window_test_run();
   memset(&list, 0, sizeof(list));
   window_menu_page_build(&list, 1);
   CHECK(window_menu_index(&list, "video_screen2_display") == 0);
   CHECK(screen_menu_inset_rows(&list, 1) == 3);
   CHECK(list.size == 7);
   CHECK(!window_menu_has(&list, "video_screen2_window_fullscreen"));
   CHECK(!window_menu_has(&list, "video_screen2_window_width"));
   CHECK(!window_menu_has(&list, "video_screen2_window_x"));
   menu_rows_deinitialize(&list);
   memset(&list, 0, sizeof(list));
   menu_displaylist_build_list(&list, config_get_ptr(),
         DISPLAYLIST_VIDEO_GAME_SCREENS_SETTINGS_LIST, true);
   CHECK(screen_menu_inset_rows(&list, 1) == 3);
   CHECK(screen_menu_inset_rows(&list, 0) == 0);
   CHECK(!window_menu_has(&list, "video_screen2_window_width"));
   menu_rows_deinitialize(&list);
   /* Short labels after the Display row */
   screen_menu_row_label(MENU_ENUM_LABEL_VIDEO_SCREEN_CORNER, 1, s, sizeof(s));
   CHECK(string_is_equal(s, "Corner"));
   screen_menu_row_label(MENU_ENUM_LABEL_VIDEO_SCREEN_SIZE, 1, s, sizeof(s));
   CHECK(string_is_equal(s, "Size"));
   screen_menu_row_label(MENU_ENUM_LABEL_VIDEO_SCREEN_OPACITY, 1, s,
         sizeof(s));
   CHECK(string_is_equal(s, "Opacity"));
   CHECK((prefs->set[1] & size) == size);
   CHECK(prefs->values[1].window_dims == VIDEO_SCALE_PACK(640, 480));
   window_test_end();
   screens_test_core_done();
#endif
}

/* With no content a screen whose Display is an Over value has the
 * rows, and they edit and reset the global values */
static void test_screen_menu_inset_rows_no_content(void)
{
   menu_rows_t list;
   video_screen_values_t values;
   settings_t *settings              = config_get_ptr();
   const video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   load_fixture("");
   screens_test_core_done();
   video_driver_clear_views();
   screen_menu_list(&list);
   CHECK(screen_menu_inset_rows(&list, 1) == 0);
   menu_rows_deinitialize(&list);
   memset(&values, 0, sizeof(values));
   strlcpy(values.display, "over:1", sizeof(values.display));
   video_driver_screen_set(1, VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY),
         &values);
   screen_menu_list(&list);
   CHECK(screen_menu_inset_rows(&list, 1) == 3);
   CHECK(screen_menu_inset_rows(&list, 0) == 0);
   menu_rows_deinitialize(&list);
   settings->flags &= ~SETTINGS_FLG_MODIFIED;
   menu_value("video_screen2_corner", "Default (Bottom Right)");
   menu_action("video_screen2_corner", MENU_ACTION_RIGHT);
   CHECK(settings->uints.video_screen_corner[1]
         == RETRO_VIDEO_SCREEN_ANCHOR_TOP_LEFT);
   menu_value("video_screen2_corner", "Top Left");
   menu_action("video_screen2_size", MENU_ACTION_RIGHT);
   CHECK(settings->uints.video_screen_size[1] == 10);
   menu_value("video_screen2_size", "10%");
   menu_action("video_screen2_opacity", MENU_ACTION_LEFT);
   CHECK(settings->uints.video_screen_opacity[1] == 100);
   menu_value("video_screen2_opacity", "100%");
   CHECK(settings->flags & SETTINGS_FLG_MODIFIED);
   CHECK(!prefs->set[1] && !prefs->dirty);
   menu_action("video_screen2_corner", MENU_ACTION_START);
   menu_action("video_screen2_size", MENU_ACTION_START);
   menu_action("video_screen2_opacity", MENU_ACTION_START);
   CHECK(!settings->uints.video_screen_corner[1]);
   CHECK(!settings->uints.video_screen_size[1]);
   CHECK(!settings->uints.video_screen_opacity[1]);
   menu_value("video_screen2_size", "Default (25%)");
   CHECK(!prefs->set[1] && !prefs->dirty);
   settings->arrays.video_screen_display[1][0] = '\0';
}

/* Left and Right pass only through values the files keep: Default,
 * then 1-8 for Corner and 10 % to 100 % in 5 % steps, both ways round;
 * a core's value between steps goes to the step beside it */
static void test_screen_menu_inset_steps(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   unsigned i;
   unsigned *corner;
   unsigned *size;
   unsigned seen = 0;
   bool valid    = true;
   settings_t *settings              = config_get_ptr();
   const video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   load_fixture("");
   screens_test_core_done();
   video_driver_clear_views();
   strlcpy(settings->arrays.video_screen_display[1], "over:1",
         sizeof(settings->arrays.video_screen_display[1]));
   corner = &settings->uints.video_screen_corner[1];
   size   = &settings->uints.video_screen_size[1];
   for (i = 0; i < 20; i++)
   {
      menu_action("video_screen2_size", MENU_ACTION_RIGHT);
      if (*size && (*size < 10 || *size > 100 || *size % 5))
         valid = false;
      if (!*size)
         break;
      seen++;
   }
   CHECK(valid && seen == 19 && !*size);
   menu_action("video_screen2_size", MENU_ACTION_LEFT);
   CHECK(*size == 100);
   menu_action("video_screen2_size", MENU_ACTION_RIGHT);
   CHECK(*size == 0);
   menu_action("video_screen2_size", MENU_ACTION_RIGHT);
   menu_action("video_screen2_size", MENU_ACTION_LEFT);
   CHECK(*size == 0);
   menu_action("video_screen2_corner", MENU_ACTION_LEFT);
   CHECK(*corner == RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT);
   menu_value("video_screen2_corner", "Bottom Right");
   menu_action("video_screen2_corner", MENU_ACTION_LEFT);
   CHECK(*corner == RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM);
   menu_action("video_screen2_corner", MENU_ACTION_RIGHT);
   menu_action("video_screen2_corner", MENU_ACTION_RIGHT);
   CHECK(*corner == 0);
   settings->arrays.video_screen_display[1][0] = '\0';

   /* A core's 33 % and 7 % */
   screens_test_core();
   window_test_begin();
   settings->bools.video_windows_enable = false;
   screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_OVER,
         RETRO_VIDEO_SCREEN_STATE_ACTIVE);
   screens[1].size    = 0.33f;
   screens[1].opacity = 0.07f;
   CHECK(video_driver_set_views(&map));
   window_test_run();
   menu_value("video_screen2_size", "33% (core default)");
   menu_action("video_screen2_size", MENU_ACTION_RIGHT);
   CHECK(prefs->values[1].size == 35);
   menu_action("video_screen2_size", MENU_ACTION_START);
   menu_action("video_screen2_size", MENU_ACTION_LEFT);
   CHECK(prefs->values[1].size == 30);
   menu_value("video_screen2_opacity", "7% (core default)");
   menu_action("video_screen2_opacity", MENU_ACTION_RIGHT);
   CHECK(prefs->values[1].opacity == 10);
   menu_action("video_screen2_opacity", MENU_ACTION_LEFT);
   CHECK(!(prefs->set[1]
            & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_OPACITY)));
   /* Left past Default, which would show the core's 7 % again */
   menu_value("video_screen2_opacity", "7% (core default)");
   menu_action("video_screen2_opacity", MENU_ACTION_LEFT);
   CHECK(prefs->values[1].opacity == 100 && (prefs->set[1]
            & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_OPACITY)));
   menu_value("video_screen2_opacity", "100%");
   screen_menu_end();
}

/* Row @name's Default as its dropdown lists it */
static void screen_menu_default_value(const char *name, const char *value)
{
   char text[64];
   rarch_setting_t *setting = menu_setting_find(name);
   CHECK(setting != NULL);
   if (!setting)
      return;
   *setting->value.target.unsigned_integer = 0;
   text[0] = '\0';
   setting->actions->repr(setting, text, sizeof(text));
   CHECK(string_is_equal(text, value));
   setting->actions->read(setting);
}

/* Default names what it gives: while a views core runs, the core's
 * value or else the global one; with none, the built-in value */
static void test_screen_menu_inset_default_text(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   settings_t *settings = config_get_ptr();
   load_fixture("");
   screens_test_core();
   window_test_begin();
   settings->bools.video_windows_enable = false;
   screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_OVER,
         RETRO_VIDEO_SCREEN_STATE_ACTIVE);
   screens[1].anchor  = RETRO_VIDEO_SCREEN_ANCHOR_TOP_LEFT;
   screens[1].size    = 0.33f;
   screens[1].opacity = 0.5f;
   CHECK(video_driver_set_views(&map));
   window_test_run();
   settings->uints.video_screen_size[1] = 40;
   menu_action("video_screen2_corner", MENU_ACTION_RIGHT);
   menu_action("video_screen2_size", MENU_ACTION_RIGHT);
   menu_action("video_screen2_opacity", MENU_ACTION_RIGHT);
   screen_menu_default_value("video_screen2_corner", "Default (Top Left)");
   screen_menu_default_value("video_screen2_size", "Default (33%)");
   screen_menu_default_value("video_screen2_opacity", "Default (50%)");

   /* A core that sends none */
   screens[1].anchor  = 0;
   screens[1].size    = 0.0f;
   screens[1].opacity = 0.0f;
   CHECK(video_driver_set_views(&map));
   window_test_run();
   screen_menu_default_value("video_screen2_size", "Default (40%)");
   screen_menu_default_value("video_screen2_opacity", "Default (100%)");
   settings->uints.video_screen_size[1] = 0;
   screen_menu_end();

   /* No views core: the global value is reset */
   settings->uints.video_screen_size[1] = 40;
   screen_menu_default_value("video_screen2_size", "Default (25%)");
   settings->uints.video_screen_size[1] = 0;
}

/* A step at a list's end over a value the row does not store, the
 * core's or the global one while a core runs, goes past Default, which
 * would show that value again; from a stored value Default clears it */
static void test_screen_menu_inset_steps_inherited(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   settings_t *settings              = config_get_ptr();
   const video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   const unsigned corner             =
      VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_CORNER);
   load_fixture("");
   screens_test_core();
   window_test_begin();
   settings->bools.video_windows_enable = false;
   screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_OVER,
         RETRO_VIDEO_SCREEN_STATE_ACTIVE);
   screens[1].anchor  = RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT;
   screens[1].size    = 1.0f;
   screens[1].opacity = 1.0f;
   CHECK(video_driver_set_views(&map));
   window_test_run();
   menu_value("video_screen2_corner", "Bottom Right (core default)");
   menu_action("video_screen2_corner", MENU_ACTION_RIGHT);
   CHECK((prefs->set[1] & corner) && prefs->values[1].corner
         == RETRO_VIDEO_SCREEN_ANCHOR_TOP_LEFT);
   menu_value("video_screen2_corner", "Top Left");
   menu_action("video_screen2_corner", MENU_ACTION_LEFT);
   CHECK(!(prefs->set[1] & corner));
   menu_value("video_screen2_corner", "Bottom Right (core default)");
   menu_value("video_screen2_size", "100% (core default)");
   menu_action("video_screen2_size", MENU_ACTION_RIGHT);
   CHECK(prefs->values[1].size == 10);
   menu_value("video_screen2_size", "10%");
   menu_value("video_screen2_opacity", "100% (core default)");
   menu_action("video_screen2_opacity", MENU_ACTION_RIGHT);
   CHECK(prefs->values[1].opacity == 10);
   menu_value("video_screen2_opacity", "10%");
   /* The Display row moves off the core's Over too */
   menu_value("video_screen2_display", "Over Top (core default)");
   menu_action("video_screen2_display", MENU_ACTION_LEFT);
   menu_value("video_screen2_display", "Auto");
   menu_action("video_screen2_display", MENU_ACTION_START);

   /* The global 10 % while the core, which sends no size, runs */
   screens[1].size = 0.0f;
   CHECK(video_driver_set_views(&map));
   window_test_run();
   settings->uints.video_screen_size[1] = 10;
   menu_action("video_screen2_size", MENU_ACTION_START);
   menu_value("video_screen2_size", "10%");
   menu_action("video_screen2_size", MENU_ACTION_LEFT);
   CHECK(prefs->values[1].size == 100 && (prefs->set[1]
            & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SIZE)));
   CHECK(settings->uints.video_screen_size[1] == 10);
   menu_value("video_screen2_size", "100%");
   settings->uints.video_screen_size[1] = 0;
   screen_menu_end();
}

static void screens_test_shader_map(struct retro_video_views *map,
      struct retro_video_view *views, struct retro_video_screen *screens);
static void screens_test_presets_begin(void);
static void screens_test_presets_end(void);
static int screens_own_gen(const video_views_map_t *map, unsigned s);

/* Screen @s's Shader row as the menu draws it */
static void screen_menu_shader_text(unsigned s, char *text, size_t len)
{
   rarch_setting_t *row = menu_setting_find_enum((enum msg_hash_enums)
         (MENU_ENUM_LABEL_VIDEO_SCREEN_SHADER + s));
   *text = '\0';
   CHECK(row != NULL);
   if (row)
      screen_menu_row_value(row, text, len);
}

/* How many of Shader, Filter and Integer Scale follow Game Screen
 * @screen + 1's Display and inset rows in @list, in that order; -1 for
 * one listed elsewhere */
static int screen_menu_shader_rows(const menu_rows_t *list, unsigned screen)
{
   static const char *const rows[] = { "shader", "filter", "integer" };
   char name[64];
   size_t at;
   unsigned r;
   int count  = 0;
   int insets = screen_menu_inset_rows(list, screen);
   snprintf(name, sizeof(name), "video_screen%u_display", screen + 1);
   at = window_menu_index(list, name);
   if (insets < 0)
      return -1;
   for (r = 0; r < ARRAY_SIZE(rows); r++)
   {
      size_t i;
      snprintf(name, sizeof(name), "video_screen%u_%s", screen + 1, rows[r]);
      i = window_menu_index(list, name);
      if (i == list->size)
         continue;
      if (at == list->size || i != at + 1 + (size_t)insets + (size_t)count)
         return -1;
      count++;
   }
   return count;
}

/* A views core's screens have Shader, Filter and Integer Scale after
 * their Display and inset rows and before their window rows, in each
 * form Game Screens takes; a LAYER has no Integer Scale. A row reads
 * what its screen resolves to, the core's value marked, a file its name
 * and a file that does not run so. */
static void test_screen_menu_shader_rows(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   menu_rows_t list;
   char s[512];
   settings_t *settings           = config_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();

   /* None with no content, or with a core that sends no screens */
   load_fixture("");
   screens_test_core_done();
   video_driver_clear_views();
   screen_menu_list(&list);
   CHECK(window_menu_has(&list, "video_screen1_display"));
   CHECK(!window_menu_has(&list, "video_screen1_shader"));
   CHECK(!window_menu_has(&list, "video_screen1_filter"));
   CHECK(!window_menu_has(&list, "video_screen1_integer"));
   menu_rows_deinitialize(&list);
   screens_test_core();
   screen_menu_list(&list);
   CHECK(!window_menu_has(&list, "video_screen1_shader"));
   CHECK(!window_menu_has(&list, "video_screen1_filter"));
   CHECK(!window_menu_has(&list, "video_screen1_integer"));
   menu_rows_deinitialize(&list);

   /* Top takes the globals, VMU A1 its NO_SHADER, SHARP and INTEGER */
   screen_menu_begin(&map, views, screens);
   screens[1].flags |= RETRO_VIDEO_SCREEN_FLAG_NO_SHADER;
   CHECK(video_driver_set_views(&map));
   settings->bools.video_smooth        = true;
   settings->bools.video_scale_integer = false;
   window_test_run();
   screen_menu_list(&list);
   CHECK(screen_menu_shader_rows(&list, 0) == 3);
   CHECK(screen_menu_shader_rows(&list, 1) == 3);
   menu_rows_deinitialize(&list);
   menu_value("video_screen1_shader", "Same as Game");
   menu_value("video_screen2_shader", "None (core default)");
   menu_value("video_screen1_filter", "Smooth");
   menu_value("video_screen1_integer", "OFF");
   menu_value("video_screen2_filter", "Sharp (core default)");
   menu_value("video_screen2_integer", "ON (core default)");
   settings->bools.video_smooth        = false;
   settings->bools.video_scale_integer = true;
   window_test_run();
   menu_value("video_screen1_filter", "Sharp");
   menu_value("video_screen1_integer", "ON");
   screen_menu_row_label(MENU_ENUM_LABEL_VIDEO_SCREEN_SHADER, 1, s, sizeof(s));
   CHECK(string_is_equal(s, "Shader"));
   screen_menu_row_label(MENU_ENUM_LABEL_VIDEO_SCREEN_FILTER, 1, s, sizeof(s));
   CHECK(string_is_equal(s, "Filter"));
   screen_menu_row_label(MENU_ENUM_LABEL_VIDEO_SCREEN_INTEGER, 1, s,
         sizeof(s));
   CHECK(string_is_equal(s, "Integer Scale"));
   menu_cbs_sublabel_for_enum((enum msg_hash_enums)
         (MENU_ENUM_LABEL_VIDEO_SCREEN_SHADER + 1), 0, 0, s, sizeof(s));
   CHECK(string_is_equal(s,
            msg_hash_to_str(MENU_ENUM_SUBLABEL_VIDEO_SCREEN_SHADER)));
   menu_cbs_sublabel_for_enum((enum msg_hash_enums)
         (MENU_ENUM_LABEL_VIDEO_SCREEN_FILTER + 1), 0, 0, s, sizeof(s));
   CHECK(string_is_equal(s,
            msg_hash_to_str(MENU_ENUM_SUBLABEL_VIDEO_SCREEN_FILTER)));
   menu_cbs_sublabel_for_enum((enum msg_hash_enums)
         (MENU_ENUM_LABEL_VIDEO_SCREEN_INTEGER + 1), 0, 0, s, sizeof(s));
   CHECK(string_is_equal(s,
            msg_hash_to_str(MENU_ENUM_SUBLABEL_VIDEO_SCREEN_INTEGER)));
#ifndef ANDROID
   /* The companion's list and a screen's page */
   settings->bools.video_windows_enable = true;
   window_test_run();
   memset(&list, 0, sizeof(list));
   menu_displaylist_build_list(&list, settings,
         DISPLAYLIST_VIDEO_GAME_SCREENS_SETTINGS_LIST, true);
   CHECK(screen_menu_shader_rows(&list, 0) == 3);
   CHECK(screen_menu_shader_rows(&list, 1) == 3);
   menu_rows_deinitialize(&list);
   memset(&list, 0, sizeof(list));
   window_menu_page_build(&list, 1);
   CHECK(window_menu_index(&list, "video_screen2_display") == 0);
   CHECK(screen_menu_shader_rows(&list, 1) == 3);
   CHECK(window_menu_index(&list, "video_screen2_window_fullscreen") == 4);
   menu_rows_deinitialize(&list);
   settings->bools.video_windows_enable = false;
#endif
   screen_menu_end();

   /* After an inset's Corner, Size and Opacity */
   load_fixture("");
   screens_test_core();
   window_test_begin();
   settings->bools.video_windows_enable = false;
   screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_OVER,
         RETRO_VIDEO_SCREEN_STATE_ACTIVE);
   CHECK(video_driver_set_views(&map));
   window_test_run();
   screen_menu_list(&list);
   CHECK(screen_menu_inset_rows(&list, 1) == 3);
   CHECK(screen_menu_shader_rows(&list, 1) == 3);
   menu_rows_deinitialize(&list);
   screen_menu_end();

   /* A LAYER, Gel: Shader and Filter, no Integer Scale */
   load_fixture("");
   screens_test_core();
   window_test_begin();
   settings->bools.video_windows_enable = false;
   video_st->views_images               = true;
   CHECK(screen_menu_layer_set(true));
   window_test_run();
   screen_menu_list(&list);
   CHECK(window_menu_has(&list, "video_screen4_display"));
   CHECK(screen_menu_shader_rows(&list, 3) == 2);
   CHECK(window_menu_has(&list, "video_screen4_shader"));
   CHECK(window_menu_has(&list, "video_screen4_filter"));
   CHECK(!window_menu_has(&list, "video_screen4_integer"));
   CHECK(screen_menu_shader_rows(&list, 0) == 3);
   menu_rows_deinitialize(&list);
   video_st->views_images = false;
   screen_menu_end();

   /* A file reads its name, built or not; one that does not load reads
    * so */
   screens_test_core();
   screens_test_presets_begin();
   window_test_begin();
   screens_test_shader_map(&map, views, screens);
   video_driver_screen_set_shader(2, "a.slangp");
   window_test_run();
   menu_value("video_screen3_shader", "a.slangp");
   screen_menu_shader_text(2, s, sizeof(s));
   CHECK(string_is_equal(s, "a.slangp"));
   {
      unsigned slot = VIDEO_VIEWS_NIBBLE(window_test_seen_views.own_slot, 2);
      CHECK(slot < VIDEO_SCREEN_SHADERS_SLOTS);
      if (slot < VIDEO_SCREEN_SHADERS_SLOTS)
         retro_atomic_store_release_int(
               &screens_shaders()->report.built[slot],
               screens_own_gen(&window_test_seen_views, 2));
   }
   window_test_run();
   CHECK(video_screen_shaders_state(screens_shaders(), 2)
         == VIDEO_SCREEN_SHADER_STATE_RUNNING);
   menu_value("video_screen3_shader", "a.slangp");
   screen_menu_shader_text(2, s, sizeof(s));
   CHECK(string_is_equal(s, "a.slangp"));
   video_driver_screen_set_shader(2, "missing.slangp");
   window_test_run();
   CHECK(video_screen_shaders_state(screens_shaders(), 2)
         == VIDEO_SCREEN_SHADER_STATE_FAILED);
   menu_value("video_screen3_shader", "missing.slangp (not loaded)");
   screen_menu_shader_text(2, s, sizeof(s));
   CHECK(string_is_equal(s, "missing.slangp (not loaded)"));
   window_test_end();
   screens_test_core_done();
   screens_test_presets_end();
}

/* Shader steps Same as Game, None and the last file picked, all kept;
 * Filter steps Auto, Smooth and Sharp and Integer Scale Auto, On and
 * Off, round again, Auto passed over while it would show the value
 * shown now; Auto and Start clear the entry. Each change is this core's and marks its file;
 * settings_t is untouched. */
static void test_screen_menu_shader_steps(void)
{
   static settings_t kept;
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   settings_t *settings        = config_get_ptr();
   video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   const unsigned shader       =
      VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SHADER);
   const unsigned filter       =
      VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_FILTER);
   const unsigned integer      =
      VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_INTEGER);
   screen_menu_begin(&map, views, screens);
   screens[1].flags |= RETRO_VIDEO_SCREEN_FLAG_NO_SHADER;
   CHECK(video_driver_set_views(&map));
   settings->bools.video_smooth        = true;
   settings->bools.video_scale_integer = false;
   window_test_run();
   prefs->dirty = false;
   memcpy(&kept, settings, sizeof(kept));

   /* Top, on the globals */
   menu_value("video_screen1_shader", "Same as Game");
   menu_action("video_screen1_shader", MENU_ACTION_RIGHT);
   menu_value("video_screen1_shader", "None");
   CHECK(prefs->set[0] == shader && prefs->dirty);
   CHECK(prefs->values[0].shader == VIDEO_SCREEN_SHADER_NONE);
   prefs->dirty = false;
   menu_action("video_screen1_shader", MENU_ACTION_RIGHT);
   menu_value("video_screen1_shader", "Same as Game");
   CHECK(prefs->set[0] == shader && prefs->dirty);
   CHECK(prefs->values[0].shader == VIDEO_SCREEN_SHADER_GAME);
   menu_action("video_screen1_shader", MENU_ACTION_LEFT);
   menu_value("video_screen1_shader", "None");
   CHECK(prefs->set[0] == shader
         && prefs->values[0].shader == VIDEO_SCREEN_SHADER_NONE);
   prefs->dirty = false;
   menu_action("video_screen1_shader", MENU_ACTION_START);
   menu_value("video_screen1_shader", "Same as Game");
   CHECK(!prefs->set[0] && prefs->dirty);

   prefs->dirty = false;
   menu_value("video_screen1_filter", "Smooth");
   menu_action("video_screen1_filter", MENU_ACTION_RIGHT);
   menu_value("video_screen1_filter", "Sharp");
   CHECK(prefs->set[0] == filter && prefs->dirty);
   CHECK(prefs->values[0].filter == VIDEO_SCREEN_FILTER_SHARP);
   prefs->dirty = false;
   menu_action("video_screen1_filter", MENU_ACTION_RIGHT);
   menu_value("video_screen1_filter", "Smooth");
   CHECK(!prefs->set[0] && prefs->dirty);
   prefs->dirty = false;
   menu_action("video_screen1_filter", MENU_ACTION_LEFT);
   menu_value("video_screen1_filter", "Sharp");
   CHECK(prefs->set[0] == filter && prefs->dirty);
   menu_action("video_screen1_filter", MENU_ACTION_LEFT);
   menu_value("video_screen1_filter", "Smooth");
   CHECK(prefs->set[0] == filter
         && prefs->values[0].filter == VIDEO_SCREEN_FILTER_SMOOTH);
   prefs->dirty = false;
   menu_action("video_screen1_filter", MENU_ACTION_START);
   menu_value("video_screen1_filter", "Smooth");
   CHECK(!prefs->set[0] && prefs->dirty);

   prefs->dirty = false;
   menu_value("video_screen1_integer", "OFF");
   menu_action("video_screen1_integer", MENU_ACTION_RIGHT);
   menu_value("video_screen1_integer", "ON");
   CHECK(prefs->set[0] == integer && prefs->dirty);
   CHECK(prefs->values[0].integer == VIDEO_SCREEN_INTEGER_ON);
   menu_action("video_screen1_integer", MENU_ACTION_RIGHT);
   menu_value("video_screen1_integer", "OFF");
   CHECK(prefs->set[0] == integer
         && prefs->values[0].integer == VIDEO_SCREEN_INTEGER_OFF);
   prefs->dirty = false;
   menu_action("video_screen1_integer", MENU_ACTION_RIGHT);
   menu_value("video_screen1_integer", "OFF");
   CHECK(!prefs->set[0] && prefs->dirty);

   /* VMU A1, on the core's NO_SHADER, SHARP and INTEGER */
   prefs->dirty = false;
   menu_value("video_screen2_shader", "None (core default)");
   menu_action("video_screen2_shader", MENU_ACTION_RIGHT);
   menu_value("video_screen2_shader", "Same as Game");
   CHECK(prefs->set[1] == shader && prefs->dirty);
   CHECK(prefs->values[1].shader == VIDEO_SCREEN_SHADER_GAME);
   menu_action("video_screen2_shader", MENU_ACTION_LEFT);
   menu_value("video_screen2_shader", "None");
   CHECK(prefs->set[1] == shader
         && prefs->values[1].shader == VIDEO_SCREEN_SHADER_NONE);
   prefs->dirty = false;
   menu_action("video_screen2_shader", MENU_ACTION_START);
   menu_value("video_screen2_shader", "None (core default)");
   CHECK(!prefs->set[1] && prefs->dirty);

   prefs->dirty = false;
   menu_value("video_screen2_filter", "Sharp (core default)");
   menu_action("video_screen2_filter", MENU_ACTION_RIGHT);
   menu_value("video_screen2_filter", "Smooth");
   CHECK(prefs->set[1] == filter && prefs->dirty);
   prefs->dirty = false;
   menu_action("video_screen2_filter", MENU_ACTION_LEFT);
   menu_value("video_screen2_filter", "Sharp (core default)");
   CHECK(!prefs->set[1] && prefs->dirty);
   prefs->dirty = false;
   menu_value("video_screen2_integer", "ON (core default)");
   menu_action("video_screen2_integer", MENU_ACTION_LEFT);
   menu_value("video_screen2_integer", "OFF");
   CHECK(prefs->set[1] == integer && prefs->dirty);
   prefs->dirty = false;
   menu_action("video_screen2_integer", MENU_ACTION_START);
   menu_value("video_screen2_integer", "ON (core default)");
   CHECK(!prefs->set[1] && prefs->dirty);

   /* With a file picked, Shader steps Same as Game, None and the file,
    * which is kept while another value is chosen */
   video_driver_screen_set_shader(0, "/x/crt.slangp");
   menu_value("video_screen1_shader", "crt.slangp (not loaded)");
   prefs->dirty = false;
   menu_action("video_screen1_shader", MENU_ACTION_RIGHT);
   menu_value("video_screen1_shader", "Same as Game");
   CHECK(prefs->set[0] == shader && prefs->dirty);
   CHECK(prefs->values[0].shader == VIDEO_SCREEN_SHADER_GAME);
   CHECK(string_is_equal(video_state_get_ptr()->screen_shaders.path[0],
            "/x/crt.slangp"));
   menu_action("video_screen1_shader", MENU_ACTION_RIGHT);
   menu_value("video_screen1_shader", "None");
   CHECK(prefs->values[0].shader == VIDEO_SCREEN_SHADER_NONE);
   prefs->dirty = false;
   menu_action("video_screen1_shader", MENU_ACTION_RIGHT);
   menu_value("video_screen1_shader", "crt.slangp (not loaded)");
   CHECK(prefs->set[0] == shader && prefs->dirty);
   CHECK(prefs->values[0].shader == VIDEO_SCREEN_SHADER_FILE);
   menu_action("video_screen1_shader", MENU_ACTION_LEFT);
   menu_value("video_screen1_shader", "None");
   menu_action("video_screen1_shader", MENU_ACTION_LEFT);
   menu_value("video_screen1_shader", "Same as Game");
   menu_action("video_screen1_shader", MENU_ACTION_LEFT);
   menu_value("video_screen1_shader", "crt.slangp (not loaded)");
   CHECK(prefs->values[0].shader == VIDEO_SCREEN_SHADER_FILE);
   menu_action("video_screen1_shader", MENU_ACTION_START);
   menu_value("video_screen1_shader", "Same as Game");
   CHECK(!prefs->set[0]);
   CHECK(!memcmp(&kept, settings, sizeof(kept)));
   screen_menu_end();
}

/* The preset files @list offers, '|' joined in order */
static void screen_menu_shader_files(const menu_rows_t *list, char *s,
      size_t len)
{
   size_t i;
   *s = '\0';
   for (i = 0; i < list->size; i++)
   {
      if (list->list[i].type != FILE_TYPE_SHADER_PRESET)
         continue;
      if (*s)
         strlcat(s, "|", len);
      strlcat(s, list->list[i].path, len);
   }
}

/* The cursor put on @list's entry @name */
static bool screen_menu_shader_go(const menu_rows_t *list, const char *name)
{
   size_t i;
   for (i = 0; i < list->size; i++)
      if (string_is_equal(list->list[i].path, name))
      {
         menu_state_get_ptr()->selection_ptr = i;
         return true;
      }
   return false;
}

/* OK on a Shader row opens the screen's list under the row's name: Same
 * as Game, then None, what it shows now checked, then the shader
 * directory's presets the driver runs for a screen. A pick is this
 * core's, kept even where it is the core's default, marks its file and
 * goes back to the row. */
static void test_screen_menu_shader_list(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   struct menu_state *menu_st         = menu_state_get_ptr();
   const menu_ctx_driver_t *saved_ctx = menu_st->driver_ctx;
   menu_handle_t *saved_menu          = menu_st->driver_data;
   menu_list_t *saved_list            = menu_st->entries.list;
   size_t saved_selection             = menu_st->selection_ptr;
   uint16_t saved_menu_flags          = menu_st->flags;
   video_screen_prefs_t *prefs        =
      &video_state_get_ptr()->screen_prefs;
   const unsigned shader              =
      VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SHADER);
   menu_rows_t *shown                 = &window_menu_shown;
   menu_file_list_cbs_t *cbs;
   char s[64];
   char files[256];
   char dir[PATH_MAX_LENGTH];
   char path[PATH_MAX_LENGTH];
   screen_menu_begin(&map, views, screens);
   screens[1].flags |= RETRO_VIDEO_SCREEN_FLAG_NO_SHADER;
   CHECK(video_driver_set_views(&map));
   window_test_run();
   prefs->dirty = false;
   window_menu_open(MENU_ENUM_LABEL_CONTENT_SETTINGS);
   window_menu_go(msg_hash_to_str(
            MENU_ENUM_LABEL_VIDEO_GAME_SCREENS_SETTINGS));
   window_menu_press(MENU_ACTION_OK);
   CHECK(window_menu_top(
            MENU_ENUM_LABEL_DEFERRED_VIDEO_GAME_SCREENS_SETTINGS_LIST));

   /* VMU A1's: None, the core's, checked; picked, it is kept */
   window_menu_go("video_screen2_shader");
   window_menu_press(MENU_ACTION_OK);
   CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SHADER_LIST));
   menu_entries_get_title(s, sizeof(s));
   CHECK(string_is_equal(s, "VMU A1: Shader"));
   CHECK(menu_driver_search_filter_enabled(
            window_menu_stack.list[window_menu_stack.size - 1].label,
            window_menu_stack.list[window_menu_stack.size - 1].type));
   CHECK(shown->size >= 2);
   if (shown->size >= 2)
   {
      CHECK(string_is_equal(shown->list[0].path, "Same as Game"));
      CHECK(string_is_equal(shown->list[1].path, "None"));
      cbs = (menu_file_list_cbs_t*)shown->list[0].actiondata;
      CHECK(cbs && !cbs->checked);
      cbs = (menu_file_list_cbs_t*)shown->list[1].actiondata;
      CHECK(cbs && cbs->checked);
      CHECK(menu_st->selection_ptr == 1);
      window_menu_press(MENU_ACTION_OK);
   }
   CHECK(prefs->set[1] == shader && prefs->dirty);
   CHECK(prefs->values[1].shader == VIDEO_SCREEN_SHADER_NONE);
   CHECK(window_menu_top(
            MENU_ENUM_LABEL_DEFERRED_VIDEO_GAME_SCREENS_SETTINGS_LIST));
   menu_value("video_screen2_shader", "None");

   /* Same as Game */
   prefs->dirty = false;
   window_menu_go("video_screen2_shader");
   window_menu_press(MENU_ACTION_OK);
   CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SHADER_LIST));
   CHECK(shown->size >= 2);
   menu_st->selection_ptr = 0;
   window_menu_press(MENU_ACTION_OK);
   CHECK(prefs->set[1] == shader && prefs->dirty);
   CHECK(prefs->values[1].shader == VIDEO_SCREEN_SHADER_GAME);
   CHECK(window_menu_top(
            MENU_ENUM_LABEL_DEFERRED_VIDEO_GAME_SCREENS_SETTINGS_LIST));
   menu_value("video_screen2_shader", "Same as Game");

   /* Top's, Same as Game from the global default */
   window_menu_go("video_screen1_shader");
   window_menu_press(MENU_ACTION_OK);
   CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SHADER_LIST));
   menu_entries_get_title(s, sizeof(s));
   CHECK(string_is_equal(s, "Top: Shader"));
   CHECK(menu_st->selection_ptr == 0);
   menu_st->selection_ptr = 1;
   window_menu_press(MENU_ACTION_OK);
   CHECK(prefs->set[0] == shader
         && prefs->values[0].shader == VIDEO_SCREEN_SHADER_NONE);
   menu_value("video_screen1_shader", "None");

   /* Below them the shader directory's presets of the types the driver
    * runs for a screen, as Load Shader Preset filters them; a file
    * picked there is the screen's */
   screens_test_presets_begin();
   prefs->dirty = false;
   window_menu_go("video_screen1_shader");
   window_menu_press(MENU_ACTION_OK);
   CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SHADER_LIST));
   menu_entries_get_title(s, sizeof(s));
   CHECK(string_is_equal(s, "Top: Shader"));
   CHECK(shown->size > 2);
   if (shown->size > 2)
   {
      CHECK(string_is_equal(shown->list[0].path, "Same as Game"));
      CHECK(string_is_equal(shown->list[1].path, "None"));
   }
   screen_menu_shader_files(shown, files, sizeof(files));
   CHECK(string_is_equal(files, "a.slangp|b.slangp|main.slangp"));
   CHECK(screen_menu_shader_go(shown, "b.slangp"));
   window_menu_press(MENU_ACTION_OK);
   CHECK(prefs->set[0] == shader && prefs->dirty);
   CHECK(prefs->values[0].shader == VIDEO_SCREEN_SHADER_FILE);
   fill_pathname_join(path, screens_preset_dir, "b.slangp", sizeof(path));
   CHECK(string_is_equal(video_state_get_ptr()->screen_shaders.path[0],
            path));
   CHECK(window_menu_top(
            MENU_ENUM_LABEL_DEFERRED_VIDEO_GAME_SCREENS_SETTINGS_LIST));
   menu_value("video_screen1_shader", "b.slangp");

   /* Opened again at the file; a GLSL driver's */
   window_menu_go("video_screen1_shader");
   window_menu_press(MENU_ACTION_OK);
   CHECK(menu_st->selection_ptr < shown->size && string_is_equal(
            shown->list[menu_st->selection_ptr].path, "b.slangp"));
   window_menu_press(MENU_ACTION_CANCEL);
   CHECK(window_menu_top(
            MENU_ENUM_LABEL_DEFERRED_VIDEO_GAME_SCREENS_SETTINGS_LIST));
   video_state_get_ptr()->screen_presets = 1u << RARCH_SHADER_GLSL;
   window_menu_go("video_screen1_shader");
   window_menu_press(MENU_ACTION_OK);
   screen_menu_shader_files(shown, files, sizeof(files));
   CHECK(string_is_equal(files, "a.glslp"));
   window_menu_press(MENU_ACTION_CANCEL);

   /* Through a directory to its file, and from there None: each back at
    * the row */
   video_state_get_ptr()->screen_presets = 1u << RARCH_SHADER_SLANG;
   fill_pathname_join(dir, screens_preset_dir, "sub", sizeof(dir));
   path_mkdir(dir);
   fill_pathname_join(path, dir, "c.slangp", sizeof(path));
   write_config(path, "shaders = 1\nshader0 = ../a.slang\n");
   window_menu_go("video_screen1_shader");
   window_menu_press(MENU_ACTION_OK);
   CHECK(screen_menu_shader_go(shown, "sub"));
   window_menu_press(MENU_ACTION_OK);
   CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SHADER_LIST));
   menu_entries_get_title(s, sizeof(s));
   CHECK(string_is_equal(s, "Top: Shader"));
   CHECK(shown->size > 2
         && string_is_equal(shown->list[0].path, "Same as Game"));
   screen_menu_shader_files(shown, files, sizeof(files));
   CHECK(string_is_equal(files, "c.slangp"));
   CHECK(screen_menu_shader_go(shown, "c.slangp"));
   window_menu_press(MENU_ACTION_OK);
   CHECK(string_is_equal(video_state_get_ptr()->screen_shaders.path[0],
            path));
   CHECK(window_menu_top(
            MENU_ENUM_LABEL_DEFERRED_VIDEO_GAME_SCREENS_SETTINGS_LIST));
   menu_value("video_screen1_shader", "c.slangp");
   window_menu_go("video_screen1_shader");
   window_menu_press(MENU_ACTION_OK);
   CHECK(screen_menu_shader_go(shown, "None"));
   window_menu_press(MENU_ACTION_OK);
   CHECK(prefs->values[0].shader == VIDEO_SCREEN_SHADER_NONE);
   CHECK(string_is_equal(video_state_get_ptr()->screen_shaders.path[0],
            path));
   CHECK(window_menu_top(
            MENU_ENUM_LABEL_DEFERRED_VIDEO_GAME_SCREENS_SETTINGS_LIST));

   menu_rows_deinitialize(&window_menu_stack);
   menu_rows_deinitialize(&window_menu_shown);
   memset(&window_menu_stack, 0, sizeof(window_menu_stack));
   memset(&window_menu_shown, 0, sizeof(window_menu_shown));
   menu_st->driver_ctx    = saved_ctx;
   menu_st->driver_data   = saved_menu;
   menu_st->entries.list  = saved_list;
   menu_st->selection_ptr = saved_selection;
   menu_st->flags         = saved_menu_flags;
   screen_menu_end();
   screens_test_presets_end();
}

/* A screen's values as the menu's rows read them: a write that changes
 * them publishes them whole, and one that changes nothing, a write or a
 * frame, moves no stamp */
static void test_screen_shown_read(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   video_screen_shown_t shown;
   video_screen_values_t values;
   int first, second;
   const unsigned bits = VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY)
                       | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SIZE);
   load_fixture("");
   screens_test_core_done();
   video_driver_clear_views();
   memset(&values, 0, sizeof(values));
   strlcpy(values.display, "over:1", sizeof(values.display));
   values.size = 30;
   video_driver_screen_set(1, bits, &values);
   first = video_driver_screen_shown_read(1, &shown);
   CHECK(shown.values.size == 30 && shown.inset && !shown.defaults);
   values.size = 45;
   video_driver_screen_set(1, bits, &values);
   second = video_driver_screen_shown_read(1, &shown);
   CHECK(second != first);
   CHECK(shown.values.size == 45 && shown.inset && !shown.defaults);
   CHECK(string_is_equal(shown.values.display, "over:1"));
   video_driver_screen_set(1, bits, &values);
   CHECK(video_driver_screen_shown_read(1, &shown) == second);
   CHECK(video_driver_screen_shown_stamp(1) == second);
   video_driver_screen_set(1, bits, NULL);
   CHECK(video_driver_screen_shown_read(1, &shown) != second);
   CHECK(!shown.values.display[0] && !shown.values.size && !shown.inset);

   /* The core's hidden screen, from a frame; the next frame has nothing
    * new */
   screen_menu_begin(&map, views, screens);
   first = video_driver_screen_shown_read(1, &shown);
   CHECK(string_is_equal(shown.values.display, VIDEO_WINDOW_DISPLAY_OFF));
   CHECK(shown.defaults & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY));
   CHECK(!shown.inset);
   window_test_run();
   CHECK(video_driver_screen_shown_stamp(1) == first);
   screen_menu_end();
}

/* A row's text is what the main thread published, and drawing it writes
 * no row buffer: with screen 2's values written under its rows, each
 * buffer keeps its sentinel, the Display row's the value it last read */
static void test_screen_menu_repr_writes_nothing(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   video_screen_values_t values;
   rarch_setting_t *display, *corner, *size, *opacity;
   rarch_setting_t *selected, *xr_x, *xr_visible;
#if defined(HAVE_VIDEO_WINDOWS) && !defined(ANDROID)
   rarch_setting_t *fullscreen, *width, *height, *x, *y;
#endif
   char s[64];
   struct menu_state *menu_st  = menu_state_get_ptr();
   video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   unsigned bits               =
        VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY)
      | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_CORNER)
      | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SIZE)
      | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_OPACITY)
      | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_XR_X)
      | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_XR_VISIBLE);
   screen_menu_begin(&map, views, screens);
   display = menu_setting_find("video_screen2_display");
   corner  = menu_setting_find("video_screen2_corner");
   size    = menu_setting_find("video_screen2_size");
   opacity = menu_setting_find("video_screen2_opacity");
   CHECK(display && corner && size && opacity);
   /* The headset rows, bound to screen 2 */
   menu_st->video_screen_selected = 1;
   selected   = menu_setting_find("video_screen_selected");
   xr_x       = menu_setting_find("video_screen_xr_x");
   xr_visible = menu_setting_find("video_screen_xr_visible");
   CHECK(selected && xr_x && xr_visible);
   if (!selected || !xr_x || !xr_visible)
      display = NULL;
#if defined(HAVE_VIDEO_WINDOWS) && !defined(ANDROID)
   fullscreen = menu_setting_find("video_screen2_window_fullscreen");
   width      = menu_setting_find("video_screen2_window_width");
   height     = menu_setting_find("video_screen2_window_height");
   x          = menu_setting_find("video_screen2_window_x");
   y          = menu_setting_find("video_screen2_window_y");
   CHECK(fullscreen && width && height && x && y);
   if (!fullscreen || !width || !height || !x || !y)
      display = NULL;
   bits |= VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_FULLSCREEN)
         | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_X)
         | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_Y)
         | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_WIDTH)
         | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_HEIGHT)
         | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_POS_SET);
#endif
   if (!display || !corner || !size || !opacity)
   {
      screen_menu_end();
      return;
   }
   CHECK(string_is_equal(display->value.target.string,
            VIDEO_WINDOW_DISPLAY_OFF));
   video_driver_screen_get(1, &values);
   strlcpy(values.display, "over:1", sizeof(values.display));
   values.corner            = RETRO_VIDEO_SCREEN_ANCHOR_TOP_LEFT;
   values.size              = 40;
   values.opacity           = 60;
   values.window_dims       = VIDEO_SCALE_PACK(640, 480);
   values.window_pos        = VIDEO_POS_PACK(12, 34);
   values.window_pos_set    = true;
   values.window_fullscreen = true;
   values.xr.x              = 1.5f;
   values.xr.visible        = false;
   video_driver_screen_set(1, bits, &values);
   *xr_x->value.target.fraction            = 7.0f;
   *xr_visible->value.target.boolean       = true;
   xr_x->index_offset                      = 7;
   xr_visible->index_offset                = 7;
   *corner->value.target.unsigned_integer  = 77;
   *size->value.target.unsigned_integer    = 77;
   *opacity->value.target.unsigned_integer = 77;
#if defined(HAVE_VIDEO_WINDOWS) && !defined(ANDROID)
   *fullscreen->value.target.boolean       = false;
   *width->value.target.unsigned_integer   = 7;
   *height->value.target.unsigned_integer  = 7;
   *x->value.target.integer                = -7;
   *y->value.target.integer                = -7;
#endif
   display->actions->repr(display, s, sizeof(s));
   CHECK(string_is_equal(s, "OFF"));
   screen_menu_row_value(corner, s, sizeof(s));
   CHECK(string_is_equal(s, "Top Left"));
   screen_menu_row_value(size, s, sizeof(s));
   CHECK(string_is_equal(s, "40%"));
   screen_menu_row_value(opacity, s, sizeof(s));
   CHECK(string_is_equal(s, "60%"));
#if defined(HAVE_VIDEO_WINDOWS) && !defined(ANDROID)
   fullscreen->actions->repr(fullscreen, s, sizeof(s));
   CHECK(string_is_equal(s, "ON"));
   width->actions->repr(width, s, sizeof(s));
   CHECK(string_is_equal(s, "640"));
   height->actions->repr(height, s, sizeof(s));
   CHECK(string_is_equal(s, "480"));
   x->actions->repr(x, s, sizeof(s));
   CHECK(string_is_equal(s, "12"));
   y->actions->repr(y, s, sizeof(s));
   CHECK(string_is_equal(s, "34"));
   CHECK(!*fullscreen->value.target.boolean);
   CHECK(*width->value.target.unsigned_integer == 7);
   CHECK(*height->value.target.unsigned_integer == 7);
   CHECK(*x->value.target.integer == -7 && *y->value.target.integer == -7);
#endif
   CHECK(string_is_equal(display->value.target.string,
            VIDEO_WINDOW_DISPLAY_OFF));
   CHECK(*corner->value.target.unsigned_integer == 77);
   CHECK(*size->value.target.unsigned_integer == 77);
   CHECK(*opacity->value.target.unsigned_integer == 77);
   selected->actions->repr(selected, s, sizeof(s));
   CHECK(string_is_equal(s, "VMU A1"));
   xr_x->actions->repr(xr_x, s, sizeof(s));
   CHECK(string_is_equal(s, "1.5 m"));
   xr_visible->actions->repr(xr_visible, s, sizeof(s));
   CHECK(string_is_equal(s, "OFF"));
   CHECK(*xr_x->value.target.fraction == 7.0f);
   CHECK(*xr_visible->value.target.boolean);
   CHECK(xr_x->index_offset == 7 && xr_visible->index_offset == 7);
   CHECK(menu_st->video_screen_selected == 1);
   /* A value changed with no write through the driver shows from the
    * next frame: the text calls no resolver */
   prefs->values[1].size = 55;
   prefs->values[1].xr.x = 2.5f;
   screen_menu_row_value(size, s, sizeof(s));
   CHECK(string_is_equal(s, "40%"));
   xr_x->actions->repr(xr_x, s, sizeof(s));
   CHECK(string_is_equal(s, "1.5 m"));
   window_test_run();
   screen_menu_row_value(size, s, sizeof(s));
   CHECK(string_is_equal(s, "55%"));
   xr_x->actions->repr(xr_x, s, sizeof(s));
   CHECK(string_is_equal(s, "2.5 m"));
   CHECK(*size->value.target.unsigned_integer == 77);
   CHECK(*xr_x->value.target.fraction == 7.0f);
   /* The menu's iterate takes them, and moves a selection the screens
    * left; the text moves neither */
   menu_setting_video_screens_shown();
   CHECK(*xr_x->value.target.fraction == 2.5f);
   CHECK(!*xr_visible->value.target.boolean);
   menu_st->video_screen_selected = 5;
   selected->actions->repr(selected, s, sizeof(s));
   xr_x->actions->repr(xr_x, s, sizeof(s));
   CHECK(menu_st->video_screen_selected == 5);
   menu_setting_video_screens_shown();
   CHECK(menu_st->video_screen_selected == 0);
   screen_menu_end();
}

/* A Display row drawn on any thread names its display's model and size
 * as the menu's iterate last published them, and leaves a new list of
 * displays for the main thread to take */
static void test_screen_menu_display_repr_takes_nothing(void)
{
   static video_window_display_t displays[1];
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   const video_window_display_t *seen;
   unsigned count;
   unsigned i;
   char s[128];
   load_fixture("");
   window_test_begin();
   window_test_named(&displays[0], 1, false, "DP-1", "DELL U2720Q",
         VIDEO_SCALE_PACK(2560, 1440));
   displays[0].monitor = true;
   video_driver_publish_window_displays(displays, 1);
   strlcpy(settings->arrays.video_screen_display[1], "DP-1",
         sizeof(settings->arrays.video_screen_display[1]));
   window_test_run();
   menu_setting_video_screens_shown();
   menu_setting_video_screen_display_repr(1, s, sizeof(s));
   CHECK(string_is_equal(s, "Display: DP-1 (DELL U2720Q 2560x1440)"));

   displays[0].dims = VIDEO_SCALE_PACK(1920, 1080);
   video_driver_publish_window_displays(displays, 1);
   menu_setting_video_screen_display_repr(1, s, sizeof(s));
   CHECK(string_is_equal(s, "Display: DP-1 (DELL U2720Q 2560x1440)"));
   CHECK(retro_atomic_load_acquire_int(&video_st->window_displays.published));
   menu_setting_video_screens_shown();
   CHECK(!retro_atomic_load_acquire_int(
            &video_st->window_displays.published));
   menu_setting_video_screen_display_repr(1, s, sizeof(s));
   CHECK(string_is_equal(s, "Display: DP-1 (DELL U2720Q 1920x1080)"));

   /* Lists taken while the menu is shut, the last held in the slot the
    * rows last read */
   seen             = video_driver_borrow_window_displays(&count);
   displays[0].dims = VIDEO_SCALE_PACK(1280, 720);
   for (i = 0; i < 6; i++)
   {
      video_driver_publish_window_displays(displays, 1);
      if (video_driver_borrow_window_displays(&count) == seen)
         break;
   }
   CHECK(i < 6);
   menu_setting_video_screens_shown();
   menu_setting_video_screen_display_repr(1, s, sizeof(s));
   CHECK(string_is_equal(s, "Display: DP-1 (DELL U2720Q 1280x720)"));

   video_driver_publish_window_displays(NULL, 0);
   settings->arrays.video_screen_display[1][0] = '\0';
   window_test_run();
   menu_setting_video_screens_shown();
   window_test_end();
}

#ifdef HAVE_COMPANION_WIMP
static void screens_test_combos_paint(void *data)
{
   unsigned i;
   for (i = 0; i < screens_test_combos_count; i++)
   {
      screens_test_combo_t *combo = &screens_test_combos[i];
      if (combo->row->type == ST_STRING_OPTIONS)
      {
         if (string_is_equal(combo->text, combo->row->value.target.string))
            continue;
         strlcpy(combo->text, combo->row->value.target.string,
               sizeof(combo->text));
      }
      else if (combo->value == *combo->row->value.target.unsigned_integer)
         continue;
      else
         combo->value = *combo->row->value.target.unsigned_integer;
      setting_generic_handle_change(combo->row);
   }
}

/* Combo boxes built while one core ran and repainted by the companion's
 * pump after another took over, the menu closed, show the running core's
 * values and write none */
static void test_screen_rows_companion_pump(void)
{
   static const struct
   {
      const char *name;
      unsigned pref;
   } rows[] = {
      { "video_screen2_display", VIDEO_SCREEN_PREF_DISPLAY },
      { "video_screen2_corner",  VIDEO_SCREEN_PREF_CORNER  },
      { "video_screen2_shader",  VIDEO_SCREEN_PREF_SHADER  },
      { "video_screen2_filter",  VIDEO_SCREEN_PREF_FILTER  },
      { "video_screen2_integer", VIDEO_SCREEN_PREF_INTEGER }
   };
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   static ui_companion_driver_t companion;
   struct retro_video_views map;
   uico_driver_state_t *uico_st      = uico_state_get_ptr();
   const ui_companion_driver_t *wimp = uico_st->wimp;
   void *wimp_data                   = uico_st->wimp_data;
   uint8_t flags                     = uico_st->flags;
   const video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   unsigned i;
   screen_menu_begin(&map, views, screens);
   screens[1].anchor = RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT;
   CHECK(video_driver_set_views(&map));
   window_test_run();
   menu_setting_video_screens_shown();
   screens_test_combos_count = ARRAY_SIZE(rows);
   for (i = 0; i < ARRAY_SIZE(rows); i++)
   {
      screens_test_combo_t *combo = &screens_test_combos[i];
      memset(combo, 0, sizeof(*combo));
      combo->row = menu_setting_find(rows[i].name);
      combo->bit = VIDEO_SCREEN_PREF_BIT(rows[i].pref);
      CHECK(combo->row != NULL);
      if (!combo->row)
      {
         screen_menu_end();
         return;
      }
      if (combo->row->type == ST_STRING_OPTIONS)
         strlcpy(combo->text, combo->row->value.target.string,
               sizeof(combo->text));
      else
         combo->value = *combo->row->value.target.unsigned_integer;
   }
   /* The menu steps each while the companion's window is shut */
   for (i = 0; i < ARRAY_SIZE(rows); i++)
   {
      menu_action(rows[i].name, MENU_ACTION_RIGHT);
      CHECK(prefs->set[1] & screens_test_combos[i].bit);
   }
   /* Another core: VMU A1 over Top, in another corner */
   video_driver_clear_views();
   screens_test_core();
   screens[1].show   = RETRO_VIDEO_SCREEN_SHOW_OVER;
   screens[1].anchor = RETRO_VIDEO_SCREEN_ANCHOR_TOP_RIGHT;
   CHECK(video_driver_set_views(&map));
   window_test_run();
   memset(&companion, 0, sizeof(companion));
   companion.iterate  = screens_test_combos_paint;
   companion.ident    = "screens_test";
   uico_st->wimp      = &companion;
   uico_st->wimp_data = NULL;
   uico_st->flags    |= UICO_ST_FLAG_WIMP_IS_INITED;
   ui_companion_driver_wimp_iterate();
   uico_st->wimp      = wimp;
   uico_st->wimp_data = wimp_data;
   uico_st->flags     = flags;
   for (i = 0; i < ARRAY_SIZE(rows); i++)
   {
      screens_test_combo_t *combo = &screens_test_combos[i];
      CHECK(!(prefs->set[1] & combo->bit));
      combo->row->actions->read(combo->row);
      if (combo->row->type == ST_STRING_OPTIONS)
         CHECK(string_is_equal(combo->text, combo->row->value.target.string));
      else
         CHECK(combo->value == *combo->row->value.target.unsigned_integer);
   }
   screen_menu_end();
}
#endif

/* The rows' published values are those in force once a core sets its
 * screens, before its first frame, and once content closes */
static void test_screen_shown_load_close(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   video_screen_shown_t shown;
   video_screen_values_t values;
   const video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   screen_menu_begin(&map, views, screens);
   video_driver_clear_views();
   screens_test_core();
   screens[1].show   = RETRO_VIDEO_SCREEN_SHOW_OVER;
   screens[1].anchor = RETRO_VIDEO_SCREEN_ANCHOR_TOP_RIGHT;
   CHECK(video_driver_set_views(&map));
   video_driver_screen_shown_read(1, &shown);
   video_driver_screen_get(1, &values);
   CHECK(shown.values.corner == values.corner);
   CHECK(string_is_equal(shown.values.display, values.display));

   menu_action("video_screen2_corner", MENU_ACTION_RIGHT);
   CHECK(prefs->set[1] & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_CORNER));
   window_test_run();
   runloop_event_deinit_core();
   video_driver_screen_shown_read(1, &shown);
   video_driver_screen_get(1, &values);
   CHECK(shown.values.corner == values.corner);
   CHECK(string_is_equal(shown.values.display, values.display));
   screen_menu_end();
}

/* A value written under the list reaches a Display row still holding
 * what it last read at the menu's next iterate, not before, and the row
 * names its base from the published names; a candidate in the row is
 * left alone */
static void test_screen_menu_follows_published(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   video_screen_values_t values;
   rarch_setting_t *row;
   char s[64];
   const unsigned display = VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY);
   screen_menu_begin(&map, views, screens);
   row = menu_setting_find("video_screen2_display");
   CHECK(row != NULL);
   if (!row)
   {
      screen_menu_end();
      return;
   }
   menu_setting_video_screens_shown();
   CHECK(string_is_equal(row->value.target.string, VIDEO_WINDOW_DISPLAY_OFF));
   memset(&values, 0, sizeof(values));
   strlcpy(values.display, "over:1", sizeof(values.display));
   video_driver_screen_set(1, display, &values);
   CHECK(string_is_equal(row->value.target.string, VIDEO_WINDOW_DISPLAY_OFF));
   menu_setting_video_screens_shown();
   CHECK(string_is_equal(row->value.target.string, "over:1"));
   row->actions->repr(row, s, sizeof(s));
   CHECK(string_is_equal(s, "Over Top"));
   /* A candidate, as a dropdown puts in the row */
   strlcpy(row->value.target.string, VIDEO_WINDOW_DISPLAY_OFF, row->size);
   values.display[0] = '\0';
   video_driver_screen_set(1, display, &values);
   menu_setting_video_screens_shown();
   CHECK(string_is_equal(row->value.target.string, VIDEO_WINDOW_DISPLAY_OFF));
   screen_menu_end();
}

/* Corner, Size, Opacity, Shader, Filter and Integer Scale offer their
 * values by name, as a dropdown and the Qt companion list them, the
 * core's marked only where it is the one shown; the list draws what is
 * shown whatever the row holds */
static void test_screen_menu_rows_offer_values(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   static const struct
   {
      const char *name;
      float max;
      float step;
      const char *shown;
   } rows[] = {
      { "video_screen2_corner", 8.0f, 1.0f, "Top Right (core default)" },
      { "video_screen2_size", 100.0f, 5.0f, "40%" },
      { "video_screen2_opacity", 100.0f, 5.0f, "Default (100%)" },
      { "video_screen2_shader", 2.0f, 1.0f, "Same as Game" },
      { "video_screen2_filter", 2.0f, 1.0f, "Sharp (core default)" },
      { "video_screen2_integer", 2.0f, 1.0f, "ON (core default)" }
   };
   /* Row, value, its text */
   static const struct
   {
      unsigned row;
      unsigned value;
      const char *text;
   } offered[] = {
      { 0, 0, "Default (Top Right)" }, { 0, 1, "Top Left" },
      { 0, 3, "Top Right (core default)" }, { 0, 8, "Bottom Right" },
      { 1, 0, "Default (50%)" }, { 1, 40, "40%" }, { 1, 55, "55%" },
      { 2, 0, "Default (100%)" }, { 2, 100, "100%" },
      { 3, 0, "Same as Game" }, { 3, 1, "None" },
      { 4, 0, "Auto" }, { 4, 1, "Smooth" }, { 4, 2, "Sharp (core default)" },
      { 5, 0, "Auto" }, { 5, 1, "ON (core default)" }, { 5, 2, "OFF" }
   };
   /* Row, the value it reads, entries listed, the checked entry and the
    * entry after it, picked */
   static const struct
   {
      unsigned row;
      unsigned value;
      size_t listed;
      size_t checked;
      const char *next;
   } dropdowns[] = {
      { 0, 3, 9, 3, "Left" },
      { 1, 40, 20, 7, "45%" },
      { 2, 0, 20, 0, "10%" },
      { 4, 2, 3, 2, NULL },
      { 5, 1, 3, 1, "OFF" }
   };
   struct retro_video_views map;
   video_screen_values_t values;
   rarch_setting_t *row[6];
   menu_file_list_cbs_t *cbs;
   menu_rows_t list;
   char s[64];
   unsigned i;
   struct menu_state *menu_st = menu_state_get_ptr();
   screen_menu_begin(&map, views, screens);
   screens[1].anchor = RETRO_VIDEO_SCREEN_ANCHOR_TOP_RIGHT;
   screens[1].flags |= RETRO_VIDEO_SCREEN_FLAG_SHARP;
   CHECK(video_driver_set_views(&map));
   video_driver_screen_get(1, &values);
   values.size = 40;
   video_driver_screen_set(1, VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SIZE),
         &values);
   window_test_run();
   for (i = 0; i < ARRAY_SIZE(rows); i++)
   {
      row[i] = menu_setting_find(rows[i].name);
      CHECK(row[i] != NULL);
      if (!row[i])
      {
         screen_menu_end();
         return;
      }
      CHECK(row[i]->flags & SD_FLAG_ENFORCE_MINRANGE);
      CHECK(row[i]->flags & SD_FLAG_ENFORCE_MAXRANGE);
      CHECK(row[i]->aux.range.min == 0.0f);
      CHECK(row[i]->aux.range.max == rows[i].max);
      CHECK(row[i]->data.number.step == rows[i].step);
      *row[i]->value.target.unsigned_integer = 77;
      screen_menu_row_value(row[i], s, sizeof(s));
      CHECK(string_is_equal(s, rows[i].shown));
   }
   for (i = 0; i < ARRAY_SIZE(offered); i++)
   {
      rarch_setting_t *r = row[offered[i].row];
      *r->value.target.unsigned_integer = offered[i].value;
      r->actions->repr(r, s, sizeof(s));
      CHECK(string_is_equal(s, offered[i].text));
   }

   /* OK opens a dropdown of the values; Size and Opacity skip the
    * percents under 10 */
   for (i = 0; menu_ctx_drivers[i]; i++)
      if (string_is_equal(menu_ctx_drivers[i]->ident, "null"))
         menu_st->driver_ctx = menu_ctx_drivers[i];
   CHECK(menu_st->driver_ctx != NULL);
   for (i = 0; i < ARRAY_SIZE(dropdowns) && menu_st->driver_ctx; i++)
   {
      rarch_setting_t *r = row[dropdowns[i].row];
      *r->value.target.unsigned_integer = dropdowns[i].value;
      CHECK(window_display_ok(r) == 1);
      CHECK(window_display_dropdown(&list, r) == dropdowns[i].listed);
      CHECK(*r->value.target.unsigned_integer == dropdowns[i].value);
      if (list.size == dropdowns[i].listed)
      {
         size_t c = dropdowns[i].checked;
         cbs = (menu_file_list_cbs_t*)list.list[c].actiondata;
         CHECK(cbs && cbs->checked);
         CHECK(list.list[c].entry_idx == dropdowns[i].value);
         if (dropdowns[i].row == 1 || dropdowns[i].row == 2)
         {
            CHECK(list.list[1].entry_idx == 10);
            CHECK(string_is_equal(list.list[1].path, "10%"));
         }
         if (dropdowns[i].next)
         {
            CHECK(string_is_equal(list.list[c + 1].path, dropdowns[i].next));
            window_display_pick(&list, c + 1);
            CHECK(*r->value.target.unsigned_integer
                  == (unsigned)list.list[c + 1].entry_idx);
         }
      }
      menu_rows_deinitialize(&list);
   }
   video_driver_screen_get(1, &values);
   CHECK(values.corner == RETRO_VIDEO_SCREEN_ANCHOR_LEFT);
   CHECK(values.size == 45);
   CHECK(values.opacity == 10);
   CHECK(values.integer == VIDEO_SCREEN_INTEGER_OFF);
   menu_st->driver_ctx = NULL;
   screen_menu_end();
}

#ifdef HAVE_OPENXR
/* A views core's headset rows write its store; Reset stores the
 * defaults for the screen and Reset All for each screen the core has */
static void test_xr_screen_menu_per_core(void)
{
   unsigned s;
   video_screen_xr_t got;
   settings_t *settings              = config_get_ptr();
   const video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   const unsigned scale              =
      VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_XR_SCALE);
   const unsigned visible            =
      VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_XR_VISIBLE);
   const unsigned x                  =
      VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_XR_X);
   load_fixture("video_driver = \"glcore\"\n");
   screens_test_core();
   window_test_views();
   set_menu_map(2);
   CHECK(prefs->in_use);
   menu_state_get_ptr()->video_screen_selected = 1;
   settings->flags &= ~SETTINGS_FLG_MODIFIED;
   menu_action("video_screen_xr_scale", MENU_ACTION_RIGHT);
   CHECK(prefs->set[1] == scale);
   CHECK(prefs->values[1].xr.scale > 1.05f);
   CHECK(settings->floats.video_screen_xr_scale[1] == 1.0f);
   CHECK(!(settings->flags & SETTINGS_FLG_MODIFIED));
   menu_value("video_screen_xr_scale", "1.1");
   /* Start clears the one entry */
   menu_action("video_screen_xr_visible", MENU_ACTION_RIGHT);
   CHECK(prefs->set[1] == (scale | visible));
   CHECK(!prefs->values[1].xr.visible);
   CHECK(settings->bools.video_screen_xr_visible[1]);
   menu_action("video_screen_xr_scale", MENU_ACTION_START);
   CHECK(prefs->set[1] == visible);
   menu_value("video_screen_xr_scale", "1.0");
   menu_action("video_screen_xr_scale", MENU_ACTION_RIGHT);
   menu_state_get_ptr()->video_screen_selected = 0;
   menu_action("video_screen_xr_x", MENU_ACTION_RIGHT);
   CHECK(prefs->set[0] == x);
   menu_state_get_ptr()->video_screen_selected = 1;
   /* Reset: the built-in placement and Visible as this core's, over the
    * global values, which stay */
   settings->floats.video_screen_xr_x[1]     = 0.5f;
   settings->floats.video_screen_xr_scale[1] = 2.0f;
   menu_action("video_screen_xr_reset", MENU_ACTION_OK);
   CHECK(prefs->set[1] == VIDEO_SCREEN_PREF_XR_ALL);
   CHECK(prefs->set[0] == x);
   CHECK(xr_is_default(&prefs->values[1].xr));
   config_get_video_screen_xr(1, &got);
   CHECK(xr_is_default(&got));
   CHECK(settings->floats.video_screen_xr_x[1] == 0.5f);
   CHECK(settings->floats.video_screen_xr_scale[1] == 2.0f);
   menu_value("video_screen_xr_scale", "1.0");
   menu_value("video_screen_xr_visible", "ON");
   CHECK(!(settings->flags & SETTINGS_FLG_MODIFIED));
   /* Start on a row still clears its entry: the global value again */
   menu_action("video_screen_xr_scale", MENU_ACTION_START);
   CHECK(prefs->set[1] == (VIDEO_SCREEN_PREF_XR_ALL & ~scale));
   menu_value("video_screen_xr_scale", "2.0");
   /* Reset All: the core's two screens, and the menu's own place */
   menu_action("video_screen_xr_visible", MENU_ACTION_RIGHT);
   CHECK(prefs->set[1] == (VIDEO_SCREEN_PREF_XR_ALL & ~scale));
   CHECK(!prefs->values[1].xr.visible);
   settings->floats.video_openxr_menu_xr_scale = 2.0f;
   menu_action("video_screen_xr_reset_all", MENU_ACTION_OK);
   for (s = 0; s < 2; s++)
   {
      CHECK(prefs->set[s] == VIDEO_SCREEN_PREF_XR_ALL);
      CHECK(xr_is_default(&prefs->values[s].xr));
   }
   for (s = 2; s < RETRO_VIDEO_VIEWS_MAX; s++)
      CHECK(!prefs->set[s]);
   config_get_video_screen_xr(1, &got);
   CHECK(xr_is_default(&got));
   CHECK(settings->floats.video_screen_xr_x[1] == 0.5f);
   CHECK(settings->floats.video_screen_xr_scale[1] == 2.0f);
   CHECK(settings->floats.video_openxr_menu_xr_scale == 1.0f);
   CHECK(settings->flags & SETTINGS_FLG_MODIFIED);
   menu_state_get_ptr()->video_screen_selected = 0;
   video_driver_clear_views();
   screens_test_core_done();
}
#endif

/* Saved by hdr_menu_open(), put back by hdr_menu_close() */
static const menu_ctx_driver_t *hdr_menu_saved_ctx;
static menu_handle_t *hdr_menu_saved_menu;
static menu_list_t *hdr_menu_saved_list;
static size_t hdr_menu_saved_selection;
static uint16_t hdr_menu_saved_flags;

/* The settings learned again, as a menu init learns them, with the main
 * output doing HDR or not */
static void hdr_menu_learn(bool hdr)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_setting_free(menu_st->entries.list_settings);
   free(menu_st->entries.list_settings);
   if (hdr)
      video_driver_modify_disp_flags(VIDEO_FLAG_HDR_SUPPORT, 0);
   else
      video_driver_modify_disp_flags(0, VIDEO_FLAG_HDR_SUPPORT);
   menu_st->entries.list_settings = menu_setting_new();
   CHECK(menu_st->entries.list_settings != NULL);
   video_driver_modify_disp_flags(0, VIDEO_FLAG_HDR_SUPPORT);
}

/* Video's list, as the menu opens it */
static void hdr_menu_video(void)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   hdr_menu_saved_ctx         = menu_st->driver_ctx;
   hdr_menu_saved_menu        = menu_st->driver_data;
   hdr_menu_saved_list        = menu_st->entries.list;
   hdr_menu_saved_selection   = menu_st->selection_ptr;
   hdr_menu_saved_flags       = menu_st->flags;
   window_menu_open(MENU_ENUM_LABEL_DEFERRED_VIDEO_SETTINGS_LIST);
}

/* Video > HDR, opened from Video's list as the menu opens it */
static void hdr_menu_open(void)
{
   hdr_menu_video();
   window_menu_go(msg_hash_to_str(MENU_ENUM_LABEL_VIDEO_HDR_SETTINGS));
   window_menu_press(MENU_ACTION_OK);
   CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_VIDEO_HDR_SETTINGS_LIST));
}

static void hdr_menu_close(void)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_deinitialize(&window_menu_stack);
   menu_rows_deinitialize(&window_menu_shown);
   memset(&window_menu_stack, 0, sizeof(window_menu_stack));
   memset(&window_menu_shown, 0, sizeof(window_menu_shown));
   menu_st->driver_ctx    = hdr_menu_saved_ctx;
   menu_st->driver_data   = hdr_menu_saved_menu;
   menu_st->entries.list  = hdr_menu_saved_list;
   menu_st->selection_ptr = hdr_menu_saved_selection;
   menu_st->flags         = hdr_menu_saved_flags;
}

static void hdr_menu_refresh(void)
{
   menu_state_get_ptr()->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                | MENU_ST_FLAG_PREVENT_POPULATE;
   window_menu_press(MENU_ACTION_NOOP);
}

/* The row @label shown: called @rich (NULL: not checked), @sublabel
 * under it */
static bool hdr_menu_row_shows(const char *label, const char *rich,
      enum msg_hash_enums sublabel)
{
   char entry_path_text[NAME_MAX_LENGTH];
   struct menu_row_view entry;
   char sublabel_text[MENU_LABEL_MAX_LENGTH];
   char title_text[MENU_LABEL_MAX_LENGTH];
   size_t i = window_menu_index(&window_menu_shown, label);
   if (i >= window_menu_shown.size)
      return false;
   MENU_ENTRY_INITIALIZE(entry);
   entry.path_buffer = entry_path_text;
   entry.sublabel_buffer = sublabel_text;
   entry.rich_label = title_text;
   menu_entry_get(&entry, 0, i, NULL, true);
   return (!rich || string_is_equal(entry.rich_label, rich))
      && string_is_equal(entry.sublabel, msg_hash_to_str(sublabel));
}

static void hdr_menu_displays(video_window_display_t *displays)
{
   window_test_named(&displays[0], 1, true, "Built-in Screen", "",
         VIDEO_SCALE_PACK(1920, 1080));
   window_test_named(&displays[1], 2, false, "Screen-2", "AYN",
         VIDEO_SCALE_PACK(1240, 1080));
}

/* Video > HDR ends with a row a display, called by the display, while
 * two or more are listed or the one listed has a slot; the companion
 * lists none */
static void test_hdr_menu_list(void)
{
   static video_window_display_t displays[2];
   menu_rows_t *shown = &window_menu_shown;
   menu_rows_t list;
   load_fixture("");
   video_driver_modify_disp_flags(VIDEO_FLAG_HDR_SUPPORT, 0);
   hdr_menu_displays(displays);
   video_driver_publish_window_displays(displays, 2);
   hdr_menu_open();
   CHECK(shown->size >= 2
         && window_menu_index(shown, "video_hdr_display1_settings")
            == shown->size - 2
         && window_menu_index(shown, "video_hdr_display2_settings")
            == shown->size - 1);
   CHECK(!window_menu_has(shown, "video_hdr_display3_settings"));
   CHECK(hdr_menu_row_shows("video_hdr_display1_settings",
            "Built-in Screen (1920x1080)",
            MENU_ENUM_SUBLABEL_VIDEO_HDR_DISPLAY_SETTINGS));
   CHECK(hdr_menu_row_shows("video_hdr_display2_settings",
            "Screen-2 (AYN 1240x1080)",
            MENU_ENUM_SUBLABEL_VIDEO_HDR_DISPLAY_SETTINGS));

   memset(&list, 0, sizeof(list));
   menu_displaylist_build_list(&list, config_get_ptr(),
         DISPLAYLIST_VIDEO_HDR_SETTINGS_LIST, true);
   CHECK(window_menu_has(&list,
            msg_hash_to_str(MENU_ENUM_LABEL_VIDEO_HDR_ENABLE)));
   CHECK(!window_menu_has(&list, "video_hdr_display1_settings"));
   menu_rows_deinitialize(&list);

   /* One display alone: listed once it has a slot */
   video_driver_publish_window_displays(displays, 1);
   hdr_menu_refresh();
   CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_VIDEO_HDR_SETTINGS_LIST));
   CHECK(!window_menu_has(shown, "video_hdr_display1_settings"));
   load_fixture(
         "video_hdr_display1_name = \"Built-in Screen\"\n"
         "video_hdr_display1_paper_white_nits = \"300\"\n");
   hdr_menu_refresh();
   CHECK(window_menu_has(shown, "video_hdr_display1_settings"));

   video_driver_publish_window_displays(NULL, 0);
   video_driver_modify_disp_flags(0, VIDEO_FLAG_HDR_SUPPORT);
   hdr_menu_close();
}

/* OK on a display's row opens its page under its name: its HDR Mode and
 * brightness rows, kept while it is unplugged; none with no display
 * opened, and no page for a row whose display has gone */
static void test_hdr_menu_page(void)
{
   static video_window_display_t displays[2];
   menu_rows_t *shown = &window_menu_shown;
   menu_displaylist_info_t info;
   menu_rows_t page;
   char s[64];
   load_fixture("");
   video_driver_modify_disp_flags(VIDEO_FLAG_HDR_SUPPORT, 0);
   hdr_menu_displays(displays);
   video_driver_publish_window_displays(displays, 2);
   hdr_menu_open();
   window_menu_go("video_hdr_display2_settings");
   window_menu_press(MENU_ACTION_OK);
   CHECK(window_menu_top(
            MENU_ENUM_LABEL_DEFERRED_VIDEO_HDR_DISPLAY_SETTINGS_LIST));
   CHECK(window_menu_stack.size && string_is_equal(
            window_menu_stack.list[window_menu_stack.size - 1].path,
            "Screen-2"));
   menu_entries_get_title(s, sizeof(s));
   CHECK(string_is_equal(s, "Screen-2"));
   CHECK(string_is_equal(menu_setting_video_hdr_display_key(), "Screen-2"));
   CHECK(shown->size == 3);
   CHECK(window_menu_index(shown, "video_hdr_display_mode") == 0);
   CHECK(window_menu_index(shown, "video_hdr_display_paper_white_nits") == 1);
   CHECK(window_menu_index(shown, "video_hdr_display_menu_nits") == 2);
   CHECK(hdr_menu_row_shows("video_hdr_display_mode", NULL,
            MENU_ENUM_SUBLABEL_VIDEO_HDR_DISPLAY_MODE));
   CHECK(hdr_menu_row_shows("video_hdr_display_paper_white_nits", NULL,
            MENU_ENUM_SUBLABEL_VIDEO_HDR_DISPLAY_PAPER_WHITE_NITS));
   CHECK(hdr_menu_row_shows("video_hdr_display_menu_nits", NULL,
            MENU_ENUM_SUBLABEL_VIDEO_HDR_DISPLAY_MENU_NITS));
   video_driver_publish_window_displays(displays, 1);
   hdr_menu_refresh();
   CHECK(window_menu_top(
            MENU_ENUM_LABEL_DEFERRED_VIDEO_HDR_DISPLAY_SETTINGS_LIST));
   CHECK(shown->size == 3);

   CHECK(!menu_setting_video_hdr_display_open("Screen-2"));
   CHECK(string_is_equal(menu_setting_video_hdr_display_key(), ""));
   memset(&page, 0, sizeof(page));
   menu_displaylist_info_init(&info);
   info.list = &page;
   menu_displaylist_ctl(DISPLAYLIST_VIDEO_HDR_DISPLAY_SETTINGS_LIST, &info,
         config_get_ptr());
   menu_displaylist_info_free(&info);
   CHECK(page.size == 1 && window_menu_has(&page,
            msg_hash_to_str(MENU_ENUM_LABEL_NO_SETTINGS_FOUND)));
   menu_rows_deinitialize(&page);

   /* Gone before Video > HDR was built again */
   video_driver_publish_window_displays(displays, 2);
   window_menu_press(MENU_ACTION_CANCEL);
   hdr_menu_refresh();
   CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_VIDEO_HDR_SETTINGS_LIST));
   video_driver_publish_window_displays(displays, 1);
   window_menu_go("video_hdr_display2_settings");
   window_menu_press(MENU_ACTION_OK);
   CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_VIDEO_HDR_SETTINGS_LIST));

   video_driver_publish_window_displays(NULL, 0);
   video_driver_modify_disp_flags(0, VIDEO_FLAG_HDR_SUPPORT);
   hdr_menu_close();
}

/* A display's row keeps what the list named when Video > HDR was built:
 * its key in alt, its ordinal and own in entry_idx, and its name. The
 * row is drawn on the video thread under threaded video, where the list
 * is not taken: a newer list is neither shown nor taken there, only by
 * the next build */
static void test_hdr_menu_row_record(void)
{
   static video_window_display_t displays[2];
   static video_window_display_t newer[2];
   menu_rows_t *shown             = &window_menu_shown;
   video_driver_state_t *video_st = video_state_get_ptr();
   size_t row;
   load_fixture("");
   video_driver_modify_disp_flags(VIDEO_FLAG_HDR_SUPPORT, 0);
   hdr_menu_displays(displays);
   video_driver_publish_window_displays(displays, 2);
   hdr_menu_open();
   row = window_menu_index(shown, "video_hdr_display2_settings");
   CHECK(row < shown->size && shown->list[row].alt
         && string_is_equal(shown->list[row].alt, "Screen-2")
         && shown->list[row].entry_idx == 2);
   row = window_menu_index(shown, "video_hdr_display1_settings");
   CHECK(row < shown->size && shown->list[row].alt
         && string_is_equal(shown->list[row].alt, "Built-in Screen")
         && shown->list[row].entry_idx == (1 | MENU_HDR_DISPLAY_ROW_OWN));

   window_test_named(&newer[0], 1, true, "Screen-3", "LG",
         VIDEO_SCALE_PACK(2560, 1440));
   window_test_named(&newer[1], 2, false, "Built-in Screen", "",
         VIDEO_SCALE_PACK(1920, 1080));
   video_driver_publish_window_displays(newer, 2);
   CHECK(hdr_menu_row_shows("video_hdr_display1_settings",
            "Built-in Screen (1920x1080)",
            MENU_ENUM_SUBLABEL_VIDEO_HDR_DISPLAY_SETTINGS));
   CHECK(hdr_menu_row_shows("video_hdr_display2_settings",
            "Screen-2 (AYN 1240x1080)",
            MENU_ENUM_SUBLABEL_VIDEO_HDR_DISPLAY_SETTINGS));
   CHECK(retro_atomic_load_acquire_int(
            &video_st->window_displays.published) != 0);

   hdr_menu_refresh();
   CHECK(hdr_menu_row_shows("video_hdr_display1_settings",
            "Screen-3 (LG 2560x1440)",
            MENU_ENUM_SUBLABEL_VIDEO_HDR_DISPLAY_SETTINGS));
   CHECK(hdr_menu_row_shows("video_hdr_display2_settings",
            "Built-in Screen (1920x1080)",
            MENU_ENUM_SUBLABEL_VIDEO_HDR_DISPLAY_SETTINGS));
   row = window_menu_index(shown, "video_hdr_display1_settings");
   CHECK(row < shown->size && shown->list[row].alt
         && string_is_equal(shown->list[row].alt, "Screen-3"));

   video_driver_publish_window_displays(NULL, 0);
   video_driver_modify_disp_flags(0, VIDEO_FLAG_HDR_SUPPORT);
   hdr_menu_close();
}

/* OK on a display's row opens the page of the display the row names,
 * however the list has moved since the row was built; a row whose
 * display has gone builds the list again instead */
static void test_hdr_menu_row_ok(void)
{
   static video_window_display_t displays[2];
   static video_window_display_t moved[2];
   load_fixture("");
   video_driver_modify_disp_flags(VIDEO_FLAG_HDR_SUPPORT, 0);
   hdr_menu_displays(displays);
   video_driver_publish_window_displays(displays, 2);
   hdr_menu_open();

   /* The same displays, the other way round */
   moved[0]         = displays[1];
   moved[1]         = displays[0];
   moved[0].ordinal = 1;
   moved[1].ordinal = 2;
   video_driver_publish_window_displays(moved, 2);
   window_menu_go("video_hdr_display2_settings");
   window_menu_press(MENU_ACTION_OK);
   CHECK(window_menu_top(
            MENU_ENUM_LABEL_DEFERRED_VIDEO_HDR_DISPLAY_SETTINGS_LIST));
   CHECK(string_is_equal(menu_setting_video_hdr_display_key(), "Screen-2"));
   CHECK(window_menu_stack.size && string_is_equal(
            window_menu_stack.list[window_menu_stack.size - 1].path,
            "Screen-2"));
   window_menu_press(MENU_ACTION_CANCEL);
   hdr_menu_refresh();
   CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_VIDEO_HDR_SETTINGS_LIST));

   /* Screen-2 replaced at the same place: no page, a list without it */
   window_test_named(&moved[0], 1, false, "Screen-3", "LG",
         VIDEO_SCALE_PACK(2560, 1440));
   video_driver_publish_window_displays(moved, 2);
   window_menu_go("video_hdr_display1_settings");
   window_menu_press(MENU_ACTION_OK);
   CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_VIDEO_HDR_SETTINGS_LIST));
   CHECK(hdr_menu_row_shows("video_hdr_display1_settings",
            "Screen-3 (LG 2560x1440)",
            MENU_ENUM_SUBLABEL_VIDEO_HDR_DISPLAY_SETTINGS));

   video_driver_publish_window_displays(NULL, 0);
   video_driver_modify_disp_flags(0, VIDEO_FLAG_HDR_SUPPORT);
   hdr_menu_close();
}

/* Learned on an SDR main output, as a start on the SDR monitor learns
 * it: Video lists HDR while a listed display can do HDR, and the
 * displays' pages open from there */
static void test_hdr_menu_sdr_main(void)
{
   static video_window_display_t displays[2];
   menu_rows_t *shown = &window_menu_shown;
   const char *hdr    = msg_hash_to_str(MENU_ENUM_LABEL_VIDEO_HDR_SETTINGS);
   char name[64];
   unsigned i;
   load_fixture("");
   hdr_menu_learn(false);
   hdr_menu_displays(displays);
   displays[1].hdr       = true;
   displays[1].hdr_known = true;
   video_driver_publish_window_displays(displays, 2);
   hdr_menu_video();
   CHECK(window_menu_has(shown, hdr));
   if (window_menu_has(shown, hdr))
   {
      window_menu_go(hdr);
      window_menu_press(MENU_ACTION_OK);
      CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_VIDEO_HDR_SETTINGS_LIST));
      CHECK(window_menu_has(shown, "video_hdr_display1_settings"));
      CHECK(window_menu_has(shown, "video_hdr_display2_settings"));
      window_menu_go("video_hdr_display2_settings");
      window_menu_press(MENU_ACTION_OK);
      CHECK(window_menu_top(
               MENU_ENUM_LABEL_DEFERRED_VIDEO_HDR_DISPLAY_SETTINGS_LIST));
      CHECK(shown->size == 3);
      CHECK(window_menu_index(shown, "video_hdr_display_mode") == 0);
      CHECK(window_menu_index(shown,
               "video_hdr_display_paper_white_nits") == 1);
      CHECK(window_menu_index(shown, "video_hdr_display_menu_nits") == 2);
      window_menu_press(MENU_ACTION_CANCEL);

      /* No display can do HDR: none of their rows */
      displays[1].hdr = false;
      video_driver_publish_window_displays(displays, 2);
      hdr_menu_refresh();
      CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_VIDEO_HDR_SETTINGS_LIST));
      for (i = 0; i < VIDEO_HDR_DISPLAYS_MAX; i++)
      {
         snprintf(name, sizeof(name), "video_hdr_display%u_settings", i + 1);
         CHECK(!window_menu_has(shown, name));
      }
      window_menu_press(MENU_ACTION_CANCEL);
   }
   /* Nor Video an HDR entry */
   displays[1].hdr = false;
   video_driver_publish_window_displays(displays, 2);
   hdr_menu_refresh();
   CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_VIDEO_SETTINGS_LIST));
   CHECK(!window_menu_has(shown, hdr));

   video_driver_publish_window_displays(NULL, 0);
   menu_setting_video_hdr_display_open(NULL);
   hdr_menu_close();
   hdr_menu_learn(true);
}

/* The rows of the screen layouts, in the order listed, and the ones each
 * layout has */
static const char *const layout_menu_rows[5] = {
   "video_screen_swap", "video_screen_ratio", "video_screen_small_position",
   "video_screen_small_size", "video_screen_gap" };
static const unsigned layout_menu_listed[VIDEO_SCREEN_LAYOUT_LAST] = {
   0x19u, 0x19u, 0x11u, 0x17u, 0x17u, 0x01u };

/* @list has the rows of the bits @listed directly under Screen Layout,
 * each once, and none of the others; Next Layout Includes ends them */
static bool layout_menu_lists(const menu_rows_t *list, unsigned listed)
{
   size_t i;
   unsigned r;
   size_t next = window_menu_index(list, "video_screen_layout") + 1;
   for (r = 0; r < ARRAY_SIZE(layout_menu_rows); r++)
   {
      unsigned count = 0;
      for (i = 0; i < list->size; i++)
         if (string_is_equal(list->list[i].label, layout_menu_rows[r]))
            count++;
      if (count != ((listed >> r) & 1u))
         return false;
      if (count && window_menu_index(list, layout_menu_rows[r]) != next++)
         return false;
   }
   return window_menu_index(list, "video_layout_next_settings") == next
      && window_menu_index(list, "video_split_screens") == next + 1;
}

/* Whether the last list built was the one shown, its rows changed in
 * place: a menu driver leaves its depth alone then */
static bool layout_menu_in_place;

static void layout_menu_populate(void *data, const char *path,
      const char *label, unsigned type)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   layout_menu_in_place       =
      (menu_st->flags & MENU_ST_FLAG_PREVENT_POPULATE) != 0;
   menu_st->flags            &= ~MENU_ST_FLAG_PREVENT_POPULATE;
}

/* Game Screens as the menu opens it, the cursor on Screen Layout */
static void layout_menu_open(void)
{
   hdr_menu_video();
   window_menu_ctx.populate_entries = layout_menu_populate;
   window_menu_go("video_game_screens_settings");
   window_menu_press(MENU_ACTION_OK);
   window_menu_go("video_screen_layout");
}

static const char *const layout_menu_names[VIDEO_SCREEN_LAYOUT_LAST] = {
   "Vertical", "Horizontal", "Auto", "Large + Small", "Hybrid", "Single" };

/* Game Screens is shown with @layout's rows, the cursor on Screen
 * Layout, which shows @layout */
static bool layout_menu_shows(unsigned layout)
{
   struct menu_row_text fields;
   char title_text[MENU_LABEL_MAX_LENGTH];
   struct menu_row_view entry;
   window_menu_entry("video_screen_layout", &entry, title_text, &fields);
   return window_menu_top(
            MENU_ENUM_LABEL_DEFERRED_VIDEO_GAME_SCREENS_SETTINGS_LIST)
      && window_menu_on("video_screen_layout")
      && string_is_equal(entry.value, layout_menu_names[layout])
      && layout_menu_lists(&window_menu_shown, layout_menu_listed[layout]);
}

/* @layout picked in the list OK opens on Screen Layout */
static void layout_menu_pick(unsigned layout)
{
   window_menu_press(MENU_ACTION_OK);
   CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST));
   CHECK(window_menu_shown.size == VIDEO_SCREEN_LAYOUT_LAST);
   menu_state_get_ptr()->selection_ptr = layout;
   window_menu_press(MENU_ACTION_OK);
   CHECK(!layout_menu_in_place);
}

/* Each layout lists the rows it uses, and the desktop companion, which
 * builds its pages once, them all. Left, Right, Start and the dropdown
 * of Screen Layout list the new layout's at once, the cursor where it
 * was. */
static void test_layout_rows(void)
{
   settings_t *settings = config_get_ptr();
   menu_rows_t list;
   unsigned l;
   load_fixture("");
   for (l = 0; l < VIDEO_SCREEN_LAYOUT_LAST; l++)
   {
      settings->uints.video_screen_layout = l;
      screen_menu_list(&list);
      CHECK(layout_menu_lists(&list, layout_menu_listed[l]));
      menu_rows_deinitialize(&list);
      memset(&list, 0, sizeof(list));
      menu_displaylist_build_list(&list, settings,
            DISPLAYLIST_VIDEO_GAME_SCREENS_SETTINGS_LIST, true);
      CHECK(layout_menu_lists(&list, 0x1fu));
      menu_rows_deinitialize(&list);
   }
   settings->uints.video_screen_layout = VIDEO_SCREEN_LAYOUT_VERTICAL;
   layout_menu_open();
   CHECK(layout_menu_shows(VIDEO_SCREEN_LAYOUT_VERTICAL));
   for (l = 1; l < VIDEO_SCREEN_LAYOUT_LAST; l++)
   {
      window_menu_press(MENU_ACTION_RIGHT);
      CHECK(settings->uints.video_screen_layout == l);
      CHECK(layout_menu_in_place);
      CHECK(layout_menu_shows(l));
   }
   while (l-- > 1)
   {
      window_menu_press(MENU_ACTION_LEFT);
      CHECK(settings->uints.video_screen_layout == l - 1);
      CHECK(layout_menu_in_place);
      CHECK(layout_menu_shows(l - 1));
   }
   for (l = VIDEO_SCREEN_LAYOUT_LAST; l-- > 0; )
   {
      layout_menu_pick(l);
      CHECK(settings->uints.video_screen_layout == l);
      CHECK(layout_menu_shows(l));
   }
   layout_menu_pick(VIDEO_SCREEN_LAYOUT_HYBRID);
   window_menu_press(MENU_ACTION_START);
   CHECK(settings->uints.video_screen_layout
         == VIDEO_SCREEN_LAYOUT_VERTICAL);
   CHECK(layout_menu_in_place);
   CHECK(layout_menu_shows(VIDEO_SCREEN_LAYOUT_VERTICAL));
   hdr_menu_close();
   load_fixture("");
}

/* A layout from elsewhere, as a hotkey, a network command or the desktop
 * companion writes it, lists its rows in place as the menu iterates. The
 * list a dropdown pick goes back to is built as any other, and once. */
static void test_layout_rows_elsewhere(void)
{
   const uint32_t refresh     = MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                              | MENU_ST_FLAG_PREVENT_POPULATE;
   settings_t *settings       = config_get_ptr();
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t list;
   rarch_setting_t *row;
   unsigned l;
   load_fixture("");
   layout_menu_open();
   menu_st->flags |= MENU_ST_FLAG_ALIVE;
   menu_setting_video_screens_shown();
   CHECK(!(menu_st->flags & refresh));
   for (l = VIDEO_SCREEN_LAYOUT_LAST; l-- > 0; )
   {
      settings->uints.video_screen_layout = l;
      menu_setting_video_screens_shown();
      CHECK((menu_st->flags & refresh) == refresh);
      window_menu_press(MENU_ACTION_NOOP);
      CHECK(layout_menu_in_place);
      CHECK(layout_menu_shows(l));
      menu_setting_video_screens_shown();
      CHECK(!(menu_st->flags & refresh));
   }
   /* A list already to be built stays as it is asked for, and the
    * companion's own is not the one shown */
   settings->uints.video_screen_layout = VIDEO_SCREEN_LAYOUT_SINGLE;
   menu_st->flags                     |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   menu_setting_video_screens_shown();
   CHECK(!(menu_st->flags & MENU_ST_FLAG_PREVENT_POPULATE));
   menu_st->flags                     &= ~refresh;
   memset(&list, 0, sizeof(list));
   menu_displaylist_build_list(&list, settings,
         DISPLAYLIST_VIDEO_GAME_SCREENS_SETTINGS_LIST, true);
   menu_rows_deinitialize(&list);
   menu_setting_video_screens_shown();
   CHECK((menu_st->flags & refresh) == refresh);
   window_menu_press(MENU_ACTION_NOOP);
   CHECK(layout_menu_shows(VIDEO_SCREEN_LAYOUT_SINGLE));
   /* The companion writes the row itself */
   row = menu_setting_find("video_screen_layout");
   CHECK(row != NULL);
   if (row)
   {
      *row->value.target.unsigned_integer = VIDEO_SCREEN_LAYOUT_HYBRID;
      row->actions->change(row);
      menu_setting_video_screens_shown();
      CHECK((menu_st->flags & refresh) == refresh);
      window_menu_press(MENU_ACTION_NOOP);
      CHECK(layout_menu_shows(VIDEO_SCREEN_LAYOUT_HYBRID));
   }
   for (l = 0; l < VIDEO_SCREEN_LAYOUT_LAST; l++)
   {
      layout_menu_pick(l);
      CHECK(layout_menu_shows(l));
      menu_setting_video_screens_shown();
      CHECK(!(menu_st->flags & refresh));
   }
   /* Written while the dropdown is shown, then a pick, then Cancel */
   for (l = 0; l < 2; l++)
   {
      window_menu_press(MENU_ACTION_OK);
      CHECK(window_menu_top(MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST));
      settings->uints.video_screen_layout = VIDEO_SCREEN_LAYOUT_LARGE_SMALL;
      menu_setting_video_screens_shown();
      CHECK(!(menu_st->flags & MENU_ST_FLAG_PREVENT_POPULATE));
      menu_st->selection_ptr = VIDEO_SCREEN_LAYOUT_SINGLE;
      window_menu_press(l ? MENU_ACTION_CANCEL : MENU_ACTION_OK);
      CHECK(!layout_menu_in_place);
      CHECK(layout_menu_shows(l ? VIDEO_SCREEN_LAYOUT_LARGE_SMALL
               : VIDEO_SCREEN_LAYOUT_SINGLE));
   }
   /* Closed, nothing is asked for until the menu opens again */
   menu_st->flags                     &= ~MENU_ST_FLAG_ALIVE;
   settings->uints.video_screen_layout = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
   menu_setting_video_screens_shown();
   CHECK(!(menu_st->flags & refresh));
   menu_st->flags                     |= MENU_ST_FLAG_ALIVE;
   menu_setting_video_screens_shown();
   CHECK((menu_st->flags & refresh) == refresh);
   window_menu_press(MENU_ACTION_NOOP);
   CHECK(layout_menu_in_place);
   CHECK(layout_menu_shows(VIDEO_SCREEN_LAYOUT_HORIZONTAL));
   /* Another page is left alone */
   window_menu_press(MENU_ACTION_CANCEL);
   settings->uints.video_screen_layout = VIDEO_SCREEN_LAYOUT_VERTICAL;
   menu_setting_video_screens_shown();
   CHECK(!(menu_st->flags & refresh));
   hdr_menu_close();
   load_fixture("");
}

static unsigned layout_menu_navigated;

static void layout_menu_navigation_set(void *data, bool scroll)
{
   layout_menu_navigated++;
}

/* A layout from elsewhere moves the rows under Screen Layout: the cursor
 * stays on its row, or goes to Screen Layout when the row is gone, and
 * the menu driver is told of a move */
static void test_layout_rows_cursor(void)
{
   static const struct
   {
      unsigned from, to;
      const char *on;
      const char *then;
   } cases[] = {
      { VIDEO_SCREEN_LAYOUT_HYBRID,   VIDEO_SCREEN_LAYOUT_VERTICAL,
        "video_screen_gap",           "video_screen_gap" },
      { VIDEO_SCREEN_LAYOUT_VERTICAL, VIDEO_SCREEN_LAYOUT_HYBRID,
        "video_split_screens",        "video_split_screens" },
      { VIDEO_SCREEN_LAYOUT_VERTICAL, VIDEO_SCREEN_LAYOUT_HORIZONTAL,
        "video_screen_small_size",    "video_screen_small_size" },
      { VIDEO_SCREEN_LAYOUT_HYBRID,   VIDEO_SCREEN_LAYOUT_SINGLE,
        "video_screen_gap",           "video_screen_layout" },
      { VIDEO_SCREEN_LAYOUT_VERTICAL, VIDEO_SCREEN_LAYOUT_HYBRID,
        "video_screen_small_size",    "video_screen_layout" },
      { VIDEO_SCREEN_LAYOUT_HYBRID,   VIDEO_SCREEN_LAYOUT_SINGLE,
        "video_screen2_display",      "video_screen2_display" }
   };
   settings_t *settings       = config_get_ptr();
   struct menu_state *menu_st = menu_state_get_ptr();
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(cases); i++)
   {
      size_t was;
      load_fixture("");
      settings->uints.video_screen_layout = cases[i].from;
      layout_menu_open();
      window_menu_ctx.navigation_set      = layout_menu_navigation_set;
      menu_st->flags                     |= MENU_ST_FLAG_ALIVE;
      menu_setting_video_screens_shown();
      window_menu_go(cases[i].on);
      was                                 = menu_st->selection_ptr;
      layout_menu_navigated               = 0;
      settings->uints.video_screen_layout = cases[i].to;
      menu_setting_video_screens_shown();
      window_menu_press(MENU_ACTION_NOOP);
      CHECK(layout_menu_in_place);
      CHECK(layout_menu_lists(&window_menu_shown,
               layout_menu_listed[cases[i].to]));
      CHECK(window_menu_on(cases[i].then));
      CHECK(layout_menu_navigated == (was != menu_st->selection_ptr));
      hdr_menu_close();
   }
   /* Moved after the layout was seen, before the list is built */
   load_fixture("");
   settings->uints.video_screen_layout = VIDEO_SCREEN_LAYOUT_HYBRID;
   layout_menu_open();
   menu_st->flags                     |= MENU_ST_FLAG_ALIVE;
   window_menu_go("video_screen_gap");
   settings->uints.video_screen_layout = VIDEO_SCREEN_LAYOUT_VERTICAL;
   menu_setting_video_screens_shown();
   window_menu_go("video_layout_next_settings");
   window_menu_press(MENU_ACTION_NOOP);
   CHECK(window_menu_on("video_layout_next_settings"));
   /* Another page's list is not taken for this one's */
   window_menu_press(MENU_ACTION_OK);
   CHECK(window_menu_top(
            MENU_ENUM_LABEL_DEFERRED_VIDEO_LAYOUT_NEXT_SETTINGS_LIST));
   window_menu_go("video_layout_next_single");
   window_menu_press(MENU_ACTION_CANCEL);
   CHECK(window_menu_on("video_layout_next_settings"));
   hdr_menu_close();
   load_fixture("");
}

/* The rows show and set the running views core's own values, Start gives
 * back the global ones, and with no such core they are the global
 * settings' */
static void test_layout_rows_per_core(void)
{
   static const struct
   {
      const char *name;
      const char *value;     /* the global one */
      const char *stepped;   /* Right, once */
      unsigned pref;
   } rows[] = {
      { "video_screen_swap", "ON", "OFF", VIDEO_LAYOUT_PREF_SWAP },
      { "video_screen_ratio", "3.0", "3.5", VIDEO_LAYOUT_PREF_RATIO },
      { "video_screen_small_position", "Left, Top", "Left",
        VIDEO_LAYOUT_PREF_SMALL_POSITION },
      { "video_screen_small_size", "70%", "75%",
        VIDEO_LAYOUT_PREF_SMALL_SIZE },
      { "video_screen_gap", "4", "5", VIDEO_LAYOUT_PREF_GAP }
   };
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   static video_screen_prefs_t kept;
   struct retro_video_views map;
   video_layout_values_t global, now;
   rarch_setting_t *row;
   settings_t *settings        = config_get_ptr();
   video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   const unsigned all          =
      VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_COUNT) - 1;
   const unsigned layout       =
      VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_LAYOUT);
   char s[64];
   unsigned i;
   screen_menu_begin(&map, views, screens);
   layout_menu_open();
   CHECK(layout_menu_shows(VIDEO_SCREEN_LAYOUT_VERTICAL));
   settings->flags &= ~SETTINGS_FLG_MODIFIED;
   for (i = 0; i < VIDEO_SCREEN_LAYOUT_HYBRID; i++)
      window_menu_press(MENU_ACTION_RIGHT);
   CHECK(prefs->layouts.set == layout);
   CHECK(prefs->layouts.values.layout == VIDEO_SCREEN_LAYOUT_HYBRID);
   CHECK(settings->uints.video_screen_layout == VIDEO_SCREEN_LAYOUT_VERTICAL);
   CHECK(layout_menu_shows(VIDEO_SCREEN_LAYOUT_HYBRID));
   window_menu_press(MENU_ACTION_START);
   CHECK(!prefs->layouts.set);
   CHECK(layout_menu_shows(VIDEO_SCREEN_LAYOUT_VERTICAL));
   layout_menu_pick(VIDEO_SCREEN_LAYOUT_HYBRID);
   CHECK(prefs->layouts.set == layout);
   CHECK(prefs->layouts.values.layout == VIDEO_SCREEN_LAYOUT_HYBRID);
   CHECK(settings->uints.video_screen_layout == VIDEO_SCREEN_LAYOUT_VERTICAL);
   CHECK(!(settings->flags & SETTINGS_FLG_MODIFIED));
   CHECK(layout_menu_shows(VIDEO_SCREEN_LAYOUT_HYBRID));
   hdr_menu_close();
   video_driver_screen_layout_set(NULL, all, NULL);

   /* Another global value for each of the rest */
   settings->bools.video_screen_swap          = true;
   settings->floats.video_screen_ratio        = 3.0f;
   settings->uints.video_screen_small_position =
      VIDEO_SMALL_POSITION_LEFT_TOP;
   settings->uints.video_screen_small_size    = 70;
   settings->uints.video_screen_gap           = 4;
   video_driver_screen_layout_get(NULL, &global);
   for (i = 0; i < ARRAY_SIZE(rows); i++)
   {
      menu_value(rows[i].name, rows[i].value);
      menu_action(rows[i].name, MENU_ACTION_RIGHT);
      menu_value(rows[i].name, rows[i].stepped);
      CHECK(prefs->layouts.set == VIDEO_LAYOUT_PREF_BIT(rows[i].pref));
      kept          = *prefs;
      prefs->in_use = false;
      video_driver_screen_layout_get(NULL, &now);
      CHECK(screens_layout_is(&now, &global));
      menu_value(rows[i].name, rows[i].value);
      *prefs        = kept;
      menu_action(rows[i].name, MENU_ACTION_START);
      CHECK(!prefs->layouts.set);
      menu_value(rows[i].name, rows[i].value);
   }
   CHECK(!(settings->flags & SETTINGS_FLG_MODIFIED));

   /* A row left listed, or shown by the desktop companion, takes a value
    * written elsewhere as the menu iterates */
   row = menu_setting_find("video_screen_gap");
   CHECK(row != NULL);
   now     = global;
   now.gap = 9;
   video_driver_screen_layout_set(NULL,
         VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_GAP), &now);
   menu_setting_video_screens_shown();
   if (row)
   {
      row->actions->repr(row, s, sizeof(s));
      CHECK(string_is_equal(s, "9"));
      /* And one written since, as the row is stepped */
      now.gap = 20;
      video_driver_screen_layout_set(NULL,
            VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_GAP), &now);
      CHECK(menu_action_handle_setting(row, 0, MENU_ACTION_RIGHT, false)
            == 0);
      CHECK(prefs->layouts.values.gap == 21);
   }
   screen_menu_end();

   /* No views core: the global settings, and Start their defaults */
   screens_test_core();
   menu_value("video_screen_gap", "4");
   for (i = 0; i < ARRAY_SIZE(rows); i++)
   {
      settings->flags &= ~SETTINGS_FLG_MODIFIED;
      menu_action(rows[i].name, MENU_ACTION_RIGHT);
      menu_value(rows[i].name, rows[i].stepped);
      CHECK(settings->flags & SETTINGS_FLG_MODIFIED);
   }
   CHECK(!prefs->layouts.set);
   CHECK(!settings->bools.video_screen_swap);
   CHECK(settings->floats.video_screen_ratio == 3.5f);
   CHECK(settings->uints.video_screen_small_position
         == VIDEO_SMALL_POSITION_LEFT);
   CHECK(settings->uints.video_screen_small_size == 75);
   CHECK(settings->uints.video_screen_gap == 5);
   for (i = 0; i < ARRAY_SIZE(rows); i++)
      menu_action(rows[i].name, MENU_ACTION_START);
   video_driver_screen_layout_get(NULL, &now);
   CHECK(!now.swap && now.ratio == VIDEO_SCREEN_RATIO_DEFAULT && !now.gap);
   CHECK(now.small_position == VIDEO_SMALL_POSITION_RIGHT);
   CHECK(now.small_size == VIDEO_SMALL_SIZE_MAX);
   screens_test_core_done();
   load_fixture("");
}

/* The desktop companion's Reset to default is a layout row's Start: the
 * running core's own value goes and the global one stays. The menu
 * drivers that say what Start does say it resets the row. */
static void test_layout_rows_reset(void)
{
   static const struct
   {
      const char *name;
      unsigned pref;
   } rows[VIDEO_LAYOUT_PREF_COUNT] = {
      { "video_screen_layout", VIDEO_LAYOUT_PREF_LAYOUT },
      { "video_screen_swap", VIDEO_LAYOUT_PREF_SWAP },
      { "video_screen_ratio", VIDEO_LAYOUT_PREF_RATIO },
      { "video_screen_small_position", VIDEO_LAYOUT_PREF_SMALL_POSITION },
      { "video_screen_small_size", VIDEO_LAYOUT_PREF_SMALL_SIZE },
      { "video_screen_gap", VIDEO_LAYOUT_PREF_GAP }
   };
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   video_layout_values_t global, own, now;
   const menu_rows_t *shown    = &window_menu_shown;
   settings_t *settings        = config_get_ptr();
   video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   unsigned left               =
      VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_COUNT) - 1;
   unsigned hinted             = 0;
   unsigned i, l;
   screen_menu_begin(&map, views, screens);
   settings->uints.video_screen_layout         = VIDEO_SCREEN_LAYOUT_HYBRID;
   settings->bools.video_screen_swap           = true;
   settings->floats.video_screen_ratio         = 3.0f;
   settings->uints.video_screen_small_position =
      VIDEO_SMALL_POSITION_LEFT_TOP;
   settings->uints.video_screen_small_size     = 70;
   settings->uints.video_screen_gap            = 4;
   video_driver_screen_layout_get(NULL, &global);
   own.layout         = VIDEO_SCREEN_LAYOUT_SINGLE;
   own.swap           = false;
   own.ratio          = 4.0f;
   own.small_position = VIDEO_SMALL_POSITION_LEFT;
   own.small_size     = 80;
   own.gap            = 8;
   video_driver_screen_layout_set(NULL, left, &own);
   CHECK(prefs->layouts.set == left);
   for (i = 0; i < ARRAY_SIZE(rows); i++)
   {
      rarch_setting_t *row = menu_setting_find(rows[i].name);
      CHECK(menu_setting_reset_to_default(row));
      left &= ~VIDEO_LAYOUT_PREF_BIT(rows[i].pref);
      CHECK(prefs->layouts.set == left);
   }
   video_driver_screen_layout_get(NULL, &now);
   CHECK(screens_layout_is(&now, &global));
   /* Hybrid lists every row but Small Screen Size, Vertical that one too */
   for (l = VIDEO_SCREEN_LAYOUT_VERTICAL; l <= VIDEO_SCREEN_LAYOUT_HYBRID;
         l += VIDEO_SCREEN_LAYOUT_HYBRID)
   {
      settings->uints.video_screen_layout = l;
      layout_menu_open();
      CHECK(layout_menu_shows(l));
      for (i = 0; i < ARRAY_SIZE(rows); i++)
      {
         size_t at = window_menu_index(shown, rows[i].name);
         if (at == shown->size)
            continue;
         hinted |= VIDEO_LAYOUT_PREF_BIT(rows[i].pref);
         CHECK(menu_cbs_start_resets_setting(
                  (const menu_file_list_cbs_t*)shown->list[at].actiondata));
      }
      hdr_menu_close();
   }
   CHECK(hinted == VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_COUNT) - 1);
   settings->uints.video_split_screens = 2;
   CHECK(menu_setting_reset_to_default(
            menu_setting_find("video_split_screens")));
   CHECK(!settings->uints.video_split_screens);
   prefs->in_use = false;
   video_driver_screen_layout_get(NULL, &now);
   CHECK(screens_layout_is(&now, &global));
   prefs->in_use = true;
   screen_menu_end();

   /* No views core: the global values go to their defaults */
   screens_test_core();
   for (i = 0; i < ARRAY_SIZE(rows); i++)
      CHECK(menu_setting_reset_to_default(menu_setting_find(rows[i].name)));
   CHECK(!prefs->layouts.set);
   video_driver_screen_layout_get(NULL, &now);
   CHECK(now.layout == VIDEO_SCREEN_LAYOUT_VERTICAL);
   CHECK(!now.swap && now.ratio == VIDEO_SCREEN_RATIO_DEFAULT && !now.gap);
   CHECK(now.small_position == VIDEO_SMALL_POSITION_RIGHT);
   CHECK(now.small_size == VIDEO_SMALL_SIZE_MAX);
   screens_test_core_done();
   load_fixture("");
}

/* Next Layout Includes opens from Game Screens: a row a layout, in the
 * layouts' order and called as they are, each a global setting of its
 * own. Auto alone starts off. */
static void test_layout_next_page(void)
{
   static const char *const rows[VIDEO_SCREEN_LAYOUT_LAST] = {
      "video_layout_next_vertical", "video_layout_next_horizontal",
      "video_layout_next_auto", "video_layout_next_large_small",
      "video_layout_next_hybrid", "video_layout_next_single" };
   const char *page          = "video_layout_next_settings";
   const char *label         = msg_hash_to_str(
         MENU_ENUM_LABEL_DEFERRED_VIDEO_LAYOUT_NEXT_SETTINGS_LIST);
   const menu_rows_t *shown  = &window_menu_shown;
   settings_t *settings      = config_get_ptr();
   const bool *const values[VIDEO_SCREEN_LAYOUT_LAST] = {
      &settings->bools.video_layout_next_vertical,
      &settings->bools.video_layout_next_horizontal,
      &settings->bools.video_layout_next_auto,
      &settings->bools.video_layout_next_large_small,
      &settings->bools.video_layout_next_hybrid,
      &settings->bools.video_layout_next_single };
   menu_file_list_cbs_t cbs;
   struct menu_row_text fields;
   char title_text[MENU_LABEL_MAX_LENGTH];
   struct menu_row_view entry;
   char title[64];
   unsigned l, r, type;
   load_fixture("");
   for (l = 0; l < VIDEO_SCREEN_LAYOUT_LAST; l++)
      CHECK(*values[l] == (l != VIDEO_SCREEN_LAYOUT_AUTO));

   layout_menu_open();
   window_menu_entry(page, &entry, title_text, &fields);
   CHECK(string_is_equal(entry.path, "Next Layout Includes"));
   CHECK(hdr_menu_row_shows(page, NULL,
            MENU_ENUM_SUBLABEL_VIDEO_LAYOUT_NEXT_SETTINGS));
   CHECK(string_is_equal(msg_hash_to_str(
               MENU_ENUM_SUBLABEL_VIDEO_LAYOUT_NEXT_SETTINGS),
            "Choose the layouts the Next Screen Layout hotkey steps through."));
   window_menu_go(page);
   window_menu_press(MENU_ACTION_OK);
   CHECK(window_menu_top(
            MENU_ENUM_LABEL_DEFERRED_VIDEO_LAYOUT_NEXT_SETTINGS_LIST));
   memset(&cbs, 0, sizeof(cbs));
   title[0] = '\0';
   menu_cbs_init_bind_title(&cbs, "", label, 0, 0);
   CHECK(cbs.action_get_title != NULL);
   if (cbs.action_get_title)
      cbs.action_get_title("", label, 0, title, sizeof(title));
   CHECK(string_is_equal(title, "Next Layout Includes"));
   CHECK(shown->size == VIDEO_SCREEN_LAYOUT_LAST);
   for (l = 0; l < VIDEO_SCREEN_LAYOUT_LAST; l++)
   {
      bool was = *values[l];
      CHECK(window_menu_index(shown, rows[l]) == l);
      if (window_menu_index(shown, rows[l]) != l)
         continue;
      window_menu_entry(rows[l], &entry, title_text, &fields);
      CHECK(string_is_equal(entry.path, layout_menu_names[l]));
      CHECK(string_is_equal(entry.value, was ? "ON" : "OFF"));
      window_menu_go(rows[l]);
      window_menu_press(MENU_ACTION_RIGHT);
      for (r = 0; r < VIDEO_SCREEN_LAYOUT_LAST; r++)
         CHECK(*values[r] == ((r == l) ? !was
                  : r != VIDEO_SCREEN_LAYOUT_AUTO));
      window_menu_press(MENU_ACTION_START);
      CHECK(*values[l] == was);
   }
   window_menu_press(MENU_ACTION_CANCEL);
   CHECK(window_menu_top(
            MENU_ENUM_LABEL_DEFERRED_VIDEO_GAME_SCREENS_SETTINGS_LIST));
   CHECK(window_menu_on(page));
   hdr_menu_close();

   load_fixture("video_layout_next_auto = \"true\"\n"
         "video_layout_next_hybrid = \"false\"\n");
   for (l = 0; l < VIDEO_SCREEN_LAYOUT_LAST; l++)
      CHECK(*values[l] == (l != VIDEO_SCREEN_LAYOUT_HYBRID));
   load_fixture("");

   /* Neither Video nor another of its pages lists them, for the menu or
    * the companion */
   for (type = DISPLAYLIST_VIDEO_FULLSCREEN_MODE_SETTINGS_LIST;
         type <= DISPLAYLIST_VIDEO_SETTINGS_LIST; type++)
      for (r = 0; r < 2; r++)
      {
         menu_rows_t list;
         memset(&list, 0, sizeof(list));
         menu_displaylist_build_list(&list, settings,
               (enum menu_displaylist_ctl_state)type, r != 0);
         for (l = 0; l < VIDEO_SCREEN_LAYOUT_LAST; l++)
            CHECK(window_menu_has(&list, rows[l])
                  == (type == DISPLAYLIST_VIDEO_LAYOUT_NEXT_SETTINGS_LIST));
         menu_rows_deinitialize(&list);
      }
}

/* Game Screens and Next Layout Includes have the grouped look of
 * Video's other pages, a page of another parent has not */
static void test_layout_next_grouped(void)
{
   static const enum msg_hash_enums labels[4] = {
      MENU_ENUM_LABEL_SETTINGS,
      MENU_ENUM_LABEL_DEFERRED_VIDEO_SETTINGS_LIST,
      MENU_ENUM_LABEL_DEFERRED_VIDEO_GAME_SCREENS_SETTINGS_LIST,
      MENU_ENUM_LABEL_DEFERRED_VIDEO_LAYOUT_NEXT_SETTINGS_LIST };
   struct menu_row rows[4];
   menu_rows_t stack;
   unsigned i;
   memset(rows, 0, sizeof(rows));
   memset(&stack, 0, sizeof(stack));
   for (i = 0; i < ARRAY_SIZE(rows); i++)
      rows[i].label = (char*)msg_hash_to_str(labels[i]);
   stack.list = rows;
   for (i = 1; i <= ARRAY_SIZE(rows); i++)
   {
      stack.size = i;
      CHECK(menu_settings_groups_at_root(&stack, 0));
   }
   rows[2].label = (char*)msg_hash_to_str(
         MENU_ENUM_LABEL_DEFERRED_VIDEO_HDR_SETTINGS_LIST);
   CHECK(!menu_settings_groups_at_root(&stack, 0));
}

/* Whether the value the row @name shows differs from the saved
 * configuration's (bit 0) and from the default (bit 1); ~0u when one of
 * them has nothing to compare it with */
static unsigned layout_menu_differs(const char *name)
{
   bool saved = false, original = false;
   const settings_t *settings = config_get_ptr();
   const rarch_setting_t *row = menu_setting_find(name);
   if (     !row
         || !config_baseline_compare_setting(settings, row,
            MENU_CHANGED_SETTING_SOURCE_CONFIG, &saved)
         || !config_baseline_compare_setting(settings, row,
            MENU_CHANGED_SETTING_SOURCE_DEFAULT, &original))
      return ~0u;
   return (saved ? 1u : 0) | (original ? 2u : 0);
}

/* The menu marks a changed layout row as it marks any other, by the value
 * the row shows: the running views core's own where it has one */
static void test_layout_rows_changed(void)
{
   static const char *const saved =
      "video_screen_layout = \"1\"\n"
      "video_screen_swap = \"true\"\n"
      "video_screen_ratio = \"3.0\"\n"
      "video_screen_small_position = \"3\"\n"
      "video_screen_small_size = \"70\"\n"
      "video_screen_gap = \"4\"\n"
      "video_split_screens = \"1\"\n";
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   video_layout_values_t values;
   settings_t *settings        = config_get_ptr();
   video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   const unsigned bits         =
        VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_LAYOUT)
      | VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_GAP);
   unsigned i;

   /* No views core: the global settings */
   load_fixture(saved);
   screens_test_core();
   CHECK(layout_menu_differs("video_split_screens") == 2);
   CHECK(layout_menu_differs("video_screen_layout") == 2);
   for (i = 0; i < ARRAY_SIZE(layout_menu_rows); i++)
      CHECK(layout_menu_differs(layout_menu_rows[i]) == 2);
   settings->uints.video_split_screens = 2;
   settings->uints.video_screen_layout = VIDEO_SCREEN_LAYOUT_HYBRID;
   settings->uints.video_screen_gap    = 8;
   CHECK(layout_menu_differs("video_split_screens") == 3);
   CHECK(layout_menu_differs("video_screen_layout") == 3);
   CHECK(layout_menu_differs("video_screen_gap") == 3);
   settings->uints.video_split_screens = 0;
   settings->uints.video_screen_layout = VIDEO_SCREEN_LAYOUT_VERTICAL;
   settings->uints.video_screen_gap    = 0;
   CHECK(layout_menu_differs("video_split_screens") == 1);
   CHECK(layout_menu_differs("video_screen_layout") == 1);
   CHECK(layout_menu_differs("video_screen_gap") == 1);
   screens_test_core_done();

   /* A views core without an entry, then with its own */
   screen_menu_begin(&map, views, screens);
   load_fixture(saved);
   CHECK(prefs->in_use && !prefs->layouts.set);
   CHECK(layout_menu_differs("video_split_screens") == 2);
   CHECK(layout_menu_differs("video_screen_layout") == 2);
   CHECK(layout_menu_differs("video_screen_gap") == 2);
   video_driver_screen_layout_get(NULL, &values);
   values.layout = VIDEO_SCREEN_LAYOUT_VERTICAL;
   values.gap    = 0;
   video_driver_screen_layout_set(NULL, bits, &values);
   CHECK(settings->uints.video_screen_layout
         == VIDEO_SCREEN_LAYOUT_HORIZONTAL);
   CHECK(settings->uints.video_screen_gap == 4);
   CHECK(layout_menu_differs("video_split_screens") == 2);
   CHECK(layout_menu_differs("video_screen_layout") == 1);
   CHECK(layout_menu_differs("video_screen_gap") == 1);
   values.layout = VIDEO_SCREEN_LAYOUT_HYBRID;
   values.gap    = 8;
   video_driver_screen_layout_set(NULL, bits, &values);
   CHECK(layout_menu_differs("video_screen_layout") == 3);
   CHECK(layout_menu_differs("video_screen_gap") == 3);
   /* Its entry as saved, over global values that are not */
   settings->uints.video_screen_layout = VIDEO_SCREEN_LAYOUT_SINGLE;
   settings->uints.video_screen_gap    = 9;
   values.layout = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
   values.gap    = 4;
   video_driver_screen_layout_set(NULL, bits, &values);
   CHECK(layout_menu_differs("video_screen_layout") == 2);
   CHECK(layout_menu_differs("video_screen_gap") == 2);
   video_driver_screen_layout_set(NULL, bits, NULL);
   CHECK(layout_menu_differs("video_screen_layout") == 3);
   CHECK(layout_menu_differs("video_screen_gap") == 3);
   screen_menu_end();
   load_fixture("");
}

/* Each of these settings is listed in one list: Video's entries, Stereo
 * 3D, Game Screens, Headset and the Screen N pages */
static void test_window_menu_one_place(void)
{
#ifndef ANDROID
   static const enum menu_displaylist_ctl_state lists[] = {
      DISPLAYLIST_VIDEO_SETTINGS_LIST,
      DISPLAYLIST_VIDEO_STEREO_SETTINGS_LIST,
      DISPLAYLIST_VIDEO_GAME_SCREENS_SETTINGS_LIST,
      DISPLAYLIST_VIDEO_HEADSET_SETTINGS_LIST
   };
   static const char *const names[] = {
      "video_stereo_settings", "video_game_screens_settings",
      "video_stereo_mode", "video_stereo_swap_eyes", "video_screen_layout",
      "video_screen_swap", "video_screen_ratio",
      "video_screen_small_position", "video_screen_gap",
      "video_windows_enable", "video_screen_windows_restore",
      "video_screen1_settings", "video_screen2_settings",
      "video_screen1_display", "video_screen2_display",
      "video_screen2_window_fullscreen", "video_screen2_window_width",
      "video_screen2_window_height", "video_screen2_window_x",
      "video_screen2_window_y",
#ifdef HAVE_OPENXR
      "video_headset_settings", "video_openxr_enable",
      "video_openxr_refresh_rate", "video_openxr_distance",
      "video_screen_xr_reset_all",
#endif
   };
   settings_t *settings = config_get_ptr();
   unsigned seen[ARRAY_SIZE(names)];
   menu_rows_t list;
   unsigned l, n, s;
#ifdef HAVE_OPENXR
   char driver[sizeof(settings->arrays.video_driver)];
#endif
   load_fixture("");
   memset(seen, 0, sizeof(seen));
   window_test_begin();
   window_test_run();
#ifdef HAVE_OPENXR
   /* After the windows' start, which may name its own driver; the lists
    * read only the name */
   strlcpy(driver, settings->arrays.video_driver, sizeof(driver));
   select_headset_driver(settings);
#endif
   settings->uints.video_screen_window_dims[1] = VIDEO_SCALE_PACK(640, 480);
   settings->uints.video_screen_layout = VIDEO_SCREEN_LAYOUT_LARGE_SMALL;
   for (l = 0; l < ARRAY_SIZE(lists) + 2; l++)
   {
      memset(&list, 0, sizeof(list));
      if (l < ARRAY_SIZE(lists))
         menu_displaylist_build_list(&list, settings, lists[l], false);
      else
         window_menu_page_build(&list, l - ARRAY_SIZE(lists));
      for (s = 0; s < list.size; s++)
         for (n = 0; n < ARRAY_SIZE(names); n++)
            if (string_is_equal(list.list[s].label, names[n]))
               seen[n]++;
      menu_rows_deinitialize(&list);
   }
   for (n = 0; n < ARRAY_SIZE(names); n++)
      if (seen[n] != 1)
      {
         fprintf(stderr, "listed %u times: %s\n", seen[n], names[n]);
         CHECK(seen[n] == 1);
      }
   settings->uints.video_screen_window_dims[1] = 0;
   settings->uints.video_screen_layout = VIDEO_SCREEN_LAYOUT_VERTICAL;
#ifdef HAVE_OPENXR
   strlcpy(settings->arrays.video_driver, driver,
         sizeof(settings->arrays.video_driver));
#endif
   window_test_end();
#endif
}

/* Blank Unused Screens' strings are everywhere, its row only on Android */
static void test_blank_unused_strings(void)
{
   char s[256];
   CHECK(string_is_equal(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_VIDEO_BLANK_UNUSED_SCREENS),
         "Blank Unused Screens"));
   CHECK(string_is_equal(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_VIDEO_BLANK_UNUSED_GAMES),
         "During Games"));
   CHECK(string_is_equal(msg_hash_to_str(MSG_BLANK_UNUSED_SCREENS_ON),
         "Blank Unused Screens on"));
   CHECK(string_is_equal(msg_hash_to_str(MSG_BLANK_UNUSED_SCREENS_OFF),
         "Blank Unused Screens off"));
   CHECK(string_is_equal(msg_hash_to_str(MSG_BLANK_UNUSED_SCREENS_NONE),
         "No unused screen to blank"));
   menu_cbs_sublabel_for_enum(MENU_ENUM_LABEL_VIDEO_BLANK_UNUSED_SCREENS,
         0, 0, s, sizeof(s));
   CHECK(string_is_equal(s,
            msg_hash_to_str(MENU_ENUM_SUBLABEL_VIDEO_BLANK_UNUSED_SCREENS)));
   CHECK(strstr(s, "Android 12") != NULL);
   CHECK(menu_setting_find_enum(
            MENU_ENUM_LABEL_VIDEO_BLANK_UNUSED_SCREENS) == NULL);
}

/* Its hotkey is in every bind list, in the hotkey menu only on Android */
static void test_blank_unused_hotkey(void)
{
   settings_t *settings         = config_get_ptr();
   const rarch_setting_t *full  = menu_setting_find_enum((enum msg_hash_enums)
         (MENU_ENUM_LABEL_INPUT_HOTKEY_BIND_BEGIN + RARCH_FULLSCREEN_TOGGLE_KEY));
   const rarch_setting_t *blank = menu_setting_find_enum((enum msg_hash_enums)
         (MENU_ENUM_LABEL_INPUT_HOTKEY_BIND_BEGIN + RARCH_BLANK_UNUSED_TOGGLE));
   menu_rows_t list;
   CHECK(string_is_equal(input_config_bind_map_get_base(
            RARCH_BLANK_UNUSED_TOGGLE), "blank_unused_toggle"));
   CHECK(string_is_equal(input_config_bind_map_get_desc(
            RARCH_BLANK_UNUSED_TOGGLE), "Blank Unused Screens (Toggle)"));
   /* Nothing to blank off Android */
   CHECK(!command_event(CMD_EVENT_BLANK_UNUSED_TOGGLE, NULL));
   /* The list's rows are labelled with their bind setting's name */
   CHECK(full && string_is_equal(full->name, "toggle_fullscreen"));
   CHECK(blank && string_is_equal(blank->name, "blank_unused_toggle"));
   load_fixture("");
   memset(&list, 0, sizeof(list));
   menu_displaylist_build_list(&list, settings,
         DISPLAYLIST_INPUT_HOTKEY_BINDS_LIST, false);
   CHECK(full && window_menu_has(&list, full->name));
   CHECK(blank && !window_menu_has(&list, blank->name));
   menu_rows_deinitialize(&list);
}

/* Takes the next queued notification: @expected, or with NULL none */
static bool screens_test_msg(const char *expected)
{
   const struct runloop_notice *entry;
   if (!(entry = runloop_notice_take(&runloop_state_get_ptr()->notices, true)))
      return !expected;
   return expected && string_is_equal(entry->msg, expected);
}

static const char *const layout_hotkey_one    = "Only one screen is shown";
static const char *const layout_hotkey_each   =
   "Each display shows one screen";
static const char *const layout_hotkey_ticked =
   "No usable layouts are ticked in Next Layout Includes";
static bool layout_hotkey_saved_font;

/* The hotkey of @cmd says @expected and nothing else */
static bool layout_hotkey_says(enum event_command cmd, const char *expected)
{
   return command_event(cmd, NULL) && screens_test_msg(expected)
      && screens_test_msg(NULL);
}

/* Two shown screens in the main window's layout: @core's, or a plain
 * frame cut by Split Screens. Either has layout settings of its own. */
static void layout_hotkey_begin(bool core)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   settings_t *settings              = config_get_ptr();
   const video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   load_fixture("");
   /* The frame's own OSD would take a notice from the queue */
   layout_hotkey_saved_font          = settings->bools.video_font_enable;
   settings->bools.video_font_enable = false;
   runloop_msg_queue_init();
   screens_test_core();
   window_test_begin();
   settings->bools.video_windows_enable = false;
   if (core)
   {
      screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
            RETRO_VIDEO_SCREEN_STATE_ACTIVE);
      CHECK(video_driver_set_views(&map));
   }
   else
   {
      video_driver_clear_views();
      screens_test_core();
      settings->uints.video_split_screens = VIDEO_SPLIT_SCREENS_STACKED;
   }
   window_test_run();
   CHECK(window_test_seen_views.num_screens == 2);
   CHECK(prefs->in_use == core);
   CHECK(video_screen_prefs_layouts_used(prefs));
   settings->flags &= ~SETTINGS_FLG_MODIFIED;
}

static void layout_hotkey_end(void)
{
   window_test_end();
   runloop_msg_queue_deinit();
   config_get_ptr()->bools.video_font_enable = layout_hotkey_saved_font;
   screens_test_core_done();
   load_fixture("");
}

/* Neither the running core's own layout settings nor the global ones
 * were written */
static bool layout_hotkey_wrote_nothing(void)
{
   return !video_state_get_ptr()->screen_prefs.layouts.set
      && !(config_get_ptr()->flags & SETTINGS_FLG_MODIFIED);
}

/* Swap Screens and Next Screen Layout: unbound hotkeys, listed
 * everywhere, and network commands. Each writes what a menu edit would,
 * the running core's own value, split or not, and the next frame has it,
 * a repeated one too. */
static void test_layout_hotkeys(void)
{
   static const struct
   {
      unsigned id;
      const char *base;
      const char *name;
      const char *command;
      enum msg_hash_enums sublabel;
      const char *text;
   } binds[2] = {
      { RARCH_SWAP_SCREENS, "swap_screens", "Swap Screens", "SWAP_SCREENS",
        MENU_ENUM_SUBLABEL_INPUT_META_SWAP_SCREENS,
        "Trades the places of the game's two main screens." },
      { RARCH_SCREEN_LAYOUT_NEXT, "screen_layout_next", "Next Screen Layout",
        "SCREEN_LAYOUT_NEXT",
        MENU_ENUM_SUBLABEL_INPUT_META_SCREEN_LAYOUT_NEXT,
        "Switches to the next layout ticked in Next Layout Includes." }
   };
   static const struct
   {
      unsigned layout;
      const char *says;
   } steps[] = {
      { VIDEO_SCREEN_LAYOUT_HORIZONTAL,  "Layout: Horizontal" },
      { VIDEO_SCREEN_LAYOUT_LARGE_SMALL, "Layout: Large + Small" },
      { VIDEO_SCREEN_LAYOUT_HYBRID,      "Layout: Hybrid" },
      { VIDEO_SCREEN_LAYOUT_SINGLE,      "Layout: Single" },
      { VIDEO_SCREEN_LAYOUT_VERTICAL,    "Layout: Vertical" }
   };
   static command_t handle;
   settings_t *settings        = config_get_ptr();
   video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   const unsigned swap         =
      VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_SWAP);
   const unsigned layout       =
      VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_LAYOUT);
   video_layout_values_t now;
   menu_rows_t list;
   unsigned i, c;

   load_fixture("");
   memset(&list, 0, sizeof(list));
   menu_displaylist_build_list(&list, settings,
         DISPLAYLIST_INPUT_HOTKEY_BINDS_LIST, false);
   for (i = 0; i < ARRAY_SIZE(binds); i++)
   {
      const struct retro_keybind *bind = &input_config_binds[0][binds[i].id];
      CHECK(string_is_equal(input_config_bind_map_get_base(binds[i].id),
               binds[i].base));
      CHECK(string_is_equal(input_config_bind_map_get_desc(binds[i].id),
               binds[i].name));
      CHECK(string_is_equal(msg_hash_to_str(binds[i].sublabel),
               binds[i].text));
      CHECK(window_menu_has(&list, binds[i].base));
      CHECK(RETRO_KEYBIND_KEY(bind) == RETROK_UNKNOWN && bind->joykey == NO_BTN
            && bind->joyaxis == AXIS_NONE);
      memset(&handle, 0, sizeof(handle));
      CHECK(command_run(&handle, binds[i].command, NULL));
      CHECK(handle.state[binds[i].id]);
   }
   menu_rows_deinitialize(&list);

   for (c = 0; c < 2; c++)
   {
      layout_hotkey_begin(c != 0);
      for (i = 0; i < 2; i++)
      {
         settings->flags &= ~SETTINGS_FLG_MODIFIED;
         CHECK(layout_hotkey_says(CMD_EVENT_SCREENS_SWAP, "Screens swapped"));
         video_driver_screen_layout_get(NULL, &now);
         CHECK(now.swap == !i);
         CHECK(prefs->layouts.set == swap);
         CHECK(!settings->bools.video_screen_swap);
         CHECK(!(settings->flags & SETTINGS_FLG_MODIFIED));
         window_test_repeat();
         CHECK(window_test_seen_views.swap == (i ? 0u : 0x12u));
      }
      for (i = 0; i < ARRAY_SIZE(steps); i++)
      {
         settings->flags &= ~SETTINGS_FLG_MODIFIED;
         CHECK(layout_hotkey_says(CMD_EVENT_SCREEN_LAYOUT_NEXT,
                  steps[i].says));
         video_driver_screen_layout_get(NULL, &now);
         CHECK(now.layout == steps[i].layout);
         CHECK(prefs->layouts.set == (swap | layout));
         CHECK(settings->uints.video_screen_layout
               == VIDEO_SCREEN_LAYOUT_VERTICAL);
         CHECK(!(settings->flags & SETTINGS_FLG_MODIFIED));
         window_test_repeat();
         CHECK(window_test_settings.screen_layout == steps[i].layout);
      }
      layout_hotkey_end();
   }

   /* From a layout that is not ticked, to the next that is */
   layout_hotkey_begin(true);
   settings->uints.video_screen_layout = VIDEO_SCREEN_LAYOUT_AUTO;
   CHECK(layout_hotkey_says(CMD_EVENT_SCREEN_LAYOUT_NEXT,
            "Layout: Large + Small"));
   video_driver_screen_layout_set(NULL, layout, NULL);
   /* Only the one in use is ticked: it is named, and stays the global
    * one's */
   settings->uints.video_screen_layout          = VIDEO_SCREEN_LAYOUT_HYBRID;
   settings->bools.video_layout_next_vertical    = false;
   settings->bools.video_layout_next_horizontal  = false;
   settings->bools.video_layout_next_large_small = false;
   settings->bools.video_layout_next_single      = false;
   CHECK(layout_hotkey_says(CMD_EVENT_SCREEN_LAYOUT_NEXT, "Layout: Hybrid"));
   CHECK(layout_hotkey_wrote_nothing());
   settings->bools.video_layout_next_hybrid      = false;
   CHECK(layout_hotkey_says(CMD_EVENT_SCREEN_LAYOUT_NEXT,
            layout_hotkey_ticked));
   CHECK(layout_hotkey_wrote_nothing());

   /* A display each is two places too */
   settings->bools.video_windows_enable = true;
   window_test_run();
   CHECK(window_test_seen.plan.separate_mask == 2u);
   CHECK(layout_hotkey_says(CMD_EVENT_SCREENS_SWAP, "Screens swapped"));
   window_test_run();
   CHECK(window_test_seen.plan.separate_mask == 1u);
   layout_hotkey_end();
}

/* With one screen in a place of its own, or no views, neither hotkey
 * changes anything */
static void test_swap_hotkey_one_screen(void)
{
   static const struct
   {
      const char *display;   /* Screen 2's */
      unsigned state;
   } cases[] = {
      { VIDEO_WINDOW_DISPLAY_OFF, RETRO_VIDEO_SCREEN_STATE_ACTIVE },
      { "",                       RETRO_VIDEO_SCREEN_STATE_ABSENT },
      { "over:1",                 RETRO_VIDEO_SCREEN_STATE_ACTIVE },
      { "",                       RETRO_VIDEO_SCREEN_STATE_ACTIVE }
   };
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   video_layout_values_t now;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   unsigned i, layout;
   for (i = 0; i < ARRAY_SIZE(cases); i++)
   {
      layout_hotkey_begin(true);
      strlcpy(settings->arrays.video_screen_display[1], cases[i].display,
            sizeof(settings->arrays.video_screen_display[1]));
      screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
            cases[i].state);
      CHECK(video_driver_set_views(&map));
      /* The last has two screens and then no views at all */
      if (i + 1 == ARRAY_SIZE(cases))
      {
         window_test_run();
         CHECK(layout_hotkey_says(CMD_EVENT_SCREENS_SWAP, "Screens swapped"));
         video_driver_screen_layout_set(NULL,
               VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_SWAP), NULL);
         window_test_flags = 0;
      }
      window_test_run();
      CHECK(video_driver_screens_swap() == VIDEO_LAYOUT_ONE_SCREEN);
      CHECK(video_driver_screen_layout_next(0x3b, &layout)
            == VIDEO_LAYOUT_ONE_SCREEN);
      CHECK(layout_hotkey_says(CMD_EVENT_SCREENS_SWAP, layout_hotkey_one));
      CHECK(layout_hotkey_says(CMD_EVENT_SCREEN_LAYOUT_NEXT,
               layout_hotkey_one));
      video_driver_screen_layout_get(NULL, &now);
      CHECK(!now.swap && now.layout == VIDEO_SCREEN_LAYOUT_VERTICAL);
      CHECK(layout_hotkey_wrote_nothing());
      video_driver_clear_views();
      CHECK(video_driver_screens_swap() == VIDEO_LAYOUT_ONE_SCREEN);
      CHECK(!video_st->views_presented);
      layout_hotkey_end();
   }
}

/* With one screen on each display every layout looks the same: Next
 * Screen Layout changes nothing, until a display has two. Swap Screens
 * trades the displays' screens. */
static void test_layout_hotkey_displays(void)
{
   static struct retro_video_view views[3];
   static struct retro_video_screen screens[3];
   video_window_display_t displays[2];
   struct retro_video_views map;
   settings_t *settings = config_get_ptr();
   unsigned c;
   for (c = 0; c < 2; c++)
   {
      layout_hotkey_begin(c != 0);
      settings->bools.video_windows_enable = true;
      window_test_run();
      CHECK(window_test_seen.plan.main_mask == 1u);
      CHECK(window_test_seen.plan.separate_mask == 2u);
      CHECK(layout_hotkey_says(CMD_EVENT_SCREEN_LAYOUT_NEXT,
               layout_hotkey_each));
      CHECK(layout_hotkey_wrote_nothing());
      CHECK(layout_hotkey_says(CMD_EVENT_SCREENS_SWAP, "Screens swapped"));
      window_test_run();
      CHECK(window_test_seen.plan.main_mask == 2u);
      CHECK(layout_hotkey_says(CMD_EVENT_SCREEN_LAYOUT_NEXT,
               layout_hotkey_each));
      /* In the main window too */
      strlcpy(settings->arrays.video_screen_display[1],
            VIDEO_WINDOW_DISPLAY_BOTH,
            sizeof(settings->arrays.video_screen_display[1]));
      window_test_run();
      CHECK(window_test_seen.plan.main_mask == 3u);
      CHECK(window_test_seen.plan.separate_mask);
      CHECK(layout_hotkey_says(CMD_EVENT_SCREEN_LAYOUT_NEXT,
               "Layout: Horizontal"));
      /* With the windows off, the last frame's go for nothing */
      settings->arrays.video_screen_display[1][0] = '\0';
      window_test_run();
      CHECK(layout_hotkey_says(CMD_EVENT_SCREEN_LAYOUT_NEXT,
               layout_hotkey_each));
      settings->bools.video_windows_enable = false;
      window_test_run();
      CHECK(layout_hotkey_says(CMD_EVENT_SCREEN_LAYOUT_NEXT,
               "Layout: Large + Small"));
      layout_hotkey_end();
   }

   /* Three screens, two of them on the second display, then the third an
    * inset of the second */
   layout_hotkey_begin(true);
   screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
         RETRO_VIDEO_SCREEN_STATE_ACTIVE);
   views[1].width   = views[2].width = 4;
   views[2].height  = 1;
   views[2].x       = 4;
   views[2].y       = 1;
   views[2].screen  = 2;
   screens[2].state = RETRO_VIDEO_SCREEN_STATE_ACTIVE;
   screens[2].show  = RETRO_VIDEO_SCREEN_SHOW_SHOWN;
   map.num_views    = 3;
   map.num_screens  = 3;
   CHECK(video_driver_set_views(&map));
   screens_test_kept_count = window_test_displays(screens_test_kept,
         VIDEO_WINDOW_DISPLAYS_MAX);
   window_test_display(&displays[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "Panel");
   window_test_display(&displays[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "Second");
   video_driver_publish_window_displays(displays, 2);
   settings->bools.video_windows_enable = true;
   for (c = 1; c < 3; c++)
      strlcpy(settings->arrays.video_screen_display[c], "Second",
            sizeof(settings->arrays.video_screen_display[c]));
   window_test_run();
   CHECK(window_test_seen.display == 2);
   CHECK(window_test_seen.plan.main_mask == 1u);
   CHECK(window_test_seen.window_screens[VIDEO_WINDOWS_PRESENTATION] == 6u);
   CHECK(layout_hotkey_says(CMD_EVENT_SCREEN_LAYOUT_NEXT,
            "Layout: Horizontal"));
   strlcpy(settings->arrays.video_screen_display[2], "over:2",
         sizeof(settings->arrays.video_screen_display[2]));
   window_test_run();
   CHECK(window_test_seen.window_screens[VIDEO_WINDOWS_PRESENTATION] == 6u);
   CHECK(window_test_seen.core.over == 4u);
   CHECK(layout_hotkey_says(CMD_EVENT_SCREEN_LAYOUT_NEXT,
            layout_hotkey_each));
   screens_test_monitors_done();
   layout_hotkey_end();
}

/* While the driver draws the map whole no layout shows, and neither
 * hotkey changes anything */
static void test_layout_hotkeys_whole(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   layout_hotkey_begin(true);
   window_test_flags |= 1u << GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK;
   window_test_run();
   CHECK(video_st->views_presented && video_st->views_fallback);
   CHECK(video_driver_screens_swap() == VIDEO_LAYOUT_ONE_SCREEN);
   CHECK(layout_hotkey_says(CMD_EVENT_SCREENS_SWAP, layout_hotkey_one));
   CHECK(layout_hotkey_says(CMD_EVENT_SCREEN_LAYOUT_NEXT,
            layout_hotkey_one));
   CHECK(layout_hotkey_wrote_nothing());
   window_test_flags &= ~(1u << GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK);
   window_test_run();
   CHECK(layout_hotkey_says(CMD_EVENT_SCREENS_SWAP, "Screens swapped"));
   CHECK(layout_hotkey_says(CMD_EVENT_SCREEN_LAYOUT_NEXT,
            "Layout: Horizontal"));
   layout_hotkey_end();
}

#ifdef HAVE_OPENXR
/* A headset shows the screens by number, in a row or a column: the
 * hotkeys do as in a session, whether the window has the layout or, as
 * gl2's, the map whole. With no headset shown they are the window's. */
static void test_layout_hotkeys_headset(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   unsigned state                 = VIDEO_XR_HEADSET_PRESENTING
                                  | VIDEO_XR_HEADSET_VISIBLE;
   video_layout_values_t now;
   video_xr_host_t host;
   unsigned i;
   memset(&host, 0, sizeof(host));
   host.state = menu_test_headset_state;
   host.user  = &state;
   /* The last with a display for each screen, which it does not follow */
   for (i = 0; i < 3; i++)
   {
      layout_hotkey_begin(true);
      video_driver_set_xr_host(&host);
      if (i == 1)
         window_test_flags |= 1u << GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK;
      settings->bools.video_windows_enable = i == 2;
      window_test_run();
      CHECK(video_st->views_fallback == (i == 1));
      CHECK(video_driver_screens_swap() == VIDEO_LAYOUT_HEADSET);
      CHECK(layout_hotkey_says(CMD_EVENT_SCREENS_SWAP,
               "Swap Screens is not used with a headset"));
      CHECK(layout_hotkey_wrote_nothing());
      CHECK(layout_hotkey_says(CMD_EVENT_SCREEN_LAYOUT_NEXT,
               "Layout: Horizontal"));
      CHECK(layout_hotkey_says(CMD_EVENT_SCREEN_LAYOUT_NEXT,
               "Layout: Vertical"));
      video_driver_screen_layout_set(NULL,
            VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_LAYOUT), NULL);
      settings->bools.video_layout_next_vertical   = false;
      settings->bools.video_layout_next_horizontal = false;
      CHECK(layout_hotkey_says(CMD_EVENT_SCREEN_LAYOUT_NEXT,
               layout_hotkey_ticked));
      CHECK(layout_hotkey_wrote_nothing());
      video_driver_screen_layout_get(NULL, &now);
      CHECK(now.layout == VIDEO_SCREEN_LAYOUT_VERTICAL && !now.swap);
      video_driver_set_xr_host(NULL);
      layout_hotkey_end();
   }
   /* The headset shows nothing of a session that is idle, or begun and
    * not yet visible */
   for (i = 0; i < 2; i++)
   {
      static const char *const says[] = { "Layout: Horizontal",
         "Layout: Large + Small", "Layout: Hybrid", "Layout: Single",
         "Layout: Vertical" };
      unsigned l;
      layout_hotkey_begin(true);
      state = VIDEO_XR_HEADSET_PRESENTING
            | (i ? VIDEO_XR_HEADSET_TRACKING : 0);
      video_driver_set_xr_host(&host);
      window_test_run();
      CHECK(layout_hotkey_says(CMD_EVENT_SCREENS_SWAP, "Screens swapped"));
      for (l = 0; l < ARRAY_SIZE(says); l++)
         CHECK(layout_hotkey_says(CMD_EVENT_SCREEN_LAYOUT_NEXT, says[l]));
      video_driver_set_xr_host(NULL);
      layout_hotkey_end();
   }
}
#endif

/* A session has no swap and no large screen: Next Screen Layout has
 * Vertical, Horizontal and Auto there, as far as they are ticked */
static void test_layout_hotkeys_session(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   video_layout_values_t now;
   layout_hotkey_begin(true);
   /* As the merged map of two consoles, a screen each */
   video_st->views.num_units = 2;
   video_st->views.unit[1]   = 1;
   video_st->views_gen++;
   window_test_run();
   CHECK(window_test_seen_views.num_units == 2);
   CHECK(video_driver_screens_swap() == VIDEO_LAYOUT_SESSION);
   CHECK(layout_hotkey_says(CMD_EVENT_SCREENS_SWAP,
            "Swap Screens is not used in local multiplayer"));
   CHECK(layout_hotkey_wrote_nothing());
   CHECK(layout_hotkey_says(CMD_EVENT_SCREEN_LAYOUT_NEXT,
            "Layout: Horizontal"));
   CHECK(layout_hotkey_says(CMD_EVENT_SCREEN_LAYOUT_NEXT,
            "Layout: Vertical"));
   settings->bools.video_layout_next_auto = true;
   CHECK(layout_hotkey_says(CMD_EVENT_SCREEN_LAYOUT_NEXT,
            "Layout: Horizontal"));
   CHECK(layout_hotkey_says(CMD_EVENT_SCREEN_LAYOUT_NEXT, "Layout: Auto"));
   CHECK(layout_hotkey_says(CMD_EVENT_SCREEN_LAYOUT_NEXT,
            "Layout: Vertical"));
   video_driver_screen_layout_set(NULL,
         VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_LAYOUT), NULL);
   settings->uints.video_screen_layout = VIDEO_SCREEN_LAYOUT_HYBRID;
   CHECK(layout_hotkey_says(CMD_EVENT_SCREEN_LAYOUT_NEXT,
            "Layout: Vertical"));
   video_driver_screen_layout_set(NULL,
         VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_LAYOUT), NULL);
   settings->bools.video_layout_next_vertical   = false;
   settings->bools.video_layout_next_horizontal = false;
   settings->bools.video_layout_next_auto       = false;
   CHECK(layout_hotkey_says(CMD_EVENT_SCREEN_LAYOUT_NEXT,
            layout_hotkey_ticked));
   CHECK(layout_hotkey_wrote_nothing());
   video_driver_screen_layout_get(NULL, &now);
   CHECK(now.layout == VIDEO_SCREEN_LAYOUT_HYBRID && !now.swap);
   layout_hotkey_end();
}

#ifdef HAVE_THREADS
static slock_t *snapshot_lock;
static scond_t *snapshot_ready;
static bool snapshot_done;
static const video_windows_frame_t *snapshot_windows_at;
static video_windows_frame_t snapshot_windows;
static unsigned snapshot_drawn;
static int snapshot_data;

static void *snapshot_init(const video_info_t *info)
{
   (void)info;
   return &snapshot_data;
}

static bool snapshot_frame(void *data, const void *frame, unsigned dims,
      uint64_t count, unsigned pitch, const char *msg,
      video_frame_info_t *info)
{
   (void)data;
   (void)frame;
   (void)dims;
   (void)count;
   (void)pitch;
   (void)msg;
   slock_lock(snapshot_lock);
   snapshot_windows_at = info->windows;
   if (info->windows)
      snapshot_windows = *info->windows;
   /* The serial a window layout published now carries */
   snapshot_drawn = video_state_get_ptr()->windows_drawn;
   snapshot_done = true;
   scond_signal(snapshot_ready);
   slock_unlock(snapshot_lock);
   return true;
}

static void snapshot_free(void *data)
{
   (void)data;
}
#endif

/* The threaded wrapper hands the video thread its own copy of the
 * frame's windows, never the main thread's, and stamps its serial
 * before the driver draws it */
static void test_window_frame_snapshot(void)
{
#ifdef HAVE_THREADS
   static video_frame_info_t frame;
   static video_driver_t driver;
   const video_driver_t *threaded = NULL;
   void *data                     = NULL;
   video_windows_frame_t *owned   = &video_state_get_ptr()->windows;
   video_info_t info;
   uint32_t pixel = 0;
   bool initialized;
   unsigned restore, serial;
   window_test_begin();
   window_test_run();
   window_test_end();
   CHECK(window_test_handed == owned);
   memset(&frame, 0, sizeof(frame));
   frame.windows = window_test_handed;
   restore       = owned->restore;
   /* A snapshot the main thread's frames have not drawn */
   serial        = ++owned->serial;
   memset(&driver, 0, sizeof(driver));
   memset(&info, 0, sizeof(info));
   driver.init        = snapshot_init;
   driver.frame       = snapshot_frame;
   driver.free        = snapshot_free;
   driver.ident       = "snapshot";
   info.input_scale   = 1;
   info.rgb32         = true;
   snapshot_lock      = slock_new();
   snapshot_ready     = scond_new();
   snapshot_done      = false;
   initialized        = video_init_thread(&threaded, &data, &driver, info);
   CHECK(initialized);
   if (initialized)
   {
      frame.views.num_views       = 2;
      frame.views.views[0].screen = 1;
      frame.views.views[1].screen = 0;
      slock_lock(snapshot_lock);
      CHECK(threaded->frame(data, &pixel, VIDEO_SCALE_PACK(1, 1),
               1, sizeof(pixel), NULL, &frame));
      /* rewritten for the next frame, after a settings change */
      owned->settings[1].mode   = VIDEO_WINDOW_HIDDEN;
      owned->plan.separate_mask = 0;
      owned->restore++;
      owned->serial++;
      if (!snapshot_done)
         scond_wait_timeout(snapshot_ready, snapshot_lock, 2000000);
      CHECK(snapshot_done);
      CHECK(snapshot_windows_at != NULL);
      CHECK(snapshot_windows_at != owned);
      CHECK(snapshot_windows.settings[1].mode == VIDEO_WINDOW_SEPARATE);
      CHECK(snapshot_windows.plan.separate_mask == 2u);
      CHECK(snapshot_windows.restore == restore);
      CHECK(snapshot_drawn == serial);
      slock_unlock(snapshot_lock);
      /* A frame without windows hands none on */
      frame.windows = NULL;
      slock_lock(snapshot_lock);
      snapshot_done = false;
      CHECK(threaded->frame(data, &pixel, VIDEO_SCALE_PACK(1, 1),
               2, sizeof(pixel), NULL, &frame));
      if (!snapshot_done)
         scond_wait_timeout(snapshot_ready, snapshot_lock, 2000000);
      CHECK(snapshot_done);
      CHECK(snapshot_windows_at == NULL);
      slock_unlock(snapshot_lock);
      threaded->free(data);
   }
   scond_free(snapshot_ready);
   slock_free(snapshot_lock);
#endif
}

#ifdef HAVE_THREADS
static video_frame_info_t snapshot_queued;

static bool snapshot_queue_frame(void *data, const void *frame, unsigned dims,
      uint64_t count, unsigned pitch, const char *msg,
      video_frame_info_t *info)
{
   (void)data;
   (void)frame;
   (void)dims;
   (void)count;
   (void)pitch;
   (void)msg;
   slock_lock(snapshot_lock);
   snapshot_queued = *info;
   snapshot_done = true;
   scond_signal(snapshot_ready);
   slock_unlock(snapshot_lock);
   return true;
}
#endif

static void test_screen_frame_snapshot(void)
{
   static video_frame_info_t frame;
   settings_t *settings = config_get_ptr();
   load_fixture("video_screen2_xr_x = \"0.25\"\n");
   settings->floats.video_screen_xr_scale[7] = 20.0f;
   settings->floats.video_screen_xr_y[1] = -0.3f;
   settings->floats.video_screen_xr_z[1] = 0.4f;
   settings->floats.video_screen_xr_yaw[1] = 45.0f;
   settings->floats.video_screen_xr_pitch[1] = -30.0f;
   settings->floats.video_screen_xr_roll[1] = 90.0f;
   settings->floats.video_screen_xr_x[7] = (float)HUGE_VAL;
   settings->floats.video_openxr_menu_xr_y     = 0.5f;
   settings->floats.video_openxr_menu_xr_scale = 20.0f;
   settings->bools.video_openxr_menu_placed    = true;
   memset(&frame, 0, sizeof(frame));
   video_driver_build_info(&frame);
   CHECK(!frame.headset_menu_follow);
   settings->bools.video_openxr_menu_follow    = true;
   video_driver_build_info(&frame);
   CHECK(frame.headset_menu_follow);
   settings->bools.video_openxr_menu_follow    = false;
   CHECK(frame.headset_menu.y == 0.5f);
   CHECK(frame.headset_menu.scale == 10.0f);
   CHECK(frame.headset_menu.visible);
   CHECK(frame.headset_menu_placed);
   CHECK(frame.headset_screens[1].x == 0.25f);
   CHECK(frame.headset_screens[7].scale == 10.0f);
   CHECK(frame.headset_screens[7].x == 0.0f);
   CHECK(frame.headset_screens[1].y == -0.3f);
   CHECK(frame.headset_screens[1].z == 0.4f);
   CHECK(frame.headset_screens[1].yaw == 45.0f);
   CHECK(frame.headset_screens[1].pitch == -30.0f);
   CHECK(frame.headset_screens[1].roll == 90.0f);
   CHECK(frame.headset_screens[0].visible);
#ifdef HAVE_THREADS
   {
      static video_driver_t driver;
      const video_driver_t *threaded = NULL;
      void *data = NULL;
      video_info_t info;
      uint32_t pixel = 0;
      bool initialized;
      memset(&driver, 0, sizeof(driver));
      memset(&info, 0, sizeof(info));
      driver.init = snapshot_init;
      driver.frame = snapshot_queue_frame;
      driver.free = snapshot_free;
      driver.ident = "snapshot";
      info.input_scale = 1;
      info.rgb32 = true;
      snapshot_lock = slock_new();
      snapshot_ready = scond_new();
      snapshot_done = false;
      initialized = video_init_thread(&threaded, &data, &driver, info);
      CHECK(initialized);
      if (initialized)
      {
         frame.views.num_views = 2;
         frame.views.views[0].screen = 1;
         frame.views.views[1].screen = 0;
         slock_lock(snapshot_lock);
         CHECK(threaded->frame(data, &pixel, VIDEO_SCALE_PACK(1, 1),
                  1, sizeof(pixel), NULL, &frame));
         settings->floats.video_screen_xr_x[1] = 0.75f;
         video_state_get_ptr()->views_core.num_views = 1;
         video_state_get_ptr()->views_core.views[0].screen = 0;
         frame.headset_screens[1].x = 0.9f;
         frame.views.views[0].screen = 0;
         frame.views.num_views = 1;
         if (!snapshot_done)
            scond_wait_timeout(snapshot_ready, snapshot_lock, 2000000);
         CHECK(snapshot_done);
         CHECK(snapshot_queued.headset_screens[1].x == 0.25f);
         CHECK(settings->floats.video_screen_xr_x[1] == 0.75f);
         CHECK(snapshot_queued.views.num_views == 2);
         CHECK(snapshot_queued.views.views[0].screen == 1);
         slock_unlock(snapshot_lock);
         threaded->free(data);
      }
      scond_free(snapshot_ready);
      slock_free(snapshot_lock);
   }
#endif
}

#ifdef HAVE_THREADS
static void redraw_viewport(void *data, struct video_viewport *vp)
{
   (void)data;
   (void)vp;
}

/* As gl2 and vulkan read a screenshot: the cached frame drawn again,
 * here on the video thread */
static bool redraw_read_viewport(void *data, uint8_t *buffer, bool is_idle)
{
   (void)data;
   (void)buffer;
   (void)is_idle;
   window_test_run();
   return true;
}

/* A screenshot through the threaded wrapper, back on the main thread */
static void window_test_redraw(const video_driver_t *threaded, void *data)
{
   static uint8_t buffer[3];
   video_driver_state_t *video_st  = video_state_get_ptr();
   video_st->current_video         = (video_driver_t*)threaded;
   video_st->data                  = data;
   video_st->thread_wrapper_active = true;
   CHECK(threaded->read_viewport(data, buffer, false));
   video_st->current_video         = &window_test_driver;
   video_st->data                  = &window_test_driver;
   video_st->thread_wrapper_active = false;
   CHECK(window_test_handed == &video_st->windows_redraw);
}
#endif

/* A redraw of the cached frame, as a threaded screenshot or GPU
 * recording has, keeps the last frame's route */
static void test_window_redraw(void)
{
#ifdef HAVE_THREADS
   static video_driver_t driver;
   const video_driver_t *threaded = NULL;
   void *data                     = NULL;
   video_driver_state_t *video_st = video_state_get_ptr();
   const unsigned both            =
        VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU)
      | VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_NOTIFICATIONS);
   settings_t *settings           = config_get_ptr();
   video_window_display_t displays[3];
   video_window_display_t monitors[2];
   video_window_ui_target_t ui[VIDEO_WINDOW_UI_LAYERS];
   video_windows_route_t route;
   video_windows_route_t *held;
   video_info_t info;
   unsigned layer;
   window_test_display(&monitors[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "DP-1");
   window_test_display(&monitors[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "HDMI-A-1");
   monitors[0].monitor = monitors[1].monitor = true;
   window_test_display(&displays[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "Built-in Screen");
   window_test_display(&displays[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "Screen-2");
   window_test_display(&displays[2], 3, VIDEO_WINDOW_CONNECTION_DIRECT,
         false, "HDMI");
   memset(&driver, 0, sizeof(driver));
   memset(&info, 0, sizeof(info));
   driver.init          = snapshot_init;
   driver.frame         = window_test_frame;
   driver.free          = snapshot_free;
   driver.viewport_info = redraw_viewport;
   driver.read_viewport = redraw_read_viewport;
   driver.ident         = "redraw";
   info.input_scale     = 1;
   info.rgb32           = true;
   window_test_begin();
   if (video_init_thread(&threaded, &data, &driver, info))
   {
      /* The main thread's frames go straight to the test driver, as
       * without the wrapper; window_test_redraw() installs it */
      video_st->thread_wrapper_active = false;
      /* An external monitor takes Game Screen 1 in a Presentation,
       * RetroArch staying on its panel; a redraw keeps the route */
      video_driver_publish_window_displays(displays, 3);
      window_test_run();
      CHECK(window_test_seen.display == 3);
      CHECK(!window_test_seen.monitors);
      window_test_redraw(threaded, data);
      CHECK(window_test_seen.display == 3);
      CHECK(window_test_seen.plan.main_mask == 2u);
      CHECK(window_test_seen.plan.separate_mask == 1u);
      CHECK(window_test_seen.window_screens[VIDEO_WINDOWS_PRESENTATION]
            == 1u);
      CHECK(window_test_seen.serial == video_st->windows.serial);

      /* With the UI, a keep and the logo routed: every UI layer is the
       * main window's, the rest as routed. The route the redraw holds. */
      held       = &video_st->windows_routes.slot[
            video_st->windows_routes.held - 1];
      route      = *held;
      memcpy(ui, video_st->windows_ui, sizeof(ui));
      held->ui   = both;
      held->keep = 1;
      held->logo = true;
      for (layer = 0; layer < VIDEO_WINDOW_UI_LAYERS; layer++)
         video_st->windows_ui[layer].window = VIDEO_WINDOWS_PRESENTATION;
      window_test_redraw(threaded, data);
      for (layer = 0; layer < VIDEO_WINDOW_UI_LAYERS; layer++)
      {
         CHECK(window_test_seen.ui[layer].window == 0);
         CHECK(!window_test_seen.ui[layer].wait);
      }
      CHECK(window_test_seen.window_ui[VIDEO_WINDOWS_PRESENTATION]
            == both);
      CHECK(window_test_seen.window_keep
            == 1u << VIDEO_WINDOWS_PRESENTATION);
      CHECK(window_test_seen.logo);
      CHECK(window_test_seen.serial == video_st->windows.serial);
      *held = route;
      memcpy(video_st->windows_ui, ui, sizeof(ui));

      /* Nowhere to go: still attached */
      displays[1].on = false;
      video_driver_publish_window_displays(displays, 2);
      window_test_run();
      window_test_redraw(threaded, data);
      CHECK(window_test_seen.display == 0);
      CHECK(window_test_seen.plan.main_mask == 3u);
      CHECK(window_test_seen.window_screens[1] == 0u);

      /* Desktop: a redraw takes the newest route handed over, never
       * the app thread's own copy */
      video_driver_publish_window_displays(monitors, 2);
      strlcpy(settings->arrays.video_screen_display[1], "HDMI-A-1",
            sizeof(settings->arrays.video_screen_display[1]));
      window_test_run();
      window_test_redraw(threaded, data);
      CHECK(window_test_seen.monitors);
      CHECK(window_test_seen.settings[1].monitor == 2);
      strlcpy(settings->arrays.video_screen_display[1], "DP-1",
            sizeof(settings->arrays.video_screen_display[1]));
      window_test_run();
      route = video_st->windows_route;
      video_st->windows_route.target[1] = 7;
      window_test_redraw(threaded, data);
      CHECK(window_test_seen.settings[1].monitor == 1);
      video_st->windows_route = route;
      settings->arrays.video_screen_display[1][0] = '\0';

      /* A redraw takes the values the last frame published, not those
       * the app thread is part way through resolving */
      window_test_run();
      window_test_redraw(threaded, data);
      {
         video_windows_frame_t seen = window_test_seen;
         video_screen_xr_t xr       = window_test_seen_xr;
         unsigned pos               = video_st->screens_resolved[1].window_pos;
         float x                    = settings->floats.video_screen_xr_x[1];
         video_st->screens_resolved[1].window_pos = VIDEO_POS_PACK(123, 45);
         strlcpy(video_st->screens_routed[1], VIDEO_WINDOW_DISPLAY_OFF,
               sizeof(video_st->screens_routed[1]));
         settings->floats.video_screen_xr_x[1] = x + 0.5f;
         window_test_redraw(threaded, data);
         CHECK(window_test_seen.settings[1].pos  == seen.settings[1].pos);
         CHECK(window_test_seen.settings[1].mode == seen.settings[1].mode);
         CHECK(window_test_seen_xr.x == xr.x);
         video_st->screens_resolved[1].window_pos = pos;
         settings->floats.video_screen_xr_x[1]    = x;
         window_test_run();
      }
      /* And the map: not views_frame as the app thread's next frame
       * writes it */
      window_test_redraw(threaded, data);
      {
         unsigned w = window_test_seen_views.views[1].width;
         video_st->views_frame.views[1].width = w + 1;
         window_test_redraw(threaded, data);
         CHECK(window_test_seen_views.views[1].width == w);
         video_st->views_frame.views[1].width = w;
      }

      video_driver_publish_window_displays(NULL, 0);
      window_test_run();
      threaded->free(data);
   }
   else
      CHECK(false);
   window_test_end();
#endif
}

static void hdr_window_slot(unsigned i, const char *name, unsigned mode,
      float paper_white_nits, float menu_nits)
{
   settings_t *settings = config_get_ptr();
   strlcpy(settings->arrays.video_hdr_display_name[i], name,
         sizeof(settings->arrays.video_hdr_display_name[i]));
   settings->uints.video_hdr_display_mode[i]              = mode;
   settings->floats.video_hdr_display_paper_white_nits[i] = paper_white_nits;
   settings->floats.video_hdr_display_menu_nits[i]        = menu_nits;
}

static bool hdr_values_are(const video_hdr_values_t *values, unsigned mode,
      float paper_white_nits, float menu_nits)
{
   return values->mode == mode
      && values->paper_white_nits == paper_white_nits
      && values->menu_nits == menu_nits;
}

typedef struct hdr_test_saved
{
   char names[2][VIDEO_WINDOW_DISPLAY_NAME_SIZE];
   float papers[2];
   float menus[2];
   float paper;
   float menu;
   unsigned modes[2];
   unsigned mode;
} hdr_test_saved_t;

/* Video > HDR at HDR10, 203 and 120 nits; it and slots 0 and 1 are put
 * back by hdr_test_end() */
static void hdr_test_begin(hdr_test_saved_t *saved)
{
   settings_t *settings = config_get_ptr();
   unsigned i;
   saved->mode  = settings->uints.video_hdr_mode;
   saved->paper = settings->floats.video_hdr_paper_white_nits;
   saved->menu  = settings->floats.video_hdr_menu_nits;
   for (i = 0; i < 2; i++)
   {
      strlcpy(saved->names[i], settings->arrays.video_hdr_display_name[i],
            sizeof(saved->names[i]));
      saved->modes[i]  = settings->uints.video_hdr_display_mode[i];
      saved->papers[i] =
         settings->floats.video_hdr_display_paper_white_nits[i];
      saved->menus[i]  = settings->floats.video_hdr_display_menu_nits[i];
   }
   settings->uints.video_hdr_mode              = 1;
   settings->floats.video_hdr_paper_white_nits = 203.0f;
   settings->floats.video_hdr_menu_nits        = 120.0f;
}

static void hdr_test_end(const hdr_test_saved_t *saved)
{
   settings_t *settings = config_get_ptr();
   unsigned i;
   settings->uints.video_hdr_mode              = saved->mode;
   settings->floats.video_hdr_paper_white_nits = saved->paper;
   settings->floats.video_hdr_menu_nits        = saved->menu;
   for (i = 0; i < 2; i++)
      hdr_window_slot(i, saved->names[i], saved->modes[i],
            saved->papers[i], saved->menus[i]);
}

/* Each window has its display's values, its slot's over Video > HDR's;
 * a window on no known display has Video > HDR's, never another
 * display's */
static void test_window_hdr_values(void)
{
#ifdef HAVE_THREADS
   static video_driver_t driver;
   const video_driver_t *threaded = NULL;
   void *data                     = NULL;
   video_info_t info;
#endif
   hdr_test_saved_t saved;
   video_window_display_t displays[2];
   video_windows_held_t held;
   settings_t *settings = config_get_ptr();
   unsigned w;
   hdr_test_begin(&saved);
   hdr_window_slot(0, "RA-B", VIDEO_HDR_DISPLAY_MODE_SCRGB, 400.0f, 0.0f);
   hdr_window_slot(1, "RA-A", VIDEO_HDR_DISPLAY_MODE_DEFAULT, 250.0f, 0.0f);
   window_test_display(&displays[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "RA-A");
   window_test_display(&displays[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "RA-B");
   displays[0].monitor = displays[1].monitor = true;
   window_test_begin();
   video_driver_publish_window_displays(displays, 2);
   strlcpy(settings->arrays.video_screen_display[1], "RA-B",
         sizeof(settings->arrays.video_screen_display[1]));
   window_test_run();
   CHECK(window_test_seen.settings[1].monitor == 2);
   CHECK(hdr_values_are(video_windows_hdr_values(&window_test_seen,
               window_test_seen.settings[1].monitor),
            2, 400.0f, 120.0f));
   strlcpy(settings->arrays.video_screen_display[1], "RA-A",
         sizeof(settings->arrays.video_screen_display[1]));
   window_test_run();
   CHECK(window_test_seen.settings[1].monitor == 1);
   CHECK(hdr_values_are(video_windows_hdr_values(&window_test_seen,
               window_test_seen.settings[1].monitor),
            1, 250.0f, 120.0f));
   /* Auto with saved bounds: the platform picks the monitor */
   settings->arrays.video_screen_display[1][0]    = '\0';
   settings->uints.video_screen_window_pos[1]     = VIDEO_POS_PACK(0, 0);
   settings->uints.video_screen_window_dims[1]    =
      VIDEO_SCALE_PACK(640, 480);
   settings->bools.video_screen_window_pos_set[1] = true;
   window_test_run();
   CHECK(window_test_seen.settings[1].monitor == 0);
   CHECK(hdr_values_are(video_windows_hdr_values(&window_test_seen,
               window_test_seen.settings[1].monitor),
            1, 203.0f, 120.0f));
   settings->bools.video_screen_window_pos_set[1] = false;
   settings->uints.video_screen_window_dims[1]    = 0;
   /* The display's mode Off */
   settings->uints.video_hdr_display_mode[0] = VIDEO_HDR_DISPLAY_MODE_OFF;
   strlcpy(settings->arrays.video_screen_display[1], "RA-B",
         sizeof(settings->arrays.video_screen_display[1]));
   window_test_run();
   CHECK(hdr_values_are(video_windows_hdr_values(&window_test_seen,
               window_test_seen.settings[1].monitor),
            0, 400.0f, 120.0f));
   settings->uints.video_hdr_display_mode[0] = VIDEO_HDR_DISPLAY_MODE_SCRGB;
   /* An override's paper white, as one loaded leaves it, reaches a
    * display that has none of its own */
   settings->floats.video_hdr_paper_white_nits           = 300.0f;
   settings->floats.video_hdr_display_paper_white_nits[1] = 0.0f;
   window_test_run();
   CHECK(hdr_values_are(video_windows_hdr_values(&window_test_seen,
               window_test_seen.settings[1].monitor),
            2, 400.0f, 120.0f));
   strlcpy(settings->arrays.video_screen_display[1], "RA-A",
         sizeof(settings->arrays.video_screen_display[1]));
   window_test_run();
   CHECK(hdr_values_are(video_windows_hdr_values(&window_test_seen,
               window_test_seen.settings[1].monitor),
            1, 300.0f, 120.0f));
   settings->floats.video_hdr_paper_white_nits           = 203.0f;
   settings->floats.video_hdr_display_paper_white_nits[1] = 250.0f;
   /* RA-B unplugged: Game Screen 2's window is on RA-A */
   video_driver_publish_window_displays(displays, 1);
   strlcpy(settings->arrays.video_screen_display[1], "RA-B",
         sizeof(settings->arrays.video_screen_display[1]));
   window_test_run();
   for (w = 0; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (window_test_seen.window_screens[w] & 2u)
         break;
   CHECK(w < RETRO_VIDEO_VIEWS_MAX);
   if (w < RETRO_VIDEO_VIEWS_MAX)
   {
      CHECK(window_test_seen.settings[w].monitor == 1);
      CHECK(hdr_values_are(video_windows_hdr_values(&window_test_seen,
               window_test_seen.settings[w].monitor),
               1, 250.0f, 120.0f));
   }
#ifdef HAVE_THREADS
   /* A redraw shows the values last laid out, and new ones once a
    * frame lays them out */
   memset(&driver, 0, sizeof(driver));
   memset(&info, 0, sizeof(info));
   driver.init          = snapshot_init;
   driver.frame         = window_test_frame;
   driver.free          = snapshot_free;
   driver.viewport_info = redraw_viewport;
   driver.read_viewport = redraw_read_viewport;
   driver.ident         = "redraw";
   info.input_scale     = 1;
   info.rgb32           = true;
   video_driver_publish_window_displays(displays, 2);
   window_test_run();
   CHECK(hdr_values_are(video_windows_hdr_values(&window_test_seen,
               window_test_seen.settings[1].monitor),
            2, 400.0f, 120.0f));
   if (video_init_thread(&threaded, &data, &driver, info))
   {
      video_state_get_ptr()->thread_wrapper_active = false;
      window_test_redraw(threaded, data);
      CHECK(window_test_seen.settings[1].monitor == 2);
      CHECK(hdr_values_are(video_windows_hdr_values(&window_test_seen,
               window_test_seen.settings[1].monitor),
               2, 400.0f, 120.0f));
      settings->floats.video_hdr_display_paper_white_nits[0] = 600.0f;
      window_test_redraw(threaded, data);
      CHECK(hdr_values_are(video_windows_hdr_values(&window_test_seen,
               window_test_seen.settings[1].monitor),
               2, 400.0f, 120.0f));
      window_test_run();
      CHECK(hdr_values_are(video_windows_hdr_values(&window_test_seen,
               window_test_seen.settings[1].monitor),
               2, 600.0f, 120.0f));
      window_test_redraw(threaded, data);
      CHECK(hdr_values_are(video_windows_hdr_values(&window_test_seen,
               window_test_seen.settings[1].monitor),
               2, 600.0f, 120.0f));
      threaded->free(data);
   }
   else
      CHECK(false);
#endif
   settings->arrays.video_screen_display[1][0] = '\0';
   video_driver_publish_window_displays(NULL, 0);
   window_test_run();
   window_test_end();

   /* Android: the Presentation on its display */
   window_test_display(&displays[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "Built-in Screen");
   window_test_display(&displays[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "Screen-2");
   hdr_window_slot(0, "Screen-2", VIDEO_HDR_DISPLAY_MODE_DEFAULT,
         500.0f, 0.0f);
   window_test_begin();
   video_driver_publish_window_displays(displays, 2);
   window_test_run();
   CHECK(window_test_seen.display == 2);
   CHECK(window_test_seen.settings[VIDEO_WINDOWS_PRESENTATION].monitor == 0);
   CHECK(hdr_values_are(
            video_windows_hdr_values(&window_test_seen,
               window_test_seen.display),
            1, 500.0f, 120.0f));
   /* The renderer's read: by the display it was made on, no monitor */
   memset(&held, 0, sizeof(held));
   held.display[VIDEO_WINDOWS_PRESENTATION] = window_test_seen.display;
   CHECK(hdr_values_are(video_windows_held_hdr_values(&window_test_seen,
               &held, VIDEO_WINDOWS_PRESENTATION), 1, 500.0f, 120.0f));
#ifdef HAVE_THREADS
   /* Placement keeps its route; a brightness edit alone still
    * publishes it for a redraw */
   if (video_init_thread(&threaded, &data, &driver, info))
   {
      video_state_get_ptr()->thread_wrapper_active = false;
      settings->floats.video_hdr_display_paper_white_nits[0] = 650.0f;
      window_test_run();
      window_test_redraw(threaded, data);
      CHECK(window_test_seen.display == 2);
      CHECK(hdr_values_are(
               video_windows_hdr_values(&window_test_seen,
                  window_test_seen.display),
               1, 650.0f, 120.0f));
      threaded->free(data);
   }
   else
      CHECK(false);
#endif
   video_driver_publish_window_displays(NULL, 0);
   window_test_run();
   window_test_end();

   hdr_test_end(&saved);
}

/* An Auto window stays on the monitor it was made on when its target
 * moves (the main window dragged onto that monitor, or another one
 * plugged in), and keeps that monitor's values */
static void test_window_hdr_sticky(void)
{
   hdr_test_saved_t saved;
   video_window_display_t displays[2];
   video_windows_held_t held;
   unsigned retire, create;
   hdr_test_begin(&saved);
   hdr_window_slot(0, "RA-A", VIDEO_HDR_DISPLAY_MODE_OFF, 250.0f, 0.0f);
   hdr_window_slot(1, "RA-B", VIDEO_HDR_DISPLAY_MODE_HDR10, 400.0f, 0.0f);
   window_test_display(&displays[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "RA-A");
   window_test_display(&displays[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "RA-B");
   displays[0].monitor = displays[1].monitor = true;
   window_test_begin();
   memset(&held, 0, sizeof(held));
   video_driver_publish_window_displays(displays, 2);
   window_test_run();
   video_windows_steps(&held, &window_test_seen, &retire, &create);
   CHECK(create == 2u);
   held.live |= create;
   CHECK(held.made[1].monitor == 2);
   CHECK(hdr_values_are(video_windows_held_hdr_values(&window_test_seen,
               &held, 1), 1, 400.0f, 120.0f));
   /* The main window dragged onto RA-B */
   displays[0].own = false;
   displays[1].own = true;
   video_driver_publish_window_displays(displays, 2);
   window_test_run();
   CHECK(window_test_seen.settings[1].monitor == 1);
   video_windows_steps(&held, &window_test_seen, &retire, &create);
   CHECK(!retire && !create);
   CHECK(held.made[1].monitor == 2);
   CHECK(hdr_values_are(video_windows_held_hdr_values(&window_test_seen,
               &held, 1), 1, 400.0f, 120.0f));
   /* RA-A alone, then RA-B plugged in */
   memset(&held, 0, sizeof(held));
   displays[0].own = true;
   displays[1].own = false;
   video_driver_publish_window_displays(displays, 1);
   window_test_run();
   video_windows_steps(&held, &window_test_seen, &retire, &create);
   CHECK(create == 2u);
   held.live |= create;
   CHECK(held.made[1].monitor == 1);
   CHECK(hdr_values_are(video_windows_held_hdr_values(&window_test_seen,
               &held, 1), 0, 250.0f, 120.0f));
   video_driver_publish_window_displays(displays, 2);
   window_test_run();
   CHECK(window_test_seen.settings[1].monitor == 2);
   video_windows_steps(&held, &window_test_seen, &retire, &create);
   CHECK(!retire && !create);
   CHECK(held.made[1].monitor == 1);
   CHECK(hdr_values_are(video_windows_held_hdr_values(&window_test_seen,
               &held, 1), 0, 250.0f, 120.0f));
   video_driver_publish_window_displays(NULL, 0);
   window_test_run();
   window_test_end();
   hdr_test_end(&saved);
}

/* By ordinal, whatever the list's order; Video > HDR's for 0, for an
 * ordinal not listed and for one past the list's limit */
static void test_window_hdr_ordinals(void)
{
   hdr_test_saved_t saved;
   video_window_display_t displays[2];
   hdr_test_begin(&saved);
   hdr_window_slot(0, "RA-B", VIDEO_HDR_DISPLAY_MODE_SCRGB, 400.0f, 0.0f);
   hdr_window_slot(1, "RA-A", VIDEO_HDR_DISPLAY_MODE_DEFAULT, 250.0f, 0.0f);
   window_test_display(&displays[0], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "RA-A");
   window_test_display(&displays[1], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "RA-B");
   displays[0].monitor = displays[1].monitor = true;
   window_test_begin();
   video_driver_publish_window_displays(displays, 2);
   window_test_run();
   CHECK(window_test_seen.settings[1].monitor == 1);
   CHECK(hdr_values_are(video_windows_hdr_values(&window_test_seen, 1),
            2, 400.0f, 120.0f));
   CHECK(hdr_values_are(video_windows_hdr_values(&window_test_seen, 2),
            1, 250.0f, 120.0f));
   CHECK(hdr_values_are(video_windows_hdr_values(&window_test_seen, 0),
            1, 203.0f, 120.0f));
   CHECK(hdr_values_are(video_windows_hdr_values(&window_test_seen, 3),
            1, 203.0f, 120.0f));
   CHECK(hdr_values_are(video_windows_hdr_values(&window_test_seen,
               VIDEO_WINDOW_DISPLAYS_MAX + 1), 1, 203.0f, 120.0f));
   video_driver_publish_window_displays(NULL, 0);
   window_test_run();
   window_test_end();
   hdr_test_end(&saved);
}

/* The display a window's values and HDR outcome go by: the
 * Presentation's, else the monitor it was made on, else none */
static void test_window_held_ordinal(void)
{
   static video_windows_frame_t frame;
   video_windows_held_t held;
   memset(&frame, 0, sizeof(frame));
   memset(&held, 0, sizeof(held));
   frame.display   = 2;
   held.display[1] = 2;
   CHECK(video_windows_held_ordinal(&frame, &held, 1) == 2);
   /* The Presentation's display wins over the monitor made on */
   held.display[1]      = 4;
   held.made_known      = 1u << 1;
   held.made[1].monitor = 3;
   CHECK(video_windows_held_ordinal(&frame, &held, 1) == 4);
   frame.display        = 0;
   CHECK(video_windows_held_ordinal(&frame, &held, 1) == 3);
   held.made_known = 0;
   CHECK(video_windows_held_ordinal(&frame, &held, 1) == 0);
}

/* Each output's HDR outcome reads back as stored; the main window's id
 * and ids past the last are not window channels */
static void test_hdr_outcome_channels(void)
{
   video_driver_set_hdr_main_outcome(0x123);
   CHECK(video_driver_hdr_main_outcome() == 0x123);
   video_driver_set_hdr_window_outcome(3, 0x45);
   CHECK(video_driver_hdr_window_outcome(3) == 0x45);
   video_driver_set_hdr_window_outcome(0, 0x67);
   video_driver_set_hdr_window_outcome(RETRO_VIDEO_VIEWS_MAX, 0x67);
   CHECK(video_driver_hdr_window_outcome(0) == 0);
   CHECK(video_driver_hdr_window_outcome(RETRO_VIDEO_VIEWS_MAX) == 0);
   CHECK(video_driver_hdr_main_outcome() == 0x123);
   video_driver_set_hdr_main_outcome(0);
   video_driver_set_hdr_window_outcome(3, 0);
}

#ifdef HAVE_THREADS
/* The ids a renderer makes for the frame it was just handed, stepping
 * its windows as gl2 and vulkan do */
static unsigned redraw_made(video_windows_held_t *held, const char *from)
{
   unsigned w, retire, create;
   video_windows_steps(held, window_test_handed ? &window_test_seen : NULL,
         &retire, &create);
   held->live &= ~retire;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (create & (1u << w))
      {
         held->live      |= 1u << w;
         held->display[w] = window_test_seen.display;
         fprintf(stderr, "redraw own moved: window %u made by the %s"
               " frame, Game Screen 2 on monitor %u\n", w, from,
               window_test_seen.settings[1].monitor);
      }
   return create;
}

static unsigned redraw_bits(unsigned bits)
{
   unsigned n = 0;
   for (; bits; bits &= bits - 1)
      n++;
   return n;
}
#endif

/* The main window dragged to the monitor an Auto window is on, under
 * the threaded wrapper: the window stays where it was made; after an
 * edit, redraws of the cached frame between the app thread's frames
 * make it again once, on the other monitor */
static void test_window_redraw_own_moved(void)
{
#ifdef HAVE_THREADS
   static video_driver_t driver;
   const video_driver_t *threaded = NULL;
   void *data                     = NULL;
   video_driver_state_t *video_st = video_state_get_ptr();
   video_window_display_t monitors[2];
   video_windows_held_t held;
   video_info_t info;
   unsigned i;
   unsigned made                  = 0;
   window_test_display(&monitors[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "DP-1");
   window_test_display(&monitors[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "HDMI-A-1");
   monitors[0].monitor = monitors[1].monitor = true;
   memset(&driver, 0, sizeof(driver));
   memset(&info, 0, sizeof(info));
   memset(&held, 0, sizeof(held));
   driver.init          = snapshot_init;
   driver.frame         = window_test_frame;
   driver.free          = snapshot_free;
   driver.viewport_info = redraw_viewport;
   driver.read_viewport = redraw_read_viewport;
   driver.ident         = "redraw";
   info.input_scale     = 1;
   info.rgb32           = true;
   window_test_begin();
   if (video_init_thread(&threaded, &data, &driver, info))
   {
      video_st->thread_wrapper_active = false;
      /* Game Screen 2 on Auto: the monitor RetroArch is not on */
      video_driver_publish_window_displays(monitors, 2);
      window_test_run();
      CHECK(redraw_bits(redraw_made(&held, "app")) == 1);
      CHECK(window_test_seen.settings[1].monitor == 2);
      window_test_redraw(threaded, data);
      CHECK(!redraw_made(&held, "redraw"));

      /* The main window dragged onto HDMI-A-1, as X11 republishes it */
      monitors[0].own = false;
      monitors[1].own = true;
      video_driver_publish_window_displays(monitors, 2);
      for (i = 0; i < 4; i++)
      {
         window_test_redraw(threaded, data);
         made += redraw_bits(redraw_made(&held, "redraw"));
         window_test_run();
         made += redraw_bits(redraw_made(&held, "app"));
      }
      fprintf(stderr, "redraw own moved, no edit: %u remake(s)\n", made);
      CHECK(made == 0);
      CHECK(window_test_seen.settings[1].monitor == 1);
      video_driver_edit_window(1);
      for (i = 0; i < 4; i++)
      {
         window_test_redraw(threaded, data);
         made += redraw_bits(redraw_made(&held, "redraw"));
         window_test_run();
         made += redraw_bits(redraw_made(&held, "app"));
      }
      fprintf(stderr, "redraw own moved: %u remake(s)\n", made);
      CHECK(made == 1);
      CHECK(window_test_seen.settings[1].monitor == 1);

      video_driver_publish_window_displays(NULL, 0);
      window_test_run();
      threaded->free(data);
   }
   else
      CHECK(false);
   window_test_end();
#endif
}

/* An edit between the app thread's frames: a redraw's route is from
 * before it, so the edit waits for the frame laid out with it */
static void test_window_redraw_edit(void)
{
#ifdef HAVE_THREADS
   static video_driver_t driver;
   const video_driver_t *threaded = NULL;
   void *data                     = NULL;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   video_window_display_t monitors[2];
   video_windows_held_t held;
   video_info_t info;
   unsigned edit;
   window_test_display(&monitors[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "DP-1");
   window_test_display(&monitors[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "HDMI-A-1");
   monitors[0].monitor = monitors[1].monitor = true;
   memset(&driver, 0, sizeof(driver));
   memset(&info, 0, sizeof(info));
   memset(&held, 0, sizeof(held));
   driver.init          = snapshot_init;
   driver.frame         = window_test_frame;
   driver.free          = snapshot_free;
   driver.viewport_info = redraw_viewport;
   driver.read_viewport = redraw_read_viewport;
   driver.ident         = "redraw";
   info.input_scale     = 1;
   info.rgb32           = true;
   window_test_begin();
   if (video_init_thread(&threaded, &data, &driver, info))
   {
      video_st->thread_wrapper_active = false;
      strlcpy(settings->arrays.video_screen_display[1], "DP-1",
            sizeof(settings->arrays.video_screen_display[1]));
      video_driver_publish_window_displays(monitors, 2);
      window_test_run();
      CHECK(redraw_bits(redraw_made(&held, "app")) == 1);
      CHECK(window_test_seen.settings[1].monitor == 1);

      /* To Auto, the other monitor: only the app thread's frame knows */
      settings->arrays.video_screen_display[1][0] = '\0';
      video_driver_edit_window(1);
      edit = held.made[1].edit;
      window_test_redraw(threaded, data);
      CHECK(!redraw_made(&held, "redraw"));
      CHECK(!held.update);
      CHECK(held.made[1].edit == edit);
      window_test_run();
      CHECK(window_test_seen.settings[1].monitor == 2);
      CHECK(redraw_bits(redraw_made(&held, "app")) == 1);
      CHECK(held.made[1].monitor == 2);

      /* A placement edit: update() from that frame too, not the redraw */
      strlcpy(settings->arrays.video_screen_display[1], "HDMI-A-1",
            sizeof(settings->arrays.video_screen_display[1]));
      video_driver_edit_window(1);
      window_test_run();
      CHECK(!redraw_made(&held, "app"));
      settings->uints.video_screen_window_pos[1]     = VIDEO_POS_PACK(10, 20);
      settings->bools.video_screen_window_pos_set[1] = true;
      video_driver_edit_window(1);
      window_test_redraw(threaded, data);
      CHECK(!redraw_made(&held, "redraw"));
      CHECK(!held.update);
      window_test_run();
      CHECK(!redraw_made(&held, "app"));
      CHECK(held.update == 2u);
      CHECK(held.made[1].pos == VIDEO_POS_PACK(10, 20));

      /* Only the frame with the edit can reopen the window. */
      video_driver_close_windows(&window_test_seen,
            window_test_seen.window_screens[1]);
      held.closed_edit[1] = window_test_seen.settings[1].edit;
      held.closed         = 2u;
      held.live           = 0u;
      window_test_run();
      CHECK(!redraw_made(&held, "app"));
      settings->arrays.video_screen_display[1][0] = '\0';
      settings->uints.video_screen_window_pos[1]     = 0;
      settings->bools.video_screen_window_pos_set[1] = false;
      video_driver_edit_window(1);
      window_test_redraw(threaded, data);
      CHECK(!redraw_made(&held, "redraw"));
      CHECK(held.made[1].monitor == 2);
      monitors[0].own = false;
      monitors[1].own = true;
      video_driver_publish_window_displays(monitors, 2);
      window_test_run();
      CHECK(window_test_seen.settings[1].monitor == 1);
      CHECK(redraw_bits(redraw_made(&held, "app")) == 1);
      CHECK(held.made[1].monitor == 1);

      video_driver_publish_window_displays(NULL, 0);
      window_test_run();
      threaded->free(data);
   }
   else
      CHECK(false);
   window_test_end();
#endif
}

/* A redraw lays out with the masks the last frame left */
static void test_screens_redraw_masks(void)
{
#ifdef HAVE_THREADS
   static video_driver_t driver;
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   const video_driver_t *threaded = NULL;
   void *data                     = NULL;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   video_info_t info;
   memset(&driver, 0, sizeof(driver));
   memset(&info, 0, sizeof(info));
   driver.init          = snapshot_init;
   driver.frame         = window_test_frame;
   driver.free          = snapshot_free;
   driver.viewport_info = redraw_viewport;
   driver.read_viewport = redraw_read_viewport;
   driver.ident         = "redraw";
   info.input_scale     = 1;
   info.rgb32           = true;
   screens_test_core();
   window_test_begin();
   /* In the main window, unless left out */
   strlcpy(settings->arrays.video_screen_display[1],
         VIDEO_WINDOW_DISPLAY_MAIN,
         sizeof(settings->arrays.video_screen_display[1]));
   screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_HIDDEN,
         RETRO_VIDEO_SCREEN_STATE_ACTIVE);
   CHECK(video_driver_set_views(&map));
   if (video_init_thread(&threaded, &data, &driver, info))
   {
      video_st->thread_wrapper_active = false;
      window_test_run();
      CHECK(window_test_seen_placed == 1);
      window_test_seen_placed        = 0;
      window_test_seen_views.left_out = 0;
      window_test_redraw(threaded, data);
      CHECK(window_test_seen_placed == 1);
      CHECK(window_test_seen_views.left_out == 0x2u);
      threaded->free(data);
   }
   else
      CHECK(false);
   settings->arrays.video_screen_display[1][0] = '\0';
   window_test_end();
   screens_test_core_done();
#endif
}

/* A redraw draws the inset where the frame did */
static void test_screens_redraw_inset(void)
{
#ifdef HAVE_THREADS
   static video_driver_t driver;
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   static video_views_layout_t drawn;
   struct retro_video_views map;
   const video_driver_t *threaded = NULL;
   void *data                     = NULL;
   video_driver_state_t *video_st = video_state_get_ptr();
   video_info_t info;
   memset(&driver, 0, sizeof(driver));
   memset(&info, 0, sizeof(info));
   driver.init          = snapshot_init;
   driver.frame         = window_test_frame;
   driver.free          = snapshot_free;
   driver.viewport_info = redraw_viewport;
   driver.read_viewport = redraw_read_viewport;
   driver.ident         = "redraw";
   info.input_scale     = 1;
   info.rgb32           = true;
   screens_test_core();
   window_test_begin();
   screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_OVER,
         RETRO_VIDEO_SCREEN_STATE_ACTIVE);
   screens[1].size = 0.0f;
   CHECK(video_driver_set_views(&map));
   if (video_init_thread(&threaded, &data, &driver, info))
   {
      video_st->thread_wrapper_active = false;
      window_test_run();
      CHECK(screens_test_inset());
      drawn = window_test_seen_layout;
      memset(&window_test_seen_layout, 0, sizeof(window_test_seen_layout));
      window_test_redraw(threaded, data);
      CHECK(screens_test_inset());
      CHECK(!memcmp(window_test_seen_layout.placements, drawn.placements,
            2 * sizeof(drawn.placements[0])));
      /* Again, the main thread part way through arranging the map */
      video_st->views_core.over = 0;
      video_st->views_core.base = 0;
      memset(video_st->views_core.size, 0,
            sizeof(video_st->views_core.size));
      memset(&window_test_seen_layout, 0, sizeof(window_test_seen_layout));
      window_test_redraw(threaded, data);
      CHECK(screens_test_inset());
      CHECK(!memcmp(window_test_seen_layout.placements, drawn.placements,
            2 * sizeof(drawn.placements[0])));
      threaded->free(data);
   }
   else
      CHECK(false);
   window_test_end();
   screens_test_core_done();
#endif
}

/* Each layout setting, global or the core's own, in the frame's
 * settings or its map */
static void test_layout_reaches_frame(void)
{
   static video_frame_info_t info;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   const unsigned all             =
      VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_COUNT) - 1;
   video_layout_values_t values, defaults;
   unsigned i;
   load_fixture("");
   screens_test_core();
   window_test_begin();
   settings->bools.video_windows_enable = false;
   screens_layout_values(&values);
   for (i = 0; i < 2; i++)
   {
      video_st->screen_prefs.in_use = i != 0;
      video_driver_screen_layout_set(NULL, all, NULL);
      video_driver_screen_layout_get(NULL, &defaults);
      window_test_run();
      CHECK(window_test_settings.screen_layout == defaults.layout);
      CHECK(window_test_settings.ratio == defaults.ratio);
      CHECK(window_test_settings.gap == defaults.gap);
      CHECK(window_test_settings.small_position == defaults.small_position);
      CHECK(window_test_settings.small_size == defaults.small_size);
      CHECK(window_test_seen_views.place == 0x21u);
      CHECK(!window_test_seen_views.swap);
      video_st->screen_prefs.in_use = i != 0;
      video_driver_screen_layout_set(NULL, all, &values);
      window_test_run();
      CHECK(window_test_settings.screen_layout == values.layout);
      CHECK(window_test_settings.ratio == values.ratio);
      CHECK(window_test_settings.gap == values.gap);
      CHECK(window_test_settings.small_position == values.small_position);
      CHECK(window_test_settings.small_size == values.small_size);
      CHECK(window_test_seen_views.swap == 0x12u);
      /* A frame built without views carries them too */
      memset(&info, 0, sizeof(info));
      video_driver_build_info(&info);
      CHECK(info.views_settings.screen_layout == values.layout);
      CHECK(info.views_settings.ratio == values.ratio);
      /* The core's own differ from the global ones next */
      video_st->screen_prefs.in_use = false;
      video_driver_screen_layout_set(NULL, all, NULL);
   }
   window_test_end();
   screens_test_core_done();
   load_fixture("");
}

/* Which of the two views @layout puts first, top or left; 2 when it does
 * not draw both */
static unsigned screens_layout_first(const video_views_layout_t *layout)
{
   const video_views_placement_t *a = &layout->placements[0];
   const video_views_placement_t *b = &layout->placements[1];
   if (layout->num_placements != 2 || a->view == b->view)
      return 2;
   if (VIDEO_POS_Y(a->dst.pos) == VIDEO_POS_Y(b->dst.pos))
      return VIDEO_POS_X(a->dst.pos) < VIDEO_POS_X(b->dst.pos)
         ? a->view : b->view;
   return VIDEO_POS_Y(a->dst.pos) < VIDEO_POS_Y(b->dst.pos)
      ? a->view : b->view;
}

/* As the runloop redraws a paused core under the menu */
static void window_test_paused(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   video_st->frame_repeat         = true;
   window_test_run();
   video_st->frame_repeat         = false;
}

/* Swap Screens is in the next frame shown, whether the core draws one,
 * repeats its last or is paused: in the main window's layout, a separate
 * window's and a redraw's. The same value again lays nothing out. */
static void test_layout_swap_at_once(void)
{
   static void (*const shows[])(void) = {
      window_test_run, window_test_repeat, window_test_paused };
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   const unsigned swap            =
      VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_SWAP);
   const unsigned dims            = VIDEO_SCALE_PACK(640, 480);
   video_layout_values_t values;
   unsigned i;
   load_fixture("");
   screens_test_core();
   window_test_begin();
   memset(&values, 0, sizeof(values));
   /* Each way of showing a frame, with the global setting and the core's */
   for (i = 0; i < 2 * ARRAY_SIZE(shows); i++)
   {
      void (*show)(void) = shows[i / 2];
      const video_views_layout_t *window;
      unsigned gen, windows_gen, on;
      settings->bools.video_windows_enable = false;
      video_st->screen_prefs.in_use        = (i & 1) != 0;
      video_driver_screen_layout_set(NULL, swap, NULL);
      window_test_run();
      CHECK(screens_layout_first(&window_test_seen_layout) == 0);
      for (on = 1; on < 3; on++)
      {
         values.swap = on == 1;
         gen         = video_st->views_core_gen;
         video_st->screen_prefs.in_use = (i & 1) != 0;
         video_driver_screen_layout_set(NULL, swap, &values);
         show();
         CHECK(video_st->views_core_gen != gen);
         CHECK(screens_layout_first(&window_test_seen_layout)
               == (values.swap ? 1u : 0u));
         CHECK(window_test_seen_views.swap == (values.swap ? 0x12u : 0u));
#ifdef HAVE_THREADS
         CHECK(video_st->views_published.core.swap
               == video_st->views_core.swap);
         CHECK(video_st->views_published.core_gen
               == video_st->views_core_gen);
#endif
         /* The value it has */
         gen         = video_st->views_core_gen;
         video_st->views_layout.areas[1].dims = VIDEO_SCALE_PACK(7, 7);
         video_st->screen_prefs.in_use = (i & 1) != 0;
         video_driver_screen_layout_set(NULL, swap, &values);
         show();
         CHECK(video_st->views_core_gen == gen);
         CHECK(video_st->views_layout.areas[1].dims
               == VIDEO_SCALE_PACK(7, 7));
      }

      /* Both screens in screen 2's window */
      settings->bools.video_windows_enable = true;
      window_test_run();
      CHECK(window_test_seen.plan.separate_mask == 2u);
      window      = video_driver_window_layout_lent(&window_test_seen,
            &window_test_settings, 1, 0x3u, dims);
      CHECK(window && screens_layout_first(window) == 0);
      windows_gen = window_test_seen.core_gen;
      values.swap = true;
      video_st->screen_prefs.in_use = (i & 1) != 0;
      video_driver_screen_layout_set(NULL, swap, &values);
      show();
      CHECK(window_test_seen.core_gen != windows_gen);
      window      = video_driver_window_layout_lent(&window_test_seen,
            &window_test_settings, 1, 0x3u, dims);
      CHECK(window && screens_layout_first(window) == 1);
      windows_gen = window_test_seen.core_gen;
      show();
      CHECK(window_test_seen.core_gen == windows_gen);
      video_st->screen_prefs.in_use = false;
      video_driver_screen_layout_set(NULL, swap, NULL);
   }
   video_driver_publish_window_layout(1, 0, 0, NULL, NULL, 0, 0);
   window_test_end();
   screens_test_core_done();
}

/* A redraw on the video thread has the swap of the last frame */
static void test_layout_swap_redraw(void)
{
#ifdef HAVE_THREADS
   static video_driver_t driver;
   const video_driver_t *threaded = NULL;
   void *data                     = NULL;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   video_layout_values_t values;
   video_info_t info;
   memset(&driver, 0, sizeof(driver));
   memset(&info, 0, sizeof(info));
   driver.init          = snapshot_init;
   driver.frame         = window_test_frame;
   driver.free          = snapshot_free;
   driver.viewport_info = redraw_viewport;
   driver.read_viewport = redraw_read_viewport;
   driver.ident         = "redraw";
   info.input_scale     = 1;
   info.rgb32           = true;
   screens_test_core();
   window_test_begin();
   strlcpy(settings->arrays.video_screen_display[1],
         VIDEO_WINDOW_DISPLAY_MAIN,
         sizeof(settings->arrays.video_screen_display[1]));
   if (video_init_thread(&threaded, &data, &driver, info))
   {
      video_st->thread_wrapper_active = false;
      window_test_run();
      CHECK(screens_layout_first(&window_test_seen_layout) == 0);
      memset(&values, 0, sizeof(values));
      values.swap = true;
      video_driver_screen_layout_set(NULL,
            VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_SWAP), &values);
      window_test_paused();
      memset(&window_test_seen_layout, 0, sizeof(window_test_seen_layout));
      window_test_redraw(threaded, data);
      CHECK(screens_layout_first(&window_test_seen_layout) == 1);
      /* Screen 2 in a window of its own, which shows screen 1 */
      settings->arrays.video_screen_display[1][0] = '\0';
      window_test_run();
      window_test_redraw(threaded, data);
      CHECK(window_test_seen.window_screens[1] == 1u);
      CHECK(window_test_seen.window_places[1] == 2u);
      CHECK(window_test_seen_layout.num_placements == 1);
      CHECK(window_test_seen_layout.placements[0].view == 1);
      threaded->free(data);
   }
   else
      CHECK(false);
   settings->arrays.video_screen_display[1][0] = '\0';
   window_test_end();
   screens_test_core_done();
#endif
}

/* As window_test_paused(), with the menu open */
static void window_test_menu_up(void)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   uint16_t flags             = menu_st->flags;
   menu_st->flags            |= MENU_ST_FLAG_ALIVE;
   window_test_paused();
   menu_st->flags             = flags;
}

static void swap_test_set(bool on)
{
   video_layout_values_t values;
   memset(&values, 0, sizeof(values));
   values.swap = on;
   video_driver_screen_layout_set(NULL,
         VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_SWAP), &values);
}

/* Two monitors, "DP-1" and "DP-2", RetroArch on the one of number @own;
 * 2 marks neither */
static void layout_display_list_pending(unsigned own, bool pending)
{
   video_window_display_t displays[2];
   window_test_display(&displays[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         own == 0, "DP-1");
   window_test_display(&displays[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         own == 1, "DP-2");
   displays[0].monitor = displays[1].monitor = true;
   if (pending)
      video_driver_publish_window_displays_pending(displays, 2);
   else
      video_driver_publish_window_displays(displays, 2);
}

static void layout_display_list(unsigned own)
{
   layout_display_list_pending(own, false);
}

/* window_test_views() of a core with a store, in the main window alone,
 * drawn by a driver without HDR; no display known yet */
static void layout_display_begin(void)
{
   load_fixture("");
   screens_test_kept_count = window_test_displays(screens_test_kept,
         VIDEO_WINDOW_DISPLAYS_MAX);
   video_driver_publish_window_displays(NULL, 0);
   screens_test_core();
   window_test_begin();
   config_get_ptr()->bools.video_windows_enable = false;
   CHECK(video_state_get_ptr()->screen_prefs.in_use);
   /* As video_driver_init_internal() */
   retro_atomic_store_release_int(&video_state_get_ptr()->hdr_main_read, 0);
   video_driver_hdr_main_adopt();
}

static void layout_display_end(void)
{
   screens_test_monitors_done();
   window_test_end();
   screens_test_core_done();
   load_fixture("");
}

/* A frame as the runloop makes it: after the poll */
static void layout_display_frame(void)
{
   CHECK(!video_driver_hdr_main_poll());
   window_test_run();
}

static void layout_display_set(const char *display, unsigned layout)
{
   video_layout_values_t values;
   memset(&values, 0, sizeof(values));
   values.layout = layout;
   video_driver_screen_layout_set(display,
         VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_LAYOUT), &values);
}

/* The last frame was laid out as @layout: Hybrid alone draws one of two
 * screens twice */
static bool layout_display_shows(unsigned layout)
{
   return window_test_settings.screen_layout == layout
      && window_test_seen_layout.num_placements
         == (layout == VIDEO_SCREEN_LAYOUT_HYBRID ? 3u : 2u);
}

/* RetroArch's display is followed without HDR and without windows, and
 * stays the last one known while none is marked or listed */
static void test_main_display_key(void)
{
   layout_display_begin();
   CHECK(!*video_driver_main_display_key());
   layout_display_list(0);
   layout_display_frame();
   CHECK(string_is_equal(video_driver_main_display_key(), "DP-1"));
   layout_display_list(1);
   layout_display_frame();
   CHECK(string_is_equal(video_driver_main_display_key(), "DP-2"));
   layout_display_list(2);
   layout_display_frame();
   CHECK(string_is_equal(video_driver_main_display_key(), "DP-2"));
   video_driver_publish_window_displays(NULL, 0);
   layout_display_frame();
   CHECK(string_is_equal(video_driver_main_display_key(), "DP-2"));
   CHECK(!retro_atomic_load_acquire_int(
            &video_state_get_ptr()->hdr_main_read));
   layout_display_end();
}

/* The main window has the layout of the display it is on, the default
 * where that has none, from the first frame after the list changes */
static void test_layout_display_main(void)
{
   static video_frame_info_t info;
   unsigned count;
   layout_display_begin();
   layout_display_set(NULL, VIDEO_SCREEN_LAYOUT_VERTICAL);
   layout_display_set("DP-1", VIDEO_SCREEN_LAYOUT_HYBRID);
   layout_display_list(0);
   layout_display_frame();
   CHECK(layout_display_shows(VIDEO_SCREEN_LAYOUT_HYBRID));
   /* Swap stays the default's */
   CHECK(!window_test_settings.swap_screens);
   swap_test_set(true);
   layout_display_frame();
   CHECK(layout_display_shows(VIDEO_SCREEN_LAYOUT_HYBRID));
   CHECK(window_test_settings.swap_screens);
   /* A frame built without views has it too */
   memset(&info, 0, sizeof(info));
   video_driver_build_info(&info);
   CHECK(info.views_settings.screen_layout == VIDEO_SCREEN_LAYOUT_HYBRID);
   layout_display_list(1);
   layout_display_frame();
   CHECK(layout_display_shows(VIDEO_SCREEN_LAYOUT_VERTICAL));
   /* A menu row takes the list before the runloop's poll does */
   layout_display_frame();
   layout_display_list(0);
   video_driver_borrow_window_displays(&count);
   window_test_run();
   layout_display_frame();
   CHECK(layout_display_shows(VIDEO_SCREEN_LAYOUT_HYBRID));
   /* An edit is in the next frame */
   layout_display_set("DP-1", VIDEO_SCREEN_LAYOUT_HORIZONTAL);
   layout_display_frame();
   CHECK(layout_display_shows(VIDEO_SCREEN_LAYOUT_HORIZONTAL));
   video_driver_screen_layout_clear("DP-1");
   layout_display_frame();
   CHECK(layout_display_shows(VIDEO_SCREEN_LAYOUT_VERTICAL));
   layout_display_end();
}

/* A list that marks no display as RetroArch's, or has none, keeps the
 * layout; one never known gives the default */
static void test_layout_display_remembered(void)
{
   layout_display_begin();
   layout_display_set(NULL, VIDEO_SCREEN_LAYOUT_VERTICAL);
   layout_display_set("DP-1", VIDEO_SCREEN_LAYOUT_HYBRID);
   layout_display_frame();
   CHECK(layout_display_shows(VIDEO_SCREEN_LAYOUT_VERTICAL));
   layout_display_list(2);
   layout_display_frame();
   CHECK(layout_display_shows(VIDEO_SCREEN_LAYOUT_VERTICAL));
   layout_display_list(0);
   layout_display_frame();
   CHECK(layout_display_shows(VIDEO_SCREEN_LAYOUT_HYBRID));
   layout_display_list(2);
   layout_display_frame();
   CHECK(layout_display_shows(VIDEO_SCREEN_LAYOUT_HYBRID));
   video_driver_publish_window_displays(NULL, 0);
   layout_display_frame();
   CHECK(layout_display_shows(VIDEO_SCREEN_LAYOUT_HYBRID));
   layout_display_end();
}

/* A pending list only guesses RetroArch's display: the one known stays,
 * and its layout, until the list that is final */
static void test_layout_display_pending(void)
{
   unsigned i;
   layout_display_begin();
   layout_display_set(NULL, VIDEO_SCREEN_LAYOUT_VERTICAL);
   layout_display_set("DP-1", VIDEO_SCREEN_LAYOUT_HYBRID);
   layout_display_list(0);
   layout_display_frame();
   CHECK(layout_display_shows(VIDEO_SCREEN_LAYOUT_HYBRID));
   layout_display_list_pending(1, true);
   for (i = 0; i < 2; i++)
   {
      layout_display_frame();
      CHECK(string_is_equal(video_driver_main_display_key(), "DP-1"));
      CHECK(layout_display_shows(VIDEO_SCREEN_LAYOUT_HYBRID));
   }
   layout_display_list(1);
   layout_display_frame();
   CHECK(string_is_equal(video_driver_main_display_key(), "DP-2"));
   CHECK(layout_display_shows(VIDEO_SCREEN_LAYOUT_VERTICAL));
   layout_display_end();
}

/* A display's first edit copies the default, global values included, and
 * neither changes with the other after it */
static void test_layout_display_edit(void)
{
   const unsigned swap         =
      VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_SWAP);
   const unsigned gap          =
      VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_GAP);
   video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   video_layout_values_t first, later, want, got;
   layout_display_begin();
   screens_layout_values(&first);
   first.swap = false;
   video_driver_screen_layout_set(NULL, ~gap, &first);
   config_get_ptr()->uints.video_screen_gap = first.gap;
   CHECK(!video_driver_screen_layout_get("DP-2", &got));
   CHECK(screens_layout_is(&got, &first));

   /* Nothing to reset, and Swap is no display's: neither gives it a
    * layout of its own */
   prefs->layouts.dirty = false;
   video_driver_screen_layout_set("DP-2", gap, NULL);
   later      = first;
   later.swap = true;
   video_driver_screen_layout_set("DP-2", swap, &later);
   CHECK(!video_driver_screen_layout_get("DP-2", &got));
   CHECK(screens_layout_is(&got, &first));
   CHECK(!prefs->layouts.dirty);

   layout_display_set("DP-2", VIDEO_SCREEN_LAYOUT_SINGLE);
   want        = first;
   want.layout = VIDEO_SCREEN_LAYOUT_SINGLE;
   CHECK(video_driver_screen_layout_get("DP-2", &got));
   CHECK(screens_layout_is(&got, &want));
   CHECK(prefs->layouts.dirty);
   CHECK(!video_driver_screen_layout_get(NULL, &got));
   CHECK(screens_layout_is(&got, &first));
   CHECK(!video_driver_screen_layout_get("", &got));
   CHECK(!video_driver_screen_layout_get("DP-1", &got));
   CHECK(screens_layout_is(&got, &first));
   video_driver_screen_layout_set("DP-2", swap, &later);
   CHECK(video_driver_screen_layout_get("DP-2", &got));
   CHECK(screens_layout_is(&got, &want));

   /* The default changes: its own stay, but for Swap */
   later.layout         = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
   later.ratio          = 4.0f;
   later.gap            = 30;
   later.small_position = VIDEO_SMALL_POSITION_ABOVE;
   later.small_size     = 80;
   video_driver_screen_layout_set(NULL, ~0u, &later);
   want.swap = true;
   CHECK(video_driver_screen_layout_get("DP-2", &got));
   CHECK(screens_layout_is(&got, &want));
   /* Start: the default's value as it is now */
   video_driver_screen_layout_set("DP-2", gap, NULL);
   want.gap  = later.gap;
   CHECK(video_driver_screen_layout_get("DP-2", &got));
   CHECK(screens_layout_is(&got, &want));
   CHECK(!video_driver_screen_layout_get(NULL, &got));
   CHECK(screens_layout_is(&got, &later));

   video_driver_screen_layout_clear("DP-2");
   CHECK(!video_driver_screen_layout_get("DP-2", &got));
   CHECK(screens_layout_is(&got, &later));
   CHECK(!*prefs->layouts.display[0].name);
   layout_display_end();
}

/* A ninth display takes the slot of one that is not connected, with
 * nothing of its layout; with all eight connected its edit changes
 * nothing, the default's included */
static void test_layout_display_no_slot(void)
{
   static video_layout_set_t before;
   video_layout_set_t *set = &video_state_get_ptr()->screen_prefs.layouts;
   settings_t *settings    = config_get_ptr();
   video_window_display_t displays[VIDEO_WINDOW_DISPLAYS_MAX];
   video_layout_values_t values, got;
   char name[16];
   unsigned i;
   layout_display_begin();
   layout_display_set(NULL, VIDEO_SCREEN_LAYOUT_HORIZONTAL);
   screens_layout_values(&values);
   for (i = 0; i < VIDEO_WINDOW_DISPLAYS_MAX; i++)
   {
      snprintf(name, sizeof(name), "D%u", i + 1);
      window_test_display(&displays[i], i + 1,
            VIDEO_WINDOW_CONNECTION_UNKNOWN, !i, name);
      video_driver_screen_layout_set(name, ~0u, &values);
      CHECK(video_driver_screen_layout_get(name, &got));
   }
   video_driver_publish_window_displays(displays, VIDEO_WINDOW_DISPLAYS_MAX);
   memcpy(&before, set, sizeof(before));
   layout_display_set("D9", VIDEO_SCREEN_LAYOUT_SINGLE);
   video_driver_screen_layout_set("D9", ~0u, NULL);
   video_driver_screen_layout_clear("D9");
   video_driver_screen_layout_clear("");
   video_driver_screen_layout_clear(NULL);
   CHECK(!memcmp(&before, set, sizeof(before)));
   CHECK(!video_driver_screen_layout_get("D9", &got));
   CHECK(got.layout == VIDEO_SCREEN_LAYOUT_HORIZONTAL);

   /* "D3" is unplugged for it */
   strlcpy(displays[2].name, "D9", sizeof(displays[2].name));
   video_driver_publish_window_displays(displays, VIDEO_WINDOW_DISPLAYS_MAX);
   values.gap = 3;
   video_driver_screen_layout_set("D9",
         VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_GAP), &values);
   video_driver_screen_layout_get(NULL, &values);
   values.gap = 3;
   CHECK(video_driver_screen_layout_get("D9", &got));
   CHECK(screens_layout_is(&got, &values));
   CHECK(string_is_equal(set->display[2].name, "D9"));
   CHECK(!video_driver_screen_layout_get("D3", &got));
   /* The same values under another name are a change to save */
   video_driver_screen_layout_set("D9", ~0u, NULL);
   set->dirty = false;
   strlcpy(displays[2].name, "D10", sizeof(displays[2].name));
   video_driver_publish_window_displays(displays, VIDEO_WINDOW_DISPLAYS_MAX);
   layout_display_set("D10", VIDEO_SCREEN_LAYOUT_HORIZONTAL);
   CHECK(set->dirty);
   CHECK(string_is_equal(set->display[2].name, "D10"));
   for (i = 0; i < VIDEO_LAYOUT_DISPLAYS_MAX; i++)
      if (i != 2)
         CHECK(!memcmp(&before.display[i], &set->display[i],
                  sizeof(before.display[i])));

   /* With no store in use a display has none either, and the global
    * settings are not its */
   screens_test_core();
   settings->flags &= ~SETTINGS_FLG_MODIFIED;
   layout_display_set("D9", VIDEO_SCREEN_LAYOUT_SINGLE);
   video_driver_screen_layout_clear("D9");
   CHECK(!video_driver_screen_layout_get("D9", &got));
   CHECK(got.layout == VIDEO_SCREEN_LAYOUT_VERTICAL);
   CHECK(!*set->display[0].name && !set->set && !set->dirty);
   CHECK(!(settings->flags & SETTINGS_FLG_MODIFIED));
   layout_display_end();
}

/* A headset and a session have the default, from their first frame on and
 * no longer than they last */
static void test_layout_display_headset_session(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
#ifdef HAVE_OPENXR
   unsigned state                 = VIDEO_XR_HEADSET_PRESENTING;
   video_xr_host_t host;
#endif
   layout_display_begin();
   layout_display_set(NULL, VIDEO_SCREEN_LAYOUT_HORIZONTAL);
   layout_display_set("DP-1", VIDEO_SCREEN_LAYOUT_HYBRID);
   layout_display_list(0);
   layout_display_frame();
   CHECK(layout_display_shows(VIDEO_SCREEN_LAYOUT_HYBRID));
   /* As the merged map of two consoles, a screen each */
   video_st->views.num_units = 2;
   video_st->views.unit[1]   = 1;
   video_st->views_gen++;
   layout_display_frame();
   CHECK(window_test_seen_views.num_units == 2);
   CHECK(layout_display_shows(VIDEO_SCREEN_LAYOUT_HORIZONTAL));
   window_test_paused();
   CHECK(layout_display_shows(VIDEO_SCREEN_LAYOUT_HORIZONTAL));
   window_test_views();
   layout_display_frame();
   CHECK(layout_display_shows(VIDEO_SCREEN_LAYOUT_HYBRID));
#ifdef HAVE_OPENXR
   memset(&host, 0, sizeof(host));
   host.state = menu_test_headset_state;
   host.user  = &state;
   video_driver_set_xr_host(&host);
   layout_display_frame();
   CHECK(layout_display_shows(VIDEO_SCREEN_LAYOUT_HYBRID));
   state     |= VIDEO_XR_HEADSET_VISIBLE;
   layout_display_frame();
   CHECK(window_test_settings.screen_layout
         == VIDEO_SCREEN_LAYOUT_HORIZONTAL);
   video_driver_set_xr_host(NULL);
   layout_display_frame();
   CHECK(layout_display_shows(VIDEO_SCREEN_LAYOUT_HYBRID));
#endif
   layout_display_end();
}

/* A frame looks its slot up only after the layouts, the list or the
 * display's name moved: until then a wrong one planted here stays */
static void test_layout_display_no_compare(void)
{
   static void (*const shows[])(void) = {
      window_test_run, window_test_repeat, window_test_paused };
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   unsigned i, j;
   layout_display_begin();
   layout_display_set("DP-1", VIDEO_SCREEN_LAYOUT_HYBRID);
   layout_display_set("DP-2", VIDEO_SCREEN_LAYOUT_HORIZONTAL);
   layout_display_list(0);
   for (i = 0; i < 3; i++)
   {
      /* The poll sees the followed name move once more */
      layout_display_frame();
      layout_display_frame();
      CHECK(video_st->layout_main.slot == 0);
      video_st->layout_main.slot = 1;
      for (j = 0; j < ARRAY_SIZE(shows); j++)
      {
         CHECK(!video_driver_hdr_main_poll());
         shows[j]();
         CHECK(video_st->layout_main.slot == 1);
         CHECK(layout_display_shows(VIDEO_SCREEN_LAYOUT_HORIZONTAL));
      }
      if (i == 0)
         layout_display_set("DP-2", VIDEO_SCREEN_LAYOUT_HORIZONTAL);
      else if (i == 1)
         video_driver_publish_window_displays(NULL, 0);
      else
         strlcpy(settings->arrays.video_hdr_main_display, "DP-3",
               sizeof(settings->arrays.video_hdr_main_display));
      layout_display_frame();
      CHECK(video_st->layout_main.slot == (i == 2 ? -1 : 0));
      CHECK(layout_display_shows(i == 2 ? VIDEO_SCREEN_LAYOUT_VERTICAL
               : VIDEO_SCREEN_LAYOUT_HYBRID));
   }
   layout_display_end();
}

/* A load moves the store's edit count to a value it never had: the next
 * core's slots are other displays' */
static void test_layout_display_load(void)
{
   static const char *const cores[2] = { "Core A", "Core B" };
   video_screen_prefs_t *prefs = &video_state_get_ptr()->screen_prefs;
   char path[PATH_MAX_LENGTH];
   char text[256];
   unsigned i, gen;
   layout_display_begin();
   screens_file_begin(cores[0], path, sizeof(path));
   for (i = 0; i < 2; i++)
   {
      snprintf(text, sizeof(text),
            "video_layout_display1_layout = \"%u\"\n"
            "video_layout_display1_name = \"DP-%u\"\n"
            "video_layout_display2_layout = \"%u\"\n"
            "video_layout_display2_name = \"DP-%u\"\n",
            (unsigned)VIDEO_SCREEN_LAYOUT_HYBRID, 1 + i,
            (unsigned)VIDEO_SCREEN_LAYOUT_HORIZONTAL, 2 - i);
      screens_file_path(cores[i], path, sizeof(path));
      screens_file_write(path, text);
   }
   layout_display_list(0);
   for (i = 0; i < 4; i++)
   {
      gen = prefs->layouts_gen;
      screens_layout_load(cores[i & 1]);
      CHECK(prefs->layouts_gen != gen);
      layout_display_frame();
      CHECK(layout_display_shows((i & 1) ? VIDEO_SCREEN_LAYOUT_HORIZONTAL
               : VIDEO_SCREEN_LAYOUT_HYBRID));
   }
   for (i = 0; i < 2; i++)
   {
      screens_file_path(cores[i], path, sizeof(path));
      filestream_delete(path);
   }
   screens_file_end();
   layout_display_end();
}

/* The first @count of a phone's panel, "DP Screen" and "HDMI Screen",
 * RetroArch on number @own: placed windows, not monitors */
static void layout_placed_list_on(unsigned count, unsigned own)
{
   static const char *const names[3] = {
      "Built-in Screen", "DP Screen", "HDMI Screen" };
   video_window_display_t displays[3];
   unsigned i;
   for (i = 0; i < count; i++)
      window_test_display(&displays[i], i + 1,
            VIDEO_WINDOW_CONNECTION_UNKNOWN, i == own, names[i]);
   video_driver_publish_window_displays(displays, count);
}

/* With RetroArch on the panel */
static void layout_placed_list(unsigned count)
{
   layout_placed_list_on(count, 0);
}

/* layout_display_begin() with both screens on both of two displays */
static void layout_placed_begin(void)
{
   unsigned i;
   settings_t *settings = config_get_ptr();
   layout_display_begin();
   settings->bools.video_windows_enable = true;
   for (i = 0; i < 2; i++)
      strlcpy(settings->arrays.video_screen_display[i],
            VIDEO_WINDOW_DISPLAY_BOTH,
            sizeof(settings->arrays.video_screen_display[i]));
   layout_placed_list(2);
}

static void layout_placed_end(void)
{
   settings_t *settings = config_get_ptr();
   settings->arrays.video_screen_display[0][0] = '\0';
   settings->arrays.video_screen_display[1][0] = '\0';
   video_driver_publish_window_layout(VIDEO_WINDOWS_PRESENTATION, 0, 0,
         NULL, NULL, 0, 0);
   layout_display_end();
}

/* The last frame's screens laid out at @dims by @values */
static void layout_placed_want(const video_layout_values_t *values,
      unsigned dims, video_views_layout_t *out)
{
   video_views_layout_settings_t settings = window_test_settings;
   settings.screen_layout  = values->layout;
   settings.ratio          = values->ratio;
   settings.gap            = values->gap;
   settings.small_position = values->small_position;
   settings.small_size     = values->small_size;
   video_driver_views_layout_flat(&window_test_seen.core, &settings, dims,
         false, out);
}

/* The placed window's layout for the last frame, as a driver has it lent */
static video_views_layout_t *layout_placed_lent(unsigned dims)
{
   return video_driver_window_layout_lent(&window_test_seen,
         &window_test_settings, VIDEO_WINDOWS_PRESENTATION,
         window_test_seen.window_screens[VIDEO_WINDOWS_PRESENTATION], dims);
}

/* A touch in the middle of each of @layout's placements is on the screen
 * placed there */
static void layout_placed_touch(const video_views_layout_t *layout,
      unsigned window, unsigned generation)
{
   unsigned i;
   for (i = 0; i < layout->num_placements; i++)
   {
      const video_views_rect_t *dst = &layout->placements[i].dst;
      uint32_t pos                  = VIDEO_POS_PACK(-0x8000, -0x8000);
      CHECK(video_driver_translate_window_point(window, generation,
               VIDEO_POS_X(dst->pos) + (int)VIDEO_SCALE_W(dst->dims) / 2,
               VIDEO_POS_Y(dst->pos) + (int)VIDEO_SCALE_H(dst->dims) / 2,
               true, &pos));
      CHECK(pos != VIDEO_POS_PACK(-0x8000, -0x8000));
      CHECK((unsigned)window_test_pixel(VIDEO_POS_X(pos), 8) / 4
            == layout->placements[i].view);
   }
}

/* Both screens on two displays, each in that display's own layout:
 * drawn, and touched. One without a layout has the default, not the
 * other's. */
static void test_layout_two_displays(void)
{
   static const char *const names[2] = { "Built-in Screen", "DP Screen" };
   static video_views_layout_t want[2];
   static video_views_layout_t drawn;
   static video_windows_frame_t capable;
   const unsigned w                  = VIDEO_WINDOWS_PRESENTATION;
   const unsigned dims[2]            = {
      VIDEO_SCALE_PACK(800, 480), VIDEO_SCALE_PACK(640, 480) };
   video_layout_values_t values[2];
   video_layout_values_t global;
   video_views_layout_t *lent;
   unsigned c, d, gen;
   layout_placed_begin();
   gen = video_driver_window_generation();
   memset(&global, 0, sizeof(global));
   global.layout         = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
   global.ratio          = VIDEO_SCREEN_RATIO_DEFAULT;
   global.small_position = VIDEO_SMALL_POSITION_RIGHT;
   global.small_size     = VIDEO_SMALL_SIZE_MAX;
   video_driver_screen_layout_set(NULL, VIDEO_LAYOUT_DISPLAY_PREFS, &global);
   for (c = 0; c < 2; c++)
   {
      /* Hybrid on display c + 1, Vertical on the other */
      screens_layout_values(&values[c]);
      values[c].gap     = 1;
      values[!c]        = global;
      values[!c].layout = VIDEO_SCREEN_LAYOUT_VERTICAL;
      values[!c].gap    = 2;
      for (d = 0; d < 2; d++)
         video_driver_screen_layout_set(names[d],
               VIDEO_LAYOUT_DISPLAY_PREFS, &values[d]);
      layout_display_frame();
      CHECK(window_test_seen.display == 2);
      CHECK(window_test_seen.plan.main_mask == 3u);
      CHECK(window_test_seen.window_screens[w] == 3u);
      for (d = 0; d < 2; d++)
         layout_placed_want(&values[d], dims[d], &want[d]);
      CHECK(want[c].num_placements == 3 && want[!c].num_placements == 2);
      CHECK(video_views_layout_same(&window_test_seen_layout, &want[0]));
      lent = layout_placed_lent(dims[1]);
      CHECK(lent && video_views_layout_same(lent, &want[1]));
      video_driver_publish_window_layout(w, gen, window_test_seen.display,
            lent, &window_test_seen.core, window_test_seen.core_dims,
            dims[1]);
      layout_placed_touch(&want[0], 0, 0);
      layout_placed_touch(&want[1], w, gen);
      /* Laid out by the driver itself, and with fewer caps than the
       * frame's */
      video_driver_window_layout_screens(&window_test_seen,
            &window_test_settings, 3u, dims[1], &drawn);
      CHECK(video_views_layout_same(&drawn, &want[1]));
      capable                  = window_test_seen;
      capable.core.stack.caps |= VIDEO_VIEWS_CAP_BLENDS;
      lent = video_driver_window_layout_lent_caps(&capable,
            &window_test_settings, w, 3u, dims[1], 0);
      CHECK(lent && video_views_layout_same(lent, &want[1]));
   }
   video_driver_screen_layout_clear("DP Screen");
   layout_display_frame();
   layout_placed_want(&global, dims[1], &want[1]);
   lent = layout_placed_lent(dims[1]);
   CHECK(video_views_layout_same(&window_test_seen_layout, &want[0]));
   CHECK(lent && video_views_layout_same(lent, &want[1]));
   CHECK(!video_views_layout_same(&want[0], &want[1]));
   layout_placed_end();
}

/* A session's screens and a visible headset's have the default on the
 * placed window's display too, from their first frame on */
static void test_layout_placed_default(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
#ifdef HAVE_OPENXR
   unsigned state                 = VIDEO_XR_HEADSET_PRESENTING
                                  | VIDEO_XR_HEADSET_VISIBLE;
   video_xr_host_t host;
#endif
   layout_placed_begin();
   layout_display_set(NULL, VIDEO_SCREEN_LAYOUT_HORIZONTAL);
   layout_display_set("DP Screen", VIDEO_SCREEN_LAYOUT_HYBRID);
   layout_display_frame();
   CHECK(window_test_seen.display == 2);
   CHECK(window_test_seen.layout.layout == VIDEO_SCREEN_LAYOUT_HYBRID);
   video_st->views.num_units = 2;
   video_st->views.unit[1]   = 1;
   video_st->views_gen++;
   layout_display_frame();
   CHECK(window_test_seen_views.num_units == 2);
   CHECK(window_test_seen.display == 2);
   CHECK(window_test_seen.layout.layout == VIDEO_SCREEN_LAYOUT_HORIZONTAL);
   window_test_views();
   layout_display_frame();
   CHECK(window_test_seen.layout.layout == VIDEO_SCREEN_LAYOUT_HYBRID);
#ifdef HAVE_OPENXR
   memset(&host, 0, sizeof(host));
   host.state = menu_test_headset_state;
   host.user  = &state;
   video_driver_set_xr_host(&host);
   layout_display_frame();
   CHECK(window_test_seen.display == 2);
   CHECK(window_test_seen.layout.layout == VIDEO_SCREEN_LAYOUT_HORIZONTAL);
   video_driver_set_xr_host(NULL);
   layout_display_frame();
   CHECK(window_test_seen.layout.layout == VIDEO_SCREEN_LAYOUT_HYBRID);
#endif
   /* Without a store both windows have the global setting */
   video_st->screen_prefs.in_use = false;
   layout_display_frame();
   CHECK(window_test_seen.layout.layout == VIDEO_SCREEN_LAYOUT_VERTICAL);
   CHECK(window_test_settings.screen_layout == VIDEO_SCREEN_LAYOUT_VERTICAL);
   layout_placed_end();
}

/* The placed window's slot is looked up only after the layouts, the list
 * or its display moved: until then a wrong one planted here stays */
static void test_layout_placed_no_compare(void)
{
   static void (*const shows[])(void) = {
      window_test_run, window_test_repeat, window_test_paused };
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   unsigned i, j;
   layout_placed_begin();
   layout_placed_list(3);
   strlcpy(settings->arrays.video_screen_display[0],
         VIDEO_WINDOW_DISPLAY_MAIN,
         sizeof(settings->arrays.video_screen_display[0]));
   strlcpy(settings->arrays.video_screen_display[1], "DP Screen",
         sizeof(settings->arrays.video_screen_display[1]));
   layout_display_set("DP Screen", VIDEO_SCREEN_LAYOUT_HYBRID);
   layout_display_set("HDMI Screen", VIDEO_SCREEN_LAYOUT_HORIZONTAL);
   layout_display_set("Built-in Screen", VIDEO_SCREEN_LAYOUT_LARGE_SMALL);
   for (i = 0; i < 4; i++)
   {
      const unsigned slot = (i == 3) ? 1 : 0;
      layout_display_frame();
      CHECK(window_test_seen.display == 2 + slot);
      CHECK(video_st->layout_placed.slot == (int)slot);
      CHECK(window_test_seen.layout.layout == (slot
               ? VIDEO_SCREEN_LAYOUT_HORIZONTAL
               : VIDEO_SCREEN_LAYOUT_HYBRID));
      video_st->layout_placed.slot = 2;
      for (j = 0; j < ARRAY_SIZE(shows); j++)
      {
         CHECK(!video_driver_hdr_main_poll());
         shows[j]();
         CHECK(video_st->layout_placed.slot == 2);
         CHECK(window_test_seen.layout.layout
               == VIDEO_SCREEN_LAYOUT_LARGE_SMALL);
      }
      if (i == 0)
         layout_display_set("HDMI Screen", VIDEO_SCREEN_LAYOUT_HORIZONTAL);
      else if (i == 1)
         layout_placed_list(3);
      else if (i == 2)
         strlcpy(settings->arrays.video_screen_display[1], "HDMI Screen",
               sizeof(settings->arrays.video_screen_display[1]));
   }
   layout_placed_end();
}

/* A redraw on the video thread has the placed window's layout as the
 * last frame published it, also when that alone was edited, and never
 * the store's */
static void test_layout_placed_redraw(void)
{
#ifdef HAVE_THREADS
   static video_driver_t driver;
   static video_views_layout_t want;
   const unsigned dims            = VIDEO_SCALE_PACK(640, 480);
   const video_driver_t *threaded = NULL;
   void *data                     = NULL;
   video_layout_values_t values;
   video_views_layout_t *lent;
   video_info_t info;
   memset(&driver, 0, sizeof(driver));
   memset(&info, 0, sizeof(info));
   driver.init          = snapshot_init;
   driver.frame         = window_test_frame;
   driver.free          = snapshot_free;
   driver.viewport_info = redraw_viewport;
   driver.read_viewport = redraw_read_viewport;
   driver.ident         = "redraw";
   info.input_scale     = 1;
   info.rgb32           = true;
   layout_placed_begin();
   if (video_init_thread(&threaded, &data, &driver, info))
   {
      video_state_get_ptr()->thread_wrapper_active = false;
      layout_display_set(NULL, VIDEO_SCREEN_LAYOUT_VERTICAL);
      layout_display_set("DP Screen", VIDEO_SCREEN_LAYOUT_HORIZONTAL);
      layout_display_frame();
      window_test_redraw(threaded, data);
      video_driver_screen_layout_get("DP Screen", &values);
      layout_placed_want(&values, dims, &want);
      lent = layout_placed_lent(dims);
      CHECK(lent && video_views_layout_same(lent, &want));
      /* Not yet in a frame */
      layout_display_set("DP Screen", VIDEO_SCREEN_LAYOUT_HYBRID);
      window_test_redraw(threaded, data);
      lent = layout_placed_lent(dims);
      CHECK(lent && video_views_layout_same(lent, &want));
      window_test_paused();
      memset(&window_test_seen, 0, sizeof(window_test_seen));
      window_test_redraw(threaded, data);
      video_driver_screen_layout_get("DP Screen", &values);
      layout_placed_want(&values, dims, &want);
      CHECK(want.num_placements == 3);
      lent = layout_placed_lent(dims);
      CHECK(lent && video_views_layout_same(lent, &want));
      /* The main window's stays */
      CHECK(layout_display_shows(VIDEO_SCREEN_LAYOUT_VERTICAL));
      threaded->free(data);
   }
   else
      CHECK(false);
   layout_placed_end();
#endif
}

/* What layout_pair_map()'s screens trade: the first two, or the
 * emphasised last one and the first */
#define LAYOUT_PAIR_VERTICAL     0x12u
#define LAYOUT_PAIR_HYBRID(last) ((1u << ((last) * 4)) | ((last) + 1))

/* @count screens side by side, the last emphasised, with none that says
 * which it trades with */
static void layout_pair_map_packed(unsigned count, unsigned emphasis,
      unsigned stride)
{
   static struct retro_video_view views[RETRO_VIDEO_VIEWS_MAX];
   static struct retro_video_screen screens[RETRO_VIDEO_VIEWS_MAX];
   struct retro_video_views map;
   unsigned i;
   memset(views, 0, sizeof(views));
   memset(screens, 0, sizeof(screens));
   for (i = 0; i < count; i++)
   {
      views[i].x       = i * stride;
      views[i].width   = 1;
      views[i].height  = 2;
      views[i].screen  = i;
      screens[i].state = RETRO_VIDEO_SCREEN_STATE_ACTIVE;
      screens[i].show  = RETRO_VIDEO_SCREEN_SHOW_SHOWN;
      screens[i].order = i + 1;
   }
   screens[emphasis].flags = RETRO_VIDEO_SCREEN_FLAG_EMPHASIS;
   memset(&map, 0, sizeof(map));
   map.views       = views;
   map.num_views   = count;
   map.flags       = RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   map.screens     = screens;
   map.num_screens = count;
   memset(&video_state_get_ptr()->views_emphasis, 0,
         sizeof(video_state_get_ptr()->views_emphasis));
   CHECK(video_driver_set_views(&map));
}

static void layout_pair_map(unsigned count)
{
   layout_pair_map_packed(count, count - 1, 1);
}

/* layout_placed_begin() with three of them, Swap Screens on, Vertical for
 * the panel and Hybrid for "DP Screen" */
static void layout_pair_begin(void)
{
   layout_placed_begin();
   layout_pair_map(3);
   layout_display_set("Built-in Screen", VIDEO_SCREEN_LAYOUT_VERTICAL);
   layout_display_set("DP Screen", VIDEO_SCREEN_LAYOUT_HYBRID);
   swap_test_set(true);
}

static void layout_pair_displays(const char *const *displays, unsigned count)
{
   settings_t *settings = config_get_ptr();
   unsigned i;
   for (i = 0; i < count; i++)
      strlcpy(settings->arrays.video_screen_display[i], displays[i],
            sizeof(settings->arrays.video_screen_display[i]));
}

static void layout_pair_end(void)
{
   settings_t *settings = config_get_ptr();
   unsigned i;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      settings->arrays.video_screen_display[i][0] = '\0';
   swap_test_set(false);
   layout_placed_end();
}

#ifdef HAVE_THREADS
static bool layout_retained_refuse;
static bool layout_retained_repeat;
static bool layout_retained_fail_window;
static unsigned layout_retained_dims;

static bool layout_retained_frame(void *data, const void *frame,
      unsigned dims, uint64_t count, unsigned pitch, const char *msg,
      video_frame_info_t *info)
{
   CHECK(video_thread_is_video_thread());
   layout_retained_repeat = info->frame_repeat;
   layout_retained_dims = info->dims;
   info->frame_not_consumed = layout_retained_refuse;
   if (layout_retained_fail_window && info->windows)
      video_driver_attach_windows(
            info->windows->window_places[VIDEO_WINDOWS_PRESENTATION],
            info->windows->retry);
   return window_test_frame(data, frame, dims, count, pitch, msg, info);
}

static void layout_retained_displays(bool monitors, bool reordered)
{
   video_window_display_t displays[3];
   unsigned i;
   window_test_display(&displays[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "Built-in Screen");
   window_test_display(&displays[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, reordered ? "HDMI Screen" : "DP Screen");
   window_test_display(&displays[2], 3, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, reordered ? "DP Screen" : "HDMI Screen");
   displays[1].id = reordered && !monitors ? 2 : 1;
   displays[2].id = reordered && !monitors ? 1 : 2;
   for (i = 0; i < ARRAY_SIZE(displays); i++)
      displays[i].monitor = monitors;
   video_driver_publish_window_displays(displays, ARRAY_SIZE(displays));
}

static bool layout_retained_read(void *data, uint8_t *buffer, bool idle)
{
   (void)data;
   (void)buffer;
   (void)idle;
   video_driver_cached_frame();
   return true;
}

static void layout_retained_expect(unsigned display, unsigned main_layout,
      unsigned placed_layout, unsigned pair, unsigned emphasis,
      unsigned screens)
{
   CHECK(window_test_handed);
   CHECK(window_test_seen.display == display);
   CHECK(window_test_seen.layout.layout == placed_layout);
   CHECK(window_test_settings.screen_layout == main_layout);
   CHECK(window_test_seen_views.swap == pair);
   CHECK(window_test_seen.core.swap == pair);
   CHECK(window_test_seen.core.emphasis == emphasis);
   CHECK(window_test_seen.plan.main_mask == (7u & ~screens));
   CHECK(window_test_seen.window_screens[VIDEO_WINDOWS_PRESENTATION] == screens);
}
#endif

static void test_layout_worker_retained(void)
{
#ifdef HAVE_THREADS
   static video_driver_t driver;
   static uint32_t pixels[8 * 2];
   uint8_t buffer[3];
   const video_driver_t *threaded = NULL;
   void *data = NULL;
   video_info_t info;
   unsigned frames;
   unsigned serial;
   unsigned retry, restore;
   const unsigned resized = VIDEO_SCALE_PACK(640, 480);
   unsigned core_flags = runloop_state_get_ptr()->current_core.flags;
   video_driver_state_t *video_st = video_state_get_ptr();
   static const char *const dp[] = {"Built-in Screen", "DP Screen", "DP Screen"};
   static const char *const hdmi[] = {"Built-in Screen", "HDMI Screen", "HDMI Screen"};
   memset(&driver, 0, sizeof(driver));
   memset(&info, 0, sizeof(info));
   driver.init          = snapshot_init;
   driver.frame         = layout_retained_frame;
   driver.free          = snapshot_free;
   driver.viewport_info = redraw_viewport;
   driver.read_viewport = layout_retained_read;
   driver.ident         = "layout_retained";
   info.input_scale     = 1;
   info.rgb32           = true;
   layout_pair_begin();
   layout_retained_displays(false, false);
   layout_pair_displays(dp, 3);
   layout_display_set("DP Screen", VIDEO_SCREEN_LAYOUT_VERTICAL);
   layout_pair_map_packed(3, 1, 1);
   if (video_init_thread(&threaded, &data, &driver, info))
   {
      video_st->current_video = (video_driver_t*)threaded;
      video_st->data          = data;
      runloop_state_get_ptr()->current_core.flags |= RETRO_CORE_FLAG_INITED;
      video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
      video_thread_wait_idle();
      serial = window_test_seen.serial;
      retry = window_test_seen.retry;
      restore = window_test_seen.restore;
      layout_retained_expect(2, VIDEO_SCREEN_LAYOUT_VERTICAL,
            VIDEO_SCREEN_LAYOUT_VERTICAL, LAYOUT_PAIR_VERTICAL, 2u, 5u);

      /* The producer publishes a new frame with different packing.
       * The backend refuses it, so the worker still holds the first. */
      layout_pair_map_packed(3, 2, 2);
      layout_pair_displays(hdmi, 3);
      layout_display_set("Built-in Screen", VIDEO_SCREEN_LAYOUT_HORIZONTAL);
      layout_display_set("HDMI Screen", VIDEO_SCREEN_LAYOUT_HYBRID);
      hdr_window_slot(0, "DP Screen", 2, 365.0f, 145.0f);
      video_driver_edit_window(1);
      video_driver_restore_windows();
      layout_retained_displays(false, false);
      layout_retained_refuse = true;
      video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
      video_thread_wait_idle();
      layout_retained_refuse = false;
      layout_retained_expect(3, VIDEO_SCREEN_LAYOUT_HORIZONTAL,
            VIDEO_SCREEN_LAYOUT_HYBRID, LAYOUT_PAIR_HYBRID(2), 4u, 3u);

      frames = window_test_frames;
      video_driver_set_output_dims(resized);
      CHECK(threaded->read_viewport(data, buffer, false));
      CHECK(window_test_frames == frames + 1);
      layout_retained_expect(2, VIDEO_SCREEN_LAYOUT_VERTICAL,
            VIDEO_SCREEN_LAYOUT_VERTICAL, LAYOUT_PAIR_VERTICAL, 2u, 5u);
      CHECK(window_test_seen.serial == serial);
      CHECK(window_test_seen.retry == retry);
      CHECK(window_test_seen.restore == restore);
      CHECK(layout_retained_dims == resized);
      CHECK(hdr_values_are(video_windows_hdr_values(&window_test_seen, 2),
               2, 365.0f, 145.0f));

      /* The queued NULL refresh describes the refused packing. */
      frames = window_test_frames;
      layout_retained_fail_window = true;
      video_driver_frame(NULL, 8, 2, 0);
      video_thread_wait_idle();
      layout_retained_fail_window = false;
      CHECK(window_test_frames == frames + 1 && layout_retained_repeat);
      layout_retained_expect(2, VIDEO_SCREEN_LAYOUT_VERTICAL,
            VIDEO_SCREEN_LAYOUT_VERTICAL, LAYOUT_PAIR_VERTICAL, 2u, 5u);
      CHECK(window_test_seen.serial == serial);
      CHECK(window_test_seen.retry == retry);
      CHECK(window_test_seen.restore == restore);
      CHECK(layout_retained_dims == resized);
      CHECK(hdr_values_are(video_windows_hdr_values(&window_test_seen, 2),
               2, 365.0f, 145.0f));

      video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
      video_thread_wait_idle();
      CHECK(!video_st->windows_forced_attached);
      CHECK(threaded->read_viewport(data, buffer, false));
      layout_retained_expect(3, VIDEO_SCREEN_LAYOUT_HORIZONTAL,
            VIDEO_SCREEN_LAYOUT_HYBRID, LAYOUT_PAIR_HYBRID(2), 4u, 3u);

      /* A placed-layout change alone must replace the retained route
       * even when the main settings, packing and pair stay the same. */
      layout_display_set("HDMI Screen", VIDEO_SCREEN_LAYOUT_VERTICAL);
      video_driver_frame(NULL, 8, 2, 0);
      video_thread_wait_idle();
      serial = window_test_seen.core_gen;
      layout_display_set("HDMI Screen", VIDEO_SCREEN_LAYOUT_HORIZONTAL);
      video_driver_frame(NULL, 8, 2, 0);
      video_thread_wait_idle();
      CHECK(threaded->read_viewport(data, buffer, false));
      layout_retained_expect(3, VIDEO_SCREEN_LAYOUT_HORIZONTAL,
            VIDEO_SCREEN_LAYOUT_HORIZONTAL, LAYOUT_PAIR_VERTICAL, 4u, 5u);
      CHECK(window_test_seen.core_gen == serial);

      /* The ordinal that used to name HDMI now names DP. A retained
       * Presentation must not target it even before the app takes the
       * list, or after it takes the list but the worker refuses its frame. */
      hdr_window_slot(1, "HDMI Screen", 1, 280.0f, 155.0f);
      layout_retained_displays(false, true);
      CHECK(threaded->read_viewport(data, buffer, false));
      CHECK(!window_test_handed);
      CHECK(window_test_seen_views.swap == LAYOUT_PAIR_VERTICAL);
      layout_retained_refuse = true;
      video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
      video_thread_wait_idle();
      layout_retained_refuse = false;
      CHECK(threaded->read_viewport(data, buffer, false));
      CHECK(!window_test_handed);
      video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
      video_thread_wait_idle();
      CHECK(threaded->read_viewport(data, buffer, false));
      layout_retained_expect(2, VIDEO_SCREEN_LAYOUT_HORIZONTAL,
            VIDEO_SCREEN_LAYOUT_HORIZONTAL, LAYOUT_PAIR_VERTICAL, 4u, 5u);
      CHECK(hdr_values_are(video_windows_hdr_values(&window_test_seen, 2),
               1, 280.0f, 155.0f));

      /* Desktop ordinals also index both the requested monitor and the
       * live presence bits. A reuse cannot validate the old request. */
      layout_retained_displays(true, false);
      video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
      video_thread_wait_idle();
      CHECK(window_test_handed && window_test_seen.monitors);
      CHECK(window_test_seen.settings[1].monitor == 3);
      CHECK(window_test_seen.monitors_present == 7u);
      layout_retained_displays(true, true);
      CHECK(threaded->read_viewport(data, buffer, false));
      CHECK(!window_test_handed);
      threaded->free(data);
      video_st->current_video = &window_test_driver;
      video_st->data          = &window_test_driver;
      runloop_state_get_ptr()->current_core.flags = core_flags;
   }
   else
      CHECK(false);
   layout_pair_end();
#endif
}

#ifdef HAVE_THREADS
static struct
{
   video_windows_held_t held;
   unsigned win_gen[RETRO_VIDEO_VIEWS_MAX];
   video_window_event_t event;
   bool event_queued;
   unsigned creates;
   unsigned retires;
   unsigned draws;
   unsigned subframes;
   slock_t *lock;
   scond_t *cond;
   bool hold;
} mapping_close_drv;

static void mapping_close_queue(unsigned screen, unsigned generation,
      bool user)
{
   memset(&mapping_close_drv.event, 0, sizeof(mapping_close_drv.event));
   mapping_close_drv.event.screen     = screen;
   mapping_close_drv.event.generation = generation;
   mapping_close_drv.event.kind       = VIDEO_WINDOW_EVENT_CLOSE;
   mapping_close_drv.event.user       = user;
   mapping_close_drv.event_queued     = true;
}

static bool mapping_close_frame(void *data, const void *frame,
      unsigned dims, uint64_t count, unsigned pitch, const char *msg,
      video_frame_info_t *info)
{
   unsigned w, retire, create;
   unsigned closed                = 0;
   unsigned user_closed           = 0;
   const video_windows_frame_t *f = info->windows;

   CHECK(video_thread_is_video_thread());
   if (mapping_close_drv.lock)
   {
      slock_lock(mapping_close_drv.lock);
      while (mapping_close_drv.hold)
         scond_wait(mapping_close_drv.cond, mapping_close_drv.lock);
      slock_unlock(mapping_close_drv.lock);
   }
   layout_retained_repeat   = info->frame_repeat;
   info->frame_not_consumed = layout_retained_refuse;
   if (info->frame_not_consumed)
      return window_test_frame(data, frame, dims, count, pitch, msg, info);

   if (mapping_close_drv.held.live && mapping_close_drv.event_queued)
   {
      video_window_event_t ev        = mapping_close_drv.event;
      mapping_close_drv.event_queued = false;
      if (     ev.screen && ev.screen < RETRO_VIDEO_VIEWS_MAX
            && (mapping_close_drv.held.live & (1u << ev.screen))
            && mapping_close_drv.win_gen[ev.screen] == ev.generation
            && ev.kind == VIDEO_WINDOW_EVENT_CLOSE)
      {
         closed |= 1u << ev.screen;
         if (ev.user)
            user_closed |= 1u << ev.screen;
      }
   }
   if (!f)
   {
      unsigned pass;
      for (pass = 0; pass <= mapping_close_drv.subframes; pass++)
      {
         unsigned screens = video_windows_close_held(&mapping_close_drv.held,
               pass ? 0u : user_closed, info->windows_suppressed, &retire);
         if (screens)
            video_driver_close_held_windows(&mapping_close_drv.held, screens);
         for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
            if (retire & (1u << w))
            {
               mapping_close_drv.held.live &= ~(1u << w);
               mapping_close_drv.win_gen[w] = 0;
               mapping_close_drv.retires++;
            }
      }
      return window_test_frame(data, frame, dims, count, pitch, msg, info);
   }
   video_windows_steps(&mapping_close_drv.held, f, &retire, &create);
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (retire & (1u << w))
      {
         mapping_close_drv.held.live &= ~(1u << w);
         mapping_close_drv.win_gen[w] = 0;
         mapping_close_drv.retires++;
      }
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (     (closed & (1u << w))
            && (f->window_screens[w] || f->window_ui[w]))
      {
         if (user_closed & (1u << w))
         {
            video_driver_close_windows(f, f->window_places[w]);
            mapping_close_drv.held.closed_edit[w] = f->settings[w].edit;
            mapping_close_drv.held.closed        |= 1u << w;
         }
         else
         {
            video_driver_attach_windows(f->window_places[w], f->retry);
            mapping_close_drv.held.failed |= 1u << w;
         }
         if (mapping_close_drv.held.live & (1u << w))
         {
            mapping_close_drv.held.live &= ~(1u << w);
            mapping_close_drv.win_gen[w] = 0;
            mapping_close_drv.retires++;
         }
      }
   create &= ~closed;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (create & (1u << w))
      {
         mapping_close_drv.win_gen[w]         = video_driver_window_generation();
         mapping_close_drv.held.live         |= 1u << w;
         mapping_close_drv.held.display[w]    = f->display;
         mapping_close_drv.creates++;
      }
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (     (mapping_close_drv.held.live & (1u << w))
            && f->window_screens[w] && !(f->window_keep & (1u << w)))
         mapping_close_drv.draws++;
   return window_test_frame(data, frame, dims, count, pitch, msg, info);
}
#endif

static void test_window_close_mapping_redraw(void)
{
#ifdef HAVE_THREADS
   static video_driver_t driver;
   static uint32_t pixels[8 * 2];
   uint8_t buffer[3];
   const video_driver_t *threaded = NULL;
   void *data = NULL;
   video_info_t info;
   unsigned gen, draws_was;
   unsigned core_flags = runloop_state_get_ptr()->current_core.flags;
   video_driver_state_t *video_st = video_state_get_ptr();
   static const char *const dp[] = {
      VIDEO_WINDOW_DISPLAY_MAIN, "HDMI Screen", VIDEO_WINDOW_DISPLAY_MAIN };

   memset(&driver, 0, sizeof(driver));
   memset(&info, 0, sizeof(info));
   memset(&mapping_close_drv, 0, sizeof(mapping_close_drv));
   mapping_close_drv.lock = slock_new();
   mapping_close_drv.cond = scond_new();
   driver.init          = snapshot_init;
   driver.frame         = mapping_close_frame;
   driver.free          = snapshot_free;
   driver.viewport_info = redraw_viewport;
   driver.read_viewport = layout_retained_read;
   driver.ident         = "mapping_close";
   info.input_scale     = 1;
   info.rgb32           = true;

   layout_pair_begin();
   layout_retained_displays(true, false);
   layout_pair_displays(dp, 3);
   layout_pair_map_packed(3, 1, 1);
   if (video_init_thread(&threaded, &data, &driver, info))
   {
      video_st->current_video = (video_driver_t*)threaded;
      video_st->data          = data;
      runloop_state_get_ptr()->current_core.flags |= RETRO_CORE_FLAG_INITED;

      /* Cached read_viewport redraw during a mapping change (f == NULL)
       * with a generation-valid user close on Screen 2. */
      video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
      video_thread_wait_idle();
      gen = mapping_close_drv.win_gen[1];
      CHECK(window_test_handed && mapping_close_drv.held.live == (1u << 1));
      CHECK(gen != 0 && mapping_close_drv.creates == 1);

      layout_retained_displays(true, true);
      draws_was = mapping_close_drv.draws;
      mapping_close_queue(1, gen, true);
      CHECK(threaded->read_viewport(data, buffer, false));
      CHECK(!window_test_handed);
      CHECK(mapping_close_drv.draws == draws_was);
      CHECK(mapping_close_drv.held.live == 0);

      video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
      video_thread_wait_idle();
      CHECK(video_st->windows_closed_attached == (1u << 1));
      CHECK(window_test_seen.plan.main_mask == 7u);
      CHECK(window_test_seen.window_screens[1] == 0);
      CHECK(mapping_close_drv.held.live == 0 && mapping_close_drv.creates == 1);

      video_driver_edit_window(1);
      video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
      video_thread_wait_idle();
      CHECK(video_st->windows_closed_attached == 0);
      CHECK(mapping_close_drv.held.live == (1u << 1)
            && mapping_close_drv.creates == 2);

      /* Queued NULL repeat for refused packing during a mapping change,
       * followed by an accepted frame on the new mapping. */
      gen = mapping_close_drv.win_gen[1];
      layout_pair_map_packed(3, 2, 2);
      layout_retained_displays(true, false);
      layout_retained_refuse = true;
      video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
      video_thread_wait_idle();
      layout_retained_refuse = false;

      draws_was = mapping_close_drv.draws;
      mapping_close_drv.subframes = 1;
      mapping_close_queue(1, gen, true);
      slock_lock(mapping_close_drv.lock);
      mapping_close_drv.hold = true;
      slock_unlock(mapping_close_drv.lock);
      video_driver_frame(NULL, 8, 2, 0);
      video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
      slock_lock(mapping_close_drv.lock);
      mapping_close_drv.hold = false;
      scond_signal(mapping_close_drv.cond);
      slock_unlock(mapping_close_drv.lock);
      video_thread_wait_idle();
      mapping_close_drv.subframes = 0;
      CHECK(mapping_close_drv.draws == draws_was);
      CHECK(mapping_close_drv.held.live == 0 && mapping_close_drv.creates == 2);
      video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
      video_thread_wait_idle();
      CHECK(video_st->windows_closed_attached == (1u << 1));
      CHECK(mapping_close_drv.held.live == 0 && mapping_close_drv.creates == 2);

      video_driver_restore_windows();
      video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
      video_thread_wait_idle();
      CHECK(video_st->windows_closed_attached == 0);
      CHECK(mapping_close_drv.held.live == (1u << 1)
            && mapping_close_drv.creates == 3);

      /* Stale native generation, edit tag or restore tag during f == NULL
       * must not close the current target. */
      gen = mapping_close_drv.win_gen[1];
      layout_retained_displays(true, true);
      draws_was = mapping_close_drv.draws;
      mapping_close_queue(1, gen + 1, true);
      CHECK(threaded->read_viewport(data, buffer, false));
      CHECK(!window_test_handed && mapping_close_drv.draws == draws_was);
      video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
      video_thread_wait_idle();
      CHECK(video_st->windows_closed_attached == 0);
      CHECK(mapping_close_drv.held.live == (1u << 1)
            && mapping_close_drv.creates == 4);

      gen = mapping_close_drv.win_gen[1];
      video_driver_edit_window(1);
      layout_retained_displays(true, false);
      draws_was = mapping_close_drv.draws;
      mapping_close_queue(1, gen, true);
      CHECK(threaded->read_viewport(data, buffer, false));
      CHECK(!window_test_handed && mapping_close_drv.draws == draws_was);
      video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
      video_thread_wait_idle();
      CHECK(video_st->windows_closed_attached == 0);
      CHECK(mapping_close_drv.held.live == (1u << 1)
            && mapping_close_drv.creates == 5);

      gen = mapping_close_drv.win_gen[1];
      video_driver_restore_windows();
      layout_retained_displays(true, true);
      draws_was = mapping_close_drv.draws;
      mapping_close_queue(1, gen, true);
      CHECK(threaded->read_viewport(data, buffer, false));
      CHECK(!window_test_handed && mapping_close_drv.draws == draws_was);
      video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
      video_thread_wait_idle();
      CHECK(video_st->windows_closed_attached == 0);
      CHECK(mapping_close_drv.held.live == (1u << 1)
            && mapping_close_drv.creates == 6);

      /* Eight screens: closing screen 1 during f == NULL keeps its own
       * edit snapshot when screen 0 borrows spare window 1, and editing
       * screen 0 while unplugged reopens it when HDMI returns. */
      {
         static const char *const dp8[] = {
            "HDMI Screen",
            "HDMI Screen",
            VIDEO_WINDOW_DISPLAY_MAIN,
            VIDEO_WINDOW_DISPLAY_MAIN,
            VIDEO_WINDOW_DISPLAY_MAIN,
            VIDEO_WINDOW_DISPLAY_MAIN,
            VIDEO_WINDOW_DISPLAY_MAIN,
            VIDEO_WINDOW_DISPLAY_MAIN
         };
         layout_pair_displays(dp8, 8);
         layout_pair_map_packed(8, 1, 1);
         video_driver_edit_window(0);
         video_driver_edit_window(0);
         video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
         video_thread_wait_idle();
         /* Screen 1 on window 1, Screen 0 on spare window 2 */
         CHECK(mapping_close_drv.held.live == ((1u << 1) | (1u << 2)));
         gen = mapping_close_drv.win_gen[1];

         layout_retained_displays(true, false);
         mapping_close_queue(1, gen, true);
         CHECK(threaded->read_viewport(data, buffer, false));
         CHECK(mapping_close_drv.held.live == 0);

         /* App folds Screen 1 to attached; Screen 0 borrows spare window 1
          * with settings[1] = settings[0] (different edit count). */
         video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
         video_thread_wait_idle();
         CHECK(video_st->windows_closed_attached == (1u << 1));
         CHECK(mapping_close_drv.held.live == (1u << 1));
         CHECK(window_test_seen.window_places[1] == (1u << 0));

         /* Close screen 0 on spare window 1 during f == NULL, then edit
          * it while HDMI is unplugged and screen 1 holds window 1. */
         gen = mapping_close_drv.win_gen[1];
         layout_retained_displays(true, true);
         mapping_close_queue(1, gen, true);
         CHECK(threaded->read_viewport(data, buffer, false));
         CHECK(mapping_close_drv.held.live == 0);

         {
            video_window_display_t single;
            memset(&single, 0, sizeof(single));
            single.ordinal = 1;
            single.id      = 10;
            single.own     = true;
            single.valid   = true;
            single.on      = true;
            single.monitor = true;
            strlcpy(single.name, "Built-in Screen", sizeof(single.name));
            video_driver_publish_window_displays(&single, 1);
         }
         video_driver_edit_window(1);
         video_driver_edit_window(0);
         video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
         video_thread_wait_idle();
         CHECK(video_st->windows_closed_attached == 0);
         CHECK(mapping_close_drv.held.live == (1u << 1));
         CHECK(window_test_seen.window_places[1] == (1u << 1));

         layout_retained_displays(true, false);
         video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
         video_thread_wait_idle();
         CHECK(mapping_close_drv.held.live == ((1u << 1) | (1u << 2)));
      }

      /* Placed Presentation with the menu on HDMI Screen: closing during
       * f == NULL attaches the screen while the menu window still opens. */
      {
         static const char *const placed_dp[] = {
            "Built-in Screen", "HDMI Screen", "Built-in Screen" };
         settings_t *settings = config_get_ptr();
         char saved_menu[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
         unsigned saved_follows = settings->uints.video_menu_follows;
         uint32_t menu_was      = menu_state_get_ptr()->flags;
         strlcpy(saved_menu, settings->arrays.video_menu_display,
               sizeof(saved_menu));
         video_driver_restore_windows();
         layout_retained_displays(false, false);
         layout_pair_displays(placed_dp, 3);
         layout_pair_map_packed(3, 1, 1);
         settings->uints.video_menu_follows = VIDEO_MENU_FOLLOWS_SEPARATE;
         strlcpy(settings->arrays.video_menu_display, "HDMI Screen",
               sizeof(settings->arrays.video_menu_display));
         menu_state_get_ptr()->flags |= MENU_ST_FLAG_ALIVE;
         video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
         video_thread_wait_idle();
         CHECK(mapping_close_drv.held.live == (1u << 1));
         gen = mapping_close_drv.win_gen[1];

         layout_retained_displays(false, true);
         mapping_close_queue(1, gen, true);
         CHECK(threaded->read_viewport(data, buffer, false));
         CHECK(mapping_close_drv.held.live == 0);

         video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
         video_thread_wait_idle();
         CHECK(video_st->windows_closed_attached == (1u << 1));
         CHECK(window_test_seen.window_places[1] == 0);
         CHECK(window_test_seen.window_ui[1] != 0);
         CHECK(mapping_close_drv.held.live == (1u << 1));

         menu_state_get_ptr()->flags        = menu_was;
         settings->uints.video_menu_follows = saved_follows;
         strlcpy(settings->arrays.video_menu_display, saved_menu,
               sizeof(settings->arrays.video_menu_display));
      }

      threaded->free(data);
      video_st->current_video = &window_test_driver;
      video_st->data          = &window_test_driver;
      runloop_state_get_ptr()->current_core.flags = core_flags;
   }
   else
      CHECK(false);
   layout_pair_end();
   scond_free(mapping_close_drv.cond);
   slock_free(mapping_close_drv.lock);
#endif
}

#ifdef HAVE_THREADS
static bool route_bytes_filled(const unsigned char *buf, size_t len,
      unsigned char fill)
{
   size_t i;
   for (i = 0; i < len; i++)
      if (buf[i] != fill)
         return false;
   return true;
}

static void route_box_tail_fill(video_views_redraw_box_t *box, int word)
{
   const size_t route_off = offsetof(video_views_redraw_t, window_route);
   const size_t route_end = route_off + VIDEO_WINDOWS_ROUTE_FRAME_BYTES;
   size_t i;
   for (i = 0; i < VIDEO_VIEWS_REDRAW_WORDS; i++)
      if (     i * sizeof(int) >= route_off
            && (i + 1) * sizeof(int) <= route_end)
      {
         retro_atomic_store_relaxed_int(&box->words[i], word);
         retro_atomic_store_relaxed_int(
               &box->words[VIDEO_VIEWS_REDRAW_WORDS + i], word);
      }
}

static bool route_box_tail_is(const video_views_redraw_box_t *box, int word)
{
   const size_t route_off = offsetof(video_views_redraw_t, window_route);
   const size_t route_end = route_off + VIDEO_WINDOWS_ROUTE_FRAME_BYTES;
   size_t i;
   bool found = false;
   for (i = 0; i < VIDEO_VIEWS_REDRAW_WORDS; i++)
      if (     i * sizeof(int) >= route_off
            && (i + 1) * sizeof(int) <= route_end)
      {
         found = true;
         if (     retro_atomic_load_relaxed_int(&box->words[i]) != word
               || retro_atomic_load_relaxed_int(
                     &box->words[VIDEO_VIEWS_REDRAW_WORDS + i]) != word)
            return false;
      }
   return found;
}

static struct
{
   video_frame_info_t built;
   bool build_info;
   bool built_ok;
} inactive_route_drv;

static bool inactive_route_frame(void *data, const void *frame,
      unsigned dims, uint64_t count, unsigned pitch, const char *msg,
      video_frame_info_t *info)
{
   if (inactive_route_drv.build_info)
   {
      video_driver_build_info(&inactive_route_drv.built);
      inactive_route_drv.built_ok = true;
   }
   layout_retained_dims = info->dims;
   return mapping_close_frame(data, frame, dims, count, pitch, msg, info);
}
#endif

static void test_layout_worker_inactive_route(void)
{
#ifdef HAVE_THREADS
   static video_driver_t driver;
   static uint32_t pixels[8 * 2];
   static const char *const dp[] = {
      "Built-in Screen", "DP Screen", "DP Screen" };
   static const char *const hdmi[] = {
      "Built-in Screen", "HDMI Screen", "HDMI Screen" };
   uint8_t buffer[3];
   unsigned char expected_route[VIDEO_WINDOWS_ROUTE_FRAME_BYTES];
   video_windows_route_t saved_windows_route;
   const video_driver_t *threaded = NULL;
   void *data = NULL;
   video_info_t info;
   thread_video_t *thr;
   const video_views_redraw_t *retained;
   unsigned active_serial, active_retry, active_restore, active_edit1;
   unsigned gen, gen_was, serial_was, saved_frame_gen;
   unsigned core_flags = runloop_state_get_ptr()->current_core.flags;
   settings_t *settings = config_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();

   memset(&driver, 0, sizeof(driver));
   memset(&info, 0, sizeof(info));
   memset(&mapping_close_drv, 0, sizeof(mapping_close_drv));
   memset(&inactive_route_drv, 0, sizeof(inactive_route_drv));
   driver.init          = snapshot_init;
   driver.frame         = inactive_route_frame;
   driver.free          = snapshot_free;
   driver.viewport_info = redraw_viewport;
   driver.read_viewport = layout_retained_read;
   driver.ident         = "inactive_route";
   info.input_scale     = 1;
   info.rgb32           = true;

   layout_pair_begin();
   layout_retained_displays(false, false);
   layout_pair_displays(dp, 3);
   layout_display_set("DP Screen", VIDEO_SCREEN_LAYOUT_VERTICAL);
   layout_pair_map_packed(3, 1, 1);

   if (video_init_thread(&threaded, &data, &driver, info))
   {
      thr                     = (thread_video_t*)data;
      video_st->current_video = (video_driver_t*)threaded;
      video_st->data          = data;
      runloop_state_get_ptr()->current_core.flags |= RETRO_CORE_FLAG_INITED;

      video_driver_edit_window(1);
      video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
      video_thread_wait_idle();
      active_serial  = window_test_seen.serial;
      active_retry   = window_test_seen.retry;
      active_restore = window_test_seen.restore;
      active_edit1   = window_test_seen.settings[1].edit;
      gen            = mapping_close_drv.win_gen[VIDEO_WINDOWS_PRESENTATION];
      memcpy(expected_route, video_st->views_published.window_route,
            sizeof(expected_route));
      CHECK(video_st->views_published.windows_active);
      retained = video_thread_retained_views(NULL);
      CHECK(retained && retained->windows_active);
      CHECK(mapping_close_drv.held.live == (1u << VIDEO_WINDOWS_PRESENTATION));
      layout_retained_expect(2, VIDEO_SCREEN_LAYOUT_VERTICAL,
            VIDEO_SCREEN_LAYOUT_VERTICAL, LAYOUT_PAIR_VERTICAL, 2u, 5u);

      /* Active -> inactive while refused or packing-incompatible:
       * retained active route, Swap pair, identity and held close stay. */
      settings->bools.video_windows_enable = false;
      layout_pair_map_packed(3, 2, 2);
      layout_display_set("Built-in Screen", VIDEO_SCREEN_LAYOUT_HORIZONTAL);
      layout_retained_refuse = true;
      video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
      video_thread_wait_idle();
      layout_retained_refuse = false;
      CHECK(!video_st->views_published.windows_active);
      retained = video_thread_retained_views(NULL);
      CHECK(retained && retained->windows_active);
      CHECK(threaded->read_viewport(data, buffer, false));
      layout_retained_expect(2, VIDEO_SCREEN_LAYOUT_VERTICAL,
            VIDEO_SCREEN_LAYOUT_VERTICAL, LAYOUT_PAIR_VERTICAL, 2u, 5u);
      CHECK(window_test_seen.serial == active_serial);
      CHECK(window_test_seen.retry == active_retry);
      CHECK(window_test_seen.restore == active_restore);
      CHECK(window_test_seen.settings[1].edit == active_edit1);

      video_driver_frame(NULL, 8, 2, 0);
      video_thread_wait_idle();
      CHECK(layout_retained_repeat);
      layout_retained_expect(2, VIDEO_SCREEN_LAYOUT_VERTICAL,
            VIDEO_SCREEN_LAYOUT_VERTICAL, LAYOUT_PAIR_VERTICAL, 2u, 5u);
      CHECK(window_test_seen.restore == active_restore);
      CHECK(window_test_seen.settings[1].edit == active_edit1);

      layout_retained_displays(false, true);
      mapping_close_queue(VIDEO_WINDOWS_PRESENTATION, gen, true);
      CHECK(threaded->read_viewport(data, buffer, false));
      CHECK(!window_test_handed);
      CHECK(mapping_close_drv.held.live == 0);
      CHECK(mapping_close_drv.held.closed_screens == 6u);
      CHECK((retro_atomic_load_acquire_int(
                  &video_st->windows_close_edit[1]) & 1) != 0);
      CHECK((retro_atomic_load_acquire_int(
                  &video_st->windows_close_edit[2]) & 1) != 0);
      layout_retained_displays(false, false);
      video_driver_restore_windows();

      /* Accepting the inactive frame clears windows_active; subsequent
       * cached redraws and packing repeats use no stale route. */
      video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
      video_thread_wait_idle();
      CHECK(!window_test_handed);
      retained = video_thread_retained_views(NULL);
      CHECK(retained && !retained->windows_active);
      CHECK(threaded->read_viewport(data, buffer, false));
      CHECK(!window_test_handed);
      CHECK(window_test_settings.screen_layout
            == VIDEO_SCREEN_LAYOUT_HORIZONTAL);
      layout_pair_map_packed(3, 1, 1);
      layout_retained_refuse = true;
      video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
      video_thread_wait_idle();
      layout_retained_refuse = false;
      video_driver_frame(NULL, 8, 2, 0);
      video_thread_wait_idle();
      CHECK(layout_retained_repeat && !window_test_handed);
      video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
      video_thread_wait_idle();

      /* Inactive -> inactive updates copy zero dormant route bytes across
       * source capture, seqlatch publish/read, ring slots and retained. */
      saved_windows_route = video_st->windows_route;
      saved_frame_gen     = video_st->windows_routes.frame_gen;
      memset(&video_st->windows_route, 0xa5, VIDEO_WINDOWS_ROUTE_FRAME_BYTES);
      video_st->windows_routes.frame_gen++;
      memset(video_st->views_published.window_route, 0x5a,
            sizeof(video_st->views_published.window_route));
      route_box_tail_fill(&video_st->views_redraw_box, 0x33333333);
      memset(video_st->views_redraw.window_route, 0x22,
            sizeof(video_st->views_redraw.window_route));
      memset(thr->frame.slot[0].views.window_route, 0x11,
            sizeof(thr->frame.slot[0].views.window_route));
      memset(thr->frame.slot[1].views.window_route, 0x11,
            sizeof(thr->frame.slot[1].views.window_route));
      memset(((video_views_redraw_t*)retained)->window_route, 0x11,
            VIDEO_WINDOWS_ROUTE_FRAME_BYTES);

      serial_was                    = video_st->views_published.serial;
      inactive_route_drv.build_info = true;
      inactive_route_drv.built_ok   = false;
      layout_display_set("Built-in Screen", VIDEO_SCREEN_LAYOUT_HYBRID);
      swap_test_set(false);
      video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
      video_thread_wait_idle();
      layout_pair_map_packed(3, 2, 2);
      swap_test_set(true);
      video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
      video_thread_wait_idle();
      inactive_route_drv.build_info = false;

      CHECK(video_st->views_published.serial >= serial_was + 2);
      CHECK(inactive_route_drv.built_ok);
      CHECK(inactive_route_drv.built.views_settings.screen_layout
            == VIDEO_SCREEN_LAYOUT_HYBRID);
      CHECK(video_st->views_redraw.serial == video_st->views_published.serial);
      CHECK(!video_st->views_redraw.windows_active);
      retained = video_thread_retained_views(NULL);
      CHECK(retained && retained->serial == video_st->views_published.serial);
      CHECK(!retained->windows_active);
      CHECK(threaded->read_viewport(data, buffer, false));
      CHECK(!window_test_handed);
      CHECK(window_test_settings.screen_layout == VIDEO_SCREEN_LAYOUT_HYBRID);
      CHECK(window_test_seen_views.swap == LAYOUT_PAIR_HYBRID(2));

      CHECK(route_bytes_filled(video_st->views_published.window_route,
               sizeof(video_st->views_published.window_route), 0x5a));
      CHECK(route_box_tail_is(&video_st->views_redraw_box, 0x33333333));
      CHECK(route_bytes_filled(video_st->views_redraw.window_route,
               sizeof(video_st->views_redraw.window_route), 0x22));
      CHECK(route_bytes_filled(thr->frame.slot[0].views.window_route,
               sizeof(thr->frame.slot[0].views.window_route), 0x11));
      CHECK(route_bytes_filled(thr->frame.slot[1].views.window_route,
               sizeof(thr->frame.slot[1].views.window_route), 0x11));
      CHECK(route_bytes_filled(retained->window_route,
               VIDEO_WINDOWS_ROUTE_FRAME_BYTES, 0x11));

      video_st->windows_route            = saved_windows_route;
      video_st->windows_routes.frame_gen = saved_frame_gen;

      /* Inactive retained -> refused active frame never leaks the refused
       * frame's route on cached redraw or packing repeat. */
      settings->bools.video_windows_enable = true;
      layout_pair_map_packed(3, 1, 1);
      layout_display_set("Built-in Screen", VIDEO_SCREEN_LAYOUT_VERTICAL);
      layout_display_set("DP Screen", VIDEO_SCREEN_LAYOUT_VERTICAL);
      layout_retained_refuse = true;
      video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
      video_thread_wait_idle();
      layout_retained_refuse = false;
      CHECK(video_st->views_published.windows_active);
      retained = video_thread_retained_views(NULL);
      CHECK(retained && !retained->windows_active);
      CHECK(threaded->read_viewport(data, buffer, false));
      CHECK(!window_test_handed);
      CHECK(window_test_settings.screen_layout == VIDEO_SCREEN_LAYOUT_HYBRID);
      CHECK(window_test_seen_views.swap == LAYOUT_PAIR_HYBRID(2));
      video_driver_frame(NULL, 8, 2, 0);
      video_thread_wait_idle();
      CHECK(layout_retained_repeat && !window_test_handed);
      CHECK(window_test_settings.screen_layout == VIDEO_SCREEN_LAYOUT_HYBRID);

      /* Inactive -> active accepted frame transfers the complete route. */
      inactive_route_drv.build_info = true;
      inactive_route_drv.built_ok   = false;
      video_driver_frame(pixels, 8, 2, 8 * sizeof(pixels[0]));
      video_thread_wait_idle();
      inactive_route_drv.build_info = false;
      retained = video_thread_retained_views(NULL);
      CHECK(inactive_route_drv.built_ok);
      CHECK(retained && retained->windows_active);
      CHECK(video_st->views_redraw.windows_active);
      CHECK(!memcmp(video_st->views_redraw.window_route,
               video_st->views_published.window_route,
               sizeof(video_st->views_redraw.window_route)));
      CHECK(!memcmp(retained->window_route,
               video_st->views_published.window_route,
               VIDEO_WINDOWS_ROUTE_FRAME_BYTES));
      CHECK(threaded->read_viewport(data, buffer, false));
      layout_retained_expect(2, VIDEO_SCREEN_LAYOUT_VERTICAL,
            VIDEO_SCREEN_LAYOUT_VERTICAL, LAYOUT_PAIR_VERTICAL, 2u, 5u);
      CHECK(window_test_seen.settings[1].edit == active_edit1 + 1);

      /* Active -> active main-layout-only updates advance serial without
       * bumping frame_gen and must still transfer the active route. */
      gen_was    = video_st->windows_routes.frame_gen;
      serial_was = video_st->views_published.serial;
      memcpy(expected_route, video_st->views_published.window_route,
            sizeof(expected_route));
      memset(thr->frame.slot[0].views.window_route, 0x44,
            sizeof(thr->frame.slot[0].views.window_route));
      memset(thr->frame.slot[1].views.window_route, 0x44,
            sizeof(thr->frame.slot[1].views.window_route));
      memset(((video_views_redraw_t*)retained)->window_route, 0x44,
            VIDEO_WINDOWS_ROUTE_FRAME_BYTES);
      memset(video_st->views_redraw.window_route, 0x44,
            sizeof(video_st->views_redraw.window_route));

      inactive_route_drv.build_info = true;
      layout_display_set("Built-in Screen", VIDEO_SCREEN_LAYOUT_HORIZONTAL);
      video_driver_frame(NULL, 8, 2, 0);
      video_thread_wait_idle();
      layout_display_set("Built-in Screen", VIDEO_SCREEN_LAYOUT_HYBRID);
      video_driver_frame(NULL, 8, 2, 0);
      video_thread_wait_idle();
      inactive_route_drv.build_info = false;

      CHECK(video_st->windows_routes.frame_gen == gen_was);
      CHECK(video_st->views_published.serial == serial_was + 2);
      CHECK(!memcmp(thr->frame.slot[0].views.window_route, expected_route,
               sizeof(expected_route)));
      CHECK(!memcmp(thr->frame.slot[1].views.window_route, expected_route,
               sizeof(expected_route)));
      CHECK(!memcmp(video_st->views_redraw.window_route, expected_route,
               sizeof(expected_route)));
      retained = video_thread_retained_views(NULL);
      CHECK(retained && !memcmp(retained->window_route, expected_route,
               sizeof(expected_route)));
      CHECK(threaded->read_viewport(data, buffer, false));
      layout_retained_expect(2, VIDEO_SCREEN_LAYOUT_HYBRID,
            VIDEO_SCREEN_LAYOUT_VERTICAL, LAYOUT_PAIR_VERTICAL, 2u, 5u);

      /* Active -> active route-changing update advances frame_gen. */
      layout_pair_displays(hdmi, 3);
      layout_display_set("HDMI Screen", VIDEO_SCREEN_LAYOUT_HORIZONTAL);
      video_driver_frame(NULL, 8, 2, 0);
      video_thread_wait_idle();
      CHECK(video_st->windows_routes.frame_gen != gen_was);
      CHECK(threaded->read_viewport(data, buffer, false));
      layout_retained_expect(3, VIDEO_SCREEN_LAYOUT_HYBRID,
            VIDEO_SCREEN_LAYOUT_HORIZONTAL, LAYOUT_PAIR_VERTICAL, 2u, 5u);

      /* Clearing views drops windows_active without copying window_route. */
      route_box_tail_fill(&video_st->views_redraw_box, 0x33333333);
      video_driver_clear_views();
      CHECK(!video_st->views_published.windows_active);
      CHECK(route_box_tail_is(&video_st->views_redraw_box, 0x33333333));

      threaded->free(data);
      video_st->current_video = &window_test_driver;
      video_st->data          = &window_test_driver;
      runloop_state_get_ptr()->current_core.flags = core_flags;
   }
   else
      CHECK(false);
   layout_pair_end();
#endif
}

/* The last frame trades @pair, in the main window's views and in the
 * windows' alike */
static bool layout_pair_is(uint32_t pair)
{
   const video_driver_state_t *video_st = video_state_get_ptr();
   return    window_test_seen_views.swap == pair
          && video_st->views_core.swap   == pair
          && (  !window_test_handed
             || (  window_test_seen.core.swap     == pair
                && window_test_seen.core.place    == window_test_seen_views.place
                && window_test_seen.core.emphasis == window_test_seen_views.emphasis
                && window_test_seen.core_gen      == video_st->views_core_gen));
}

/* All of the last frame goes by one list: with "DP Screen" (@listed) the
 * three screens are on that, in RetroArch's window (@own 1) or in a
 * placed one, else they are on the panel */
static bool layout_move_shows(bool listed, unsigned own)
{
   const bool placed     = listed && !own;
   const unsigned main_l = (listed && own) ? VIDEO_SCREEN_LAYOUT_HYBRID
      : VIDEO_SCREEN_LAYOUT_VERTICAL;
   return    window_test_handed
          && window_test_settings.screen_layout == main_l
          && window_test_seen.display == (placed ? 2u : 0u)
          && window_test_seen.plan.main_mask == (placed ? 0u : 7u)
          && window_test_seen.window_screens[VIDEO_WINDOWS_PRESENTATION]
             == (placed ? 7u : 0u)
          && (  !placed || window_test_seen.layout.layout
                == VIDEO_SCREEN_LAYOUT_HYBRID)
          && layout_pair_is(listed ? LAYOUT_PAIR_HYBRID(2)
                : LAYOUT_PAIR_VERTICAL);
}

/* The display all screens name goes: the next frame has RetroArch's
 * display's layout, the pair that picks, and no window */
static void test_layout_display_move(void)
{
   static const char *const displays[3] = {
      "DP Screen", "DP Screen", "DP Screen" };
   unsigned own;
   layout_pair_begin();
   layout_pair_displays(displays, 3);
   for (own = 0; own < 2; own++)
   {
      layout_placed_list(1);
      layout_display_frame();
      CHECK(layout_move_shows(false, 0));
      layout_placed_list_on(2, own);
      layout_display_frame();
      CHECK(layout_move_shows(true, own));
      layout_placed_list(1);
      layout_display_frame();
      CHECK(layout_move_shows(false, 0));
   }
   layout_pair_end();
}

/* A list that comes after the runloop's poll is the next frame's for all
 * it shows, whichever way that is drawn */
static void test_layout_display_after_poll(void)
{
   static void (*const shows[])(void) = {
      window_test_run, window_test_repeat, window_test_paused };
   static const char *const displays[3] = {
      "DP Screen", "DP Screen", "DP Screen" };
   unsigned i;
   layout_pair_begin();
   layout_pair_displays(displays, 3);
   layout_placed_list(1);
   layout_display_frame();
   for (i = 0; i < 2 * ARRAY_SIZE(shows); i++)
   {
      const unsigned own = i & 1;
      CHECK(!video_driver_hdr_main_poll());
      layout_placed_list_on(2, own);
      shows[i / 2]();
      CHECK(layout_move_shows(true, own));
      CHECK(string_is_equal(video_driver_main_display_key(),
               own ? "DP Screen" : "Built-in Screen"));
      CHECK(!video_driver_hdr_main_poll());
      layout_placed_list(1);
      shows[i / 2]();
      CHECK(layout_move_shows(false, 0));
      CHECK(string_is_equal(video_driver_main_display_key(),
               "Built-in Screen"));
   }
   layout_pair_end();
}

static void test_layout_display_log_after_frame(void)
{
   const char *message = "[Video] Main window display: \"DP-2\".";
   const bool verbose  = verbosity_is_enabled();
   layout_display_begin();
   layout_display_list(0);
   layout_display_frame();
   layout_display_set("DP-2", VIDEO_SCREEN_LAYOUT_HYBRID);
   hdr_window_slot(0, "DP-2", 2, 350.0f, 150.0f);
   CHECK(video_driver_hdr_main()->mode == 0);
   CHECK(!video_driver_hdr_main_poll());

   retro_main_log_file_init(layer_test_log_path, false);
   verbosity_enable();
   layout_display_list(1);
   window_test_run();
   CHECK(string_is_equal(video_driver_main_display_key(), "DP-2"));
   CHECK(layout_display_shows(VIDEO_SCREEN_LAYOUT_HYBRID));
   CHECK(layer_test_logged(message) == 0);
   CHECK(video_driver_hdr_main_poll());
   CHECK(video_driver_hdr_main_poll());
   video_driver_hdr_main_adopt();
   CHECK(video_driver_hdr_main()->mode == 2);
   CHECK(layer_test_logged(message) == 1);
   if (!verbose)
      verbosity_disable();
   retro_main_log_file_deinit();
   layout_display_end();
}

#ifdef HAVE_OPENXR
/* A headset that publishes a list when the frame being made asks it
 * whether it shows: @user's count and own display */
static unsigned layout_headset_publishes(void *user)
{
   unsigned *list = (unsigned*)user;
   if (list[0])
      layout_placed_list_on(list[0], list[1]);
   list[0] = 0;
   return VIDEO_XR_HEADSET_PRESENTING;
}
#endif

/* One that comes while a frame is made is none of that frame's, and all
 * of the next */
static void test_layout_display_within_frame(void)
{
#ifdef HAVE_OPENXR
   static const char *const displays[3] = {
      "DP Screen", "DP Screen", "DP Screen" };
   video_xr_host_t host;
   unsigned i;
   unsigned list[2] = { 0, 0 };
   layout_pair_begin();
   layout_pair_displays(displays, 3);
   layout_placed_list(1);
   layout_display_frame();
   memset(&host, 0, sizeof(host));
   host.state = layout_headset_publishes;
   host.user  = list;
   video_driver_set_xr_host(&host);
   for (i = 0; i < 4; i++)
   {
      const unsigned own = i / 2;
      const bool listed  = (i & 1) != 0;
      CHECK(!video_driver_hdr_main_poll());
      list[0] = listed ? 1 : 2;
      list[1] = listed ? 0 : own;
      window_test_run();
      CHECK(!list[0]);
      CHECK(layout_move_shows(listed, own));
      window_test_run();
      CHECK(layout_move_shows(!listed, own));
   }
   video_driver_set_xr_host(NULL);
   layout_pair_end();
#endif
}

/* One pair for the frame, by the layout of the display with the most
 * screens; an inset is none, and RetroArch's display wins a tie */
static void test_layout_pair_most_screens(void)
{
   static const struct
   {
      const char *displays[5];
      unsigned count;
      unsigned main_places;
      unsigned places;
      uint32_t pair;
   } cases[] = {
      { { "Built-in Screen", "DP Screen", "DP Screen" },
         3, 0x1, 0x6, LAYOUT_PAIR_HYBRID(2) },
      { { "Built-in Screen", "Built-in Screen", "DP Screen" },
         3, 0x3, 0x4, LAYOUT_PAIR_VERTICAL },
      { { "Built-in Screen", VIDEO_WINDOW_DISPLAY_BOTH, "DP Screen" },
         3, 0x3, 0x6, LAYOUT_PAIR_VERTICAL },
      { { "Built-in Screen", "DP Screen", "over:2", "over:2",
            "Built-in Screen" },
         5, 0x11, 0xe, LAYOUT_PAIR_VERTICAL } };
   settings_t *settings = config_get_ptr();
   unsigned i;
   layout_pair_begin();
   for (i = 0; i < ARRAY_SIZE(cases); i++)
   {
      layout_pair_map(cases[i].count);
      layout_pair_displays(cases[i].displays, cases[i].count);
      layout_display_frame();
      CHECK(window_test_seen.display == 2);
      CHECK(window_test_seen.window_places[VIDEO_WINDOWS_PRESENTATION]
            == cases[i].places);
      /* The plan is after the trade */
      CHECK(window_test_seen.plan.main_mask == video_views_swapped(
               &window_test_seen.core, cases[i].main_places));
      CHECK(layout_pair_is(cases[i].pair));
   }
   /* One without a layout of its own has the default's say */
   layout_pair_map(3);
   layout_pair_displays(cases[0].displays, 3);
   layout_display_set(NULL, VIDEO_SCREEN_LAYOUT_HYBRID);
   video_driver_screen_layout_clear("DP Screen");
   layout_display_frame();
   CHECK(window_test_settings.screen_layout == VIDEO_SCREEN_LAYOUT_VERTICAL);
   CHECK(layout_pair_is(LAYOUT_PAIR_HYBRID(2)));
   /* No windows, whatever the last frame's showed */
   settings->bools.video_windows_enable = false;
   layout_display_frame();
   CHECK(!window_test_handed);
   CHECK(layout_pair_is(LAYOUT_PAIR_VERTICAL));
   layout_pair_end();
}

/* Equal frames change no map, though the pair is not the one the main
 * window's own layout would pick */
static void test_layout_core_gen_steady(void)
{
   static const char *const displays[3] = {
      "Built-in Screen", "DP Screen", "DP Screen" };
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   unsigned c, i, gen;
   layout_pair_begin();
   layout_pair_displays(displays, 3);
   for (c = 0; c < 4; c++)
   {
      settings->bools.video_windows_enable = !(c & 2);
      swap_test_set((c & 1) != 0);
      layout_display_frame();
      CHECK(layout_pair_is(!(c & 1) ? 0
               : (c & 2) ? LAYOUT_PAIR_VERTICAL : LAYOUT_PAIR_HYBRID(2)));
      gen = video_st->views_core_gen;
      for (i = 0; i < 10; i++)
      {
         layout_display_frame();
         CHECK(video_st->views_core_gen == gen);
         CHECK(!window_test_handed || window_test_seen.core_gen == gen);
      }
   }
   layout_pair_end();
}

/* The default's key and those of layout_pair_begin()'s displays */
static const char *const layout_next_keys[3] = {
   NULL, "Built-in Screen", "DP Screen" };

/* Next Screen Layout steps the layout of layout_next_keys[@most] alone, to
 * the one returned */
static unsigned layout_next_steps(unsigned most, unsigned ticked)
{
   video_layout_values_t was[3], now;
   bool own[3];
   unsigned k;
   unsigned layout = VIDEO_SCREEN_LAYOUT_LAST;
   for (k = 0; k < 3; k++)
      own[k] = video_driver_screen_layout_get(layout_next_keys[k], &was[k]);
   CHECK(own[most] == (most != 0));
   CHECK(video_driver_screen_layout_next(ticked, &layout)
         == VIDEO_LAYOUT_DONE);
   CHECK(layout != was[most].layout);
   CHECK(layout == video_views_next_layout(was[most].layout, ticked));
   was[most].layout = layout;
   for (k = 0; k < 3; k++)
   {
      CHECK(video_driver_screen_layout_get(layout_next_keys[k], &now)
            == own[k]);
      CHECK(screens_layout_is(&now, &was[own[k] ? k : 0]));
   }
   return layout;
}

/* Next Screen Layout is for the display with the most screens,
 * RetroArch's on a tie: its own layout changes, or without one the
 * default. A session's screens and a headset's have the default. */
static void test_layout_next_display(void)
{
   static const struct
   {
      const char *displays[3];
      bool windows;
      unsigned most;   /* in layout_next_keys */
   } cases[] = {
      { { "Built-in Screen", "DP Screen", "DP Screen" }, true, 2 },
      { { "Built-in Screen", "Built-in Screen", "DP Screen" }, true, 1 },
      { { "Built-in Screen", VIDEO_WINDOW_DISPLAY_BOTH, "DP Screen" },
         true, 1 },
      /* The last windows shown go for nothing */
      { { "Built-in Screen", "DP Screen", "DP Screen" }, false, 1 } };
   const unsigned all             = 0x3b;   /* but Auto */
   const unsigned rows            = 0x3;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   unsigned c, i, layout;
#ifdef HAVE_OPENXR
   unsigned state                 = VIDEO_XR_HEADSET_PRESENTING
                                  | VIDEO_XR_HEADSET_VISIBLE;
   video_xr_host_t host;
#endif
   for (c = 0; c < 2 * ARRAY_SIZE(cases); c++)
   {
      const unsigned most = cases[c / 2].most;
      const bool own      = !(c & 1);
      layout_pair_begin();
      layout_pair_displays(cases[c / 2].displays, 3);
      layout_display_frame();
      settings->bools.video_windows_enable = cases[c / 2].windows;
      layout_display_frame();
      if (!own)
         video_driver_screen_layout_clear(layout_next_keys[most]);
      /* The first time before a frame has seen that */
      for (i = 0; i < 2; i++)
      {
         layout = layout_next_steps(own ? most : 0, all);
         layout_display_frame();
         CHECK((most == 2 ? window_test_seen.layout.layout
                  : window_test_settings.screen_layout) == layout);
      }
      layout_pair_end();
   }

   layout_pair_begin();
   layout_pair_displays(cases[0].displays, 3);
   video_st->views.num_units = 2;
   video_st->views.unit[2]   = 1;
   video_st->views_gen++;
   layout_display_frame();
   CHECK(window_test_seen_views.num_units == 2);
   layout_next_steps(0, rows);
   layout_pair_map(3);
   layout_display_frame();
   layout_next_steps(2, all);
#ifdef HAVE_OPENXR
   memset(&host, 0, sizeof(host));
   host.state = menu_test_headset_state;
   host.user  = &state;
   video_driver_set_xr_host(&host);
   /* Before a frame has seen the headset, and after */
   layout_next_steps(0, rows);
   layout_display_frame();
   layout_next_steps(0, rows);
   video_driver_set_xr_host(NULL);
#endif
   layout_pair_end();
}

/* Split Frame Into Screens gives a core that sends no map its own layouts,
 * from the first frame it splits until the core is unloaded, and nothing
 * else a views core has */
static void test_layout_split_store(void)
{
   static const char name[]       = "video_views split";
   static const struct
   {
      const char *text;
      bool in_use;
      bool layouts;
   } files[] = {
      { "video_screen_swap = \"false\"\n", false, true },
      { "video_layout_display3_name = \"DP-1\"\n"
        "video_layout_display3_gap = \"4\"\n", false, true },
      { "video_screen_gap = \"4\"\n"
        "video_screen2_size = \"50\"\n", true, true },
      { "video_screen2_size = \"50\"\n", true, false },
      { "video_screen_layout = \"9\"\n"
        "video_layout_display1_layout = \"4\"\n", false, false },
      { "video_screen_gap = \"4\"\n"
        "video_screen2_size = \"none\"\n", true, true } };
   const unsigned gap             =
      VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_GAP);
   video_driver_state_t *video_st = video_state_get_ptr();
   video_screen_prefs_t *prefs    = &video_st->screen_prefs;
   settings_t *settings           = config_get_ptr();
   video_layout_values_t values;
   video_screen_values_t screen;
   config_file_t *conf;
   char path[PATH_MAX_LENGTH];
   char text[64];
   unsigned i;
   load_fixture("");
   screens_file_begin(name, path, sizeof(path));
   memset(&screen, 0, sizeof(screen));
   /* The core's first start, and one that finds its file */
   for (i = 0; i < 2; i++)
   {
      const unsigned layout = i ? VIDEO_SCREEN_LAYOUT_HYBRID
         : VIDEO_SCREEN_LAYOUT_VERTICAL;
      window_test_begin();
      settings->bools.video_windows_enable = false;
      video_driver_clear_views();
      screens_test_core();
      strlcpy(prefs->library_name, name, sizeof(prefs->library_name));
      CHECK(config_load_video_screen_prefs(name, prefs, screens_shaders())
            == (i != 0));
      CHECK(!prefs->in_use && prefs->layouts_in_use == (i != 0));
      video_driver_screen_layout_get(NULL, &values);
      CHECK(values.layout == layout);
      settings->uints.video_split_screens = VIDEO_SPLIT_SCREENS_STACKED;
      window_test_run();
      CHECK(window_test_seen_views.num_screens == 2);
      CHECK(window_test_settings.screen_layout == layout);
      CHECK(!prefs->in_use && prefs->layouts_in_use);
      CHECK(video_driver_screen_layout_get("DP-1", &values) == (i != 0));

      settings->flags &= ~SETTINGS_FLG_MODIFIED;
      layout_display_set(NULL, VIDEO_SCREEN_LAYOUT_HYBRID);
      layout_display_set("DP-1", VIDEO_SCREEN_LAYOUT_SINGLE);
      CHECK(settings->uints.video_screen_layout
            == VIDEO_SCREEN_LAYOUT_VERTICAL);
      CHECK(!(settings->flags & SETTINGS_FLG_MODIFIED));
      window_test_repeat();
      CHECK(window_test_settings.screen_layout == VIDEO_SCREEN_LAYOUT_HYBRID);
      /* A screen's own choice stays the global one */
      screen.size = 40 + i;
      video_driver_screen_set(1,
            VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SIZE), &screen);
      CHECK(settings->uints.video_screen_size[1] == 40 + i);
      CHECK(!prefs->set[1]);

      settings->uints.video_split_screens = VIDEO_SPLIT_SCREENS_OFF;
      window_test_run();
      CHECK(!video_st->views_presented);
      video_driver_screen_layout_get(NULL, &values);
      CHECK(values.layout == VIDEO_SCREEN_LAYOUT_HYBRID);
      values.gap = 5 + i;
      video_driver_screen_layout_set(NULL, gap, &values);
      CHECK(!settings->uints.video_screen_gap);
      CHECK(!prefs->in_use);
      window_test_end();
      runloop_event_deinit_core();
      CHECK(!prefs->layouts_in_use);
      video_driver_screen_layout_get(NULL, &values);
      CHECK(values.layout == VIDEO_SCREEN_LAYOUT_VERTICAL && !values.gap);
      conf = config_file_new_from_path_to_string(path);
      CHECK(conf != NULL);
      if (conf)
      {
         CHECK(!screens_file_keys(conf));
         CHECK(screens_file_layout_keys(conf) == 2);
         CHECK(config_get_array(conf, "video_screen_layout", text,
                  sizeof(text)) && string_is_equal(text, "4"));
         CHECK(config_get_array(conf, "video_screen_gap", text,
                  sizeof(text)) && string_is_equal(text, i ? "6" : "5"));
         CHECK(config_get_array(conf, "video_layout_display1_layout", text,
                  sizeof(text)) && string_is_equal(text, "5"));
         config_file_free(conf);
      }
   }

   /* Without content the frames are no core's */
   window_test_begin();
   settings->bools.video_windows_enable = false;
   video_driver_clear_views();
   screens_test_core_done();
   settings->uints.video_split_screens  = VIDEO_SPLIT_SCREENS_STACKED;
   window_test_run();
   CHECK(window_test_seen_views.num_screens == 2);
   CHECK(!prefs->layouts_in_use);
   window_test_end();

   for (i = 0; i < ARRAY_SIZE(files); i++)
   {
      screens_file_write(path, files[i].text);
      screens_test_core();
      CHECK(config_load_video_screen_prefs(name, prefs, screens_shaders()));
      CHECK(prefs->in_use == files[i].in_use);
      CHECK(prefs->layouts_in_use == files[i].layouts);
   }
   screens_test_core_done();
   filestream_delete(path);
   screens_file_end();
   load_fixture("");
}

/* A new list before a frame can number the displays another way: Next
 * Screen Layout still steps the one the last frame had the most screens
 * on */
static void test_layout_next_relisted(void)
{
   static const char *const displays[3] = {
      "Built-in Screen", "DP Screen", "DP Screen" };
   video_window_display_t list[2];
   unsigned taken;
   layout_pair_begin();
   layout_pair_displays(displays, 3);
   layout_display_frame();
   taken = video_driver_window_displays_taken();
   window_test_display(&list[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN, false,
         "DP Screen");
   window_test_display(&list[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN, true,
         "Built-in Screen");
   video_driver_publish_window_displays(list, 2);
   video_driver_hdr_main_poll();
   CHECK(video_driver_window_displays_taken() != taken);
   layout_next_steps(2, 0x3b);
   layout_pair_end();
}

/* The displays are asked for once a frame has shown two screens to lay
 * out, and until the core is unloaded */
static void test_window_displays_wanted(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   settings_t *settings = config_get_ptr();
   load_fixture("");
   video_driver_clear_views();
   screens_test_core();
   window_test_begin();
   settings->bools.video_windows_enable = false;
   /* Two in the map, and no frame yet or none drawn as views */
   CHECK(!video_driver_window_displays_wanted());
   window_test_flags = 0;
   window_test_run();
   CHECK(!video_driver_window_displays_wanted());
   window_test_flags = 1u << GFX_CTX_FLAGS_VIDEO_VIEWS;
   window_test_one_screen(false);
   window_test_run();
   CHECK(window_test_placements() == 1);
   CHECK(!video_driver_window_displays_wanted());
   window_test_one_screen(true);
   window_test_run();
   CHECK(window_test_placements());
   CHECK(!video_driver_window_displays_wanted());
   screens_test_map(&map, views, screens, RETRO_VIDEO_SCREEN_SHOW_OVER,
         RETRO_VIDEO_SCREEN_STATE_ACTIVE);
   CHECK(video_driver_set_views(&map));
   window_test_run();
   CHECK(window_test_placements() == 2);
   CHECK(!video_driver_window_displays_wanted());

   window_test_views();
   CHECK(!video_driver_window_displays_wanted());
   window_test_run();
   CHECK(video_driver_window_displays_wanted());
   window_test_one_screen(false);
   window_test_run();
   CHECK(video_driver_window_displays_wanted());
   /* The core's unload */
   video_driver_clear_views();
   CHECK(!video_driver_window_displays_wanted());
   window_test_run();
   CHECK(!video_driver_window_displays_wanted());

   settings->uints.video_split_screens = VIDEO_SPLIT_SCREENS_STACKED;
   window_test_run();
   CHECK(window_test_seen_views.num_screens == 2);
   CHECK(video_driver_window_displays_wanted());
   window_test_end();
   CHECK(!video_driver_window_displays_wanted());
   screens_test_core_done();
   load_fixture("");
}

/* @first and @second as the Displays of Game Screens 1 and 2, with
 * RetroArch on the first of two monitors, or of a phone's two panels */
static void swap_test_displays(bool monitors, const char *first,
      const char *second)
{
   video_window_display_t displays[2];
   settings_t *settings = config_get_ptr();
   window_test_display(&displays[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "RA-A");
   window_test_display(&displays[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "RA-B");
   displays[0].monitor = displays[1].monitor = monitors;
   strlcpy(settings->arrays.video_screen_display[0], first,
         sizeof(settings->arrays.video_screen_display[0]));
   strlcpy(settings->arrays.video_screen_display[1], second,
         sizeof(settings->arrays.video_screen_display[1]));
   video_driver_publish_window_displays(displays, 2);
   window_test_run();
}

/* Swap Screens and both Displays back at their defaults, and no window */
static void swap_test_end(void)
{
   unsigned w;
   settings_t *settings = config_get_ptr();
   video_driver_screen_layout_set(NULL,
         VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_SWAP), NULL);
   settings->uints.video_menu_follows          = 0;
   settings->arrays.video_screen_display[0][0] = '\0';
   settings->arrays.video_screen_display[1][0] = '\0';
   for (w = 1; w < 3; w++)
      video_driver_publish_window_layout(w, 0, 0, NULL, NULL, 0, 0);
   video_driver_publish_window_displays(NULL, 0);
   video_driver_restore_windows();
   window_test_run();
   input_driver_hold_clear();
   window_test_end();
}

/* A driver that made the last frame's windows, @windows */
static void swap_test_make(video_windows_held_t *held, unsigned windows)
{
   unsigned w, retire, create;
   memset(held, 0, sizeof(*held));
   video_windows_steps(held, &window_test_seen, &retire, &create);
   CHECK(!retire && create == windows);
   held->live = create;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (create & (1u << w))
         held->display[w] = window_test_seen.display;
}

/* Whether the last frame leaves that driver's windows as they are */
static bool swap_test_kept(video_windows_held_t *held)
{
   unsigned retire, create;
   video_windows_steps(held, &window_test_seen, &retire, &create);
   return !retire && !create && !held->update;
}

/* Window @w drawn from the last frame as a driver draws it, in the slot
 * lent for it: the one screen it shows */
static unsigned swap_test_draw(unsigned w, unsigned generation)
{
   const unsigned dims                = VIDEO_SCALE_PACK(640, 480);
   const video_views_layout_t *layout = video_driver_window_layout_lent(
         &window_test_seen, &window_test_settings, w,
         window_test_seen.window_screens[w], dims);
   unsigned shown                     = (layout->num_placements == 1)
      ? layout->placements[0].view : RETRO_VIDEO_VIEWS_MAX;
   video_driver_publish_window_layout(w, generation,
         window_test_seen.display, layout, &window_test_seen.core,
         window_test_seen.core_dims, dims);
   return shown;
}

/* The screen under the middle of window @w, for a mouse and a touch */
static unsigned swap_test_touch(unsigned w, unsigned generation)
{
   input_pointer_frame_t frame;
   input_video_window_t window;
   uint32_t mouse, touch;
   const uint32_t at = w ? VIDEO_POS_PACK(320, 240)
      : VIDEO_POS_PACK(400, 240);
   memset(&frame, 0, sizeof(frame));
   memset(&window, 0, sizeof(window));
   frame.pos         = at;
   window.window     = w;
   window.generation = generation;
   input_driver_publish_window_pointers(&frame, &window, 1, 0);
   mouse = input_driver_device_pos(0, RETRO_DEVICE_POINTER, 0);
   input_driver_publish_window_touches(&at, &window, 1, 1, 1);
   touch = input_driver_device_pos(0, RETRO_DEVICE_POINTER, 0);
   input_driver_publish_pointers(&frame, 0, 0);
   input_driver_publish_touches(&at, 0, 0, 0);
   if (mouse != touch || touch == VIDEO_POS_PACK(-0x8000, -0x8000))
      return RETRO_VIDEO_VIEWS_MAX;
   return window_test_pixel(VIDEO_POS_X(touch), 8) / 4;
}

/* Swap Screens trades what the main window and a screen's own window
 * show in the next frame shown, whichever way that is, and touches
 * follow. The windows, the route and the settings stay as they are, and
 * the fullscreen hotkey is for the screen whose window it is. */
static void test_swap_windows(void)
{
   static void (*const shows[])(void) = {
      window_test_run, window_test_repeat, window_test_paused,
      window_test_menu_up };
   /* Game Screen 2 on another monitor; Game Screen 1 there, in the spare
    * id; Game Screen 2 on a phone's second panel, the menu with it */
   static const struct
   {
      const char *first;
      const char *second;
      unsigned window;
      unsigned own;
      bool monitors;
   } cases[] = {
      { "", "RA-B", 1, 1, true },
      { "RA-B", VIDEO_WINDOW_DISPLAY_MAIN, 2, 0, true },
      { "", "", VIDEO_WINDOWS_PRESENTATION, 1, false }
   };
   static video_windows_held_t held;
   static video_windows_route_t route;
   static video_window_settings_t kept[RETRO_VIDEO_VIEWS_MAX];
   video_window_ui_target_t menu;
   unsigned c, i, step, gen, retire, create;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   bool *fullscreen               =
      settings->bools.video_screen_window_fullscreen;
   load_fixture("");
   window_test_begin();
   window_test_driver.focus = window_test_focus;
   window_test_has_focus    = true;
   for (c = 0; c < ARRAY_SIZE(cases); c++)
   {
      const unsigned w   = cases[c].window;
      const unsigned own = cases[c].own;
      settings->uints.video_menu_follows = cases[c].monitors ? 0 : 1;
      swap_test_set(false);
      swap_test_displays(cases[c].monitors, cases[c].first,
            cases[c].second);
      CHECK(window_test_seen.monitors == cases[c].monitors);
      swap_test_make(&held, 1u << w);
      gen = video_driver_window_generation();
      CHECK(swap_test_draw(w, gen) == own);
      window_test_run();
      for (i = 0; i < ARRAY_SIZE(shows); i++)
         for (step = 0; step < 3; step++)
         {
            const unsigned shown = (step == 1) ? !own : own;
            swap_test_set(step == 1);
            shows[i]();
            CHECK(window_test_seen.window_screens[w] == 1u << shown);
            CHECK(window_test_seen.window_places[w]  == 1u << own);
            CHECK(window_test_seen.plan.separate_mask == 1u << shown);
            CHECK(window_test_seen.plan.main_mask     == 1u << !shown);
            CHECK(window_test_seen_layout.num_placements == 1);
            CHECK(window_test_seen_layout.placements[0].view == !shown);
            CHECK(swap_test_kept(&held));
            CHECK(swap_test_draw(w, gen)  == shown);
            CHECK(swap_test_touch(w, gen) == shown);
            CHECK(swap_test_touch(0, 0)   == !shown);
            if (!step)
            {
               route = video_st->windows_route;
               menu  = video_st->windows_ui[VIDEO_WINDOW_UI_MENU];
               memcpy(kept, window_test_seen.settings, sizeof(kept));
               CHECK(menu.window == (cases[c].monitors ? 0 : w));
            }
            CHECK(!memcmp(&route, &video_st->windows_route, sizeof(route)));
            CHECK(!memcmp(&menu, &video_st->windows_ui[VIDEO_WINDOW_UI_MENU],
                     sizeof(menu)));
            CHECK(!memcmp(kept, window_test_seen.settings, sizeof(kept)));
            CHECK(string_is_equal(settings->arrays.video_screen_display[0],
                     cases[c].first));
            CHECK(string_is_equal(settings->arrays.video_screen_display[1],
                     cases[c].second));
         }
      swap_test_set(true);
      window_test_run();
      video_driver_publish_window_focus(w, gen, true);
      CHECK(swap_test_draw(w, gen) == !own);
      /* A display's Presentation has no windowed mode */
      CHECK(video_driver_window_fullscreen_toggle() == cases[c].monitors);
      CHECK(fullscreen[own] == cases[c].monitors && !fullscreen[!own]);
      window_test_run();
      video_windows_steps(&held, &window_test_seen, &retire, &create);
      CHECK(!retire && !create
            && held.update == (cases[c].monitors ? 1u << w : 0));
      fullscreen[own] = false;
      video_driver_publish_window_layout(w, 0, 0, NULL, NULL, 0, 0);
   }
   /* Each in a window of its own: those trade, and the main window still
    * shows neither */
   settings->uints.video_menu_follows = 0;
   swap_test_set(false);
   swap_test_displays(true, "RA-B", "RA-B");
   swap_test_make(&held, 0x6u);
   CHECK(window_test_placements() == 0);
   swap_test_set(true);
   window_test_run();
   CHECK(window_test_seen.window_screens[1] == 1u);
   CHECK(window_test_seen.window_screens[2] == 2u);
   CHECK(window_test_seen.window_places[1]  == 2u);
   CHECK(window_test_seen.window_places[2]  == 1u);
   CHECK(window_test_seen.plan.main_mask == 0u);
   CHECK(window_test_placements() == 0);
   CHECK(swap_test_kept(&held));
   swap_test_end();
}

/* A window moved while swapped, or just before Swap Screens is toggled,
 * saves its bounds to the screen whose window it is */
static void test_swap_window_bounds(void)
{
   /* The swap a window is moved under, and that of the frame that saves */
   static const bool swaps[][2] = {
      { true, true }, { true, false }, { false, true } };
   static video_windows_held_t held;
   settings_t *settings = config_get_ptr();
   unsigned *pos        = settings->uints.video_screen_window_pos;
   unsigned *dims       = settings->uints.video_screen_window_dims;
   bool *pos_set        = settings->bools.video_screen_window_pos_set;
   unsigned c, i;
   load_fixture("");
   window_test_begin();
   /* Game Screen 2's window, then Game Screen 1's, by its spare id */
   for (c = 0; c < 2; c++)
   {
      const unsigned w   = c ? 2 : 1;
      const unsigned own = !c;
      pos[0]     = pos[1]     = 0;
      dims[0]    = dims[1]    = 0;
      pos_set[0] = pos_set[1] = false;
      swap_test_set(true);
      swap_test_displays(true, c ? "RA-B" : "",
            c ? VIDEO_WINDOW_DISPLAY_MAIN : "RA-B");
      CHECK(window_test_seen.window_screens[w] == 1u << !own);
      swap_test_make(&held, 1u << w);
      for (i = 0; i < ARRAY_SIZE(swaps); i++)
      {
         const unsigned to   = VIDEO_POS_PACK(100 * (i + 1), 50);
         const unsigned size = VIDEO_SCALE_PACK(600 + i, 400);
         swap_test_set(swaps[i][0]);
         window_test_run();
         CHECK(swap_test_kept(&held));
         video_driver_publish_window_bounds(w, held.made_screens[w],
               held.made[w].edit, to, size, true);
         video_windows_held_saved(&held, w, to, size, true);
         swap_test_set(swaps[i][1]);
         window_test_run();
         CHECK(window_test_seen.window_screens[w]
               == 1u << (swaps[i][1] ? !own : own));
         CHECK(pos[own] == to && dims[own] == size && pos_set[own]);
         CHECK(!pos[!own] && !dims[!own] && !pos_set[!own]);
         /* Saved where the window is: it is not moved again */
         CHECK(swap_test_kept(&held));
      }
   }
   pos[0]     = 0;
   dims[0]    = 0;
   pos_set[0] = false;
   swap_test_end();
}

/* A window closed, or that the renderer could not make or keep, while
 * swapped: the screen it showed is back in the main window, beside or
 * without the other as the Displays say, and the window stays gone
 * until its own screen's rows, a restore or a retry ask for it again */
static void test_swap_window_close(void)
{
   static video_windows_held_t held;
   unsigned c, i, create, retire;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   load_fixture("");
   window_test_begin();
   swap_test_set(true);
   for (c = 0; c < 6; c++)
   {
      /* Game Screen 2's window, Game Screen 1's, and Game Screen 2's
       * with Game Screen 1 in another */
      const unsigned w    = (c / 2 == 1) ? 2 : 1;
      const unsigned own  = (c / 2 != 1);
      const bool other    = c / 2 == 2;
      const bool user     = !(c & 1);
      const unsigned rest = other ? 1u : 3u;
      swap_test_displays(true, c / 2 ? "RA-B" : "",
            (c / 2 == 1) ? VIDEO_WINDOW_DISPLAY_MAIN : "RA-B");
      CHECK(window_test_seen.window_screens[w] == 1u << !own);
      CHECK(window_test_seen.window_places[w]  == 1u << own);
      CHECK(window_test_placements() == !other);
      swap_test_make(&held, (1u << w) | (other ? 4u : 0));
      if (user)
      {
         video_driver_close_windows(&window_test_seen,
               window_test_seen.window_places[w]);
         held.closed_edit[w] = window_test_seen.settings[w].edit;
         held.closed        |= 1u << w;
      }
      else
      {
         video_driver_attach_windows(window_test_seen.window_places[w],
               window_test_seen.retry);
         held.failed        |= 1u << w;
      }
      held.live &= ~(1u << w);
      /* Swap Screens does not open it again, nor the other screen's rows
       * one that was closed */
      for (i = 0; i < 6; i++)
      {
         if (user && i == 2)
            video_driver_edit_window(!own);
         swap_test_set(i != 4);
         window_test_run();
         CHECK((user ? video_st->windows_closed_attached
                  : video_st->windows_forced_attached) == 1u << own);
         CHECK(window_test_seen.plan.main_mask
               == ((other && i == 4) ? 2u : rest));
         CHECK(window_test_placements() == (other ? 1 : 2));
         CHECK(!window_test_seen.window_screens[w]);
         CHECK(!window_test_seen.window_places[w]);
         CHECK(window_test_seen.window_places[2] == (other ? 1u : 0u));
         video_windows_steps(&held, &window_test_seen, &retire, &create);
         CHECK(!retire && !create);
      }
      CHECK(string_is_equal(settings->arrays.video_screen_display[own],
               "RA-B"));
      /* Its own screen's rows do, or the next retry */
      if (user)
         video_driver_edit_window(own);
      else
         video_driver_retry_windows();
      window_test_run();
      CHECK(window_test_seen.window_screens[w] == 1u << !own);
      CHECK(window_test_seen.window_places[w]  == 1u << own);
      video_windows_steps(&held, &window_test_seen, &retire, &create);
      CHECK(!retire && create == 1u << w);
   }
   swap_test_end();
}

/* Which of the two views @layout draws wider; 2 when neither, or when it
 * does not draw both */
static unsigned screens_layout_large(const video_views_layout_t *layout)
{
   const video_views_placement_t *a = &layout->placements[0];
   const video_views_placement_t *b = &layout->placements[1];
   if (     layout->num_placements != 2 || a->view == b->view
         || VIDEO_SCALE_W(a->dst.dims) == VIDEO_SCALE_W(b->dst.dims))
      return 2;
   return VIDEO_SCALE_W(a->dst.dims) > VIDEO_SCALE_W(b->dst.dims)
      ? a->view : b->view;
}

/* The core's emphasis: its first at once, a later one when 30 frames
 * drawn had it, repeats not counted, and a new core's first at once.
 * Large + Small draws that screen large; Vertical draws both alike. */
static void test_layout_emphasis_frame(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   static const unsigned layouts[2] = {
      VIDEO_SCREEN_LAYOUT_VERTICAL, VIDEO_SCREEN_LAYOUT_LARGE_SMALL };
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   struct retro_video_views map;
   unsigned i, l;
   for (l = 0; l < ARRAY_SIZE(layouts); l++)
   {
      const unsigned was = l ? 0 : 2;
      const unsigned now = l ? 1 : 2;
      settings->uints.video_screen_layout = layouts[l];
      null_refresh_begin(&map, views, screens);
      CHECK(window_test_seen_views.emphasis == 0x1u);
      CHECK(screens_layout_large(&window_test_seen_layout) == was);
      screens[0].flags &= ~RETRO_VIDEO_SCREEN_FLAG_EMPHASIS;
      screens[1].flags  = RETRO_VIDEO_SCREEN_FLAG_EMPHASIS;
      CHECK(video_driver_set_views(&map));
      for (i = 1; i < VIDEO_VIEWS_EMPHASIS_HOLD; i++)
      {
         window_test_run();
         CHECK(window_test_seen_views.emphasis == 0x1u);
         CHECK(screens_layout_large(&window_test_seen_layout) == was);
         window_test_repeat();
         CHECK(window_test_seen_views.emphasis == 0x1u);
         CHECK(screens_layout_large(&window_test_seen_layout) == was);
      }
      window_test_run();
      CHECK(window_test_seen_views.emphasis == 0x2u);
      CHECK(screens_layout_large(&window_test_seen_layout) == now);
      null_refresh_end();
      CHECK(video_st->views_emphasis.valid);
      null_refresh_begin(&map, views, screens);
      CHECK(window_test_seen_views.emphasis == 0x1u);
      CHECK(screens_layout_large(&window_test_seen_layout) == was);
      null_refresh_end();
   }
   settings->uints.video_screen_layout = VIDEO_SCREEN_LAYOUT_VERTICAL;
}

/* A core's load clears the last one's hold */
static void test_layout_emphasis_core_init(void)
{
   video_views_emphasis_t *emphasis =
      &video_state_get_ptr()->views_emphasis;
   enum rarch_core_type type        = CORE_TYPE_DUMMY;
   video_views_emphasis_take(emphasis, 0x2u);
   /* Ends at the content, which this harness has none of */
   command_event(CMD_EVENT_CORE_INIT, &type);
   CHECK(video_views_emphasis_take(emphasis, 0x1u) == 0x1u);
   command_event(CMD_EVENT_CORE_DEINIT, NULL);
}

/* The core's order places its screens, a repeat's too, in the main
 * window and a separate one */
static void test_layout_order_frame(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   const video_views_layout_t *window;
   settings_t *settings = config_get_ptr();
   const unsigned dims  = VIDEO_SCALE_PACK(640, 480);
   null_refresh_begin(&map, views, screens);
   CHECK(screens_layout_first(&window_test_seen_layout) == 0);
   screens[0].order = 2;
   screens[1].order = 1;
   CHECK(video_driver_set_views(&map));
   window_test_repeat();
   CHECK(window_test_seen_views.place == 0x12u);
   CHECK(screens_layout_first(&window_test_seen_layout) == 1);
   window_test_run();
   CHECK(screens_layout_first(&window_test_seen_layout) == 1);

   /* Both screens in screen 2's window */
   screens[0].order = 1;
   screens[1].order = 2;
   settings->bools.video_windows_enable = true;
   CHECK(video_driver_set_views(&map));
   window_test_run();
   CHECK(window_test_seen.plan.separate_mask == 2u);
   window = video_driver_window_layout_lent(&window_test_seen,
         &window_test_settings, 1, 0x3u, dims);
   CHECK(window && screens_layout_first(window) == 0);
   screens[0].order = 2;
   screens[1].order = 1;
   CHECK(video_driver_set_views(&map));
   window_test_repeat();
   window = video_driver_window_layout_lent(&window_test_seen,
         &window_test_settings, 1, 0x3u, dims);
   CHECK(window && screens_layout_first(window) == 1);
   video_driver_publish_window_layout(1, 0, 0, NULL, NULL, 0, 0);
   null_refresh_end();
}

/* A redraw draws an image screen with the handles last published, not
 * the main thread's, which may be part way through the next frame */
static void test_screens_redraw_image(void)
{
#ifdef HAVE_THREADS
   static video_driver_t driver;
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_screen_image dsi;
   struct retro_video_views map;
   const video_driver_t *threaded = NULL;
   void *data                     = NULL;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   video_info_t info;
   memset(&driver, 0, sizeof(driver));
   memset(&info, 0, sizeof(info));
   driver.init          = snapshot_init;
   driver.frame         = window_test_frame;
   driver.free          = snapshot_free;
   driver.viewport_info = redraw_viewport;
   driver.read_viewport = redraw_read_viewport;
   driver.ident         = "redraw";
   info.input_scale     = 1;
   info.rgb32           = true;
   images_test_frames_begin();
   settings->bools.video_windows_enable = true;
   strlcpy(settings->arrays.video_screen_display[2],
         VIDEO_WINDOW_DISPLAY_MAIN,
         sizeof(settings->arrays.video_screen_display[2]));
   images_test_pattern(1);
   images_test_picture(screens_test_dsi_pixels, 1);
   screens_test_dsi_small(&map, views, screens, &dsi);
   screens[2].image  = &images_test_image;
   screens[2].show   = RETRO_VIDEO_SCREEN_SHOW_OVER;
   screens[2].anchor = RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT;
   screens[2].size   = 0.25f;
   CHECK(video_driver_set_views(&map));
   if (video_init_thread(&threaded, &data, &driver, info))
   {
      video_st->thread_wrapper_active = false;
      window_test_run();
      CHECK(screens_test_image_placed(2, VIDEO_VIEWS_PLACEMENT_INSET) == 1);
      CHECK(window_test_seen_views.image_tex[2] == 101);
      memset(&window_test_seen_layout, 0, sizeof(window_test_seen_layout));
      memset(&window_test_seen_views, 0, sizeof(window_test_seen_views));
      window_test_redraw(threaded, data);
      CHECK(screens_test_image_placed(2, VIDEO_VIEWS_PLACEMENT_INSET) == 1);
      CHECK(window_test_seen_views.image_tex[2] == 101);
      /* Again, the main thread part way through the next frame */
      video_st->views_core.image_tex[2]  = 0;
      video_st->views_frame.image_tex[2] = 0;
      memset(&window_test_seen_layout, 0, sizeof(window_test_seen_layout));
      memset(&window_test_seen_views, 0, sizeof(window_test_seen_views));
      window_test_redraw(threaded, data);
      CHECK(screens_test_image_placed(2, VIDEO_VIEWS_PLACEMENT_INSET) == 1);
      CHECK(window_test_seen_views.image_tex[2] == 101);
      threaded->free(data);
   }
   else
      CHECK(false);
   settings->arrays.video_screen_display[2][0] = '\0';
   memset(screens_test_dsi_pixels, 0, sizeof(screens_test_dsi_pixels));
   window_test_end();
#endif
}

/* screens_test_map()'s two screens and its VMU, screen 1 with NO_SHADER
 * and a user None on screen 2 */
static void screens_test_shader_map(struct retro_video_views *map,
      struct retro_video_view *views, struct retro_video_screen *screens)
{
   video_screen_values_t values;
   screens_test_map(map, views, screens, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
         RETRO_VIDEO_SCREEN_STATE_ACTIVE);
   map->num_screens  = 3;
   screens[1].flags |= RETRO_VIDEO_SCREEN_FLAG_NO_SHADER;
   CHECK(video_driver_set_views(map));
   memset(&values, 0, sizeof(values));
   values.shader = VIDEO_SCREEN_SHADER_NONE;
   video_driver_screen_set(2, VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SHADER),
         &values);
}

static void screens_test_presets_begin(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   screens_presets_write();
   strlcpy(screens_saved_shader_dir, settings->paths.directory_video_shader,
         sizeof(screens_saved_shader_dir));
   strlcpy(settings->paths.directory_video_shader, screens_preset_dir,
         sizeof(settings->paths.directory_video_shader));
   screens_saved_presets               = video_st->screen_presets;
   screens_saved_shader_enable         = settings->bools.video_shader_enable;
   video_st->screen_presets            = 1u << RARCH_SHADER_SLANG;
   settings->bools.video_shader_enable = true;
}

/* After the content's unload: the driver's teardown frees what it held */
static void screens_test_presets_end(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   strlcpy(settings->paths.directory_video_shader, screens_saved_shader_dir,
         sizeof(settings->paths.directory_video_shader));
   video_st->screen_presets            = screens_saved_presets;
   settings->bools.video_shader_enable = screens_saved_shader_enable;
   video_screen_shaders_driver_gone(screens_shaders());
   CHECK(!screens_shaders()->retired);
}

/* Screen @s's lent preset and its generation in @map, through its slot */
static const struct video_shader *screens_own_preset(
      const video_views_map_t *map, unsigned s)
{
   unsigned slot = VIDEO_VIEWS_NIBBLE(map->own_slot, s);
   return slot < VIDEO_SCREEN_SHADERS_SLOTS ? map->own_preset[slot] : NULL;
}

static int screens_own_gen(const video_views_map_t *map, unsigned s)
{
   unsigned slot = VIDEO_VIEWS_NIBBLE(map->own_slot, s);
   return slot < VIDEO_SCREEN_SHADERS_SLOTS ? map->own_gen[slot] : 0;
}

/* Each frame's None screens, and every screen's resolved Filter */
static void test_screen_shader_map_frame(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   video_screen_values_t values;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   bool saved_smooth              = settings->bools.video_smooth;
   const unsigned shader          =
      VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SHADER);
   const unsigned filter          =
      VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_FILTER);
   settings->bools.video_smooth = true;
   screens_test_core();
   window_test_begin();
   screens_test_shader_map(&map, views, screens);
   window_test_run();
   CHECK(video_st->views_frame.unshaded == 0x6u);
   CHECK(window_test_seen_views.unshaded == 0x6u);
   /* SHARP on 1 and 2 */
   CHECK(video_st->views_frame.nearest == 0x6u);
   CHECK(window_test_seen_views.nearest == 0x6u);
   /* Same as Game over NO_SHADER; a user Sharp, and Smooth over SHARP */
   memset(&values, 0, sizeof(values));
   values.shader = VIDEO_SCREEN_SHADER_GAME;
   video_driver_screen_set(1, shader, &values);
   values.filter = VIDEO_SCREEN_FILTER_SHARP;
   video_driver_screen_set(0, filter, &values);
   values.filter = VIDEO_SCREEN_FILTER_SMOOTH;
   video_driver_screen_set(2, filter, &values);
   window_test_run();
   CHECK(video_st->views_frame.unshaded == 0x4u);
   CHECK(video_st->views_frame.nearest == 0x3u);
   CHECK(window_test_seen_views.nearest == 0x3u);
   /* With no entry, the global Bilinear Filtering */
   video_driver_screen_set(0, filter, NULL);
   window_test_run();
   CHECK(video_st->views_frame.nearest == 0x2u);
   settings->bools.video_smooth = false;
   window_test_run();
   CHECK(video_st->views_frame.nearest == 0x3u);
   CHECK(video_st->views_frame.unshaded == 0x4u);
   /* a.slangp on screen 2 in place of its user None; NO_SHADER's None
    * on 1 again */
   screens_test_presets_begin();
   video_driver_screen_set(1, shader, NULL);
   video_driver_screen_set_shader(2, "a.slangp");
   window_test_run();
   CHECK(video_st->views_frame.unshaded == 0x2u);
   CHECK(video_st->views_frame.own == 0x4u);
   CHECK(window_test_seen_views.unshaded == 0x2u);
   CHECK(window_test_seen_views.own == 0x4u);
   CHECK(screens_own_preset(&window_test_seen_views, 2) != NULL);
   settings->bools.video_smooth = saved_smooth;
   window_test_end();
   screens_test_core_done();
   screens_test_presets_end();
}

/* Without screen information no screen is unshaded, whatever the
 * entries, and every screen takes Bilinear Filtering */
static void test_screen_shader_no_screens(void)
{
   video_screen_values_t values;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   bool saved_smooth              = settings->bools.video_smooth;
   screens_test_core();
   window_test_begin();
   CHECK(!video_st->views_screens.count);
   memset(&values, 0, sizeof(values));
   values.shader = VIDEO_SCREEN_SHADER_NONE;
   values.filter = VIDEO_SCREEN_FILTER_SHARP;
   video_driver_screen_set(0, VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SHADER)
         | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_FILTER), &values);
   settings->bools.video_smooth = true;
   window_test_run();
   CHECK(window_test_seen_views.num_views == 2);
   CHECK(!video_st->views_frame.unshaded && !video_st->views_frame.nearest);
   settings->bools.video_smooth = false;
   window_test_run();
   CHECK(!video_st->views_frame.unshaded
         && video_st->views_frame.nearest == 0x3u);
   CHECK(!window_test_seen_views.unshaded
         && window_test_seen_views.nearest == 0x3u);
   /* Nor any screen's own file */
   screens_test_presets_begin();
   video_driver_screen_set_shader(1, "a.slangp");
   CHECK(video_driver_screen_get(1, &values) == 0
         && values.shader == VIDEO_SCREEN_SHADER_FILE);
   window_test_run();
   CHECK(!video_st->views_frame.own && !video_st->views_frame.unshaded);
   CHECK(!window_test_seen_views.own);
   settings->bools.video_smooth = saved_smooth;
   window_test_end();
   screens_test_core_done();
   screens_test_presets_end();
}

#ifdef HAVE_THREADS
/* screens_test_shader_map() with a user On and a.slangp on screen 0, as
 * drawn */
static bool screens_test_shader_seen(void)
{
   return window_test_seen_views.unshaded     == 0x6u
       && window_test_seen_views.nearest      == 0x6u
       && window_test_seen_views.integer      == 0x3u
       && window_test_seen_views.integer_core == 0x2u
       && window_test_seen_views.own          == 0x1u
       && screens_own_preset(&window_test_seen_views, 0)
          == screens_seen_preset
       && screens_own_gen(&window_test_seen_views, 0) == screens_seen_gen;
}
#endif

/* A redraw draws the last presented frame's unshaded, nearest, integer
 * and own bits and its lent presets, not zeros or the main thread's next
 * frame's */
static void test_screen_shader_redraw_box(void)
{
#ifdef HAVE_THREADS
   static video_driver_t driver;
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   video_screen_values_t values;
   const video_driver_t *threaded = NULL;
   void *data                     = NULL;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   bool saved_smooth              = settings->bools.video_smooth;
   bool saved_integer             = settings->bools.video_scale_integer;
   video_info_t info;
   memset(&driver, 0, sizeof(driver));
   memset(&info, 0, sizeof(info));
   driver.init          = snapshot_init;
   driver.frame         = window_test_frame;
   driver.free          = snapshot_free;
   driver.viewport_info = redraw_viewport;
   driver.read_viewport = redraw_read_viewport;
   driver.ident         = "redraw";
   info.input_scale     = 1;
   info.rgb32           = true;
   settings->bools.video_smooth        = true;
   settings->bools.video_scale_integer = false;
   screens_test_core();
   screens_test_presets_begin();
   window_test_begin();
   screens_test_shader_map(&map, views, screens);
   memset(&values, 0, sizeof(values));
   values.integer = VIDEO_SCREEN_INTEGER_ON;
   video_driver_screen_set(0,
         VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_INTEGER), &values);
   video_driver_screen_set_shader(0, "a.slangp");
   if (video_init_thread(&threaded, &data, &driver, info))
   {
      video_st->thread_wrapper_active = false;
      window_test_run();
      screens_seen_preset = screens_own_preset(&video_st->views_frame, 0);
      screens_seen_gen    = screens_own_gen(&video_st->views_frame, 0);
      CHECK(screens_seen_preset && screens_seen_gen > 0);
      CHECK(screens_test_shader_seen());
      memset(&window_test_seen_views, 0, sizeof(window_test_seen_views));
      window_test_redraw(threaded, data);
      CHECK(screens_test_shader_seen());
      /* Again, the main thread part way through the next frame */
      video_st->views_core.unshaded      = 0x1u;
      video_st->views_core.nearest       = 0x1u;
      video_st->views_core.integer       = 0x4u;
      video_st->views_core.integer_core  = 0x4u;
      video_st->views_frame.unshaded     = 0x1u;
      video_st->views_frame.nearest      = 0x1u;
      video_st->views_frame.integer      = 0x4u;
      video_st->views_frame.integer_core = 0x4u;
      video_st->views_core.own           = 0;
      video_st->views_frame.own          = 0;
      memset(video_st->views_core.own_preset, 0,
            sizeof(video_st->views_core.own_preset));
      memset(video_st->views_frame.own_preset, 0,
            sizeof(video_st->views_frame.own_preset));
      memset(video_st->views_core.own_gen, 0,
            sizeof(video_st->views_core.own_gen));
      memset(video_st->views_frame.own_gen, 0,
            sizeof(video_st->views_frame.own_gen));
      memset(&window_test_seen_views, 0, sizeof(window_test_seen_views));
      window_test_redraw(threaded, data);
      CHECK(screens_test_shader_seen());
      threaded->free(data);
   }
   else
      CHECK(false);
   settings->bools.video_smooth        = saved_smooth;
   settings->bools.video_scale_integer = saved_integer;
   window_test_end();
   screens_test_core_done();
   screens_test_presets_end();
#endif
}

/* With Video Shaders off, or shaders toggled off for the frame, from the
 * first frame: a file screen is drawn as None, a Same as Game screen is
 * in neither mask */
static void test_screen_shader_off_cold(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
#ifdef HAVE_MENU
   static struct video_shader toggled;
#endif
   struct retro_video_views map;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
#ifdef HAVE_MENU
   struct video_shader *saved_menu = video_st->menu_driver_shader;
#endif
   screens_test_core();
   screens_test_presets_begin();
   settings->bools.video_shader_enable = false;
   window_test_begin();
   screens_test_shader_map(&map, views, screens);
   video_driver_screen_set_shader(2, "a.slangp");
   window_test_run();
   CHECK(video_st->views_frame.unshaded == 0x6u);
   CHECK(window_test_seen_views.unshaded == 0x6u);
   CHECK(!video_st->views_frame.own && !window_test_seen_views.own);
#ifdef HAVE_MENU
   /* Video Shaders on, shaders toggled off */
   settings->bools.video_shader_enable = true;
   toggled.flags                = SHDR_FLAG_DISABLED;
   video_st->menu_driver_shader = &toggled;
   window_test_flags           |= 1u << GFX_CTX_FLAGS_SHADERS_SLANG;
   window_test_run();
   CHECK(window_test_seen_views.unshaded == 0x6u);
   CHECK(!window_test_seen_views.own);
   toggled.flags                = 0;
#else
   settings->bools.video_shader_enable = true;
#endif
   /* Both on: its own preset */
   window_test_run();
   CHECK(window_test_seen_views.unshaded == 0x2u);
   CHECK(window_test_seen_views.own == 0x4u);
#ifdef HAVE_MENU
   video_st->menu_driver_shader = saved_menu;
#endif
   window_test_end();
   screens_test_core_done();
   screens_test_presets_end();
}

/* One notification a failed file, numbered from 1: a missing file posts
 * once and later frames nothing; a generation the driver refuses posts
 * once */
static void test_screen_shader_notify(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   char expected[NAME_MAX_LENGTH];
   settings_t *settings = config_get_ptr();
   bool saved_font      = settings->bools.video_font_enable;
   unsigned slot;
   snprintf(expected, sizeof(expected),
         msg_hash_to_str(MSG_VIDEO_SCREEN_SHADER_FAILED), 3);
   /* The frame's own OSD would take it from the queue */
   settings->bools.video_font_enable = false;
   runloop_msg_queue_init();
   screens_test_core();
   screens_test_presets_begin();
   window_test_begin();
   screens_test_shader_map(&map, views, screens);
   video_driver_screen_set_shader(2, "missing.slangp");
   window_test_run();
   CHECK(window_test_seen_views.unshaded == 0x6u);
   CHECK(screens_test_msg(expected));
   CHECK(screens_test_msg(NULL));
   window_test_run();
   window_test_run();
   CHECK(screens_test_msg(NULL));
   video_driver_screen_set_shader(2, "a.slangp");
   window_test_run();
   CHECK(window_test_seen_views.own == 0x4u);
   CHECK(screens_test_msg(NULL));
   /* As a gl2 driver under a Cg main preset answers */
   slot = VIDEO_VIEWS_NIBBLE(window_test_seen_views.own_slot, 2);
   if (slot < VIDEO_SCREEN_SHADERS_SLOTS)
      retro_atomic_store_release_int(&screens_shaders()->report.refused[slot],
            screens_own_gen(&window_test_seen_views, 2));
   window_test_run();
   CHECK(!window_test_seen_views.own);
   CHECK(window_test_seen_views.unshaded == 0x6u);
   CHECK(screens_test_msg(expected));
   CHECK(screens_test_msg(NULL));
   window_test_run();
   CHECK(screens_test_msg(NULL));
   window_test_end();
   runloop_msg_queue_deinit();
   settings->bools.video_font_enable = saved_font;
   screens_test_core_done();
   screens_test_presets_end();
}

static bool screens_test_set_shader(void *data,
      enum rarch_shader_type type, const char *path)
{
   (void)data;
   (void)type;
   (void)path;
   return true;
}

static bool screens_test_load_step(void *data, shader_load_deferred_t *d)
{
   (void)data;
   (void)d;
   return false;
}

/* Screen 2's file refused at the generation drawn, as gl2 under a Cg
 * main preset answers: drawn as None. Returns that generation. */
static int screens_test_refuse(void)
{
   unsigned slot = VIDEO_VIEWS_NIBBLE(window_test_seen_views.own_slot, 2);
   int gen       = screens_own_gen(&window_test_seen_views, 2);
   if (slot < VIDEO_SCREEN_SHADERS_SLOTS)
      retro_atomic_store_release_int(&screens_shaders()->report.refused[slot],
            gen);
   window_test_run();
   CHECK(!window_test_seen_views.own);
   return gen;
}

/* A refused file runs again at a new generation once the main preset
 * changes: through set_shader, and at a deferred load's end */
static void test_screen_shader_main_changed(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   video_driver_state_t *video_st = video_state_get_ptr();
   shader_load_deferred_t *d      = &video_st->shader_deferred;
   int gen;
   runloop_msg_queue_init();
   screens_test_core();
   screens_test_presets_begin();
   window_test_begin();
   window_test_driver.set_shader       = screens_test_set_shader;
   window_test_driver.shader_load_step = screens_test_load_step;
   screens_test_shader_map(&map, views, screens);
   video_driver_screen_set_shader(2, "a.slangp");
   window_test_run();
   CHECK(window_test_seen_views.own == 0x4u);
   gen = screens_test_refuse();
   CHECK(video_shader_apply_shader(config_get_ptr(), RARCH_SHADER_SLANG,
            NULL, false));
   window_test_run();
   CHECK(window_test_seen_views.own == 0x4u);
   CHECK(screens_own_gen(&window_test_seen_views, 2) > gen);
   gen = screens_test_refuse();
   d->state          = SHADER_LOAD_DONE;
   d->preset_path[0] = '\0';
   video_driver_shader_deferred_tick();
   CHECK(d->state == SHADER_LOAD_IDLE);
   window_test_run();
   CHECK(window_test_seen_views.own == 0x4u);
   CHECK(screens_own_gen(&window_test_seen_views, 2) > gen);
   window_test_end();
   runloop_msg_queue_deinit();
   screens_test_core_done();
   screens_test_presets_end();
}

/* A driver restart while content runs keeps a screen's preset at a new
 * generation and leaves no map naming it; content closed (the unload,
 * then the drivers' teardown): the presets go, the report is cleared,
 * and the file loaded again gets a generation no earlier one had */
static void test_screen_shader_lifecycle(void)
{
   static struct retro_video_view views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   video_driver_state_t *video_st = video_state_get_ptr();
   video_screen_shaders_t *store  = screens_shaders();
   const struct video_shader *preset;
   unsigned slot, s;
   int gen;
   screens_test_core();
   screens_test_presets_begin();
   window_test_begin();
   screens_test_shader_map(&map, views, screens);
   video_driver_screen_set_shader(2, "a.slangp");
   window_test_run();
   preset = screens_own_preset(&window_test_seen_views, 2);
   gen    = screens_own_gen(&window_test_seen_views, 2);
   slot   = VIDEO_VIEWS_NIBBLE(window_test_seen_views.own_slot, 2);
   CHECK(preset && gen > 0 && slot < VIDEO_SCREEN_SHADERS_SLOTS);
   if (slot < VIDEO_SCREEN_SHADERS_SLOTS)
   {
      retro_atomic_store_release_int(&store->report.built[slot], gen);
      window_test_driver.free = window_test_free;
      video_driver_free_internal();
      CHECK(!retro_atomic_load_acquire_int(&store->report.built[slot]));
      CHECK(!video_st->views_core.own && !video_st->views_frame.own);
      for (s = 0; s < RETRO_VIDEO_SCREENS_MAX; s++)
         CHECK(   !video_st->views_core.own_preset[s]
               && !video_st->views_frame.own_preset[s]);
#ifdef HAVE_THREADS
      CHECK(!video_st->views_published.core.own_preset[slot]);
#endif
      video_st->data = &window_test_driver;
      video_st->poke = &window_test_poke;
      window_test_run();
      CHECK(screens_own_preset(&window_test_seen_views, 2) == preset);
      CHECK(screens_own_gen(&window_test_seen_views, 2) > gen);
      gen = screens_own_gen(&window_test_seen_views, 2);
      /* Content closed: unloaded, then the drivers go */
      retro_atomic_store_release_int(&store->report.built[slot], gen);
      video_st->screen_prefs.dirty = false;
      runloop_event_deinit_core();
      CHECK(!store->retired && !screens_shaders_alive());
      CHECK(!retro_atomic_load_acquire_int(&store->report.built[slot]));
      video_st->data = &window_test_driver;
      video_st->poke = &window_test_poke;
      /* The next content */
      screens_test_core();
      screens_test_shader_map(&map, views, screens);
      video_driver_screen_set_shader(2, "a.slangp");
      window_test_run();
      CHECK(screens_own_gen(&window_test_seen_views, 2) > gen);
   }
   window_test_end();
   screens_test_core_done();
   screens_test_presets_end();
}

/* Multi-hop OVER -> LAYER -> OVER -> root chains route onto the
 * outermost root's window even when the outer inset has a lower screen
 * index than the intermediate inset. */
static void test_window_multihop_over_layer_over(void)
{
   static struct retro_video_view views[5];
   static struct retro_video_screen screens[5];
   struct retro_video_views map;
   video_window_display_t monitors[2];
   video_screen_values_t v;
   video_driver_state_t *video_st = video_state_get_ptr();
   unsigned disp_bit = VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY);
   unsigned i;

   screens_test_core();
   window_test_begin();
   video_st->views_images = true;
   video_driver_views_publish_caps(
         VIDEO_VIEWS_CAP_BLENDS | VIDEO_VIEWS_CAP_UPRIGHT);

   memset(views, 0, sizeof(views));
   memset(screens, 0, sizeof(screens));
   memset(&map, 0, sizeof(map));
   for (i = 0; i < 5; i++)
   {
      views[i].x      = i;
      views[i].y      = 0;
      views[i].width  = 1;
      views[i].height = 2;
      views[i].screen = i;
   }
   screens[2].show   = RETRO_VIDEO_SCREEN_SHOW_OVER;
   screens[2].base   = 3;
   screens[3].show   = RETRO_VIDEO_SCREEN_SHOW_LAYER;
   screens[3].base   = 4;
   screens[3].blend  = RETRO_VIDEO_SCREEN_BLEND_ALPHA;
   screens[3].x      = 0.0f;
   screens[3].y      = 0.0f;
   screens[3].width  = 1.0f;
   screens[3].height = 1.0f;
   map.views         = views;
   map.num_views     = 5;
   map.flags         = RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   map.screens       = screens;
   map.num_screens   = 5;
   CHECK(video_driver_set_views(&map));

   /* Root 1 on Main; Screen 4 (user) over Screen 1; Layer 3 on Screen 4;
    * Screen 2 (core OVER, index 2 < 4) on Layer 3. */
   memset(&v, 0, sizeof(v));
   strlcpy(v.display, VIDEO_WINDOW_DISPLAY_MAIN, sizeof(v.display));
   video_driver_screen_set(1, disp_bit, &v);
   strlcpy(v.display, "over:2", sizeof(v.display));
   video_driver_screen_set(4, disp_bit, &v);

   window_test_run();
   CHECK(window_test_seen.core.over == ((1u << 2) | (1u << 4)));
   CHECK(window_test_seen.core.layer == (1u << 3));
   CHECK(!window_test_seen.plan.separate_mask);
   CHECK(window_test_seen.settings[2].mode == VIDEO_WINDOW_ATTACHED);

   /* Root 1 on a separate display: both inset 4 and outer inset 2 (index 2 < 4)
    * follow root 1 into window 1 without detaching screen 2. */
   window_test_display(&monitors[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         true, "\\\\.\\DISPLAY1");
   window_test_display(&monitors[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN,
         false, "\\\\.\\DISPLAY2");
   monitors[0].monitor = monitors[1].monitor = true;
   monitors[0].dims    = monitors[1].dims    = VIDEO_SCALE_PACK(1920, 1080);
   monitors[1].pos     = VIDEO_POS_PACK(1920, 0);
   video_driver_publish_window_displays(monitors, 2);
   strlcpy(v.display, "\\\\.\\DISPLAY2", sizeof(v.display));
   video_driver_screen_set(1, disp_bit, &v);
   window_test_run();
   CHECK(window_test_seen.plan.separate_mask == (1u << 1));
   CHECK(window_test_seen.window_screens[1]
         == ((1u << 1) | (1u << 2) | (1u << 4)));
   CHECK(!window_test_seen.window_screens[2]);
   CHECK(!window_test_seen.window_screens[4]);

   video_driver_screen_set(1, disp_bit, NULL);
   video_driver_screen_set(4, disp_bit, NULL);
   video_driver_publish_window_displays(NULL, 0);
   video_driver_views_publish_caps(0);
   window_test_end();
   screens_test_core_done();
}

/* A UI layer in another window lays out at its target's size, waiting
 * or not; one in the main window at the main window's UI size */
static void test_window_ui_layer_dims(void)
{
   static video_frame_info_t info;
   static video_windows_frame_t frame;
   memset(&info, 0, sizeof(info));
   memset(&frame, 0, sizeof(frame));
   info.dims = VIDEO_SCALE_PACK(800, 480);
   CHECK(video_frame_ui_layer_dims(&info, VIDEO_WINDOW_UI_MENU)
         == VIDEO_SCALE_PACK(800, 480));
   info.views_layout.ui_per_eye = true;
   info.views_layout.ui_dims    = VIDEO_SCALE_PACK(400, 480);
   CHECK(video_frame_ui_layer_dims(&info, VIDEO_WINDOW_UI_NOTIFICATIONS)
         == VIDEO_SCALE_PACK(400, 480));
   info.windows = &frame;
   frame.ui[VIDEO_WINDOW_UI_MENU].window = VIDEO_WINDOWS_PRESENTATION;
   frame.ui[VIDEO_WINDOW_UI_MENU].dims   = VIDEO_SCALE_PACK(1240, 1080);
   CHECK(video_frame_ui_layer_dims(&info, VIDEO_WINDOW_UI_MENU)
         == VIDEO_SCALE_PACK(1240, 1080));
   CHECK(video_frame_ui_layer_dims(&info, VIDEO_WINDOW_UI_NOTIFICATIONS)
         == VIDEO_SCALE_PACK(400, 480));
   frame.ui[VIDEO_WINDOW_UI_MENU].wait   = true;
   CHECK(video_frame_ui_layer_dims(&info, VIDEO_WINDOW_UI_MENU)
         == VIDEO_SCALE_PACK(1240, 1080));
   frame.ui[VIDEO_WINDOW_UI_MENU].window = 0;
   CHECK(video_frame_ui_layer_dims(&info, VIDEO_WINDOW_UI_MENU)
         == VIDEO_SCALE_PACK(400, 480));
   CHECK(video_frame_ui_layer_dims(&info, VIDEO_WINDOW_UI_LAYERS)
         == VIDEO_SCALE_PACK(400, 480));
}

#ifdef HAVE_GFX_WIDGETS
static gfx_display_ctx_draw_t logo_test_seen;
static unsigned logo_test_draws;

static void logo_test_draw(gfx_display_ctx_draw_t *draw, void *data,
      unsigned video_dims)
{
   (void)data;
   (void)video_dims;
   /* Inspect the borrowed vertices while the draw is live. */
   CHECK(draw->coords && draw->coords->color);
   if (draw->coords && draw->coords->color)
   {
      unsigned i;
      for (i = 0; i < 16; i++)
         CHECK(draw->coords->color[i] == 1.0f);
   }
   logo_test_seen = *draw;
   logo_test_draws++;
}

/* The idle logo: one quad, centred, a quarter of the shorter side; no
 * texture, nothing drawn */
static void test_window_idle_logo(void)
{
   static video_frame_info_t info;
   static gfx_display_ctx_driver_t driver;
   gfx_display_t *p_disp           = disp_get_ptr();
   gfx_display_ctx_driver_t *saved = p_disp->dispctx;
   memset(&info, 0, sizeof(info));
   memset(&driver, 0, sizeof(driver));
   driver.draw              = logo_test_draw;
   driver.handles_transform = true;
   p_disp->dispctx          = &driver;
   info.disp_userdata       = p_disp;
   info.dims                = VIDEO_SCALE_PACK(800, 480);
   logo_test_draws          = 0;
   gfx_widgets_draw_idle_logo(&info, 0);
   CHECK(logo_test_draws == 0);
   gfx_widgets_draw_idle_logo(&info, 7);
   CHECK(logo_test_draws == 1);
   CHECK(logo_test_seen.texture == 7);
   CHECK(logo_test_seen.dims == VIDEO_SCALE_PACK(120, 120));
   CHECK(logo_test_seen.pos
         == VIDEO_POS_PACK(VIDEO_PX(340.0f), VIDEO_PX(180.0f)));
   p_disp->dispctx = saved;
}
#endif

#if defined(HAVE_X11) || defined(HAVE_WAYLAND) || defined(NATIVE_SDL)
/* The 3DS map of test_window_pointer_mapping() for the screens' own
 * windows: Screen 2 is the lower screen, 320x240 at (240, 240) of an
 * 800x480 frame */
static void native_core_frame(video_windows_frame_t *snap)
{
   struct retro_video_view v[3];
   memset(snap, 0, sizeof(*snap));
   memset(v, 0, sizeof(v));
   v[0].width = v[1].width = 400;
   v[0].height = v[1].height = 240;
   v[1].x      = 400;
   v[0].eye    = RETRO_VIDEO_VIEW_EYE_LEFT;
   v[1].eye    = RETRO_VIDEO_VIEW_EYE_RIGHT;
   v[2].x      = 240;
   v[2].y      = 240;
   v[2].width  = 320;
   v[2].height = 240;
   v[2].screen = 1;
   CHECK(video_views_validate(v, 3, &snap->core));
   snap->core_dims = VIDEO_SCALE_PACK(800, 480);
}

/* Window 1's layout for its @dims pixels, published as a renderer
 * publishes it after drawing the window */
static void native_core_publish(const video_windows_frame_t *snap,
      unsigned generation, unsigned dims)
{
   static video_views_layout_t layout;
   video_views_layout_settings_t layout_settings;
   memset(&layout_settings, 0, sizeof(layout_settings));
   video_driver_window_layout_screens(snap, &layout_settings, 2u, dims,
         &layout);
   CHECK(layout.num_placements == 1);
   video_driver_publish_window_layout(1, generation, 0, &layout,
         &snap->core, snap->core_dims, dims);
}

/* Where native_core_frame()'s lower screen is drawn in a window of
 * @dims pixels: whole at its 4:3, centred. With s = min(W / 320,
 * H / 240) it is 320s x 240s at ((W - 320s) / 2, (H - 240s) / 2). */
static void native_core_rect(unsigned dims, int *x, int *y, int *w, int *h)
{
   double win_w = VIDEO_SCALE_W(dims);
   double win_h = VIDEO_SCALE_H(dims);
   double s     = win_w / 320.0;
   if (win_h / 240.0 < s)
      s = win_h / 240.0;
   *x = (int)floor((win_w - 320.0 * s) / 2.0 + 0.5);
   *y = (int)floor((win_h - 240.0 * s) / 2.0 + 0.5);
   *w = (int)floor(320.0 * s + 0.5);
   *h = (int)floor(240.0 * s + 0.5);
}

/* libretro's place of pixel @p of @size: -0x7fff at the first,
 * 0x7fff at the last, p * 0xffff / (size - 1) - 0x8000 between */
static int16_t native_core_norm(unsigned p, unsigned size)
{
   if (!p)
      return -0x7fff;
   if (p >= size - 1)
      return 0x7fff;
   return (int16_t)((long)p * 0xffffL / (long)(size - 1) - 0x8000L);
}

/* @v held to the @size pixels from @first */
static int native_core_clamp(int v, int first, int size)
{
   if (v < first)
      return first;
   if (v >= first + size)
      return first + size - 1;
   return v;
}

/* What the core reads as RETRO_DEVICE_POINTER for pixel @x,@y of a
 * window of @dims pixels showing the lower screen: the frame's pixel
 * under it, 240 + (x - left) * 320 / (320s) across and 240 + (y - top)
 * * 240 / (240s) down, placed in the 800x480 frame. A point on a bar is
 * held to the screen's nearest edge. */
static uint32_t native_core_pos(unsigned dims, int x, int y)
{
   int left, top, w, h;
   native_core_rect(dims, &left, &top, &w, &h);
   x = native_core_clamp(x, left, w);
   y = native_core_clamp(y, top, h);
   return VIDEO_POS_PACK(
         native_core_norm(240 + (unsigned)(x - left) * 320 / (unsigned)w,
            800),
         native_core_norm(240 + (unsigned)(y - top) * 240 / (unsigned)h,
            480));
}

/* The corners and centre of @w x @h at @x,@y, and a point on a bar
 * beside it: six points at most */
static unsigned native_rect_points(int x, int y, int w, int h,
      int (*points)[2])
{
   unsigned i;
   unsigned n = 5;
   for (i = 0; i < 4; i++)
   {
      points[i][0] = (i & 1) ? x + w - 1 : x;
      points[i][1] = (i & 2) ? y + h - 1 : y;
   }
   points[4][0] = x + w / 2;
   points[4][1] = y + h / 2;
   if (x > 0 || y > 0)
   {
      points[5][0] = (x > 0) ? x / 2 : x + w / 2;
      points[5][1] = (x > 0) ? y + h / 2 : y / 2;
      n++;
   }
   return n;
}

/* native_rect_points() of the lower screen in a window of @dims */
static unsigned native_core_points(unsigned dims, int (*points)[2])
{
   int x, y, w, h;
   native_core_rect(dims, &x, &y, &w, &h);
   return native_rect_points(x, y, w, h, points);
}
#endif

#include "native_windows.c"
#include "native_x11.c"
#include "native_wayland.c"
#include "native_win32.c"
#include "native_sdl.c"

/* A context of 'ident' with its main window up */
static const gfx_ctx_driver_t *native_context(const char *ident,
      enum gfx_ctx_api api, unsigned major, unsigned minor, void **data)
{
   const gfx_ctx_driver_t *ctx;
#if defined(HAVE_VULKAN) && defined(HAVE_WAYLAND)
   if (strcmp(ident, "vk_wayland") == 0)
      ctx = video_context_driver_init(false, config_get_ptr(), NULL,
            &gfx_ctx_vk_wayland, ident, api, major, minor, false, data);
   else
#endif
#if defined(HAVE_VULKAN) && defined(HAVE_SDL3)
   if (strcmp(ident, "vk_sdl3") == 0)
      ctx = video_context_driver_init(false, config_get_ptr(), NULL,
            &gfx_ctx_sdl3_vk, ident, api, major, minor, false, data);
   else
#endif
#if defined(NATIVE_WIN32) && defined(HAVE_VULKAN)
   if (strcmp(ident, "vk_w") == 0)
      ctx = video_context_driver_init(false, config_get_ptr(), NULL,
            &gfx_ctx_w_vk, ident, api, major, minor, false, data);
   else
#endif
#if defined(HAVE_VULKAN) && defined(HAVE_X11) && defined(HAVE_XCB)
   if (strcmp(ident, "vk_x") == 0)
      ctx = video_context_driver_init(false, config_get_ptr(), NULL,
            &gfx_ctx_vk_x, ident, api, major, minor, false, data);
   else
#endif
   ctx = video_context_driver_init_first(NULL, ident, api, major, minor,
         false, data);
   /* A failed set_video_mode has freed the context already */
   if (     !ctx
         || !ctx->set_video_mode(*data, VIDEO_SCALE_PACK(640, 480), false))
   {
      CHECK(!"context");
      return NULL;
   }
   if (api == GFX_CTX_OPENGL_API)
      ctx->swap_interval(*data, 1);
   return ctx;
}

/* The main window remade, as a fullscreen toggle that is not done in
 * place or a video reinit from the menu remakes it, with a screen's
 * window up: the driver's teardown keeps that window, and the next
 * driver's start takes it as it was, with the focus the user left
 * where it was (on the main window, then on the screen's); a context
 * up and gone in between, as a probe that fails is, leaves it kept.
 * X11's checks the window system's side too: native_x11_kept(). */
static void native_window_kept(const char *ident, enum gfx_ctx_api api,
      unsigned major, unsigned minor)
{
   unsigned round;
#if defined(NATIVE_SDL) && !defined(HAVE_SDL3)
   unsigned video_refs = 0;
   /* Video down and another subsystem up, as the sdl2 joypad driver
    * leaves SDL: the first context holds the only video reference */
   if (native_sdl_ident(ident))
   {
      SDL_InitSubSystem(SDL_INIT_EVENTS);
      for (; SDL_WasInit(SDL_INIT_VIDEO); video_refs++)
         SDL_QuitSubSystem(SDL_INIT_VIDEO);
   }
#endif
   for (round = 0; round < 2; round++)
   {
      video_window_request_t request;
      video_window_native_t window;
      void *state, *surface;
      unsigned dims;
      bool focused;
      unsigned display = 0;
      bool took        = false;
      void *data       = NULL;
      const gfx_ctx_driver_t *ctx = native_context(ident, api, major,
            minor, &data);
      if (!ctx)
         return;
#ifdef NATIVE_SDL
      if (native_sdl_ident(ident) && native_sdl_no_windows(ctx, data))
         return;
#endif
#ifdef NATIVE_WIN32
      if (native_w32_ident(ident))
         native_window_input = native_w32_pump;
#endif
      memset(&request, 0, sizeof(request));
      memset(&window, 0, sizeof(window));
      request.screen        = 1;
      request.generation    = video_driver_window_generation();
      request.settings.mode = VIDEO_WINDOW_SEPARATE;
      request.settings.dims = VIDEO_SCALE_PACK(320, 240);
      CHECK(ctx->windows->create(data, &request, &window));
      native_window_wait(ctx, data, &request, &window,
            NATIVE_EVENT(RESUME), 0);
      native_window_settle(ctx, data, &request, 100000);
      if (round)
      {
#ifdef NATIVE_WIN32
         if (native_w32_ident(ident))
            native_w32_focus(ctx, data, &request, &window, true);
#endif
#ifdef NATIVE_SDL
         if (     native_sdl_ident(ident)
               && (     !native_sdl_driver("x11")
                     || native_sdl_managed((SDL_Window*)window.surface)))
            native_sdl_focus(ctx, data, &request, &window, true);
#endif
#ifdef HAVE_WAYLAND
         if (native_wl_ident(ident))
         {
            native_wl_input((gfx_ctx_wayland_data_t*)data, true);
            native_wl_focus(ctx, data, &request, &window);
            native_wl_input((gfx_ctx_wayland_data_t*)data, false);
         }
#endif
      }
      state   = window.state;
      surface = window.surface;
      dims    = window.dims;
      focused = window.focused;
      fprintf(stderr, "native %s: screen window focused %d before the "
            "remake: %d\n", ident, round, focused);

      if (ctx->windows->keep)
         ctx->windows->keep(data, &window);
      else
         ctx->windows->destroy(data, &window);
      CHECK(window.state == NULL);
      ctx->destroy(data);
      data = NULL;
      if (round && (data = ctx->init(NULL)))
         ctx->destroy(data);
      data = NULL;
      if (!(ctx = native_context(ident, api, major, minor, &data)))
         return;
      took = ctx->windows->take
         && ctx->windows->take(data, request.screen, &window, &display);
      fprintf(stderr, "native %s: remade main, screen focused %d: "
            "window %s, focused %d\n", ident, round,
            took ? "kept" : "made again", window.focused);
      CHECK(took);
#if defined(NATIVE_SDL) && !defined(HAVE_SDL3)
      /* The hold handed on, not the last reference quit under both */
      if (native_sdl_ident(ident) && !SDL_WasInit(SDL_INIT_VIDEO))
      {
         CHECK(!"SDL video down after the take");
         return;
      }
#endif
      if (!took)
         CHECK(ctx->windows->create(data, &request, &window));
      else
      {
         CHECK(window.state == state && window.surface == surface);
         CHECK(window.dims == dims);
         CHECK(window.generation == request.generation);
         CHECK(window.focused == focused);
         native_window_settle(ctx, data, &request, 300000);
         CHECK(window.state == state);
      }
#ifdef NATIVE_WIN32
      if (took && round && native_w32_ident(ident))
         CHECK(GetForegroundWindow() == native_w32_window(&window));
#endif
      ctx->windows->destroy(data, &window);
      ctx->destroy(data);
#ifdef NATIVE_WIN32
      native_window_input = NULL;
#endif
   }
#if defined(NATIVE_SDL) && !defined(HAVE_SDL3)
   if (native_sdl_ident(ident))
   {
      /* SDL as the tests before left it */
      for (; video_refs; video_refs--)
         SDL_InitSubSystem(SDL_INIT_VIDEO);
      SDL_QuitSubSystem(SDL_INIT_EVENTS);
   }
#endif
}

#if (defined(HAVE_SDL3) || defined(NATIVE_WGL)) && defined(HAVE_VULKAN)
/* A window kept by a GL context is not a Vulkan one's to take: SDL 3
 * makes it for one API, and WGL has set a pixel format on it. One is
 * made in its place. */
static void native_window_kept_gl(const char *gl_ident,
      const char *vk_ident)
{
   video_window_request_t request;
   video_window_native_t window;
   const gfx_ctx_driver_t *ctx;
   unsigned display   = 0;
   bool took;
   void *data         = NULL;
   settings_t *config = config_get_ptr();
   /* SDL 3's are up only as the configured context */
   strlcpy(config->arrays.video_context_driver, gl_ident,
         sizeof(config->arrays.video_context_driver));
   ctx = native_context(gl_ident, GFX_CTX_OPENGL_API, 0, 0, &data);
   strlcpy(config->arrays.video_context_driver, vk_ident,
         sizeof(config->arrays.video_context_driver));
   if (!ctx)
      return;
   memset(&request, 0, sizeof(request));
   memset(&window, 0, sizeof(window));
   request.screen        = 1;
   request.generation    = video_driver_window_generation();
   request.settings.mode = VIDEO_WINDOW_SEPARATE;
   request.settings.dims = VIDEO_SCALE_PACK(320, 240);
   CHECK(ctx->windows->create(data, &request, &window));
   native_window_wait(ctx, data, &request, &window,
         NATIVE_EVENT(RESUME), 0);
   ctx->windows->keep(data, &window);
   ctx->destroy(data);
   data = NULL;
   if (!(ctx = native_context(vk_ident, GFX_CTX_VULKAN_API, 1, 0, &data)))
      return;
   took = ctx->windows->take(data, request.screen, &window, &display);
   fprintf(stderr, "native %s: %s's window %s\n", vk_ident, gl_ident,
         took ? "taken" : "not taken");
   CHECK(!took);
   if (took)
      ctx->windows->destroy(data, &window);
   CHECK(ctx->windows->create(data, &request, &window));
   native_window_wait(ctx, data, &request, &window,
         NATIVE_EVENT(RESUME), 0);
   ctx->windows->destroy(data, &window);
   ctx->destroy(data);
}
#endif

/* What shows on the window system's side that a window is gone;
 * a Wayland client sees nothing */
typedef struct
{
#ifdef HAVE_X11
   Display *watch;
   Window win;
#endif
#ifdef NATIVE_WIN32
   HWND hwnd;
#endif
#ifdef NATIVE_SDL
   unsigned long id;
#endif
   void *state;
} native_gone_t;

static void native_gone_watch(const char *ident,
      const video_window_native_t *window, native_gone_t *gone)
{
   memset(gone, 0, sizeof(*gone));
   gone->state = window->state;
#ifdef HAVE_X11
   if (native_x11_ident(ident) && (gone->watch = XOpenDisplay(NULL)))
   {
      gone->win = native_x11_window(window);
      XSelectInput(gone->watch, gone->win, StructureNotifyMask);
      XSync(gone->watch, False);
   }
#endif
#ifdef NATIVE_WIN32
   if (native_w32_ident(ident))
      gone->hwnd = native_w32_window(window);
#endif
#ifdef NATIVE_SDL
   if (native_sdl_ident(ident))
      gone->id = (unsigned long)SDL_GetWindowID(
            ((native_sdl_state_t*)window->state)->win);
#endif
}

/* Whether the watched window is gone; the watch ends */
static bool native_gone(native_gone_t *gone)
{
   bool destroyed = true;
#ifdef HAVE_X11
   if (gone->watch)
   {
      retro_time_t deadline = cpu_features_get_time_usec() + 2000000;
      destroyed             = false;
      while (!destroyed && cpu_features_get_time_usec() < deadline)
      {
         XEvent event;
         XSync(gone->watch, False);
         while (XPending(gone->watch))
         {
            XNextEvent(gone->watch, &event);
            if (     event.type == DestroyNotify
                  && event.xdestroywindow.window == gone->win)
               destroyed = true;
         }
         if (!destroyed)
            retro_sleep(2);
      }
      XCloseDisplay(gone->watch);
      gone->watch = NULL;
   }
#endif
#ifdef NATIVE_WIN32
   if (gone->hwnd)
      destroyed = !IsWindow(gone->hwnd);
#endif
#ifdef NATIVE_SDL
   if (gone->id)
      destroyed =    !SDL_WasInit(SDL_INIT_VIDEO)
                  || !SDL_GetWindowFromID((Uint32)gone->id);
#endif
   return destroyed;
}

/* What the frontend runs once the next driver is up */
static void native_release_kept(void)
{
#ifdef HAVE_WAYLAND
   gfx_ctx_wl_release_kept();
#endif
#ifdef NATIVE_WIN32
   win32_window_release_kept();
#endif
   video_driver_release_kept_windows();
}

/* A kept window nobody takes goes, by the release the frontend runs
 * once the next driver is up (after init, in a threaded driver's
 * CMD_INIT, after a failed init and at quit), by a create for its
 * screen, and by a take on another visual (X11) or context (Wayland) */
static void native_window_kept_gone(const char *ident,
      enum gfx_ctx_api api, unsigned major, unsigned minor)
{
   unsigned round;
   unsigned rounds = 2;
#ifdef HAVE_X11
   if (native_x11_ident(ident))
      rounds = 3;
#endif
#ifdef HAVE_WAYLAND
   if (native_wl_ident(ident))
      rounds = 3;
#endif
   for (round = 0; round < rounds; round++)
   {
      video_window_request_t request;
      video_window_native_t window;
      native_gone_t gone;
      bool destroyed;
      unsigned display = 0;
      bool took        = false;
      void *data       = NULL;
      const gfx_ctx_driver_t *ctx = native_context(ident, api, major,
            minor, &data);
      if (!ctx)
         return;
#ifdef NATIVE_SDL
      if (native_sdl_ident(ident) && native_sdl_no_windows(ctx, data))
         return;
#endif
#ifdef NATIVE_WIN32
      if (native_w32_ident(ident))
         native_window_input = native_w32_pump;
#endif
      memset(&request, 0, sizeof(request));
      memset(&window, 0, sizeof(window));
      request.screen        = 1;
      request.generation    = video_driver_window_generation();
      request.settings.mode = VIDEO_WINDOW_SEPARATE;
      request.settings.dims = VIDEO_SCALE_PACK(320, 240);
      CHECK(ctx->windows->create(data, &request, &window));
      native_window_wait(ctx, data, &request, &window,
            NATIVE_EVENT(RESUME), 0);
      native_gone_watch(ident, &window, &gone);
      ctx->windows->keep(data, &window);
      ctx->destroy(data);
      data = NULL;
      if (!(ctx = native_context(ident, api, major, minor, &data)))
      {
         native_gone(&gone);
         return;
      }
      if (round == 1)
      {
         request.generation = video_driver_window_generation();
         CHECK(ctx->windows->create(data, &request, &window));
      }
      else if (round == 2)
      {
#ifdef HAVE_X11
         if (native_x11_ident(ident))
            took = x11_video_window_take(data, request.screen, &window,
                  &display, ~(VisualID)0);
#endif
#ifdef HAVE_WAYLAND
         if (native_wl_ident(ident))
            took = wl_video_window_take(&gone, request.screen, &window,
                  &display);
#endif
         CHECK(!took);
      }
      else
      {
#ifdef HAVE_WAYLAND
         if (native_wl_ident(ident))
            native_wl_kept_configure(ctx, data, &request,
                  (wl_video_window_t*)gone.state);
#endif
         native_release_kept();
      }
      destroyed = native_gone(&gone);
      fprintf(stderr, "native %s: kept, %s: %s\n", ident, round == 1
            ? "a create for its screen" : round == 2 ? "a mismatched take"
            : "the frontend's release", destroyed ? "gone" : "still up");
      CHECK(destroyed);
      if (round == 1)
         native_window_wait(ctx, data, &request, &window,
               NATIVE_EVENT(RESUME), 0);
      else if (!took && ctx->windows->take(data, request.screen, &window,
               &display))
         CHECK(!"taken after it went");
      if (window.state)
         ctx->windows->destroy(data, &window);
      ctx->destroy(data);
#ifdef NATIVE_WIN32
      native_window_input = NULL;
#endif
   }
}

#ifdef HAVE_WAYLAND
typedef struct
{
   const gfx_ctx_driver_t *ctx;
   void *data;
   video_window_native_t *window;
   bool took;
} native_wl_take_t;

static void native_wl_take_run(void *arg)
{
   unsigned display      = 0;
   native_wl_take_t *job = (native_wl_take_t*)arg;
   job->took             = job->ctx->windows->take(job->data, 1,
         job->window, &display);
}

/* Video turned threaded with a window kept: it is taken on the video
 * thread, so the seat's focus on this one, the frontend's, waits in
 * the queue for that thread's poll */
static void native_wl_kept_thread(const char *ident, enum gfx_ctx_api api,
      unsigned major, unsigned minor)
{
#ifdef HAVE_THREADS
   video_window_request_t request;
   video_window_native_t window;
   native_wl_take_t job;
   sthread_t *thread;
   void *data                  = NULL;
   const gfx_ctx_driver_t *ctx = native_context(ident, api, major, minor,
         &data);
   if (!ctx)
      return;
   memset(&request, 0, sizeof(request));
   memset(&window, 0, sizeof(window));
   request.screen        = 1;
   request.generation    = video_driver_window_generation();
   request.settings.mode = VIDEO_WINDOW_SEPARATE;
   request.settings.dims = VIDEO_SCALE_PACK(320, 240);
   CHECK(ctx->windows->create(data, &request, &window));
   native_window_wait(ctx, data, &request, &window,
         NATIVE_EVENT(RESUME), 0);
   CHECK(!window.focused);
   ctx->windows->keep(data, &window);
   ctx->destroy(data);
   data = NULL;
   if (!(ctx = native_context(ident, api, major, minor, &data)))
      return;
   job.ctx    = ctx;
   job.data   = data;
   job.window = &window;
   job.took   = false;
   if ((thread = sthread_create(native_wl_take_run, &job)))
      sthread_join(thread);
   CHECK(job.took);
   if (!job.took)
   {
      ctx->destroy(data);
      return;
   }
   wl_video_window_keyboard((gfx_ctx_wayland_data_t*)data,
         (struct wl_surface*)window.surface, true);
   fprintf(stderr, "native %s: taken on another thread, focus from this "
         "one %s\n", ident, window.focused ? "handled here" : "queued");
   CHECK(!window.focused);
   native_window_drain(ctx, data, &request);
   CHECK(window.focused);
   wl_video_window_keyboard((gfx_ctx_wayland_data_t*)data,
         (struct wl_surface*)window.surface, false);
   native_window_drain(ctx, data, &request);
   ctx->windows->destroy(data, &window);
   ctx->destroy(data);
#endif
}
#endif

#if defined(NATIVE_WIN32) && defined(HAVE_THREADS)
/* What a threaded driver does with screen 1's window, on the video
 * thread: init makes it, takes the last driver's, or neither; free
 * keeps it. FOREIGN is a driver of another kind (SDL): no Win32
 * context, and its free holds the thread with a hook of its own. */
enum native_w32_thread_init
{
   NATIVE_W32_THREAD_MAKE = 0,
   NATIVE_W32_THREAD_TAKE,
   NATIVE_W32_THREAD_NONE,
   NATIVE_W32_THREAD_FOREIGN
};

typedef struct
{
   const char *ident;
   enum gfx_ctx_api api;
   unsigned major;
   unsigned minor;
   enum native_w32_thread_init init;
   const gfx_ctx_driver_t *ctx;
   void *data;
   video_window_request_t request;
   video_window_native_t window;
   bool took;
   bool foreign_ended;
} native_w32_thread_t;

static native_w32_thread_t native_w32_thread;

static void *native_w32_thread_init(const video_info_t *info)
{
   native_w32_thread_t *job = &native_w32_thread;
   unsigned display         = 0;
   (void)info;
   job->data = NULL;
   job->took = false;
   job->ctx  = NULL;
   if (job->init == NATIVE_W32_THREAD_FOREIGN)
      return job;
   if (!(job->ctx = native_context(job->ident, job->api, job->major,
         job->minor, &job->data)))
      return NULL;
   native_window_input = native_w32_pump;
   if (job->init == NATIVE_W32_THREAD_TAKE)
      job->took = job->ctx->windows->take(job->data, job->request.screen,
            &job->window, &display);
   else if (job->init == NATIVE_W32_THREAD_MAKE)
   {
      memset(&job->window, 0, sizeof(job->window));
      job->request.generation = video_driver_window_generation();
      if (job->ctx->windows->create(job->data, &job->request,
            &job->window))
         native_window_wait(job->ctx, job->data, &job->request,
               &job->window, NATIVE_EVENT(RESUME), 0);
   }
   return job;
}

static bool native_w32_thread_frame(void *data, const void *frame,
      unsigned dims, uint64_t count, unsigned pitch, const char *msg,
      video_frame_info_t *info)
{
   return true;
}

static void native_w32_thread_foreign_ends(void)
{
   native_w32_thread.foreign_ended = true;
}

static void native_w32_thread_free(void *data)
{
   native_w32_thread_t *job = (native_w32_thread_t*)data;
   if (!job->ctx)
   {
      video_thread_host_hold(native_w32_thread_foreign_ends);
      return;
   }
   if (job->window.state)
      job->ctx->windows->keep(job->data, &job->window);
   job->ctx->destroy(job->data);
   native_window_input = NULL;
}

/* A threaded driver up, its init being 'init'; its data in *data */
static const video_driver_t *native_w32_thread_up(
      enum native_w32_thread_init init, void **data)
{
   static video_driver_t driver;
   const video_driver_t *threaded = NULL;
   video_info_t info;
   memset(&driver, 0, sizeof(driver));
   memset(&info, 0, sizeof(info));
   driver.init            = native_w32_thread_init;
   driver.frame           = native_w32_thread_frame;
   driver.free            = native_w32_thread_free;
   driver.ident           = "native_w32_thread";
   info.input_scale       = 1;
   info.rgb32             = true;
   native_w32_thread.init = init;
   *data                  = NULL;
   if (!video_init_thread(&threaded, data, &driver, info))
   {
      CHECK(!"threaded driver up");
      return NULL;
   }
   return threaded;
}

/* Threaded video restarted with a screen's window up: it is kept on the
 * video thread, held for the next driver, which takes it there as it
 * was. One the next driver does not take goes once that driver is up;
 * with the next driver not threaded, it goes with the thread, also when
 * no main window was kept to hold it. */
static void native_w32_kept_thread(const char *ident,
      enum gfx_ctx_api api, unsigned major, unsigned minor)
{
   const video_driver_t *threaded;
   void *data = NULL;
   void *state;
   HWND hwnd, main_hwnd;
   memset(&native_w32_thread, 0, sizeof(native_w32_thread));
   native_w32_thread.ident                  = ident;
   native_w32_thread.api                    = api;
   native_w32_thread.major                  = major;
   native_w32_thread.minor                  = minor;
   native_w32_thread.request.screen         = 1;
   native_w32_thread.request.settings.mode  = VIDEO_WINDOW_SEPARATE;
   native_w32_thread.request.settings.dims  = VIDEO_SCALE_PACK(320, 240);
   win32_window_release_kept();

   if (!(threaded = native_w32_thread_up(NATIVE_W32_THREAD_MAKE, &data)))
      return;
   state     = native_w32_thread.window.state;
   hwnd      = native_w32_window(&native_w32_thread.window);
   main_hwnd = main_window.hwnd;
   threaded->free(data);
   CHECK(video_thread_host_is_held());
   CHECK(IsWindow(hwnd));
   if (!(threaded = native_w32_thread_up(NATIVE_W32_THREAD_TAKE, &data)))
      return;
   fprintf(stderr, "native %s: threaded restart, screen window %s\n",
         ident, native_w32_thread.took ? "kept" : "made again");
   CHECK(native_w32_thread.took);
   CHECK(main_window.hwnd == main_hwnd);
   CHECK(native_w32_thread.window.state == state);
   CHECK(native_w32_window(&native_w32_thread.window) == hwnd);
   CHECK(IsWindow(hwnd));

   /* Not taken by the next driver */
   threaded->free(data);
   if (!(threaded = native_w32_thread_up(NATIVE_W32_THREAD_NONE, &data)))
      return;
   fprintf(stderr, "native %s: threaded restart not taking it: %s\n",
         ident, IsWindow(hwnd) ? "still up" : "gone");
   CHECK(!IsWindow(hwnd));
   threaded->free(data);
   win32_window_release_kept();
   CHECK(!video_thread_host_is_held());

   /* The next driver of another kind, whose keep holds the thread with
    * a hook of its own: the main window it cannot take goes once it is
    * up, as its own teardown does */
   if ((threaded = native_w32_thread_up(NATIVE_W32_THREAD_MAKE, &data)))
   {
      main_hwnd = main_window.hwnd;
      threaded->free(data);
      CHECK(IsWindow(main_hwnd) && video_thread_host_is_held());
      native_w32_thread.foreign_ended = false;
      if ((threaded = native_w32_thread_up(NATIVE_W32_THREAD_FOREIGN,
            &data)))
      {
         fprintf(stderr, "native %s: another kind of driver up, the main "
               "window left: %s\n", ident,
               IsWindow(main_hwnd) ? "still up" : "gone");
         CHECK(!IsWindow(main_hwnd));
         threaded->free(data);
         CHECK(video_thread_host_is_held());
         win32_window_release_kept();
         CHECK(native_w32_thread.foreign_ended);
         CHECK(!video_thread_host_is_held());
      }
   }

   /* Only a screen's window kept, then video not threaded */
   _putenv("RETROARCH_WINDOW_KEEP=0");
   if ((threaded = native_w32_thread_up(NATIVE_W32_THREAD_MAKE, &data)))
   {
      hwnd = native_w32_window(&native_w32_thread.window);
      threaded->free(data);
      CHECK(IsWindow(hwnd) && video_thread_host_is_held());
      win32_window_release_kept();
      fprintf(stderr, "native %s: kept alone, video not threaded: %s\n",
            ident, IsWindow(hwnd) ? "still up" : "gone");
      CHECK(!IsWindow(hwnd));
      CHECK(!video_thread_host_is_held());
      if ((threaded = native_w32_thread_up(NATIVE_W32_THREAD_MAKE, &data)))
      {
         fprintf(stderr, "native %s: screen 1 made again after: %s\n",
               ident, native_w32_thread.window.state ? "yes" : "no");
         CHECK(native_w32_thread.window.state != NULL);
         threaded->free(data);
         win32_window_release_kept();
      }
   }
   _putenv("RETROARCH_WINDOW_KEEP=");
}
#endif

/* 'core': a 3.2 core GL context, as glcore asks for; else the
 * driver's default one, as gl does */
/* A window manager started beside the run frames the main window when
 * it comes up, moving it under the checks: wait for one to announce
 * itself first. Bare X goes on after the time limit. The connection
 * is returned to be closed after the run (native_wm_done): closed
 * here, it could be the server's last, and Xvfb resets with its last
 * client gone, refusing the frontend's own connect while it does. */
static void *native_wait_wm(void)
{
#ifdef HAVE_X11
   Display *dpy = XOpenDisplay(NULL);
   retro_time_t deadline;
   if (!dpy)
      return NULL;
   deadline = cpu_features_get_time_usec() + 5000000;
   for (;;)
   {
      Atom type;
      int format;
      unsigned long count, after;
      unsigned char *prop = NULL;
      bool up             = XGetWindowProperty(dpy, DefaultRootWindow(dpy),
            XInternAtom(dpy, "_NET_SUPPORTING_WM_CHECK", False), 0, 1,
            False, XA_WINDOW, &type, &format, &count, &after, &prop)
         == Success && count == 1;
      if (prop)
         XFree(prop);
      if (up)
         break;
      if (cpu_features_get_time_usec() > deadline)
      {
         fprintf(stderr, "native: no window manager on the display\n");
         break;
      }
      retro_sleep(20);
   }
   return dpy;
#else
   return NULL;
#endif
}

static void native_wm_done(void *dpy)
{
#ifdef HAVE_X11
   if (dpy)
      XCloseDisplay((Display*)dpy);
#endif
}

static void test_window_native_lifecycle(const char *ident, bool core)
{
   video_window_request_t request;
   video_window_native_t window;
   unsigned restart;
   unsigned previous    = 0;
   enum gfx_ctx_api api = strstr(ident, "vk")
      ? GFX_CTX_VULKAN_API : strcmp(ident, "d3d") == 0
      ? GFX_CTX_NONE : GFX_CTX_OPENGL_API;
#ifdef NATIVE_WIN32
   /* This is the main thread, which may keep the main window up for
    * the next lifetime (win32_window_keep()) */
   if (native_w32_ident(ident))
      task_queue_init(false, NULL);
#endif
#ifdef HAVE_X11
   /* Off at the first connect, so the monitor worker starts lazily.
    * This is the main thread, where key events are acted on. */
   if (native_x11_ident(ident))
   {
      config_get_ptr()->bools.video_windows_enable = false;
      task_queue_init(false, NULL);
   }
#endif
   for (restart = 0; restart < 2; restart++)
   {
      const gfx_ctx_driver_t *ctx;
      void *ctx_data = NULL;
      memset(&request, 0, sizeof(request));
      memset(&window, 0, sizeof(window));
      request.screen        = 1;
      request.generation    = video_driver_window_generation();
      request.settings.mode = VIDEO_WINDOW_SEPARATE;
      request.settings.dims = VIDEO_SCALE_PACK(320, 240);
      /* Titled by the core's name for its screen the second time */
      if (restart)
         strlcpy(request.name, "VMU A1", sizeof(request.name));
#ifdef NATIVE_WIN32
      /* UTF-8, as a core gives it */
      if (restart && native_w32_ident(ident))
         strlcpy(request.name, "\xc3\x89" "cran A1", sizeof(request.name));
#endif
      CHECK(request.generation > previous);
      strlcpy(config_get_ptr()->arrays.video_context_driver, ident,
            sizeof(config_get_ptr()->arrays.video_context_driver));
#if defined(NATIVE_SDL) && !defined(HAVE_SDL3)
      /* The first core window asks for a debug context; ahead of the
       * chain below, whose last else is the list's */
      if (!restart && native_sdl_ident(ident))
         video_driver_get_hw_context()->debug_context = core;
#endif
#if defined(HAVE_VULKAN) && defined(HAVE_X11) && defined(HAVE_XCB)
      /* Vulkan contexts are not on the GL list */
      if (strcmp(ident, "vk_x") == 0)
         ctx = video_context_driver_init(false, config_get_ptr(), NULL,
               &gfx_ctx_vk_x, ident, api, 1, 0, false, &ctx_data);
      else
#endif
#if defined(HAVE_VULKAN) && defined(HAVE_WAYLAND)
      if (strcmp(ident, "vk_wayland") == 0)
         ctx = video_context_driver_init(false, config_get_ptr(), NULL,
               &gfx_ctx_vk_wayland, ident, api, 1, 0, false, &ctx_data);
      else
#endif
#if defined(HAVE_VULKAN) && defined(HAVE_SDL3)
      if (strcmp(ident, "vk_sdl3") == 0)
         ctx = video_context_driver_init(false, config_get_ptr(), NULL,
               &gfx_ctx_sdl3_vk, ident, api, 1, 0, false, &ctx_data);
      else
#endif
#ifdef NATIVE_WIN32
#ifdef HAVE_VULKAN
      if (strcmp(ident, "vk_w") == 0)
         ctx = video_context_driver_init(false, config_get_ptr(), NULL,
               &gfx_ctx_w_vk, ident, api, 1, 0, false, &ctx_data);
      else
#endif
      /* No context: the native table a Direct3D driver uses */
      if (strcmp(ident, "d3d") == 0)
         ctx = native_w32_d3d_init(&ctx_data);
      else
#endif
      ctx = video_context_driver_init_first(NULL, ident, api,
            api == GFX_CTX_VULKAN_API ? 1 : (core ? 3 : 0),
            api == GFX_CTX_VULKAN_API ? 0 : (core ? 2 : 0), false,
            &ctx_data);
      CHECK(ctx != NULL);
      if (!ctx)
         return;
      fprintf(stderr, "native context: requested %s, selected %s\n",
            ident, ctx->ident);
      CHECK(strcmp(ctx->ident, ident) == 0);
      if (strcmp(ctx->ident, ident) != 0)
      {
         ctx->destroy(ctx_data);
         return;
      }
      /* A failed set_video_mode has freed the context already */
      if (!ctx->set_video_mode(ctx_data, VIDEO_SCALE_PACK(640, 480), false))
      {
         CHECK(!"set_video_mode");
         return;
      }
#if defined(NATIVE_SDL) && !defined(HAVE_SDL3)
      if (!restart && native_sdl_ident(ident))
      {
         native_sdl_profile(ctx, ctx_data, api,
               core ? 3 : 0, core ? 2 : 0, core);
         video_driver_get_hw_context()->debug_context = false;
      }
#endif
#if defined(HAVE_X11) && defined(RARCH_HAVE_X11_MONITORS)
      /* First a context whose monitor worker cannot start */
      if (     !restart && native_x11_ident(ident)
            && !(ctx = native_x11_unlisted(ctx, &ctx_data, api,
                  api == GFX_CTX_VULKAN_API ? 1 : (core ? 3 : 0),
                  api == GFX_CTX_VULKAN_API ? 0 : (core ? 2 : 0))))
         return;
      /* Then, on two monitors, the toggle on from the start */
      if (     restart && native_x11_ident(ident)
            && !(ctx = native_x11_located(ctx, &ctx_data, api,
                  api == GFX_CTX_VULKAN_API ? 1 : (core ? 3 : 0),
                  api == GFX_CTX_VULKAN_API ? 0 : (core ? 2 : 0))))
         return;
#endif
      if (api == GFX_CTX_OPENGL_API)
         ctx->swap_interval(ctx_data, 1);
#ifdef NATIVE_SDL
      if (native_sdl_ident(ident) && native_sdl_no_windows(ctx, ctx_data))
         return;
#endif
      CHECK(ctx->windows != NULL);
      if (     ctx->windows
            && !(     ctx->windows->create && ctx->windows->update
                   && ctx->windows->poll   && ctx->windows->destroy))
      {
         CHECK(!"window operations");
         ctx->destroy(ctx_data);
         return;
      }
#ifdef NATIVE_WIN32
      if (native_w32_ident(ident))
         native_window_input = native_w32_pump;
#endif
      if (ctx->windows)
      {
         CHECK(ctx->windows->create(ctx_data, &request, &window));
         CHECK(window.generation == request.generation);
         CHECK(window.surface != NULL && window.state != NULL);
#ifdef HAVE_X11
         if (native_x11_ident(ident))
         {
            CHECK(window.kind == VIDEO_WINDOW_NATIVE_X11);
            if (window.state)
               native_x11_lifecycle(ctx, ctx_data, &request, &window);
         }
#endif
#ifdef HAVE_WAYLAND
         if (native_wl_ident(ident))
         {
            CHECK(window.kind == VIDEO_WINDOW_NATIVE_WAYLAND);
            native_wl_input((gfx_ctx_wayland_data_t*)ctx_data, true);
            if (window.state)
               native_wl_lifecycle(ctx, ctx_data, &request, &window);
         }
#endif
#ifdef NATIVE_WIN32
         if (native_w32_ident(ident))
         {
            CHECK(window.kind == VIDEO_WINDOW_NATIVE_WIN32);
            if (window.state)
               native_w32_lifecycle(ctx, ctx_data, &request, &window);
         }
#endif
#ifdef NATIVE_SDL
         if (native_sdl_ident(ident))
         {
            CHECK(window.kind == NATIVE_SDL_KIND);
            if (window.state)
               native_sdl_lifecycle(ctx, ctx_data, &request, &window);
         }
#endif
         previous = window.generation;
#ifdef HAVE_X11
         /* The context takes the window down, with a close and a resize
          * queued for it that the next lifetime must not see */
         if (!restart && window.state && native_x11_ident(ident))
         {
            Window w = native_x11_window(&window);
            XResizeWindow(g_x11_dpy, w, 500, 400);
            native_x11_close(g_x11_dpy, w);
            XSync(g_x11_dpy, False);
         }
#endif
#ifdef HAVE_WAYLAND
         /* Focus as well, by the seat */
         if (!restart && window.state && native_wl_ident(ident))
         {
            native_wl_kwin(&request,
                  "var g = w.frameGeometry;"
                  " w.frameGeometry = {x: g.x, y: g.y, width: 500,"
                  " height: 400}; w.closeWindow();");
            native_wl_flood((gfx_ctx_wayland_data_t*)ctx_data,
                  (struct wl_surface*)window.surface, 100, true, true, true);
         }
         if (native_wl_ident(ident))
            native_wl_input((gfx_ctx_wayland_data_t*)ctx_data, false);
#endif
#ifdef NATIVE_WIN32
         if (!restart && window.state && native_w32_ident(ident))
         {
            HWND w = native_w32_window(&window);
            PostMessage(w, WM_SIZE, SIZE_RESTORED, MAKELPARAM(500, 400));
            PostMessage(w, WM_CLOSE, 0, 0);
         }
#endif
#ifdef NATIVE_SDL
         if (!restart && window.state && native_sdl_ident(ident))
         {
            SDL_Window *w = (SDL_Window*)window.surface;
            native_sdl_push(w, NATIVE_SDL_RESIZE, 500, 400);
            native_sdl_push(w, NATIVE_SDL_CLOSE, 0, 0);
         }
#endif
      }
      ctx->destroy(ctx_data);
      CHECK(window.state == NULL && window.surface == NULL);
#ifdef HAVE_X11
      if (native_x11_ident(ident))
      {
         CHECK(native_x11_titled(g_x11_dpy, &request) == 0);
         native_x11_torn_down(!restart);
      }
#endif
#ifdef NATIVE_WIN32
      if (native_w32_ident(ident))
      {
         native_w32_torn_down(&request);
         native_window_input = NULL;
      }
#endif
#ifdef NATIVE_SDL
      if (native_sdl_ident(ident))
         native_sdl_torn_down(ctx, !restart);
#endif
   }
#ifdef HAVE_X11
   if (native_x11_ident(ident))
   {
#ifdef RARCH_HAVE_X11_MONITORS
      native_x11_listed(ident, api,
            api == GFX_CTX_VULKAN_API ? 1 : (core ? 3 : 0),
            api == GFX_CTX_VULKAN_API ? 0 : (core ? 2 : 0));
#endif
      native_x11_kept(ident, api,
            api == GFX_CTX_VULKAN_API ? 1 : (core ? 3 : 0),
            api == GFX_CTX_VULKAN_API ? 0 : (core ? 2 : 0));
   }
   else
#endif
   if (strcmp(ident, "d3d") != 0)
      native_window_kept(ident, api,
            api == GFX_CTX_VULKAN_API ? 1 : (core ? 3 : 0),
            api == GFX_CTX_VULKAN_API ? 0 : (core ? 2 : 0));
   if (strcmp(ident, "d3d") != 0)
      native_window_kept_gone(ident, api,
            api == GFX_CTX_VULKAN_API ? 1 : (core ? 3 : 0),
            api == GFX_CTX_VULKAN_API ? 0 : (core ? 2 : 0));
#if defined(NATIVE_WIN32) && defined(HAVE_THREADS)
   if (native_w32_ident(ident) && strcmp(ident, "d3d") != 0)
      native_w32_kept_thread(ident, api,
            api == GFX_CTX_VULKAN_API ? 1 : (core ? 3 : 0),
            api == GFX_CTX_VULKAN_API ? 0 : (core ? 2 : 0));
#endif
#ifdef HAVE_WAYLAND
   if (native_wl_ident(ident))
      native_wl_kept_thread(ident, api,
            api == GFX_CTX_VULKAN_API ? 1 : (core ? 3 : 0),
            api == GFX_CTX_VULKAN_API ? 0 : (core ? 2 : 0));
#endif
#if defined(HAVE_SDL3) && defined(HAVE_VULKAN)
   if (strcmp(ident, "vk_sdl3") == 0)
      native_window_kept_gl("gl_sdl3", ident);
#endif
#if defined(NATIVE_WGL) && defined(HAVE_VULKAN)
   if (strcmp(ident, "vk_w") == 0)
   {
      native_window_input = native_w32_pump;
      native_window_kept_gl("wgl", ident);
      native_window_input = NULL;
   }
#endif
#ifdef NATIVE_WIN32
   if (native_w32_ident(ident))
      native_w32_teardown(ident, api, core);
#endif
#ifdef HAVE_WAYLAND
   if (native_wl_ident(ident))
      native_wl_teardown(ident, api, core);
#endif
}

/* A controller's Plays As player saved into a game override: gone with
 * the override unloaded and back with it loaded, placed at once each
 * time as the menu's Unload and Load Override place it; set back to
 * Auto, a controller the main config gives a player is saved as Auto. */
static void test_plays_as_override(void)
{
   static rarch_system_info_t system_info;
   settings_t *settings = config_get_ptr();
   uint8_t before[MAX_USERS];
   char device[64];
   char text[192];
   config_file_t *conf;
   unsigned minimal, player, u;

   memset(&system_info, 0, sizeof(system_info));
   system_info.info.library_name = "video_screens_test";
   for (minimal = 0; minimal < 2; minimal++)
   {
      snprintf(text, sizeof(text), "%sinput_max_users = \"4\"\n"
            "input_plays_as_device_1 = \"0002:0002 B\"\n"
            "input_plays_as_player_1 = \"3\"\n",
            minimal ? "config_save_minimal = \"true\"\n" : "");
      load_fixture(text);
      CHECK(settings->bools.config_save_minimal == (minimal != 0));
      for (u = 0; u < MAX_USERS; u++)
         settings->uints.input_joypad_index[u] = u;
      input_config_set_device_name(0, "A");
      input_config_set_device_display_name(0, "A");
      input_config_set_device_vid(0, 1);
      input_config_set_device_pid(0, 1);
      input_config_set_device_name(1, "B");
      input_config_set_device_display_name(1, "B");
      input_config_set_device_vid(1, 2);
      input_config_set_device_pid(1, 2);
      /* connected: only a connect takes an entry */
      input_config_plays_as_place(0, true);
      input_config_plays_as_place(1, true);
      CHECK(input_config_plays_as_player(1) == 3);
      CHECK(settings->uints.input_joypad_index[2] == 1);
      CHECK(input_config_plays_as_set(0, 2));
      input_autoconfigure_reallocate_ports(0);
      CHECK(settings->uints.input_joypad_index[1] == 0);

      path_set(RARCH_PATH_BASENAME, "plays_as_game.rom");
      CHECK(config_save_overrides(OVERRIDE_GAME, &system_info, false, NULL) == 1);
      strlcpy(generated_path, path_get(RARCH_PATH_CONFIG_OVERRIDE),
            sizeof(generated_path));
      conf = config_file_new_from_path_to_string(generated_path);
      CHECK(conf != NULL);
      if (conf)
      {
         CHECK(config_get_array(conf, "input_plays_as_device_1", device, sizeof(device))
               && string_is_equal(device, "0001:0001 A"));
         CHECK(config_get_uint(conf, "input_plays_as_player_1", &player) && player == 2);
         CHECK(config_get_entry(conf, "input_plays_as_device_2") == NULL);
         config_file_free(conf);
      }

      /* Unload Override */
      input_config_plays_as_players(before);
      CHECK(config_unload_override());
      input_autoconfigure_plays_as_reread(before);
      CHECK(input_config_plays_as_player(0) == 0);
      CHECK(input_config_plays_as_player(1) == 3);
      CHECK(settings->uints.input_joypad_index[0] == 0);
      CHECK(settings->uints.input_joypad_index[2] == 1);

      /* Load Override */
      input_config_plays_as_players(before);
      config_unload_override();
      CHECK(config_load_override_file(generated_path));
      input_autoconfigure_plays_as_reread(before);
      CHECK(input_config_plays_as_player(0) == 2);
      CHECK(input_config_plays_as_player(1) == 3);
      CHECK(settings->uints.input_joypad_index[1] == 0);
      CHECK(settings->uints.input_joypad_index[2] == 1);

      /* Unload Override, then Start on the override info row */
      input_config_plays_as_players(before);
      CHECK(config_unload_override());
      input_autoconfigure_plays_as_reread(before);
      input_config_plays_as_players(before);
      CHECK(config_load_override(&system_info));
      input_autoconfigure_plays_as_reread(before);
      CHECK(input_config_plays_as_player(0) == 2);
      CHECK(input_config_plays_as_player(1) == 3);
      CHECK(settings->uints.input_joypad_index[1] == 0);
      CHECK(settings->uints.input_joypad_index[2] == 1);

      CHECK(input_config_plays_as_set(0, 0));
      CHECK(input_config_plays_as_set(1, 0));
      CHECK(config_save_overrides(OVERRIDE_GAME, &system_info, false, NULL) == 1);
      conf = config_file_new_from_path_to_string(generated_path);
      CHECK(conf != NULL);
      if (conf)
      {
         CHECK(config_get_array(conf, "input_plays_as_device_1", device, sizeof(device))
               && string_is_equal(device, "0002:0002 B"));
         CHECK(config_get_uint(conf, "input_plays_as_player_1", &player) && player == 0);
         CHECK(config_get_entry(conf, "input_plays_as_device_2") == NULL);
         config_file_free(conf);
      }
      CHECK(config_unload_override());
      CHECK(input_config_plays_as_player(1) == 3);
      CHECK(config_load_override_file(generated_path));
      CHECK(input_config_plays_as_player(1) == 0);
      CHECK(config_unload_override());
      path_clear(RARCH_PATH_BASENAME);
      for (u = 0; u < 2; u++)
      {
         input_config_clear_device_name(u);
         input_config_clear_device_display_name(u);
         input_config_set_device_vid(u, 0);
         input_config_set_device_pid(u, 0);
         input_config_plays_as_release(u);
      }
   }
   load_fixture("");
}

/* A pad of one model connected in @slot, or unplugged from it. */
static void plays_as_pad(unsigned slot, bool connected)
{
   input_config_set_device_vid(slot, connected ? 1 : 0);
   input_config_set_device_pid(slot, connected ? 1 : 0);
   if (connected)
   {
      input_config_set_device_name(slot, "Pad");
      input_config_set_device_display_name(slot, "Pad");
      input_config_plays_as_place(slot, true);
      return;
   }
   input_config_clear_device_name(slot);
   input_config_clear_device_display_name(slot);
   input_config_plays_as_release(slot);
}

/* Two of a model, a game override giving the first Player 5: with it
 * unplugged, Unload Override, Load Override and Start on the override
 * row leave the other on Auto, and the first plays its own back. */
static void test_plays_as_override_twin(void)
{
   static rarch_system_info_t system_info;
   settings_t *settings = config_get_ptr();
   uint8_t before[MAX_USERS];
   char path[2048];
   unsigned step, u;

   memset(&system_info, 0, sizeof(system_info));
   system_info.info.library_name = "video_screens_test";
   for (step = 0; step < 3; step++)
   {
      load_fixture("input_max_users = \"4\"\n"
            "input_plays_as_device_1 = \"0001:0001 Pad\"\n"
            "input_plays_as_player_1 = \"2\"\n");
      for (u = 0; u < MAX_USERS; u++)
         settings->uints.input_joypad_index[u] = u;
      plays_as_pad(0, true);
      plays_as_pad(1, true);
      CHECK(input_config_plays_as_player(0) == 2);
      CHECK(input_config_plays_as_entry(1) == -1);
      CHECK(input_config_plays_as_set(0, 5));
      input_autoconfigure_reallocate_ports(0);
      path_set(RARCH_PATH_BASENAME, "plays_as_twin.rom");
      CHECK(config_save_overrides(OVERRIDE_GAME, &system_info, false, NULL) == 1);
      strlcpy(path, path_get(RARCH_PATH_CONFIG_OVERRIDE), sizeof(path));

      plays_as_pad(0, false);
      input_config_plays_as_players(before);
      if (step == 0)
         CHECK(config_unload_override());
      else if (step == 1)
      {
         config_unload_override();
         CHECK(config_load_override_file(path));
      }
      else
         CHECK(config_load_override(&system_info));
      input_autoconfigure_plays_as_reread(before);
      CHECK(input_config_plays_as_entry(1) == -1);
      CHECK(input_config_plays_as_player(1) == 0);
      plays_as_pad(0, true);
      CHECK(input_config_plays_as_player(0) == (step ? 5u : 2u));

      config_unload_override();
      path_clear(RARCH_PATH_BASENAME);
      for (u = 0; u < 2; u++)
         plays_as_pad(u, false);
   }
   load_fixture("");
}

/* Two of a model, the second given Player 4 by a game override: with
 * the first unplugged, loading it the first time, Start on its row and
 * Load Override give the second its Player 4, and the first, back,
 * plays its own. */
static void test_plays_as_override_unplugged(void)
{
   static rarch_system_info_t system_info;
   settings_t *settings = config_get_ptr();
   uint8_t before[MAX_USERS];
   char path[2048];
   unsigned step, u;

   memset(&system_info, 0, sizeof(system_info));
   system_info.info.library_name = "video_screens_test";
   for (step = 0; step < 3; step++)
   {
      load_fixture("input_max_users = \"4\"\n"
            "input_plays_as_device_1 = \"0001:0001 Pad\"\n"
            "input_plays_as_player_1 = \"2\"\n");
      for (u = 0; u < MAX_USERS; u++)
         settings->uints.input_joypad_index[u] = u;
      plays_as_pad(0, true);
      plays_as_pad(1, true);
      CHECK(input_config_plays_as_set(1, 4));
      input_autoconfigure_reallocate_ports(1);
      path_set(RARCH_PATH_BASENAME, "plays_as_unplugged.rom");
      CHECK(config_save_overrides(OVERRIDE_GAME, &system_info, false, NULL) == 1);
      strlcpy(path, path_get(RARCH_PATH_CONFIG_OVERRIDE), sizeof(path));
      /* the first time: from the main config, the second on Auto */
      if (step == 0)
      {
         input_config_plays_as_players(before);
         CHECK(config_unload_override());
         input_autoconfigure_plays_as_reread(before);
         CHECK(input_config_plays_as_entry(1) == -1);
      }

      plays_as_pad(0, false);
      input_config_plays_as_players(before);
      if (step == 0)
         CHECK(config_load_override_file(path));
      else if (step == 1)
         CHECK(config_load_override(&system_info));
      else
      {
         config_unload_override();
         CHECK(config_load_override_file(path));
      }
      input_autoconfigure_plays_as_reread(before);
      CHECK(input_config_plays_as_entry(1) == 1);
      CHECK(input_config_plays_as_player(1) == 4);
      plays_as_pad(0, true);
      CHECK(input_config_plays_as_entry(0) == 0);
      CHECK(input_config_plays_as_player(0) == 2);

      config_unload_override();
      path_clear(RARCH_PATH_BASENAME);
      for (u = 0; u < 2; u++)
         plays_as_pad(u, false);
   }
   load_fixture("");
}

int main(int argc, char **argv)
{
#ifdef VIDEO_SCREENS_RUNTIME_TEST
   if (getenv("RA_SCREEN_TEST_SCRIPT"))
      return rarch_main(argc, argv, NULL);
#endif
   if (     (argc == 3 || argc == 4)
         && strcmp(argv[1], "--native-windows") == 0)
   {
      void *wm_dpy;
      rtime_init();
      retroarch_config_init();
      retroarch_ctl(RARCH_CTL_STATE_FREE, NULL);
      frontend_driver_init_first(NULL);
      config_set_defaults(config_get_ptr());
      retro_main_log_file_init(NULL, false);
      verbosity_enable();
      wm_dpy = native_wait_wm();
      test_window_native_lifecycle(argv[2],
            argc == 3 || strcmp(argv[3], "gl") != 0);
      native_wm_done(wm_dpy);
      if (failures)
         return 1;
      puts("PASS native window lifecycle");
      return 0;
   }
   if (argc != 2 && argc != 3)
      return 2;
   fill_pathname_join(fixture_path, argv[1], "fixture.cfg", sizeof(fixture_path));
   fill_pathname_join(saved_path, argv[1], "saved.cfg", sizeof(saved_path));
   fill_pathname_join(override_path, argv[1], "override.cfg", sizeof(override_path));
   fill_pathname_join(screens_config_dir, argv[1], "screens", sizeof(screens_config_dir));
   fill_pathname_join(layer_test_log_path, argv[1], "layer.log", sizeof(layer_test_log_path));
   config_file_set_io_default(config_file_io_filestream());
   rtime_init();
   retroarch_config_init();
   retroarch_ctl(RARCH_CTL_STATE_FREE, NULL);
   frontend_driver_init_first(NULL);
   /* The video builder, learned and cached once, keeps the HDR rows */
   video_driver_modify_disp_flags(VIDEO_FLAG_HDR_SUPPORT, 0);
   menu_state_get_ptr()->entries.list_settings = menu_setting_new();
   CHECK(menu_state_get_ptr()->entries.list_settings != NULL);
   CHECK(menu_setting_find_enum(MENU_ENUM_LABEL_VIDEO_HDR_ENABLE) != NULL);
   video_driver_modify_disp_flags(0, VIDEO_FLAG_HDR_SUPPORT);
   if (argc == 2)
   {
      test_window_config();
      test_override_remove_active();
      test_window_display_config();
      test_hdr_display_config();
      test_hdr_display_resolve();
      test_hdr_display_slot();
      test_hdr_main_display();
      test_hdr_main_metadata();
      test_hdr_display_override();
      test_hdr_menu_offered();
      test_hdr_any_display_on();
      test_hdr_menu_gates();
      test_hdr_menu_rows();
      test_hdr_menu_list();
      test_hdr_menu_page();
      test_hdr_menu_row_record();
      test_hdr_menu_row_ok();
      test_hdr_menu_sdr_main();
      test_window_migration();
      test_window_menu_config();
      test_xr_config_roundtrip();
      test_xr_minimal_save();
      test_xr_override_unload();
      test_xr_config_invalid();
      test_xr_menu_place_config();
      test_screen_prefs_file_roundtrip();
      test_screen_prefs_two_cores();
      test_screen_prefs_clean_not_written();
      test_screen_prefs_all_unset_removes();
      test_layout_prefs_file();
      test_layout_prefs_bad_values();
      test_layout_set_resolve();
      test_layout_set_put();
      test_layout_displays_file();
      test_layout_displays_file_bad();
      test_layout_file_pr1();
      test_layout_per_core();
      test_layout_global();
      test_layout_global_bad_values();
      test_layout_auto_kept();
      test_screen_prefs_invalid_entries();
      test_screen_prefs_window_keys_kept();
      test_screen_prefs_not_in_override();
      test_screen_prefs_saved_for_loaded_core();
      test_screen_prefs_inset_keys();
      test_screen_prefs_inset_invalid();
      test_screen_shader_keys();
      test_screen_shader_keys_junk();
      test_screen_shader_path_keys();
      test_screen_shader_set();
      test_screen_shader_unload_paths();
      test_screen_shader_slots();
      test_screen_shader_watch_kept();
      test_screen_shader_types();
      test_screen_shader_missing_kept();
      test_screen_shader_off();
      test_screen_shader_release();
      test_screen_shader_retired_gen();
      test_screen_shader_old_chain_kept();
      test_screen_shader_refused();
      test_screen_shader_posted_once();
      test_screen_shader_pick_churn();
      test_screen_shader_unload();
      test_config_inset_globals();
   }
   test_window_layout();
   test_window_frame();
   test_window_layout_frame_settings();
   test_window_monitors_frame();
   test_window_hdr_values();
   test_window_hdr_sticky();
   test_window_hdr_ordinals();
   test_window_held_ordinal();
   test_hdr_outcome_channels();
   test_window_fullscreen_hotkey();
   test_window_bounds_saved();
   test_window_bounds_edit();
   test_window_displays();
   test_window_display_names();
   test_window_moves();
   test_window_shown_lag();
   test_window_shown_moved();
   test_window_shown_reinit();
   test_window_ui_targets();
#ifdef HAVE_OVERLAY
   test_window_overlay_desktop();
#endif
   test_window_ui_wait_moved();
   test_window_turned();
   test_window_turned_touch();
   test_window_turned_display();
   test_window_turned_waiting();
   test_window_pointer_mapping();
   test_window_pointer_no_input();
   test_fallback_no_input();
   test_status_screens();
   test_status_images();
   test_session_screens();
   test_views_screens_frontend();
   test_screens_images_gone();
   test_images_get();
   test_images_get_again();
   test_images_lend_hand_in();
   test_images_copy();
   test_images_refusals();
   test_images_keep_last();
   test_images_dropped();
   test_images_get_unused();
   test_images_unload();
   test_images_upload_lend();
   test_images_upload_copy();
   test_images_upload_565();
   test_images_upload_padded();
   test_images_update_in_place();
   test_images_gen_landings();
   test_images_null_refresh();
   test_images_dropped_repeat();
   test_images_not_shown();
   test_images_frameskip();
   test_images_every_frame();
   test_images_nearest();
   test_images_blank_no_upload();
   test_images_unload_surface();
   test_images_restart();
   test_images_resize();
   test_images_failed();
   test_images_rgba();
   test_images_gone_kept();
   test_images_per_instance();
#if defined(HAVE_DYNAMIC) && defined(HAVE_RUNAHEAD) && !defined(_WIN32)
   test_images_second_unload_order();
#endif
   test_images_main_again();
   test_images_second_freed_repeat();
   test_images_left_out();
   test_images_left_out_lend();
   test_images_lend_open();
   test_images_left_out_every_frame();
   test_screens_left_out_repeat_frame();
   test_screens_layer_left_out();
   test_xr_menu_image_screen();
   test_screens_upright_turned();
   test_screens_user_off_turned();
   test_screens_image_turned();
   test_screens_rotation_with_map();
   test_window_image_frame();
   test_screens_core_show();
   test_screens_core_over_inset();
   test_screens_user_over();
   test_screens_over_base_hidden();
   test_screens_user_off_windows_off();
   test_screens_none_placed_pointer();
   test_null_refresh_no_input();
   test_null_refresh_hidden();
   test_null_refresh_blank();
   test_null_refresh_shown_blank();
   test_null_refresh_inset();
   test_null_refresh_own_window();
   test_null_refresh_views_changed();
   test_screens_writes_per_core();
   test_screen_set_default_clears();
   test_screens_core_default_bits();
   test_window_absent_back();
   test_window_screen0_left_out();
   test_window_inset_with_base();
   test_window_screen0_inset();
   test_route_inset_as_base();
   test_route_core_over_auto();
   test_window_pointer_inset();
   test_window_bounds_per_core();
   test_window_placement_not_per_core();
   test_window_fullscreen_hotkey_per_core();
   test_window_pointer_release();
   test_window_menu_main_touch();
   test_window_menu_touch_window();
   test_window_menu_mouse_kept();
   test_window_generation();
   test_window_kept_pending();
   test_window_ui_layer_dims();
#ifdef HAVE_GFX_WIDGETS
   test_window_idle_logo();
#endif
   test_window_frame_snapshot();
   test_window_menu_settings();
   test_window_menu_display();
   test_window_menu_monitors();
   test_display_offered_over();
   test_window_menu_display_dropdown();
   test_window_menu_rows();
   test_window_menu_follows_screens();
   test_window_menu_list();
   test_window_menu_game_screens_route();
   test_window_menu_window_rows();
   test_window_menu_rows_moved();
   test_window_menu_rows_redraw();
   test_window_menu_rows_core();
   test_window_menu_screen_page();
   test_window_menu_screen_names();
   test_screen_menu_basic_rows();
   test_screen_menu_core_default_start();
   test_screen_menu_dropdown();
   test_screen_menu_row_follows();
   test_screen_menu_no_content_rows();
   test_screen_menu_no_views_core();
   test_screen_menu_window_rows_per_core();
   test_screen_menu_page_label();
   test_screen_menu_over_values();
   test_screen_menu_over_core_default();
   test_screen_menu_over_offer();
   test_screen_menu_over_no_content();
   test_screen_menu_inset_rows();
   test_screen_menu_image_rows();
   test_screen_menu_layer_rows();
   test_screen_menu_inset_rows_shown();
   test_screen_menu_inset_rows_follow_display();
   test_screen_menu_inset_window_rows();
   test_screen_menu_inset_rows_no_content();
   test_screen_menu_inset_steps();
   test_screen_menu_inset_steps_inherited();
   test_screen_menu_inset_default_text();
   test_screen_menu_shader_rows();
   test_screen_menu_shader_steps();
   test_screen_menu_shader_list();
   test_screen_shown_read();
   test_screen_menu_repr_writes_nothing();
   test_screen_menu_display_repr_takes_nothing();
#ifdef HAVE_COMPANION_WIMP
   test_screen_rows_companion_pump();
#endif
   test_screen_shown_load_close();
   test_screen_menu_follows_published();
   test_screen_menu_rows_offer_values();
   test_layout_rows();
   test_layout_rows_elsewhere();
   test_layout_rows_cursor();
   test_layout_rows_per_core();
   test_layout_rows_reset();
   test_layout_next_page();
   test_layout_next_grouped();
   test_layout_rows_changed();
   test_window_menu_one_place();
   test_blank_unused_strings();
   test_blank_unused_hotkey();
   test_layout_hotkeys();
   test_swap_hotkey_one_screen();
   test_layout_hotkey_displays();
   test_layout_hotkeys_whole();
#ifdef HAVE_OPENXR
   test_layout_hotkeys_headset();
#endif
   test_layout_hotkeys_session();
   test_window_redraw();
   test_window_redraw_own_moved();
   test_window_redraw_edit();
   test_screens_redraw_masks();
   test_screens_redraw_inset();
   test_layout_reaches_frame();
   test_layout_swap_at_once();
   test_layout_swap_redraw();
   test_main_display_key();
   test_layout_display_main();
   test_layout_display_remembered();
   test_layout_display_pending();
   test_layout_display_edit();
   test_layout_display_no_slot();
   test_layout_display_headset_session();
   test_layout_display_no_compare();
   test_layout_display_load();
   test_layout_two_displays();
   test_layout_placed_default();
   test_layout_placed_no_compare();
   test_layout_placed_redraw();
   test_layout_worker_retained();
   test_window_close_mapping_redraw();
   test_layout_worker_inactive_route();
   test_layout_display_move();
   test_layout_display_after_poll();
   test_layout_display_log_after_frame();
   test_layout_display_within_frame();
   test_layout_pair_most_screens();
   test_layout_core_gen_steady();
   test_layout_next_display();
   test_layout_split_store();
   test_layout_next_relisted();
   test_window_displays_wanted();
   test_swap_windows();
   test_swap_window_bounds();
   test_swap_window_close();
   test_layout_emphasis_frame();
   test_layout_order_frame();
   test_screens_redraw_image();
   test_screen_shader_map_frame();
   test_screen_shader_no_screens();
   test_screen_shader_redraw_box();
   test_screen_shader_off_cold();
   test_screen_shader_notify();
   test_screen_shader_main_changed();
   test_screen_shader_lifecycle();
   test_window_multihop_over_layer_over();
   test_screen_frame_snapshot();
   test_xr_screen_menu();
   test_xr_menu_map_change();
   test_xr_menu_reset_all();
   test_xr_edit_writes();
#ifdef HAVE_OPENXR
   test_xr_edit_per_core();
   test_xr_screen_menu_per_core();
   test_xr_menu_tracked_screen();
   test_xr_edit_rows();
   test_xr_laser_beam_row();
   test_xr_edit_smoothing_row();
   test_xr_edit_snap_angles_row();
   test_xr_edit_hinge_gap_row();
#endif
   test_plays_as_override();
   test_plays_as_override_twin();
   test_plays_as_override_unplugged();
   test_layout_emphasis_core_init();
   menu_setting_free(menu_state_get_ptr()->entries.list_settings);
   free(menu_state_get_ptr()->entries.list_settings);
   menu_state_get_ptr()->entries.list_settings = NULL;
   if (failures)
      return 1;
   puts("PASS video_screens_test");
   return 0;
}
