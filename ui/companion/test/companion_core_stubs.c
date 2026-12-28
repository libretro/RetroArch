/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

/* The RetroArch state the companion core reaches for, replaced by
 * fixtures so companion_core.c + playlist.c link against libretro-common
 * alone. The test sets up @test_settings and @test_runloop. Everything
 * that would launch content, run a task or talk to the menu records the
 * call instead. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include <boolean.h>
#include <retro_miscellaneous.h>
#include <file/file_path.h>
#include <streams/file_stream.h>

#include "../../../configuration.h"
#include "../../../runloop.h"
#include "../../../core_info.h"
#include "../../../msg_hash.h"
#include "../../../command.h"
#include "../../../content.h"
#include "../../../tasks/task_content.h"
#include "../../../tasks/tasks_internal.h"
#include "../../../menu/menu_driver.h"
#include "../../../input/input_driver.h"
#include "../../../gfx/video_driver.h"
#include "../../../paths.h"
#include "../../../gfx/gfx_thumbnail_results.h"
#include "../../../menu/menu_entries.h"
#include "../../../menu/menu_displaylist.h"
#include "../../../menu/menu_setting.h"

settings_t test_settings;
runloop_state_t test_runloop;
static input_driver_state_t test_input;
static video_driver_state_t test_video;
static struct menu_state test_menu;

/* What the core asked RetroArch to do. */
int  stub_calls_load_with_new_core;
int  stub_calls_load_with_current_core;
int  stub_calls_start_core;
int  stub_calls_dbscan;
int  stub_calls_command;
char stub_last_content[PATH_MAX_LENGTH];
char stub_last_core[PATH_MAX_LENGTH];
char stub_last_scan_dir[PATH_MAX_LENGTH];

settings_t *config_get_ptr(void) { return &test_settings; }
runloop_state_t *runloop_state_get_ptr(void) { return &test_runloop; }
input_driver_state_t *input_state_get_ptr(void) { return &test_input; }
bool input_driver_mouse_grabbed(void) { return (test_input.flags & INP_FLAG_GRAB_MOUSE_STATE) != 0; }
video_driver_state_t *video_state_get_ptr(void) { return &test_video; }
struct menu_state *menu_state_get_ptr(void) { return &test_menu; }
bool menu_driver_ctl(enum rarch_menu_ctl_state state, void *data) { (void)state; (void)data; return true; }
uint8_t content_get_flags(void) { return 0; }
bool content_finish_tmp(const char *path, bool ok)
{ return filestream_finish_atomic(path, ok) == 0; }

/* RetroArch's path slots: one string per type, enough for the core. */
static char test_paths[16][PATH_MAX_LENGTH];
const char *path_get(enum rarch_path_type type) { return (unsigned)type < 16 ? test_paths[type] : ""; }
bool path_set(enum rarch_path_type type, const char *path)
{
   if ((unsigned)type >= 16) return false;
   strlcpy(test_paths[type], path ? path : "", PATH_MAX_LENGTH);
   return true;
}
void path_clear(enum rarch_path_type type) { if ((unsigned)type < 16) test_paths[type][0] = '\0'; }

void RARCH_LOG(const char *fmt, ...)  { (void)fmt; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; }
void RARCH_ERR(const char *fmt, ...)  { (void)fmt; }
void RARCH_DBG(const char *fmt, ...)  { (void)fmt; }

/* No cores installed by default: the core-info world is empty. A test
 * that needs installed cores sets stub_core_count (up to 80): that many
 * fixture cores, "Fixture Core 01".. with version "1.0", then show up
 * in core_info_get_list(). */
size_t stub_core_count = 0;
static core_info_t stub_cores[80];
static char stub_core_names[80][20];
static core_info_list_t stub_core_list;
/* core_info_find() knows one core, with @databases, once a test names
 * it through stub_core_info_find_set(). */
static char stub_find_core_path[PATH_MAX_LENGTH];
static char stub_find_core_dbs[NAME_MAX_LENGTH];
static core_info_t stub_find_core;
void stub_core_info_find_set(const char *path, const char *databases)
{
   strlcpy(stub_find_core_path, path ? path : "", sizeof(stub_find_core_path));
   strlcpy(stub_find_core_dbs, databases ? databases : "", sizeof(stub_find_core_dbs));
}
bool core_info_find(const char *core_path, core_info_t **core_info)
{
   if (core_info)
      *core_info = NULL;
   if (!*stub_find_core_path || !core_path || strcmp(core_path, stub_find_core_path))
      return false;
   memset(&stub_find_core, 0, sizeof(stub_find_core));
   stub_find_core.databases = *stub_find_core_dbs ? stub_find_core_dbs : NULL;
   if (core_info)
      *core_info = &stub_find_core;
   return true;
}
bool core_info_get_list(core_info_list_t **list)
{
   size_t i;
   if (!list)
      return false;
   *list = NULL;
   if (!stub_core_count)
      return false;
   if (stub_core_count > 80)
      stub_core_count = 80;
   for (i = 0; i < stub_core_count; i++)
   {
      snprintf(stub_core_names[i], sizeof(stub_core_names[i]), "Fixture Core %02u", (unsigned)(i + 1));
      stub_cores[i].display_name    = stub_core_names[i];
      stub_cores[i].display_version = (char*)"1.0";
      stub_cores[i].path            = (char*)"/nonexistent/fixture_core.so";
   }
   stub_core_list.list       = stub_cores;
   stub_core_list.count      = stub_core_count;
   stub_core_list.info_count = stub_core_count;
   *list = &stub_core_list;
   return true;
}
bool core_info_init_current_core(void) { return false; }
void core_info_list_get_supported_cores(core_info_list_t *l, const char *p,
      const core_info_t **infos, size_t *num) { (void)l; (void)p; if (infos) *infos = NULL; if (num) *num = 0; }
bool core_info_list_update_missing_firmware(core_info_ctx_firmware_t *info) { (void)info; return false; }
bool core_info_core_file_id_is_equal(const char *a, const char *b) { (void)a; (void)b; return false; }

const char *msg_hash_to_str(enum msg_hash_enums msg)
{
   /* Only what the tests compare against by name. */
   switch (msg)
   {
      case MENU_ENUM_LABEL_VALUE_QT_ALL_PLAYLISTS: return "All Playlists";
      case MENU_ENUM_LABEL_VALUE_HISTORY_TAB:      return "History";
      case MENU_ENUM_LABEL_VALUE_FAVORITES_TAB:    return "Favorites";
      case MENU_ENUM_LABEL_VALUE_IMAGES_TAB:       return "Images";
      case MENU_ENUM_LABEL_VALUE_MUSIC_TAB:        return "Music";
      case MENU_ENUM_LABEL_VALUE_VIDEO_TAB:        return "Videos";
      case MENU_ENUM_LABEL_VALUE_QT_VIEW_TYPE_LIST:  return "List";
      case MENU_ENUM_LABEL_VALUE_QT_VIEW_TYPE_ICONS: return "Icons";
      default:
      {
         /* Distinct per message: a popup drops a second item with the
          * same title, so identical placeholders would collapse menus. */
         static char buf[8][32];
         static unsigned k;
         char *b = buf[k++ & 7];
         snprintf(b, 32, "msg#%u", (unsigned)msg);
         return b;
      }
   }
}

/* The binds input_config_bind() reads. This file stands in for
 * input/input_driver.c, so it owns the array; the test writes a bind
 * through input_config_bind_edit() like everything else. */
static struct retro_keybind stub_user_binds[RARCH_BIND_LIST_END];
struct retro_keybind *input_config_binds[MAX_USERS] = { stub_user_binds };

struct retro_keybind *input_config_bind_edit(unsigned user, unsigned id)
{
   (void)user;
   return &stub_user_binds[id];
}

/* retroarch_ctl: whether a core runs, as a test sets it */
bool companion_test_core_loaded = false;
bool retroarch_ctl(enum rarch_ctl_state state, void *data)
{
   (void)data;
   return state == RARCH_CTL_IS_CORE_LOADED && companion_test_core_loaded;
}

/* The menu shader, fabricated: two parameters. */
#include "../../../gfx/video_shader_parse.h"
static struct video_shader test_shader;
struct video_shader *menu_shader_get(void)
{
   if (!test_shader.num_parameters)
   {
      strlcpy(test_shader.path, "/shaders/crt.slang", sizeof(test_shader.path));
      test_shader.num_parameters = 2;
      strlcpy(test_shader.parameters[0].id, "SCANLINE", 64);
      strlcpy(test_shader.parameters[0].desc, "Scanline strength", 64);
      test_shader.parameters[0].minimum = 0.0f; test_shader.parameters[0].maximum = 1.0f;
      test_shader.parameters[0].step = 0.05f; test_shader.parameters[0].initial = 0.5f;
      video_shader_param_set(&test_shader.parameters[0], 0.5f);
      strlcpy(test_shader.parameters[1].id, "CURV", 64);
      test_shader.parameters[1].desc[0] = '\0';   /* no desc: id shows */
      test_shader.parameters[1].minimum = 0.0f; test_shader.parameters[1].maximum = 10.0f;
      test_shader.parameters[1].step = 1.0f; test_shader.parameters[1].initial = 2.0f;
      test_shader.parameters[1].pass = 1;
      video_shader_param_set(&test_shader.parameters[1], 2.0f);
      test_shader.passes = 3;
      strlcpy(test_shader.pass[0].source.path, "a.slang", sizeof(test_shader.pass[0].source.path));
      strlcpy(test_shader.pass[1].source.path, "b.slang", sizeof(test_shader.pass[1].source.path));
      strlcpy(test_shader.pass[2].source.path, "c.slang", sizeof(test_shader.pass[2].source.path));
   }
   return &test_shader;
}

/* Back to the shader above on the next menu_shader_get() */
void stub_shader_reset(void)
{
   memset(&test_shader, 0, sizeof(test_shader));
}

/* As the real resolve looks to the caller: the parameters found again,
 * at their initial values, here in the other order */
int stub_resolves;
void video_shader_resolve_parameters(struct video_shader *shader)
{
   unsigned i, n = shader->num_parameters;
   stub_resolves++;
   for (i = 0; i < n / 2; i++)
   {
      struct video_shader_parameter t = shader->parameters[i];
      shader->parameters[i]           = shader->parameters[n - 1 - i];
      shader->parameters[n - 1 - i]   = t;
   }
   for (i = 0; i < n; i++)
      video_shader_param_set(&shader->parameters[i],
            shader->parameters[i].initial);
}

char stub_last_pass_dir[PATH_MAX_LENGTH];
void menu_driver_set_last_shader_pass_path(const char *path)
{
   fill_pathname_basedir(stub_last_pass_dir, path, sizeof(stub_last_pass_dir));
}
void menu_driver_get_last_shader_pass_path(const char **directory,
      const char **file_name)
{
   if (directory)
      *directory = stub_last_pass_dir;
   if (file_name)
      *file_name = NULL;
}

int stub_calls_shader_apply;

/* The driver's live shader: the same parameters, in the other order,
 * so a store has to find its parameter by id. */
static struct video_shader test_live_shader;
bool video_shader_driver_get_current_shader(video_shader_ctx_t *shader)
{
   if (!test_live_shader.num_parameters)
   {
      test_live_shader.num_parameters = 2;
      strlcpy(test_live_shader.parameters[0].id, "CURV", 64);
      strlcpy(test_live_shader.parameters[1].id, "SCANLINE", 64);
   }
   shader->data = &test_live_shader;
   return true;
}
void video_shader_driver_set_parameter(struct video_shader *live_shader,
      unsigned index, float value)
{
   if (live_shader && index < live_shader->num_parameters)
      video_shader_param_set(&live_shader->parameters[index], value);
}
float stub_live_param(const char *id)
{
   unsigned i;
   for (i = 0; i < test_live_shader.num_parameters; i++)
      if (!strcmp(test_live_shader.parameters[i].id, id))
         return video_shader_param_get(&test_live_shader.parameters[i]);
   return -1.0f;
}
/* A simple preset: the menu copy's path is its pass, the preset is this */
const char *video_shader_get_current_shader_preset(void)
{
   return "/shaders/crt.slangp";
}

uint32_t stub_ctx_flags;
bool video_context_driver_get_flags(gfx_ctx_flags_t *flags)
{
   flags->flags = stub_ctx_flags;
   return true;
}

char stub_last_preset_dir[PATH_MAX_LENGTH];
void menu_driver_set_last_shader_preset_path(const char *path)
{
   fill_pathname_basedir(stub_last_preset_dir, path, sizeof(stub_last_preset_dir));
}
void menu_driver_get_last_shader_preset_path(const char **directory,
      const char **file_name)
{
   if (directory)
      *directory = stub_last_preset_dir;
   if (file_name)
      *file_name = NULL;
}

enum rarch_shader_type video_shader_get_type_from_ext(const char *ext,
      bool *is_preset)
{
   if (is_preset)
      *is_preset = true;
   return (ext && !strcmp(ext, "slangp")) ? RARCH_SHADER_SLANG
      : RARCH_SHADER_NONE;
}

char stub_preset_loaded[PATH_MAX_LENGTH];
int  stub_preset_merge = -1;  /* -1 set, 0 append, 1 prepend */
bool menu_shader_manager_set_preset(struct video_shader *shader,
      enum rarch_shader_type type, const char *preset_path, bool apply)
{
   (void)shader; (void)type; (void)apply;
   strlcpy(stub_preset_loaded, preset_path, sizeof(stub_preset_loaded));
   stub_preset_merge = -1;
   return true;
}
bool menu_shader_manager_append_preset(struct video_shader *shader,
      const char *preset_path, const bool prepend)
{
   (void)shader;
   strlcpy(stub_preset_loaded, preset_path, sizeof(stub_preset_loaded));
   stub_preset_merge = prepend ? 1 : 0;
   return true;
}

/* The menu's lists, fabricated: each entry's action records its list
 * index; a settings row the companions leave out sits in each. */
int    stub_action_ok_calls;
size_t stub_action_ok_idx;
char   stub_override_loaded[PATH_MAX_LENGTH];
char   stub_override_saved_as[NAME_MAX_LENGTH];
char   stub_preset_saved_as[NAME_MAX_LENGTH];

static int stub_action_ok(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   (void)path; (void)label; (void)type; (void)entry_idx;
   stub_action_ok_calls++;
   stub_action_ok_idx = idx;
   return 0;
}
static size_t stub_action_get_value(menu_rows_t *list, unsigned *w,
      unsigned type, unsigned i, const char *label, char *s, size_t len,
      const char *path, char *s2, size_t len2)
{
   (void)list; (void)w; (void)type; (void)i; (void)label; (void)path;
   strlcpy(s2, "in use", len2);
   return strlcpy(s, "in_use.cfg", len);
}
static int stub_action_sublabel(menu_rows_t *list, unsigned type,
      unsigned i, const char *label, const char *path, char *s, size_t len)
{
   (void)list; (void)type; (void)label; (void)path;
   snprintf(s, len, "help %u", i);
   return 0;
}
static void stub_list_add(menu_rows_t *list, const char *text,
      enum msg_hash_enums id)
{
   menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)calloc(1, sizeof(*cbs));
   menu_rows_append(list, text, "", 0, 0, 0);
   cbs->enum_idx         = id;
   cbs->action_ok        = stub_action_ok;
   cbs->action_get_value = stub_action_get_value;
   cbs->action_sublabel  = stub_action_sublabel;
   list->list[list->size - 1].actiondata = cbs;
}
/* menu lists built, for the tests that count them */
int stub_list_builds;
unsigned menu_displaylist_parse_core_option_override_list(menu_rows_t *list,
      bool show_core_options_flush)
{
   stub_list_builds++;
   stub_list_add(list, "Options File", MENU_ENUM_LABEL_CORE_OPTION_OVERRIDE_INFO);
   stub_list_add(list, "Save Game Options", MENU_ENUM_LABEL_GAME_SPECIFIC_CORE_OPTIONS_CREATE);
   if (show_core_options_flush)
      stub_list_add(list, "Flush", MENU_ENUM_LABEL_CORE_OPTIONS_FLUSH);
   stub_list_add(list, "Reset", MENU_ENUM_LABEL_CORE_OPTIONS_RESET);
   return (unsigned)list->size;
}
unsigned menu_displaylist_parse_remap_file_manager_list(menu_rows_t *list,
      bool remap_save_on_exit)
{
   stub_list_builds++;
   (void)remap_save_on_exit;
   stub_list_add(list, "Remap File", MENU_ENUM_LABEL_REMAP_FILE_INFO);
   stub_list_add(list, "Load", MENU_ENUM_LABEL_REMAP_FILE_LOAD);
   stub_list_add(list, "Save As", MENU_ENUM_LABEL_REMAP_FILE_SAVE_AS);
   stub_list_add(list, "Save Game", MENU_ENUM_LABEL_REMAP_FILE_SAVE_GAME);
   return (unsigned)list->size;
}
unsigned menu_displaylist_build_list(menu_rows_t *list, settings_t *settings,
      enum menu_displaylist_ctl_state type, bool include_everything)
{
   stub_list_builds++;
   (void)settings; (void)include_everything;
   if (type == DISPLAYLIST_OPTIONS_OVERRIDES)
   {
      stub_list_add(list, "Override File", MENU_ENUM_LABEL_OVERRIDE_FILE_INFO);
      stub_list_add(list, "Load", MENU_ENUM_LABEL_OVERRIDE_FILE_LOAD);
      stub_list_add(list, "Save As", MENU_ENUM_LABEL_OVERRIDE_FILE_SAVE_AS);
      stub_list_add(list, "Save Game", MENU_ENUM_LABEL_SAVE_CURRENT_CONFIG_OVERRIDE_GAME);
   }
   else if (type == DISPLAYLIST_INPUT_TURBO_FIRE_SETTINGS_LIST)
   {
      stub_list_add(list, "Turbo", MENU_ENUM_LABEL_INPUT_TURBO_ENABLE);
      stub_list_add(list, "Period", MENU_ENUM_LABEL_INPUT_TURBO_PERIOD);
   }
   else if (type == DISPLAYLIST_INPUT_HAPTIC_FEEDBACK_SETTINGS_LIST)
      stub_list_add(list, "Strength", MENU_ENUM_LABEL_INPUT_RUMBLE_GAIN);
   else if (type == DISPLAYLIST_INPUT_SETTINGS_LIST)
   {
      stub_list_add(list, "Other", MENU_ENUM_LABEL_INPUT_TURBO_ENABLE);
      stub_list_add(list, "Deadzone", MENU_ENUM_LABEL_INPUT_ANALOG_DEADZONE);
   }
   else if (type == DISPLAYLIST_SHADER_PRESET_MANAGER)
   {
      stub_list_add(list, "Watch", MENU_ENUM_LABEL_SHADER_WATCH_FOR_CHANGES);
      stub_list_add(list, "Preset File", MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_FILE_INFO);
      stub_list_add(list, "Save As", MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_AS);
      stub_list_add(list, "Save Global", MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_GLOBAL);
   }
   return (unsigned)list->size;
}
/* As in the menu's table: Watch is a value, the Save Game override an
 * action setting */
const char setting_float_formats[SETTING_FMT_COUNT][9] = {"", "%.0f", "%.1f", "%.2f"};
static rarch_setting_t stub_watch_setting;
/* The shader settings of the Shader Options window, in its order:
 * enable, save reference, watch, remember folder, simulated input
 * resolution. The test reads the values here. */
bool stub_shader_flags[5];
static rarch_setting_t stub_shader_settings[5];
static rarch_setting_t stub_save_game_setting;
/* The simulated input resolution's width and height: 16..1920 and
 * 16..1080, 320x240 by default */
static rarch_setting_t stub_sim_w_setting;
static rarch_setting_t stub_sim_h_setting;
/* The Controls settings page's entries: a check box, an integer, a
 * combo (0, 25 .. 100) and a slider (0.00 .. 1.00) */
static bool stub_turbo;
static unsigned stub_period, stub_gain;
static float stub_deadzone;
static rarch_setting_t stub_turbo_setting, stub_period_setting,
   stub_gain_setting, stub_deadzone_setting;
static size_t stub_gain_repr(rarch_setting_t *s, char *out, size_t len)
{
   return (size_t)snprintf(out, len, "%u%%", setting_uint_get(s));
}
static const setting_actions_t stub_gain_actions =
   { NULL, NULL, NULL, NULL, NULL, NULL, NULL, stub_gain_repr };
int stub_setting_changes;
void setting_generic_handle_change(rarch_setting_t *setting)
{
   (void)setting;
   stub_setting_changes++;
}
bool menu_setting_reset_to_default(rarch_setting_t *setting)
{
   if (setting == &stub_turbo_setting)
      stub_turbo = false;
   else if (setting == &stub_deadzone_setting)
      stub_deadzone = 0.0f;
   else
      return false;
   return true;
}
static rarch_setting_t *stub_controls_setting(enum msg_hash_enums enum_idx)
{
   stub_turbo_setting.type = ST_BOOL;
   stub_turbo_setting.ui_type = ST_UI_TYPE_CHECKBOX;
   stub_turbo_setting.value.target.boolean = &stub_turbo;
   stub_period_setting.type = ST_UINT;
   stub_period_setting.ui_type = ST_UI_TYPE_UINT_SPINBOX;
   stub_period_setting.flags = SD_FLAG_ENFORCE_MINRANGE | SD_FLAG_ENFORCE_MAXRANGE;
   stub_period_setting.aux.range.min = 1;
   stub_period_setting.aux.range.max = 100;
   stub_period_setting.data.number.step = 1;
   stub_period_setting.value.target.unsigned_integer = &stub_period;
   stub_gain_setting.type = ST_UINT;
   stub_gain_setting.ui_type = ST_UI_TYPE_UINT_COMBOBOX;
   stub_gain_setting.flags = SD_FLAG_ENFORCE_MINRANGE | SD_FLAG_ENFORCE_MAXRANGE;
   stub_gain_setting.aux.range.min = 0;
   stub_gain_setting.aux.range.max = 100;
   stub_gain_setting.data.number.step = 25;
   stub_gain_setting.actions = &stub_gain_actions;
   stub_gain_setting.value.target.unsigned_integer = &stub_gain;
   stub_deadzone_setting.type = ST_FLOAT;
   stub_deadzone_setting.ui_type = ST_UI_TYPE_FLOAT_SLIDER_AND_SPINBOX;
   stub_deadzone_setting.flags = SD_FLAG_ENFORCE_MINRANGE | SD_FLAG_ENFORCE_MAXRANGE;
   stub_deadzone_setting.aux.range.min = 0.0f;
   stub_deadzone_setting.aux.range.max = 1.0f;
   stub_deadzone_setting.data.number.step = 0.01f;
   stub_deadzone_setting.detail.format = SETTING_FMT_2;
   stub_deadzone_setting.value.target.fraction = &stub_deadzone;
   switch (enum_idx)
   {
      case MENU_ENUM_LABEL_INPUT_TURBO_ENABLE:     return &stub_turbo_setting;
      case MENU_ENUM_LABEL_INPUT_TURBO_PERIOD:     return &stub_period_setting;
      case MENU_ENUM_LABEL_INPUT_RUMBLE_GAIN:      return &stub_gain_setting;
      case MENU_ENUM_LABEL_INPUT_ANALOG_DEADZONE:  return &stub_deadzone_setting;
      default: break;
   }
   return NULL;
}
rarch_setting_t *menu_setting_find_enum(enum msg_hash_enums enum_idx)
{
   rarch_setting_t *controls = stub_controls_setting(enum_idx);
   if (controls)
      return controls;
   stub_watch_setting.type     = ST_BOOL;
   stub_watch_setting.value.target.boolean = &stub_shader_flags[2];
   stub_save_game_setting.type = ST_ACTION;
   stub_sim_w_setting.type     = ST_UINT;
   stub_sim_w_setting.aux.range.min      = 16;
   stub_sim_w_setting.aux.range.max      = 1920;
   stub_sim_w_setting.data.number.initial.unsigned_integer = 320;
   stub_sim_h_setting.type     = ST_UINT;
   stub_sim_h_setting.aux.range.min      = 16;
   stub_sim_h_setting.aux.range.max      = 1080;
   stub_sim_h_setting.data.number.initial.unsigned_integer = 240;
   if (enum_idx == MENU_ENUM_LABEL_SHADER_WATCH_FOR_CHANGES)
      return &stub_watch_setting;
   {
      static const enum msg_hash_enums shader_labels[5] = {
         MENU_ENUM_LABEL_VIDEO_SHADERS_ENABLE,
         MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_REFERENCE,
         MENU_ENUM_LABEL_SHADER_WATCH_FOR_CHANGES,
         MENU_ENUM_LABEL_VIDEO_SHADER_REMEMBER_LAST_DIR,
         MENU_ENUM_LABEL_VIDEO_SHADER_SIMULATED_INPUT_RES
      };
      unsigned k;
      for (k = 0; k < 5; k++)
         if (enum_idx == shader_labels[k] && k != 2)
         {
            stub_shader_settings[k].type = ST_BOOL;
            stub_shader_settings[k].short_description = "Shader flag";
            stub_shader_settings[k].value.target.boolean =
               &stub_shader_flags[k];
            return &stub_shader_settings[k];
         }
   }
   if (enum_idx == MENU_ENUM_LABEL_SAVE_CURRENT_CONFIG_OVERRIDE_GAME)
      return &stub_save_game_setting;
   if (enum_idx == MENU_ENUM_LABEL_VIDEO_SHADER_SIMULATED_INPUT_RES_WIDTH)
      return &stub_sim_w_setting;
   if (enum_idx == MENU_ENUM_LABEL_VIDEO_SHADER_SIMULATED_INPUT_RES_HEIGHT)
      return &stub_sim_h_setting;
   return NULL;
}
/* An action setting run by the setting itself, as the companion does */
int stub_handle_setting_calls;
int stub_handle_setting_save_game;
int menu_action_handle_setting(rarch_setting_t *setting,
      unsigned type, unsigned action, bool wraparound)
{
   (void)type; (void)wraparound;
   if (action != MENU_ACTION_OK)
      return -1;
   stub_handle_setting_calls++;
   stub_handle_setting_save_game = (setting == &stub_save_game_setting);
   return 0;
}
/* The Controls window's input: the port's remap tables are the
 * settings', a bind is called "Btn<id>", and the test holds buttons
 * through stub_held. */
uint32_t stub_held;
struct key_desc key_descriptors[RARCH_MAX_KEYS];
const unsigned input_config_bind_order[24] = {
   0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11,
   12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23 };
static const struct input_bind_label stub_no_names;
unsigned input_remapping_user_port(unsigned user)
{
   return test_settings.uints.input_remap_ports[user];
}
void input_first_press_set_by_hand(unsigned user) { (void)user; }
void input_remapping_update_port_map(void) { }
void input_config_set_remap_id(unsigned user, unsigned id, unsigned remap)
{
   test_settings.uints.input_remap_ids[user][id] = remap;
}
uint32_t input_driver_user_controls_bound(unsigned user)
{
   (void)user;
   return stub_held;
}
unsigned libretro_device_get_size(unsigned *devices, size_t size,
      unsigned port)
{
   (void)size; (void)port;
   devices[0] = RETRO_DEVICE_NONE;
   devices[1] = RETRO_DEVICE_JOYPAD;
   devices[2] = RETRO_DEVICE_ANALOG;
   return 3;
}
unsigned input_config_get_device(unsigned port)
{
   return test_settings.uints.input_libretro_device[port];
}
void menu_setting_libretro_device_set(unsigned port, unsigned device)
{
   test_settings.uints.input_libretro_device[port] = device;
}
const char *menu_setting_libretro_device_name(unsigned port, unsigned device)
{
   (void)port;
   return device == RETRO_DEVICE_NONE ? "None"
      : device == RETRO_DEVICE_JOYPAD ? "RetroPad" : "RetroPad w/ Analog";
}
const char *input_config_get_device_display_name(unsigned port)
{ (void)port; return "Test Pad"; }
const char *input_config_get_device_name(unsigned port)
{ (void)port; return "Test Pad"; }
size_t input_config_get_device_tag(unsigned port, bool slot_shown,
      char *s, size_t len)
{ (void)port; (void)slot_shown; (void)s; (void)len; return 0; }
bool input_config_get_device_autoconfigured(unsigned port)
{ (void)port; return true; }
const struct retro_keybind *input_config_get_bind_auto(unsigned port,
      unsigned id)
{ (void)port; return &stub_user_binds[id]; }
const struct input_bind_label *input_config_bind_names(unsigned user,
      unsigned id)
{ (void)user; (void)id; return &stub_no_names; }
const struct input_bind_label *input_autoconf_bind_names(unsigned port,
      unsigned id)
{ (void)port; (void)id; return &stub_no_names; }
size_t input_config_get_bind_string(void *settings_data, char *s,
      const struct retro_keybind *bind, const struct retro_keybind *auto_bind,
      const struct input_bind_label *label,
      const struct input_bind_label *auto_label, bool show_auto, size_t len)
{
   (void)settings_data; (void)auto_bind; (void)label; (void)auto_label;
   (void)show_auto;
   /* the real one's length: what was written, clamped to @len */
   int n = snprintf(s, len, "Btn%u", (unsigned)(bind - stub_user_binds));
   if (n < 0 || !len)
      return 0;
   return (size_t)n < len ? (size_t)n : len - 1;
}

char stub_remap_loaded[PATH_MAX_LENGTH];
char stub_remap_saved_as[NAME_MAX_LENGTH];
bool menu_remap_file_load(const char *path)
{
   strlcpy(stub_remap_loaded, path, sizeof(stub_remap_loaded));
   return true;
}
int menu_remap_file_save_as(const char *name)
{
   strlcpy(stub_remap_saved_as, name, sizeof(stub_remap_saved_as));
   return 0;
}
bool menu_override_file_load(const char *path)
{
   strlcpy(stub_override_loaded, path, sizeof(stub_override_loaded));
   return true;
}
int menu_override_file_save_as(const char *name)
{
   strlcpy(stub_override_saved_as, name, sizeof(stub_override_saved_as));
   return 1;
}
bool menu_shader_preset_save_as(const char *name)
{
   strlcpy(stub_preset_saved_as, name, sizeof(stub_preset_saved_as));
   return true;
}

bool command_event(enum event_command cmd, void *data)
{
   (void)data;
   stub_calls_command++;
   if (cmd == CMD_EVENT_SHADERS_APPLY_CHANGES)
      stub_calls_shader_apply++;
   return true;
}

void ui_companion_driver_notify_core_options(void) { }

bool task_push_load_content_with_new_core_from_companion_ui(
      const char *core_path, const char *fullpath, const char *label,
      const char *db_name, const char *crc32, content_ctx_info_t *ci,
      retro_task_callback_t cb, void *ud)
{
   (void)label; (void)db_name; (void)crc32; (void)ci; (void)cb; (void)ud;
   stub_calls_load_with_new_core++;
   strlcpy(stub_last_core, core_path ? core_path : "", sizeof(stub_last_core));
   strlcpy(stub_last_content, fullpath ? fullpath : "", sizeof(stub_last_content));
   return true;
}

bool task_push_load_content_with_current_core_from_companion_ui(
      const char *fullpath, content_ctx_info_t *ci, enum rarch_core_type type,
      retro_task_callback_t cb, void *ud)
{
   (void)ci; (void)type; (void)cb; (void)ud;
   stub_calls_load_with_current_core++;
   strlcpy(stub_last_content, fullpath ? fullpath : "", sizeof(stub_last_content));
   return true;
}

bool task_push_start_current_core(content_ctx_info_t *ci) { (void)ci; stub_calls_start_core++; return true; }

bool stub_session_load_pending;
bool task_content_session_load_pending(void) { return stub_session_load_pending; }

bool task_push_dbscan(const char *path, retro_task_callback_t cb,
      void *user_data)
{
   (void)cb;
   (void)user_data;
   stub_calls_dbscan++;
   strlcpy(stub_last_scan_dir, path ? path : "", sizeof(stub_last_scan_dir));
   return true;
}

bool task_dbscan_chain_is_running(void) { return false; }

/* Entries and macros (input_driver.c): kept by number as their text. An
 * entry reads when it has a colon, a macro when it has a digit, as a
 * stand-in for the real parsers; sixteen of each at most. */
char stub_entry_text[256][64];
char stub_macro_text[256][64];

static bool stub_shortcut_put(char (*t)[64], unsigned n, const char *spec,
      bool (*reads)(const char *))
{
   unsigned i, had = 0;
   if (!n || n > 255 || !reads(spec))
      return false;
   for (i = 1; i < 256; i++)
      if (t[i][0] && i != n)
         had++;
   if (!t[n][0] && had >= 16)
      return false;
   strlcpy(t[n], spec, sizeof(t[n]));
   return true;
}

static bool stub_entry_reads(const char *s) { return strchr(s, ':') != NULL; }
static bool stub_macro_reads(const char *s) { return strpbrk(s, "0123456789") != NULL; }

bool input_entry_add(unsigned number, const char *spec)
{ return stub_shortcut_put(stub_entry_text, number, spec, stub_entry_reads); }
bool input_entry_remove(unsigned number)
{
   if (!number || number > 255 || !stub_entry_text[number][0])
      return false;
   stub_entry_text[number][0] = '\0';
   return true;
}
size_t input_entry_spec(unsigned number, char *s, size_t len)
{
   if (!number || number > 255 || !stub_entry_text[number][0])
      return 0;
   return strlcpy(s, stub_entry_text[number], len);
}
size_t input_entry_targets(char *s, size_t len)
{ return strlcpy(s, "menu_toggle|quit|macro_1", len); }
bool input_macro_set(unsigned number, const char *spec)
{ return stub_shortcut_put(stub_macro_text, number, spec, stub_macro_reads); }
bool input_macro_remove(unsigned number)
{
   if (!number || number > 255 || !stub_macro_text[number][0])
      return false;
   stub_macro_text[number][0] = '\0';
   return true;
}
size_t input_macro_spec(unsigned number, char *s, size_t len)
{
   if (!number || number > 255 || !stub_macro_text[number][0])
      return 0;
   return strlcpy(s, stub_macro_text[number], len);
}

char stub_match_push_path[PATH_MAX_LENGTH];
unsigned stub_match_pushes;
unsigned stub_match_bare_pushes; /* without a parsed playlist */
/* Opens the playlist in the store, as the task does */
bool task_push_pl_thumbnail_match(const playlist_config_t *playlist_config,
      playlist_t *playlist, const char *dir_thumbnails,
      const char *dir_database, bool allow_non_png, bool other_regions)
{
   (void)dir_thumbnails;
   (void)dir_database;
   (void)allow_non_png;
   (void)other_regions;
   strlcpy(stub_match_push_path,
         playlist_config ? playlist_config->path : "",
         sizeof(stub_match_push_path));
   stub_match_pushes++;
   if (!playlist)
      stub_match_bare_pushes++;
   if (playlist_config)
      gfx_thumbnail_results_open(playlist_config->path);
   return true;
}

#ifdef HAVE_NETWORKING
/* The thumbnail downloader: the transfer is recorded, and the test
 * finishes it, writing the body where the stream would, then running
 * the callback. */
char stub_http_url[PATH_MAX_LENGTH];
char stub_http_path[PATH_MAX_LENGTH];
retro_task_callback_t stub_http_cb;
void *stub_http_ud;

void *task_push_http_download_file_with_headers(const char *url,
      const char *path, bool mute, const char *title, const char *headers,
      retro_task_callback_t cb, void *user_data)
{
   (void)mute; (void)title; (void)headers;
   strlcpy(stub_http_url, url, sizeof(stub_http_url));
   strlcpy(stub_http_path, path, sizeof(stub_http_path));
   stub_http_cb = cb;
   stub_http_ud = user_data;
   return &stub_http_cb;
}

void task_set_flags(retro_task_t *task, uint8_t flags, bool set)
{
   (void)task; (void)flags; (void)set;
}
#endif
