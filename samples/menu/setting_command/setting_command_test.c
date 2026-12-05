/* One press, one command.
 *
 * Links the shipping RetroArch objects with only main() replaced (the
 * playlist_nav pattern) and boots the menu on the null video driver,
 * whose init is swapped for one that counts. Rows whose command
 * reinitialises the video driver are then pressed through
 * menu_action_handle_setting(), as the menu presses them.
 *
 * The claim: a press reinitialises the driver once - the first press
 * and every later one, with OK, right, left and Start, on a row that
 * applies its command by itself (SD_FLAG_CMD_APPLY_AUTO) and on one
 * that does not. The row's handler and the dispatcher both run the
 * change handler; when each of them fires the command, the driver
 * comes up twice for one press.
 *
 * And Start on the overlay preset rows restores what a fresh
 * configuration has - the bundled preset on mobile, none elsewhere -
 * not the directory their file browser opens in.
 *
 * And the save backup retention rows reach save_backups_set_retention()
 * (wrapped at link time) when picked from their lists, not when an
 * override is saved, with no config file read, and on Reset to Defaults.
 *
 * Requires a completed non-Qt build:
 *
 *   ./configure --disable-qt && make
 *   samples/menu/setting_command/build.sh
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <boolean.h>
#include <time/rtime.h>
#include <file/config_file.h>
#include <file/file_path.h>
#include <lists/dir_list.h>
#include <streams/file_stream.h>
#include <compat/strl.h>
#include <string/stdstring.h>

#include "../../../runloop.h"
#include "../../../nfc/nfc_reader.h"
#include "../../../record/record_driver.h"
#ifdef HAVE_MICROPHONE
#include "../../../audio/microphone_driver.h"
#endif
#include "../../../command.h"
#include "../../../core_info.h"
#include "../../../driver.h"
#include "../../../audio/audio_driver.h"
#include "../../../configuration.h"
#include "../../../file_path_special.h"
#include "../../../input/overlay_v2_builtin.h"
#include "../../../paths.h"
#include "../../../retroarch.h"
#include "../../../list_special.h"
#include "../../../save_backups.h"
#include "../../../setting_list.h"
#include "../../../menu/menu_defines.h"
#include "../../../menu/menu_setting.h"
#include "../../../menu/menu_cbs.h"
#include "../../../menu/menu_displaylist.h"
#include "../../../menu/menu_driver.h"
#include "../../../msg_hash_lbl_str.h"
#include "../../../msg_hash.h"
#include "../../../gfx/video_driver.h"
#ifdef HAVE_GFX_WIDGETS
#include <retro_atomic.h>
#include "../../../gfx/gfx_widgets.h"
#endif
#include "../../../input/input_driver.h"
#include "../../../frontend/frontend_driver.h"

static unsigned failures = 0;
static unsigned inits;
static void *(*null_init)(const video_info_t *video);
/* Off: the driver has no HDR path, so its init never asks for the
 * main window's HDR values */
static bool harness_hdr_path = true;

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

static void *harness_init(const video_info_t *video)
{
   void *ret = null_init(video);
   inits++;
   video_driver_modify_disp_flags(VIDEO_FLAG_HDR_SUPPORT, 0);
   if (harness_hdr_path)
      video_driver_hdr_main();
   return ret;
}

static void lane_icon_resolution(void)
{
   unsigned i;
   rarch_setting_t *s = menu_setting_find_enum(MENU_ENUM_LABEL_MENU_ICON_RESOLUTION);
   CHECK(s && s->type == ST_UINT && s->cmd_trigger_idx == CMD_EVENT_REINIT,
         "icon resolution must rebuild menu textures");
   if (!s)
      return;
   CHECK(setting_uint_get(s) == 0, "icon resolution defaults to Auto");
   for (i = 1; i <= 3; i++)
   {
      char label[32], expected[32];
      unsigned before = inits;
      menu_action_handle_setting(s, 0, MENU_ACTION_RIGHT, false);
      s->actions->repr(s, label, sizeof(label));
      snprintf(expected, sizeof(expected), "%u px", 32u << i);
      CHECK(setting_uint_get(s) == i && !strcmp(label, expected)
            && inits == before + 1, "icon resolution %u applied once", i);
   }
   menu_action_handle_setting(s, 0, MENU_ACTION_START, false);
   CHECK(setting_uint_get(s) == 0, "Start restores automatic icon sizing");
}

/* Presses a row with OK, right, left and Start; each press has to
 * move the setting and bring the video driver up once. */
static void lane(enum msg_hash_enums idx, const char *name, bool apply_auto)
{
   static const unsigned actions[4]    = {
      MENU_ACTION_OK, MENU_ACTION_RIGHT, MENU_ACTION_LEFT, MENU_ACTION_START
   };
   static const char *const pressed[4] = { "OK", "right", "left", "Start" };
   unsigned i;
   rarch_setting_t *s = menu_setting_find_enum(idx);

   CHECK(s != NULL, "fixture: %s is not a setting", name);
   if (!s)
      return;
   CHECK(s->type == ST_BOOL && s->cmd_trigger_idx == CMD_EVENT_REINIT,
         "fixture: %s is not a boolean that reinitialises", name);
   CHECK(!(s->flags & SD_FLAG_CMD_APPLY_AUTO) == !apply_auto,
         "fixture: %s %s its command by itself", name,
         apply_auto ? "no longer applies" : "now applies");
   /* Three flips leave it off its default, for Start to reset. */
   CHECK(*s->value.target.boolean == s->data.number.initial.boolean,
         "fixture: %s does not start at its default", name);

   for (i = 0; i < 4; i++)
   {
      bool was        = *s->value.target.boolean;
      unsigned before = inits;

      menu_action_handle_setting(s, 0, actions[i], false);

      CHECK(*s->value.target.boolean != was,
            "%s, press %u (%s): the setting did not change",
            name, i + 1, pressed[i]);
      CHECK(inits - before == 1,
            "%s, press %u (%s): the video driver was initialised %u times,"
            " want 1", name, i + 1, pressed[i], inits - before);
   }
}

/* A row whose change handler picks the command itself, whatever the
 * row's flags say: the video scale, which reinitialises while not
 * fullscreen. Start resets it and runs the change handler, and
 * menu_setting_generic() runs it again. */
static void lane_start_picks(enum msg_hash_enums idx, const char *name)
{
   unsigned before;
   rarch_setting_t *s = menu_setting_find_enum(idx);

   CHECK(s != NULL, "fixture: %s is not a setting", name);
   if (!s)
      return;
   CHECK(s->type == ST_UINT, "fixture: %s is not an unsigned setting", name);
   *s->value.target.unsigned_integer = s->data.number.initial.unsigned_integer + 1;
   before                            = inits;

   menu_action_handle_setting(s, 0, MENU_ACTION_START, false);

   CHECK(*s->value.target.unsigned_integer == s->data.number.initial.unsigned_integer,
         "%s, Start: the setting was not reset", name);
   CHECK(inits - before == 1,
         "%s, Start: the video driver was initialised %u times, want 1",
         name, inits - before);
}

#ifdef HAVE_OVERLAY
/* The bundled presets a mobile build resets to; file_path_special.h
 * names them on mobile only */
#ifdef RARCH_MOBILE
#define OVERLAY_DEFAULT     OVERLAY_V2_BUILTIN_PATH
#define OSK_OVERLAY_DEFAULT FILE_PATH_DEFAULT_OSK_OVERLAY
#else
#define OVERLAY_DEFAULT     NULL
#define OSK_OVERLAY_DEFAULT NULL
#endif

/* Start on an overlay preset row restores what a fresh configuration
 * has: on mobile, where touch devices have no other controls, the
 * bundled preset under the overlay directory; elsewhere none. The
 * row's default string is the directory its file browser opens in,
 * which is no preset. A tree built with CFLAGS=-DRARCH_MOBILE runs
 * the mobile half. */
static void lane_overlay_preset_start(enum msg_hash_enums idx,
      const char *name, const char *mobile_default)
{
   char want[PATH_MAX_LENGTH];
   rarch_setting_t *s = menu_setting_find_enum(idx);

   want[0] = '\0';
#ifdef RARCH_MOBILE
   if (idx == MENU_ENUM_LABEL_OVERLAY_PRESET)
      strlcpy(want, mobile_default, sizeof(want));
   else
      fill_pathname_join_special(want,
            config_get_ptr()->paths.directory_overlay, mobile_default,
            sizeof(want));
#else
   (void)mobile_default;
#endif

   CHECK(s != NULL, "fixture: %s is not a setting", name);
   if (!s)
      return;
   CHECK(s->data.string && *s->data.string,
         "fixture: %s has no browser directory", name);
   strlcpy(s->value.target.string, "/nowhere/preset.cfg", s->size);

   menu_action_handle_setting(s, 0, MENU_ACTION_START, false);

   CHECK(string_is_equal(s->value.target.string, want),
         "%s, Start: the preset is \"%s\", want \"%s\"", name,
         s->value.target.string, want);
}

/* The rows beside a preset keep their own reset */
static void lane_overlay_opacity_start(void)
{
   rarch_setting_t *s = menu_setting_find_enum(
         MENU_ENUM_LABEL_OSK_OVERLAY_OPACITY);

   CHECK(s != NULL && s->type == ST_FLOAT,
         "fixture: osk_overlay_opacity is not a float setting");
   if (!s || s->type != ST_FLOAT)
      return;
   *s->value.target.fraction = s->data.number.initial.fraction / 2.0f;

   menu_action_handle_setting(s, 0, MENU_ACTION_START, false);

   CHECK(*s->value.target.fraction == s->data.number.initial.fraction,
         "input_osk_overlay_opacity, Start: %f, want the default %f",
         *s->value.target.fraction, s->data.number.initial.fraction);
}
#endif


extern audio_driver_t audio_null;
static unsigned audio_inits;
static unsigned requested_audio_latency;

static void *harness_audio_init(const char *device, unsigned rate,
      unsigned latency, unsigned *new_rate)
{
   audio_inits++;
   (void)device;
   (void)rate;
   requested_audio_latency = latency;
   (void)new_rate;
   return NULL;
}

static unsigned modes;
static unsigned requested_dims;
static bool requested_fullscreen;
static bool mode_success;
static uint32_t mode_flags;

static bool harness_windowed(void *data)
{
   (void)data;
   return true;
}

static uint32_t harness_flags(void *data)
{
   (void)data;
   return mode_flags;
}

static void harness_mode(void *data, unsigned dims, bool fullscreen)
{
   (void)data;
   requested_dims = dims;
   modes++;
   requested_fullscreen = fullscreen;
   if (!mode_success)
      video_driver_modify_disp_flags(VIDEO_FLAG_DRIVER_REINIT, 0);
}

static void lane_fullscreen(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   audio_driver_state_t *audio_st = audio_state_get_ptr();
   settings_t *settings = config_get_ptr();
   const video_poke_interface_t *saved_poke = video_st->poke;
   video_poke_interface_t poke = *saved_poke;
   bool (*saved_windowed)(void*) = video_null.has_windowed;
   rarch_setting_t *s = menu_setting_find_enum(MENU_ENUM_LABEL_VIDEO_FULLSCREEN);
   core_info_t *before_core = NULL;
   core_info_t *after_core = NULL;
   void *before_audio = audio_st->context_audio_data;
   unsigned before = inits;
   unsigned before_audio_inits = audio_inits;
   unsigned i;

   CHECK(s && s->cmd_trigger_idx == CMD_EVENT_FULLSCREEN_APPLY,
         "fullscreen setting must apply its selected state");
   if (!s)
      return;
   poke.get_flags = harness_flags;
   poke.set_video_mode = harness_mode;
   video_null.has_windowed = harness_windowed;
   video_st->poke = &poke;
   mode_flags = 0;
   BIT32_SET(mode_flags, GFX_CTX_FLAGS_FULLSCREEN_IN_PLACE);
   BIT32_SET(mode_flags, GFX_CTX_FLAGS_FULLSCREEN_EXCLUSIVE_IN_PLACE);
   mode_success = true;
   modes = 0;
   video_driver_modify_disp_flags(VIDEO_FLAG_FORCE_FULLSCREEN, 0);
   settings->bools.audio_enable_menu = true;
   core_info_get_current_core(&before_core);
   if (!before_core)
   {
      core_info_init_current_core();
      core_info_get_current_core(&before_core);
   }

   for (i = 0; i < 2; i++)
   {
      bool was = settings->bools.video_fullscreen;
      menu_action_handle_setting(s, 0, MENU_ACTION_RIGHT, false);
      CHECK(settings->bools.video_fullscreen != was,
            "fullscreen menu press must change selected state");
      CHECK(requested_fullscreen == settings->bools.video_fullscreen,
            "fullscreen apply must not invert the selected state");
   }
   CHECK(!(video_driver_get_disp_flags() & VIDEO_FLAG_FORCE_FULLSCREEN),
         "menu fullscreen selection must replace forced CLI fullscreen");
   CHECK(modes == 2 && inits == before,
         "fullscreen menu presses must use in-place transitions");

   mode_success = false;
   AUDIO_FLAGS_SET(audio_st, AUDIO_FLAG_SUSPENDED);
   CHECK(command_event(CMD_EVENT_FULLSCREEN_TOGGLE, NULL),
         "failed in-place transition must recover");
   CHECK(inits == before + 1, "fallback must rebuild video once");
   CHECK(audio_inits == before_audio_inits
         && audio_st->context_audio_data == before_audio,
         "fullscreen fallback must retain audio with menu sounds enabled");
   CHECK(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_SUSPENDED,
         "fullscreen fallback must preserve suspended audio");
   core_info_get_current_core(&after_core);
   CHECK(before_core && before_core == after_core,
         "video fallback must retain the current core metadata");
   video_st->poke = &poke;
   mode_flags = 0;
   CHECK(command_event(CMD_EVENT_FULLSCREEN_APPLY, NULL),
         "unsupported in-place transition must recover");
   CHECK(modes == 3 && inits == before + 2
         && audio_inits == before_audio_inits,
         "unsupported transition must rebuild only video once");
   AUDIO_FLAGS_CLEAR(audio_st, AUDIO_FLAG_SUSPENDED);
   command_event(CMD_EVENT_AUDIO_REINIT, NULL);
   core_info_get_current_core(&after_core);
   CHECK(before_core == after_core && inits == before + 2,
         "audio reset must retain core metadata and video");
   video_st->poke = saved_poke;
   video_null.has_windowed = saved_windowed;
   settings->bools.audio_enable_menu = false;
}


#ifndef RARCH_MOBILE
static void lane_window_scale(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings = config_get_ptr();
   const video_poke_interface_t *saved_poke = video_st->poke;
   video_poke_interface_t poke = *saved_poke;
   struct retro_game_geometry saved_geometry = video_st->av_info.geometry;
   rarch_setting_t *s = menu_setting_find_enum(MENU_ENUM_LABEL_VIDEO_SCALE);
   core_info_t *before_core = NULL;
   core_info_t *after_core = NULL;
   unsigned before = inits;
   unsigned before_audio_inits = audio_inits;
   unsigned before_modes;
   unsigned expected_dims;

   CHECK(s != NULL, "fixture: window scale setting exists");
   if (!s)
      return;
   settings->bools.video_fullscreen = false;
   settings->bools.video_force_aspect = false;
   settings->bools.video_window_save_positions = false;
   settings->bools.video_window_custom_size_enable = false;
   settings->bools.audio_enable_menu = true;
   settings->uints.window_auto_dims_max = VIDEO_SCALE_PACK(1280, 960);
   video_st->av_info.geometry.base_width = 320;
   video_st->av_info.geometry.base_height = 240;
   poke.get_flags = harness_flags;
   poke.set_video_mode = harness_mode;
   video_st->poke = &poke;
   mode_flags = 0;
   BIT32_SET(mode_flags, GFX_CTX_FLAGS_WINDOW_RESIZE_IN_PLACE);
   mode_success = true;
   modes = 0;
   video_driver_modify_disp_flags(0, VIDEO_FLAG_FORCE_FULLSCREEN);
   core_info_get_current_core(&before_core);

   CHECK(command_event_resize_windowed_scale(settings, 2),
         "window scale request succeeds");
   CHECK(modes == 1 && !requested_fullscreen
         && requested_dims == VIDEO_SCALE_PACK(640, 480) && inits == before,
         "window scale must resize the live window to the requested dimensions");

   menu_action_handle_setting(s, 0, MENU_ACTION_RIGHT, false);
   CHECK(modes == 2 && settings->uints.video_scale == 3
         && requested_dims == VIDEO_SCALE_PACK(960, 720) && inits == before,
         "menu scale must apply its current value once in place");
   expected_dims = VIDEO_SCALE_PACK(320 * s->data.number.initial.unsigned_integer,
         240 * s->data.number.initial.unsigned_integer);
   menu_action_handle_setting(s, 0, MENU_ACTION_START, false);
   CHECK(modes == 3 && requested_dims == expected_dims && inits == before,
         "Start must apply the default window scale once");

   before_modes = modes;
   CHECK(!command_event_resize_windowed_scale(settings, 0) && modes == before_modes,
         "zero scale must not resize or restart");
   settings->bools.video_fullscreen = true;
   CHECK(command_event_resize_windowed_scale(settings, 4) && modes == before_modes,
         "fullscreen scale changes must wait for windowed mode");
   settings->bools.video_fullscreen = false;
   video_driver_modify_disp_flags(VIDEO_FLAG_FORCE_FULLSCREEN, 0);
   CHECK(command_event_resize_windowed_scale(settings, 2) && modes == before_modes,
         "CLI-forced fullscreen must not become windowed on a scale change");
   video_driver_modify_disp_flags(0, VIDEO_FLAG_FORCE_FULLSCREEN);

   mode_success = false;
   CHECK(command_event_resize_windowed_scale(settings, 3),
         "failed live resize must recover");
   CHECK(modes == before_modes + 1 && inits == before + 1,
         "failed live resize must rebuild video once");
   video_st->poke = &poke;
   mode_flags = 0;
   BIT32_SET(mode_flags, GFX_CTX_FLAGS_FULLSCREEN_IN_PLACE);
   CHECK(command_event_resize_windowed_scale(settings, 2),
         "unsupported live resize must recover");
   CHECK(modes == before_modes + 1 && inits == before + 2,
         "fullscreen capability alone must not attempt a live resize");
   CHECK(audio_inits == before_audio_inits,
         "resize recovery must not reopen audio with menu sounds enabled");
   core_info_get_current_core(&after_core);
   CHECK(before_core && before_core == after_core,
         "resize recovery must retain core metadata");
   video_st->poke = saved_poke;
   video_st->av_info.geometry = saved_geometry;
   settings->bools.audio_enable_menu = false;
}
#endif


static unsigned latency_cursor_calls;
static unsigned latency_aspect_calls;
static unsigned latency_record_frees;

static void latency_show_mouse(void *data, bool visible)
{
   (void)data;
   (void)visible;
   latency_cursor_calls++;
}

static void latency_set_aspect(void *data, unsigned aspect)
{
   (void)data;
   (void)aspect;
   latency_aspect_calls++;
}

static void latency_record_free(void *data)
{
   (void)data;
   latency_record_frees++;
}

#ifdef HAVE_MICROPHONE
extern microphone_driver_t microphone_null;
static unsigned latency_mic_inits;

static void *latency_mic_init(void)
{
   latency_mic_inits++;
   return NULL;
}
#endif

static void lane_hdr_restart_scope(void)
{
   rarch_setting_t *s = menu_setting_find_enum(MENU_ENUM_LABEL_VIDEO_HDR_ENABLE);
   core_info_t *before_core = NULL;
   core_info_t *after_core = NULL;
   unsigned before_video = inits;
   unsigned before_audio = audio_inits;

   config_get_ptr()->bools.audio_enable_menu = true;
   core_info_get_current_core(&before_core);
   CHECK(s != NULL, "HDR mode row must exist");
   if (!s)
      return;
   *s->value.target.unsigned_integer = 1;
   menu_setting_generic(s, 0, false);
   CHECK(inits == before_video + 1, "HDR mode must rebuild video/input once");
   CHECK(audio_inits == before_audio, "HDR mode must retain audio");
   core_info_get_current_core(&after_core);
   CHECK(before_core == after_core, "HDR mode must retain core metadata");
   before_video = inits;
   *s->value.target.unsigned_integer = 0;
   menu_setting_generic(s, 0, false);
   CHECK(inits == before_video + 1, "disabling HDR must rebuild video/input once");
   CHECK(audio_inits == before_audio, "disabling HDR must retain audio");
}

static unsigned hdr_paper_pokes;
static unsigned hdr_menu_pokes;
static float hdr_paper_poked;
static float hdr_menu_poked;
static video_poke_interface_t hdr_poke;

static void hdr_record_paper(void *data, float nits)
{
   (void)data;
   hdr_paper_pokes++;
   hdr_paper_poked = nits;
}

static void hdr_record_menu(void *data, float nits)
{
   (void)data;
   hdr_menu_pokes++;
   hdr_menu_poked = nits;
}

/* The driver's poke, recording the brightness it is given; returns the
 * one to put back */
static const video_poke_interface_t *hdr_poke_install(void)
{
   video_driver_state_t *video_st      = video_state_get_ptr();
   const video_poke_interface_t *saved = video_st->poke;

   hdr_poke                          = *saved;
   hdr_poke.set_hdr_paper_white_nits = hdr_record_paper;
   hdr_poke.set_hdr_menu_nits        = hdr_record_menu;
   video_st->poke                    = &hdr_poke;
   hdr_paper_pokes                   = 0;
   hdr_menu_pokes                    = 0;
   return saved;
}

/* The restart video_driver_hdr_main_update() asks for; the video inits
 * it took */
static unsigned hdr_restart(void)
{
   int flags       = DRIVER_VIDEO_AND_INPUT_MASK;
   unsigned before = inits;

   command_event(CMD_EVENT_REINIT, &flags);
   video_state_get_ptr()->poke = &hdr_poke;
   return inits - before;
}

/* Sets a Video > HDR row through its handler, as a press does; the
 * video inits it took */
static unsigned hdr_row(enum msg_hash_enums idx, float value)
{
   rarch_setting_t *s = menu_setting_find_enum(idx);
   unsigned before    = inits;

   CHECK(s != NULL, "fixture: HDR row %d is not a setting", (int)idx);
   if (!s)
      return 0;
   if (s->type == ST_FLOAT)
      *s->value.target.fraction = value;
   else
      *s->value.target.unsigned_integer = (unsigned)value;
   menu_setting_generic(s, 0, false);
   video_state_get_ptr()->poke = &hdr_poke;
   return inits - before;
}

/* The settings and the poke an HDR lane started with */
static settings_t hdr_kept;
static const video_poke_interface_t *hdr_kept_poke;

static void hdr_lane_begin(void)
{
   hdr_kept      = *config_get_ptr();
   hdr_kept_poke = hdr_poke_install();
}

/* Puts back what an HDR lane changed, no display list, and gives the
 * driver the values put back */
static void hdr_lane_end(void)
{
   settings_t *settings = config_get_ptr();

   settings->uints.video_hdr_mode              =
      hdr_kept.uints.video_hdr_mode;
   settings->floats.video_hdr_paper_white_nits =
      hdr_kept.floats.video_hdr_paper_white_nits;
   settings->floats.video_hdr_menu_nits        =
      hdr_kept.floats.video_hdr_menu_nits;
#ifdef HAVE_VIDEO_WINDOWS
   memcpy(settings->uints.video_hdr_display_mode,
         hdr_kept.uints.video_hdr_display_mode,
         sizeof(settings->uints.video_hdr_display_mode));
   memcpy(settings->floats.video_hdr_display_paper_white_nits,
         hdr_kept.floats.video_hdr_display_paper_white_nits,
         sizeof(settings->floats.video_hdr_display_paper_white_nits));
   memcpy(settings->floats.video_hdr_display_menu_nits,
         hdr_kept.floats.video_hdr_display_menu_nits,
         sizeof(settings->floats.video_hdr_display_menu_nits));
   memcpy(settings->arrays.video_hdr_display_name,
         hdr_kept.arrays.video_hdr_display_name,
         sizeof(settings->arrays.video_hdr_display_name));
   memcpy(settings->arrays.video_hdr_main_display,
         hdr_kept.arrays.video_hdr_main_display,
         sizeof(settings->arrays.video_hdr_main_display));
   video_driver_publish_window_displays(NULL, 0);
#endif
   if (video_driver_hdr_main_update())
      hdr_restart();
   video_state_get_ptr()->poke = hdr_kept_poke;
}

#ifdef HAVE_VIDEO_WINDOWS
static void hdr_display(video_window_display_t *d, unsigned ordinal,
      const char *name)
{
   memset(d, 0, sizeof(*d));
   d->ordinal = ordinal;
   d->valid   = true;
   d->on      = true;
   d->monitor = true;
   strlcpy(d->name, name, sizeof(d->name));
}

/* The main window moved to @own and the platform said so */
static void hdr_own(video_window_display_t *displays, unsigned count,
      unsigned own)
{
   unsigned i;
   for (i = 0; i < count; i++)
      displays[i].own = (i == own);
   video_driver_publish_window_displays(displays, count);
}
#endif

/* A staged load starts the next core with the outgoing session's
 * drivers up. The pixel format that core asks for is for its own
 * session, so the scRGB gate follows the mode asked, not the one the
 * outgoing content's frames held; what that session takes is still
 * what GET_HDR_METADATA offers while it runs */
static void lane_hdr_source_next_core(void)
{
#ifdef HAVE_VULKAN
   static const unsigned modes[2] = { 1, 0 };
   video_driver_state_t *video_st  = video_state_get_ptr();
   runloop_state_t *runloop_st     = runloop_state_get_ptr();
   settings_t *settings            = config_get_ptr();
   enum rarch_core_type type       = runloop_st->current_core_type;
   enum retro_pixel_format pix_fmt = video_st->pix_fmt;
   enum retro_pixel_format fmt;
   struct retro_hdr_metadata hdr;
   char ident[sizeof(settings->arrays.video_driver)];
   unsigned i;

   hdr_lane_begin();
   /* scRGB held by HDR frames; the null driver cannot take FP16 ones */
   settings->uints.video_hdr_mode = 2;
   hdr_restart();
   video_st->pix_fmt = RETRO_PIXEL_FORMAT_HDR10_2101010;
   hdr_restart();
   CHECK(video_st->hdr_main_held && video_driver_hdr_main()->mode == 2,
         "an init with HDR10 frames must hold scRGB");
   /* What the null driver would report had it made an scRGB swapchain */
   strlcpy(ident, settings->arrays.video_driver, sizeof(ident));
   strlcpy(settings->arrays.video_driver, "vulkan",
         sizeof(settings->arrays.video_driver));
   video_driver_set_hdr_output_mode(2);
   settings->uints.video_hdr_mode = 1;
   CHECK(!video_driver_hdr_main_update(),
         "a held mode must not ask for a restart");
   memset(&hdr, 0, sizeof(hdr));
   hdr.version = 1;
   hdr.size    = sizeof(hdr);
   CHECK(runloop_environment_cb(RETRO_ENVIRONMENT_GET_HDR_METADATA, &hdr)
         && (hdr.source_formats & RETRO_HDR_SOURCE_FORMAT_SCRGB_RGBA16F),
         "the running scRGB session must offer scRGB, got 0x%x",
         hdr.source_formats);

   runloop_st->content_switching = true;
   command_event(CMD_EVENT_CORE_DEINIT, NULL);
   CHECK(command_event(CMD_EVENT_CORE_INIT, &type),
         "fixture: the core did not start again");
   CHECK(video_st->data != NULL,
         "fixture: a staged load keeps the drivers up");
   for (i = 0; i < 2; i++)
   {
      settings->uints.video_hdr_mode = modes[i];
      fmt = RETRO_PIXEL_FORMAT_SCRGB_RGBA16F;
      CHECK(!runloop_environment_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT,
               &fmt),
            "the next core's scRGB frames must be refused with mode %u"
            " asked", modes[i]);
   }
   runloop_st->content_switching = false;
   strlcpy(settings->arrays.video_driver, ident,
         sizeof(settings->arrays.video_driver));
   video_driver_set_hdr_output_mode(0);
   video_st->pix_fmt = pix_fmt;
   hdr_restart();
   hdr_lane_end();
#endif
}

/* Brightness goes to the driver at once, a display's own over
 * Video > HDR's, and restarts nothing */
static void lane_hdr_brightness_pokes(void)
{
#ifdef HAVE_VIDEO_WINDOWS
   settings_t *settings = config_get_ptr();
   video_window_display_t displays[2];
   int slot;
#endif

   hdr_lane_begin();
   CHECK(hdr_row(MENU_ENUM_LABEL_VIDEO_HDR_PAPER_WHITE_NITS, 300.0f) == 0,
         "HDR brightness must not restart video");
   CHECK(hdr_paper_pokes == 1 && hdr_paper_poked == 300.0f,
         "HDR brightness must reach the driver once: %u pokes, %.1f",
         hdr_paper_pokes, hdr_paper_poked);
   CHECK(hdr_row(MENU_ENUM_LABEL_MENU_HDR_BRIGHTNESS_NITS, 250.0f) == 0,
         "menu brightness must not restart video");
   CHECK(hdr_menu_pokes == 1 && hdr_menu_poked == 250.0f,
         "menu brightness must reach the driver once: %u pokes, %.1f",
         hdr_menu_pokes, hdr_menu_poked);
   /* gl, gl3 and Metal have no poke: they read the frame's values */
   video_state_get_ptr()->poke = hdr_kept_poke;
   CHECK(hdr_row(MENU_ENUM_LABEL_VIDEO_HDR_PAPER_WHITE_NITS, 280.0f) == 0
         && video_driver_hdr_main()->paper_white_nits == 280.0f,
         "HDR brightness must reach a driver without the poke");
   CHECK(!video_driver_hdr_main_update()
         && hdr_paper_pokes == 1 && hdr_menu_pokes == 1,
         "brightness the driver has must not be sent again");
#ifdef HAVE_VIDEO_WINDOWS
   hdr_display(&displays[0], 1, "Built-in Screen");
   hdr_display(&displays[1], 2, "DP-2");
   hdr_own(displays, 2, 0);
   slot = video_driver_hdr_display_slot(settings, "Built-in Screen",
         displays, 2, true);
   CHECK(slot >= 0, "fixture: no HDR slot for Built-in Screen");
   if (slot >= 0)
   {
      settings->floats.video_hdr_display_paper_white_nits[slot] = 450.0f;
      CHECK(!video_driver_hdr_main_update(),
            "a display's own brightness must not restart video");
      CHECK(hdr_paper_pokes == 2 && hdr_paper_poked == 450.0f,
            "a display's own brightness must reach the driver: %u pokes, %.1f",
            hdr_paper_pokes, hdr_paper_poked);
      CHECK(hdr_row(MENU_ENUM_LABEL_VIDEO_HDR_PAPER_WHITE_NITS, 320.0f) == 0
            && hdr_paper_pokes == 2,
            "Video > HDR brightness must not reach a display with its own");
   }
#endif
   hdr_lane_end();
}

#ifdef HAVE_VIDEO_WINDOWS
/* The main window's display has its own mode: one restart to take it,
 * none once taken, and one when the window moves to a display whose
 * mode differs */
static void lane_hdr_main_own_mode(void)
{
   settings_t *settings = config_get_ptr();
   video_window_display_t displays[2];
   int slot;

   hdr_lane_begin();
   settings->uints.video_hdr_mode = 0;
   hdr_display(&displays[0], 1, "Built-in Screen");
   hdr_display(&displays[1], 2, "DP-2");
   hdr_own(displays, 2, 0);
   slot = video_driver_hdr_display_slot(settings, "Built-in Screen",
         displays, 2, true);
   CHECK(slot >= 0, "fixture: no HDR slot for Built-in Screen");
   if (slot < 0)
   {
      hdr_lane_end();
      return;
   }
   settings->uints.video_hdr_display_mode[slot] = VIDEO_HDR_DISPLAY_MODE_SCRGB;
   CHECK(video_driver_hdr_main_update(),
         "a display's own mode must ask for a restart");
   CHECK(hdr_restart() == 1, "the restart must init video once");
   CHECK(!video_driver_hdr_main_update(),
         "a mode the driver has must not ask again");
   CHECK(video_driver_hdr_main()->mode == 2,
         "the driver must be given the display's scRGB, got %u",
         video_driver_hdr_main()->mode);
   CHECK(hdr_row(MENU_ENUM_LABEL_VIDEO_HDR_ENABLE, 1) == 0,
         "Video > HDR's mode must not restart a display with its own");

   hdr_own(displays, 2, 1);
   CHECK(video_driver_hdr_main_update(),
         "a move to a display of another mode must ask for a restart");
   CHECK(hdr_restart() == 1, "the restart must init video once");
   CHECK(video_driver_hdr_main()->mode == 1,
         "DP-2 must be given Video > HDR's HDR10, got %u",
         video_driver_hdr_main()->mode);
   hdr_own(displays, 2, 1);
   CHECK(!video_driver_hdr_main_update(),
         "the same list again must not ask for a restart");

   settings->uints.video_hdr_display_mode[slot] =
      VIDEO_HDR_DISPLAY_MODE_DEFAULT;
   hdr_own(displays, 2, 0);
   CHECK(!video_driver_hdr_main_update(),
         "a move between displays of one mode must not ask for a restart");
   hdr_lane_end();
}

/* While a core sends HDR frames the mode holds and brightness still
 * applies; the change is taken once the hold ends */
static void lane_hdr_hold(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   enum retro_pixel_format pix_fmt = video_st->pix_fmt;
   video_window_display_t displays[2];
   unsigned mode, before;
   int slot;

   hdr_lane_begin();
   settings->uints.video_hdr_mode = 1;
   hdr_display(&displays[0], 1, "Built-in Screen");
   hdr_display(&displays[1], 2, "DP-2");
   hdr_own(displays, 2, 0);
   video_st->pix_fmt = RETRO_PIXEL_FORMAT_HDR10_2101010;
   hdr_restart();
   CHECK(video_st->hdr_main_held,
         "an init with HDR10 frames must hold the mode");
   mode = video_driver_hdr_main()->mode;
   slot = video_driver_hdr_display_slot(settings, "Built-in Screen",
         displays, 2, true);
   CHECK(slot >= 0, "fixture: no HDR slot for Built-in Screen");
   if (slot >= 0)
   {
      before = inits;
      settings->uints.video_hdr_display_mode[slot] =
         VIDEO_HDR_DISPLAY_MODE_OFF;
      CHECK(!video_driver_hdr_main_update() && inits == before,
            "a held mode must not ask for a restart");
      CHECK(video_driver_hdr_main()->mode == mode,
            "a held mode must not change, %u became %u",
            mode, video_driver_hdr_main()->mode);
      settings->floats.video_hdr_display_paper_white_nits[slot] = 500.0f;
      video_driver_hdr_main_update();
      CHECK(hdr_paper_pokes == 1 && hdr_paper_poked == 500.0f,
            "brightness must reach the driver while the mode holds:"
            " %u pokes, %.1f", hdr_paper_pokes, hdr_paper_poked);

      video_st->pix_fmt       = RETRO_PIXEL_FORMAT_0RGB1555;
      video_st->hdr_main_held = false;
      CHECK(video_driver_hdr_main_update(),
            "the held change must ask for a restart once the hold ends");
      hdr_restart();
      CHECK(video_driver_hdr_main()->mode == 0,
            "the restart must take the display's Off, got %u",
            video_driver_hdr_main()->mode);
      settings->arrays.video_hdr_display_name[slot][0]          = '\0';
      settings->uints.video_hdr_display_mode[slot]              =
         VIDEO_HDR_DISPLAY_MODE_DEFAULT;
      settings->floats.video_hdr_display_paper_white_nits[slot] = 0.0f;
   }
   video_st->pix_fmt = pix_fmt;
   hdr_lane_end();
}

/* Under HDR, a move between displays the platform calls HDR and SDR
 * restarts once; a move it cannot tell about restarts nothing */
static void lane_hdr_display_capability(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   enum retro_pixel_format pix_fmt = video_st->pix_fmt;
   video_window_display_t displays[4];
   unsigned before;

   hdr_lane_begin();
   settings->uints.video_hdr_mode = 1;
   hdr_display(&displays[0], 1, "P");
   hdr_display(&displays[1], 2, "Q");
   hdr_display(&displays[2], 3, "R");
   hdr_display(&displays[3], 4, "U");
   displays[0].hdr_known = true;
   displays[1].hdr_known = true;
   displays[1].hdr       = true;
   displays[2].hdr_known = true;
   hdr_own(displays, 4, 0);
   hdr_restart();
   CHECK(!video_driver_hdr_main_update(),
         "an SDR display at init must not ask for a restart");

   hdr_own(displays, 4, 1);
   CHECK(video_driver_hdr_main_update(),
         "a move from SDR to HDR must ask for a restart");
   CHECK(hdr_restart() == 1, "the restart must init video once");
   CHECK(!video_driver_hdr_main_update(),
         "no second restart after the move to HDR");
   hdr_own(displays, 4, 0);
   CHECK(video_driver_hdr_main_update(),
         "a move from HDR to SDR must ask for a restart");
   hdr_restart();
   CHECK(!video_driver_hdr_main_update(),
         "no second restart after the move to SDR");
   hdr_own(displays, 4, 2);
   CHECK(!video_driver_hdr_main_update(),
         "a move between SDR displays must not ask for a restart");
   hdr_own(displays, 4, 3);
   CHECK(!video_driver_hdr_main_update(),
         "a move to a display not known must not ask for a restart");
   hdr_own(displays, 4, 0);
   CHECK(!video_driver_hdr_main_update(),
         "a move back to SDR from one not known must not ask either");

   CHECK(hdr_row(MENU_ENUM_LABEL_VIDEO_HDR_ENABLE, 0) == 1,
         "HDR mode Off must restart once");
   hdr_own(displays, 4, 1);
   CHECK(!video_driver_hdr_main_update(),
         "with HDR off a move to HDR must not ask for a restart");
   CHECK(hdr_row(MENU_ENUM_LABEL_VIDEO_HDR_ENABLE, 1) == 1,
         "HDR mode HDR10 must restart once");

   video_st->pix_fmt = RETRO_PIXEL_FORMAT_HDR10_2101010;
   hdr_restart();
   before = inits;
   hdr_own(displays, 4, 0);
   CHECK(!video_driver_hdr_main_update() && inits == before,
         "a held mode must not restart for a move to SDR");
   video_st->pix_fmt       = RETRO_PIXEL_FORMAT_0RGB1555;
   video_st->hdr_main_held = false;
   CHECK(video_driver_hdr_main_update(),
         "the held move must ask for a restart once the hold ends");
   hdr_restart();
   video_st->pix_fmt = pix_fmt;
   hdr_lane_end();
}

/* Where the list tells, it decides over what the driver found */
static void lane_hdr_list_over_latch(void)
{
   settings_t *settings = config_get_ptr();
   video_window_display_t displays[1];

   hdr_lane_begin();
   settings->uints.video_hdr_mode = 1;
   hdr_display(&displays[0], 1, "P");
   displays[0].hdr_known = true;
   hdr_own(displays, 1, 0);
   hdr_restart();
   video_driver_set_hdr_display(VIDEO_HDR_DISPLAY_HDR);
   CHECK(!video_driver_hdr_main_update(),
         "an SDR display the driver found HDR must not ask for a restart");
   hdr_restart();
   video_driver_set_hdr_display(VIDEO_HDR_DISPLAY_HDR);
   CHECK(!video_driver_hdr_main_update(),
         "nor after a restart");
   video_driver_set_hdr_display(VIDEO_HDR_DISPLAY_SDR);
   CHECK(!video_driver_hdr_main_update(),
         "nor when what the driver found flips");
   hdr_lane_end();
}

/* A step of a display page's HDR Mode, on the main window's display,
 * restarts video once */
static void lane_hdr_display_page_mode(void)
{
   video_window_display_t displays[2];
   rarch_setting_t *s = menu_setting_find_enum(
         MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_MODE);
   unsigned before;

   hdr_lane_begin();
   CHECK(s != NULL, "fixture: a display page's HDR Mode is not a setting");
   hdr_display(&displays[0], 1, "Built-in Screen");
   hdr_display(&displays[1], 2, "DP-2");
   hdr_own(displays, 2, 0);
   hdr_restart();
   menu_setting_video_hdr_display_open("Built-in Screen");
   if (s)
   {
      before = inits;
      menu_action_handle_setting(s, 0, MENU_ACTION_RIGHT, false);
      CHECK(inits - before == 1,
            "the main window's display's HDR Mode must init video once,"
            " got %u", inits - before);
      CHECK(video_driver_hdr_main()->mode == 1,
            "the driver must be given the display's HDR10, got %u",
            video_driver_hdr_main()->mode);
   }
   menu_setting_video_hdr_display_open(NULL);
   hdr_lane_end();
}
#endif

/* Where the list says nothing, what the driver found on the display
 * decides; the first finding after an init is taken as is */
static void lane_hdr_latch_capability(void)
{
   settings_t *settings = config_get_ptr();

   hdr_lane_begin();
#ifdef HAVE_VIDEO_WINDOWS
   video_driver_publish_window_displays(NULL, 0);
#endif
   settings->uints.video_hdr_mode = 1;
   video_driver_set_hdr_display(VIDEO_HDR_DISPLAY_SDR);
   hdr_restart();
   CHECK(video_driver_hdr_display() == VIDEO_HDR_DISPLAY_UNKNOWN,
         "a driver init must forget what the last driver found");
   video_driver_set_hdr_display(VIDEO_HDR_DISPLAY_SDR);
   CHECK(!video_driver_hdr_main_update(),
         "the first finding must not ask for a restart");
   video_driver_set_hdr_display(VIDEO_HDR_DISPLAY_HDR);
   CHECK(video_driver_hdr_main_update(),
         "SDR found HDR must ask for a restart");
   CHECK(hdr_restart() == 1, "the restart must init video once");
   CHECK(!video_driver_hdr_main_update(),
         "no second restart after the display was found HDR");
   video_driver_set_hdr_display(VIDEO_HDR_DISPLAY_SDR);
   CHECK(!video_driver_hdr_main_update(),
         "the first finding after a restart must not ask for another");
   video_driver_set_hdr_display(VIDEO_HDR_DISPLAY_HDR);
   CHECK(video_driver_hdr_main_update(),
         "SDR found HDR after a restart must ask for a restart");
   hdr_restart();
   CHECK(hdr_row(MENU_ENUM_LABEL_VIDEO_HDR_ENABLE, 0) == 1,
         "HDR mode Off must restart once");
   hdr_lane_end();
}

/* Every content close starts the next core, the dummy one or the new
 * content's, through CMD_EVENT_CORE_INIT: that init ends the hold the
 * closed core's HDR frames had, and the mode wanted meanwhile is taken */
static void lane_hdr_hold_core_init(void)
{
   video_driver_state_t *video_st  = video_state_get_ptr();
   settings_t *settings            = config_get_ptr();
   enum rarch_core_type type       =
      runloop_state_get_ptr()->current_core_type;
   unsigned before;

   hdr_lane_begin();
   settings->uints.video_hdr_mode = 1;
   hdr_restart();
   video_st->pix_fmt = RETRO_PIXEL_FORMAT_HDR10_2101010;
   hdr_restart();
   CHECK(video_st->hdr_main_held,
         "an init with HDR10 frames must hold the mode");
   settings->uints.video_hdr_mode = 0;
   CHECK(!video_driver_hdr_main_update(),
         "a held mode must not ask for a restart");

   command_event(CMD_EVENT_CORE_DEINIT, NULL);
   CHECK(command_event(CMD_EVENT_CORE_INIT, &type),
         "fixture: the core did not start again");
   CHECK(!video_st->hdr_main_held,
         "the next core's init must end the hold");
   /* The drivers the core's deinit took down, brought up as a load
    * does */
   before = inits;
   CHECK(retroarch_main_init_drivers(false, false) && inits == before + 1,
         "fixture: video did not come up again");
   CHECK(video_driver_hdr_main()->mode == 0,
         "the drivers brought up must take Video > HDR's Off, got %u",
         video_driver_hdr_main()->mode);
   hdr_lane_end();
}

/* A driver whose init never asks for the HDR values has no HDR path:
 * nothing restarts it, brightness is still kept, and the mode wanted
 * meanwhile is taken by the next init that asks */
static void lane_hdr_no_hdr_path(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
#ifdef HAVE_VIDEO_WINDOWS
   video_window_display_t displays[2];
   int slot;
#endif
   unsigned before;

   hdr_lane_begin();
   settings->uints.video_hdr_mode = 1;
#ifdef HAVE_VIDEO_WINDOWS
   hdr_display(&displays[0], 1, "Built-in Screen");
   hdr_display(&displays[1], 2, "DP-2");
   displays[0].hdr_known = true;
   displays[1].hdr_known = true;
   displays[1].hdr       = true;
   hdr_own(displays, 2, 0);
#endif
   harness_hdr_path = false;
   hdr_restart();
   before = inits;

#ifdef HAVE_VIDEO_WINDOWS
   slot = video_driver_hdr_display_slot(settings, "Built-in Screen",
         displays, 2, true);
   CHECK(slot >= 0, "fixture: no HDR slot for Built-in Screen");
   if (slot >= 0)
   {
      settings->uints.video_hdr_display_mode[slot] =
         VIDEO_HDR_DISPLAY_MODE_SCRGB;
      CHECK(!video_driver_hdr_main_update(),
            "without an HDR path a display's own mode must not ask"
            " for a restart");
      settings->uints.video_hdr_display_mode[slot] =
         VIDEO_HDR_DISPLAY_MODE_DEFAULT;
   }
   slot = video_driver_hdr_display_slot(settings, "DP-2",
         displays, 2, true);
   CHECK(slot >= 0, "fixture: no HDR slot for DP-2");
   if (slot >= 0)
      settings->uints.video_hdr_display_mode[slot] =
         VIDEO_HDR_DISPLAY_MODE_OFF;
   hdr_own(displays, 2, 1);
   CHECK(!video_driver_hdr_main_update(),
         "without an HDR path a move to a display of another mode must"
         " not ask for a restart");
   hdr_own(displays, 2, 0);
   CHECK(!video_driver_hdr_main_update(),
         "nor the move back");
   displays[0].hdr = true;
   hdr_own(displays, 2, 0);
   CHECK(!video_driver_hdr_main_update(),
         "without an HDR path a display turning HDR must not ask for"
         " a restart");
   displays[0].hdr = false;
   hdr_own(displays, 2, 0);
   video_driver_publish_window_displays(NULL, 0);
#endif
   video_driver_set_hdr_display(VIDEO_HDR_DISPLAY_SDR);
   video_driver_hdr_main_update();
   video_driver_set_hdr_display(VIDEO_HDR_DISPLAY_HDR);
   CHECK(!video_driver_hdr_main_update(),
         "without an HDR path SDR found HDR must not ask for a restart");
   video_driver_set_hdr_display(VIDEO_HDR_DISPLAY_UNKNOWN);
   CHECK(hdr_row(MENU_ENUM_LABEL_VIDEO_HDR_ENABLE, 0) == 0,
         "without an HDR path Video > HDR's mode must not restart");
   CHECK(hdr_row(MENU_ENUM_LABEL_VIDEO_HDR_PAPER_WHITE_NITS, 333.0f) == 0
         && hdr_paper_pokes == 1 && hdr_paper_poked == 333.0f
         && video_st->hdr_main.paper_white_nits == 333.0f,
         "without an HDR path brightness must still be kept: %u pokes,"
         " %.1f poked, %.1f kept", hdr_paper_pokes, hdr_paper_poked,
         video_st->hdr_main.paper_white_nits);
   CHECK(inits == before,
         "a driver without an HDR path must not be restarted, got %u",
         inits - before);

   harness_hdr_path = true;
   CHECK(hdr_restart() == 1, "the restart must init video once");
   CHECK(video_driver_hdr_main()->mode == 0,
         "a driver that asks must be given the mode wanted meanwhile,"
         " got %u", video_driver_hdr_main()->mode);
   CHECK(!video_driver_hdr_main_update(),
         "a mode the driver has must not ask again");
   CHECK(hdr_row(MENU_ENUM_LABEL_VIDEO_HDR_ENABLE, 1) == 1,
         "with an HDR path Video > HDR's mode must restart once");
   hdr_lane_end();
}

/* A mode the main window's swapchain would be made in again, as HDR10
 * and scRGB are on a surface that lists scRGB only, is taken without a
 * restart, from Video > HDR or a display's page; another restarts once,
 * and so does any change once an init has forgotten what was made */
static void lane_hdr_mode_kept(void)
{
   settings_t *settings = config_get_ptr();
#ifdef HAVE_VIDEO_WINDOWS
   video_window_display_t displays[2];
   rarch_setting_t *s = menu_setting_find_enum(
         MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_MODE);
   unsigned before;
#endif

   hdr_lane_begin();
   settings->uints.video_hdr_mode = 1;
   hdr_restart();
   /* An scRGB swapchain on a surface that lists scRGB only */
   video_driver_set_hdr_main_serves(0x6);
   CHECK(hdr_row(MENU_ENUM_LABEL_VIDEO_HDR_ENABLE, 2) == 0,
         "scRGB, which the swapchain is in, must not restart video");
   CHECK(video_driver_hdr_main()->mode == 2,
         "the driver must be given scRGB, got %u",
         video_driver_hdr_main()->mode);
   CHECK(!video_driver_hdr_main_update(),
         "a mode taken must not ask again");
   CHECK(hdr_row(MENU_ENUM_LABEL_VIDEO_HDR_ENABLE, 1) == 0,
         "HDR10, made in the same scRGB, must not restart video");
   CHECK(video_driver_hdr_main()->mode == 1,
         "the driver must be given HDR10, got %u",
         video_driver_hdr_main()->mode);
   CHECK(hdr_row(MENU_ENUM_LABEL_VIDEO_HDR_ENABLE, 0) == 1,
         "Off, made in SDR, must restart video once");
   CHECK(hdr_row(MENU_ENUM_LABEL_VIDEO_HDR_ENABLE, 1) == 1,
         "after an init that said nothing a mode must restart video once");

#ifdef HAVE_VIDEO_WINDOWS
   CHECK(s != NULL, "fixture: a display page's HDR Mode is not a setting");
   hdr_display(&displays[0], 1, "Built-in Screen");
   hdr_display(&displays[1], 2, "DP-2");
   hdr_own(displays, 2, 0);
   video_driver_set_hdr_main_serves(0x6);
   menu_setting_video_hdr_display_open("Built-in Screen");
   CHECK(hdr_row(MENU_ENUM_LABEL_VIDEO_HDR_ENABLE, 2) == 0,
         "scRGB, which a display's Default follows, must not restart"
         " video");
   if (s)
   {
      before = inits;
      /* From Default: HDR10, scRGB, HDR10, Default again */
      menu_action_handle_setting(s, 0, MENU_ACTION_RIGHT, false);
      CHECK(inits == before && video_driver_hdr_main()->mode == 1,
            "a display's HDR10, made in the same scRGB, must not"
            " restart video: %u inits, mode %u", inits - before,
            video_driver_hdr_main()->mode);
      menu_action_handle_setting(s, 0, MENU_ACTION_RIGHT, false);
      CHECK(inits == before && video_driver_hdr_main()->mode == 2,
            "a display's scRGB, which the swapchain is in, must not"
            " restart video: %u inits, mode %u", inits - before,
            video_driver_hdr_main()->mode);
      menu_action_handle_setting(s, 0, MENU_ACTION_LEFT, false);
      menu_action_handle_setting(s, 0, MENU_ACTION_LEFT, false);
      CHECK(inits == before && video_driver_hdr_main()->mode == 2,
            "a display's Default, Video > HDR's scRGB, must not restart"
            " video: %u inits, mode %u", inits - before,
            video_driver_hdr_main()->mode);
      /* HDR10, scRGB, Off */
      menu_action_handle_setting(s, 0, MENU_ACTION_RIGHT, false);
      menu_action_handle_setting(s, 0, MENU_ACTION_RIGHT, false);
      menu_action_handle_setting(s, 0, MENU_ACTION_RIGHT, false);
      CHECK(inits - before == 1 && video_driver_hdr_main()->mode == 0,
            "a display's Off must restart video once: %u inits, mode %u",
            inits - before, video_driver_hdr_main()->mode);
   }
   menu_setting_video_hdr_display_open(NULL);
#endif
   hdr_lane_end();
}

/* A restart leaves no outcome from the driver before it (the null
 * driver reports none), and the hold reads as the new init took it */
static void lane_hdr_outcome_cleared(void)
{
   video_driver_state_t *video_st  = video_state_get_ptr();
   enum retro_pixel_format pix_fmt = video_st->pix_fmt;

   hdr_lane_begin();
   video_driver_set_hdr_main_outcome(0x123);
   video_driver_set_hdr_window_outcome(1, 0x45);
   CHECK(video_driver_hdr_main_outcome() == 0x123
         && video_driver_hdr_window_outcome(1) == 0x45,
         "the outcomes must read back as stored: %#x, %#x",
         video_driver_hdr_main_outcome(),
         video_driver_hdr_window_outcome(1));
   hdr_restart();
   CHECK(!video_driver_hdr_main_outcome(),
         "a restart must clear the main window's outcome, got %#x",
         video_driver_hdr_main_outcome());
   CHECK(!video_driver_hdr_window_outcome(1),
         "a restart must clear a screen window's outcome, got %#x",
         video_driver_hdr_window_outcome(1));

   video_st->pix_fmt = RETRO_PIXEL_FORMAT_HDR10_2101010;
   hdr_restart();
   CHECK(video_driver_hdr_main_held(),
         "an init with HDR10 frames must read as held");
   video_st->pix_fmt = RETRO_PIXEL_FORMAT_RGB565;
   hdr_restart();
   CHECK(!video_driver_hdr_main_held(),
         "an init with SDR frames must not read as held");
   video_st->pix_fmt = pix_fmt;
   hdr_lane_end();
}

static void hdr_outcome_text_is(unsigned word, unsigned ask, bool held,
      const char *want)
{
   char s[128];
   size_t _len;
   strlcpy(s, "unset", sizeof(s));
   _len = menu_setting_video_hdr_outcome(word, ask, held, s, sizeof(s));
   CHECK(string_is_equal(s, want) && _len == strlen(want),
         "word %#x, ask %u%s: got \"%s\" (%u), want \"%s\"",
         word, ask, held ? ", held" : "", s, (unsigned)_len, want);
   /* The Mode row's shortcut: a bare mode name exactly where the text
    * is one */
   {
      int plain  = menu_setting_video_hdr_outcome_plain(word, ask, held);
      int bare   = -1;
      if (string_is_equal(want, "SDR"))
         bare = 0;
      else if (string_is_equal(want, "HDR10"))
         bare = 1;
      else if (string_is_equal(want, "scRGB"))
         bare = 2;
      CHECK(plain == bare, "word %#x, ask %u%s: plain %d, want %d",
            word, ask, held ? ", held" : "", plain, bare);
   }
}

#define T(made, asked, h10, sc, why) video_hdr_outcome_table(made, \
      asked, h10, sc, VIDEO_HDR_REASON_ ## why)

/* A display row's value: the mode made, and why when it is not the
 * one asked */
static void lane_hdr_outcome_text(void)
{
   char s[2];
   hdr_outcome_text_is(T(2, 1, 2, 2, NONE), 1, false,
         "scRGB (HDR10 not available)");
   hdr_outcome_text_is(T(0, 1, 1, 2, DISPLAY_SDR), 1, false,
         "SDR (display not in HDR)");
   hdr_outcome_text_is(T(0, 2, 1, 2, NOT_SUPPORTED), 2, false,
         "SDR (not supported)");
   hdr_outcome_text_is(T(1, 2, 1, 1, NONE), 2, false,
         "HDR10 (scRGB not available)");
   hdr_outcome_text_is(T(1, 1, 1, 2, NONE), 1, false, "HDR10");
   hdr_outcome_text_is(T(0, 0, 1, 2, NONE), 0, false, "SDR");
   /* Served without a rebuild */
   hdr_outcome_text_is(T(2, 1, 2, 2, NONE), 2, false, "scRGB");
   /* Content holds the mode */
   hdr_outcome_text_is(T(1, 1, 1, 2, NONE), 0, true,
         "HDR10 (kept for the game's HDR)");
   hdr_outcome_text_is(T(1, 1, 1, 2, NONE), 1, true, "HDR10");
   hdr_outcome_text_is(T(2, 1, 2, 2, NONE), 2, true, "scRGB");
   hdr_outcome_text_is(T(1, 2, 1, 1, NONE), 1, true, "HDR10");
   /* A restart pending: what runs, with the reason it was built with */
   hdr_outcome_text_is(T(1, 1, 1, 2, NONE), 0, false, "HDR10");
   hdr_outcome_text_is(T(2, 1, 2, 2, NONE), 0, false,
         "scRGB (HDR10 not available)");
   /* A hand-edited ask past scRGB reads as one not served */
   hdr_outcome_text_is(T(0, 1, 0, 0, DISPLAY_SDR), 1, false,
         "SDR (display not in HDR)");
   hdr_outcome_text_is(T(0, 1, 0, 0, DISPLAY_SDR), 3, false,
         "SDR (display not in HDR)");
   hdr_outcome_text_is(0, 1, false, "");
   strlcpy(s, "x", sizeof(s));
   menu_setting_video_hdr_outcome(0, 1, false, s, 0);
   CHECK(s[0] == 'x', "no room must write nothing, got \"%s\"", s);
}

/* Row @idx of Video > HDR's @list, list->size for none */
static size_t hdr_list_find(const menu_rows_t *list,
      enum msg_hash_enums idx)
{
   size_t i;
   for (i = 0; i < list->size; i++)
   {
      const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)
         list->list[i].actiondata;
      if (cbs && cbs->enum_idx == idx)
         break;
   }
   return i;
}

/* Row @idx of @list shows @want, as the menu draws it */
static void hdr_list_shows(menu_rows_t *list, enum msg_hash_enums idx,
      const char *what, const char *want)
{
   char entry_value_text[NAME_MAX_LENGTH];
   struct menu_row_view entry;
   size_t i = hdr_list_find(list, idx);
   CHECK(i < list->size, "%s: no row", what);
   if (i >= list->size)
      return;
   MENU_ENTRY_INITIALIZE(entry);
   entry.value_buffer = entry_value_text;
   entry.flags |= MENU_ENTRY_FLAG_VALUE_ENABLED;
   menu_entry_get(&entry, 0, i, list, true);
   CHECK(string_is_equal(entry.value, want),
         "%s shows \"%s\", want \"%s\"", what, entry.value, want);
}

/* Video > HDR, built as the menu builds it */
static void hdr_list_build(menu_rows_t *list)
{
   memset(list, 0, sizeof(*list));
   menu_displaylist_build_list(list, config_get_ptr(),
         DISPLAYLIST_VIDEO_HDR_SETTINGS_LIST, false);
}

#ifdef HAVE_VIDEO_WINDOWS
/* A display row shows the output its display got, for the ask its own
 * page resolves to: the main window's on the display it is on, else
 * the output of a screen window made there */
static void lane_hdr_outcome_rows(void)
{
   const enum msg_hash_enums row1 = MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_SETTINGS;
   const enum msg_hash_enums row2 = (enum msg_hash_enums)
      (MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_SETTINGS + 1);
   settings_t *settings = config_get_ptr();
   bool offered         = (video_driver_get_disp_flags()
         & VIDEO_FLAG_HDR_SUPPORT) != 0;
   video_driver_state_t *video_st  = video_state_get_ptr();
   enum retro_pixel_format pix_fmt = video_st->pix_fmt;
   video_window_display_t displays[2];
   menu_rows_t list;
   int slot;

   hdr_lane_begin();
   video_driver_modify_disp_flags(VIDEO_FLAG_HDR_SUPPORT, 0);
   settings->uints.video_hdr_mode = 1;
   hdr_display(&displays[0], 1, "Built-in Screen");
   hdr_display(&displays[1], 2, "DP-2");
   hdr_own(displays, 2, 0);
   hdr_list_build(&list);

   video_driver_set_hdr_main_outcome(T(2, 1, 2, 2, NONE));
   video_driver_set_hdr_window_outcome(1,
         video_hdr_outcome_on(T(1, 1, 1, 2, NONE), 2));
   hdr_list_shows(&list, row1, "the main window's display",
         "scRGB (HDR10 not available)");
   hdr_list_shows(&list, row2, "screen window 1's display", "HDR10");
   hdr_list_shows(&list, MENU_ENUM_LABEL_VIDEO_HDR_ENABLE,
         "Mode beside the main window's row", "HDR10");

   /* The main window's output wins the display it shares */
   video_driver_set_hdr_window_outcome(1,
         video_hdr_outcome_on(T(1, 1, 1, 2, NONE), 1));
   hdr_list_shows(&list, row1, "a display both windows are on",
         "scRGB (HDR10 not available)");

   video_driver_set_hdr_window_outcome(1,
         video_hdr_outcome_on(T(1, 1, 1, 2, NONE), 0));
   hdr_list_shows(&list, row2, "a window on no listed display",
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MORE));

   video_driver_set_hdr_main_outcome(0);
   hdr_list_shows(&list, row1, "a main window reporting nothing",
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MORE));

   /* The ask is the display's own page's */
   slot = video_driver_hdr_display_slot(settings, "DP-2", displays, 2,
         true);
   CHECK(slot >= 0, "fixture: no HDR slot for DP-2");
   if (slot >= 0)
   {
      settings->uints.video_hdr_display_mode[slot] =
         VIDEO_HDR_DISPLAY_MODE_OFF;
      video_driver_set_hdr_window_outcome(1,
            video_hdr_outcome_on(T(0, 0, 1, 2, NONE), 2));
      hdr_list_shows(&list, row2, "a display whose page asks Off", "SDR");
      settings->uints.video_hdr_display_mode[slot] =
         VIDEO_HDR_DISPLAY_MODE_SCRGB;
      video_driver_set_hdr_window_outcome(1,
            video_hdr_outcome_on(T(2, 1, 2, 2, NONE), 2));
      hdr_list_shows(&list, row2, "a display whose page asks scRGB",
            "scRGB");
   }

   /* HDR content keeps the mode made, whatever its display's page asks */
   video_st->pix_fmt = RETRO_PIXEL_FORMAT_HDR10_2101010;
   hdr_restart();
   video_driver_set_hdr_main_outcome(T(2, 2, 1, 2, NONE));
   hdr_list_shows(&list, row1, "a held main window's display",
         "scRGB (kept for the game's HDR)");
   video_st->pix_fmt = pix_fmt;
   hdr_restart();

   menu_rows_deinitialize(&list);
   video_driver_set_hdr_window_outcome(1, 0);
   if (!offered)
      video_driver_modify_disp_flags(0, VIDEO_FLAG_HDR_SUPPORT);
   hdr_lane_end();
}
#endif

/* With no display row for the main window, Video > HDR's Mode row shows
 * its output after the setting, where the two differ */
static void lane_hdr_outcome_mode_row(void)
{
   settings_t *settings = config_get_ptr();
   bool offered         = (video_driver_get_disp_flags()
         & VIDEO_FLAG_HDR_SUPPORT) != 0;
#ifdef HAVE_VIDEO_WINDOWS
   video_window_display_t displays[2];
   int slot;
#endif
   menu_rows_t list;

   hdr_lane_begin();
   video_driver_modify_disp_flags(VIDEO_FLAG_HDR_SUPPORT, 0);
   settings->uints.video_hdr_mode = 1;
#ifdef HAVE_VIDEO_WINDOWS
   hdr_display(&displays[0], 1, "Built-in Screen");
   hdr_own(displays, 1, 0);
#endif
   hdr_list_build(&list);
   CHECK(hdr_list_find(&list, MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_SETTINGS)
         == list.size, "fixture: a display without a slot has a row");

   video_driver_set_hdr_main_outcome(T(2, 1, 2, 2, NONE));
   hdr_list_shows(&list, MENU_ENUM_LABEL_VIDEO_HDR_ENABLE,
         "Mode with no display row", "HDR10 - scRGB (HDR10 not available)");
   /* The output the setting names adds nothing */
   video_driver_set_hdr_main_outcome(T(1, 1, 1, 2, NONE));
   hdr_list_shows(&list, MENU_ENUM_LABEL_VIDEO_HDR_ENABLE,
         "Mode with HDR10 made", "HDR10");
   settings->uints.video_hdr_mode = 0;
   video_driver_set_hdr_main_outcome(T(0, 0, 1, 2, NONE));
   hdr_list_shows(&list, MENU_ENUM_LABEL_VIDEO_HDR_ENABLE,
         "Mode Off with SDR made", "Off");
   settings->uints.video_hdr_mode = 1;
   video_driver_set_hdr_main_outcome(0);
   hdr_list_shows(&list, MENU_ENUM_LABEL_VIDEO_HDR_ENABLE,
         "Mode with nothing reported", "HDR10");
   menu_rows_deinitialize(&list);

#ifdef HAVE_VIDEO_WINDOWS
   hdr_display(&displays[1], 2, "DP-2");
   hdr_own(displays, 2, 2);
   hdr_list_build(&list);
   video_driver_set_hdr_main_outcome(T(2, 1, 2, 2, NONE));
   hdr_list_shows(&list, MENU_ENUM_LABEL_VIDEO_HDR_ENABLE,
         "Mode with no row on the main window",
         "HDR10 - scRGB (HDR10 not available)");
   menu_rows_deinitialize(&list);
   video_driver_set_hdr_main_outcome(0);

   /* The ask is the remembered display's page's */
   video_driver_publish_window_displays(NULL, 0);
   slot = video_driver_hdr_display_slot(settings, "DP-2", NULL, 0, true);
   CHECK(slot >= 0, "fixture: no HDR slot for DP-2");
   if (slot >= 0)
   {
      settings->uints.video_hdr_display_mode[slot] =
         VIDEO_HDR_DISPLAY_MODE_SCRGB;
      strlcpy(settings->arrays.video_hdr_main_display, "DP-2",
            sizeof(settings->arrays.video_hdr_main_display));
      hdr_list_build(&list);
      CHECK(hdr_list_find(&list, MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_SETTINGS)
            == list.size, "fixture: an unlisted display has a row");
      video_driver_set_hdr_main_outcome(T(2, 2, 2, 2, NONE));
      hdr_list_shows(&list, MENU_ENUM_LABEL_VIDEO_HDR_ENABLE,
            "Mode on a display whose page asks scRGB", "HDR10 - scRGB");
      menu_rows_deinitialize(&list);
      video_driver_set_hdr_main_outcome(0);
   }
#endif
   if (!offered)
      video_driver_modify_disp_flags(0, VIDEO_FLAG_HDR_SUPPORT);
   hdr_lane_end();
}

#undef T

static void lane_input_restart_scope(void)
{
   rarch_setting_t *s = menu_setting_find_enum(
         MENU_ENUM_LABEL_INPUT_DEVICE_RESERVED_DEVICE_NAME);
   menu_file_list_cbs_t cbs;
   char enum_s[16];
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *menu_stack = MENU_LIST_GET(menu_st->entries.list, 0);
   core_info_t *before_core = NULL;
   core_info_t *after_core = NULL;
   unsigned before_video = inits;
   unsigned before_audio = audio_inits;

   config_get_ptr()->bools.audio_enable_menu = true;
   core_info_get_current_core(&before_core);
   CHECK(s != NULL, "reserved device row must exist");
   if (!s)
      return;
   strlcpy(s->value.target.string, "1234:5678 Test controller", s->size);
   menu_action_handle_setting(s, 0, MENU_ACTION_START, false);
   CHECK(!s->value.target.string[0], "Start must clear the reserved device");
   CHECK(inits == before_video + 1, "reservation reset must rebuild video/input once");
   CHECK(audio_inits == before_audio, "reservation reset must retain audio");
   core_info_get_current_core(&after_core);
   CHECK(before_core == after_core, "reservation reset must retain core metadata");

   memset(&cbs, 0, sizeof(cbs));
   menu_cbs_init_bind_ok(&cbs, NULL, "",
         MENU_SETTING_DROPDOWN_ITEM_INPUT_SELECT_RESERVED_DEVICE, 0, "", 0);
   CHECK(menu_stack && cbs.action_ok, "reserved device dropdown must bind OK");
   if (menu_stack && cbs.action_ok)
   {
      snprintf(enum_s, sizeof(enum_s), "%d",
            (int)MENU_ENUM_LABEL_INPUT_DEVICE_RESERVED_DEVICE_NAME);
      menu_entries_append(menu_stack, enum_s, "", MSG_UNKNOWN,
            MENU_SETTING_ACTION, 0, 0, NULL);
      strlcpy(s->value.target.string, "1234:5678 Test controller", s->size);
      before_video = inits;
      cbs.action_ok(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF), "", 0, 0, 0);
      CHECK(!s->value.target.string[0], "Off must clear the reserved device");
      CHECK(inits == before_video + 1, "reservation dropdown must rebuild video/input once");
      CHECK(audio_inits == before_audio, "reservation dropdown must retain audio");
      core_info_get_current_core(&after_core);
      CHECK(before_core == after_core, "reservation dropdown must retain core metadata");
   }

   before_video = inits;
   input_driver_platform_request(INPUT_PLATFORM_REINIT_VIDEO);
   CHECK(inits == before_video + 1, "surface recovery must rebuild video/input once");
   CHECK(audio_inits == before_audio, "surface recovery must retain audio");
   core_info_get_current_core(&after_core);
   CHECK(before_core == after_core, "surface recovery must retain core metadata");
}

static void lane_font_fallback(void)
{
   rarch_setting_t *s = menu_setting_find_enum(MENU_ENUM_LABEL_VIDEO_FONT_SIZE);
   menu_file_list_cbs_t cbs;
   core_info_t *before_core = NULL;
   core_info_t *after_core = NULL;
   unsigned before_video = inits;
   unsigned before_audio = audio_inits;

   config_get_ptr()->bools.audio_enable_menu = true;
   core_info_get_current_core(&before_core);
   CHECK(s != NULL, "font size row must exist");
   if (!s)
      return;
   menu_action_handle_setting(s, 0, MENU_ACTION_RIGHT, false);
   core_info_get_current_core(&after_core);
   CHECK(inits == before_video + 1, "private font fallback must rebuild video once");
   CHECK(audio_inits == before_audio, "private font fallback must retain audio");
   CHECK(before_core == after_core, "private font fallback must retain core metadata");
   s = menu_setting_find_enum(MENU_ENUM_LABEL_VIDEO_FONT_PATH);
   CHECK(s != NULL, "font path row must exist");
   if (!s)
      return;
   before_video = inits;
   strlcpy(s->value.target.string, "null", s->size);
   menu_setting_generic(s, 0, false);
   CHECK(inits == before_video + 1, "font path fallback must rebuild video once");
   CHECK(audio_inits == before_audio, "font path fallback must retain audio");

   memset(&cbs, 0, sizeof(cbs));
   cbs.setting = s;
   menu_cbs_init_bind_scan(&cbs, NULL, MENU_ENUM_LABEL_VIDEO_FONT_PATH_STR, 0, 0);
   CHECK(cbs.action_scan != NULL, "font path reset must bind its scan callback");
   if (!cbs.action_scan)
      return;
   before_video = inits;
   cbs.action_scan(NULL, MENU_ENUM_LABEL_VIDEO_FONT_PATH_STR, 0, 0);
   core_info_get_current_core(&after_core);
   CHECK(inits == before_video + 1, "font path reset must rebuild video once");
   CHECK(audio_inits == before_audio, "font path reset must retain audio");
   CHECK(before_core == after_core, "font path reset must retain core metadata");
}

/* save_backups_set_retention(), through -Wl,--wrap */
static unsigned retention_calls;
static unsigned retention_set[3];

void __real_save_backups_set_retention(enum save_backups_retention mode,
      unsigned keep, unsigned max_age_days);

void __wrap_save_backups_set_retention(enum save_backups_retention mode,
      unsigned keep, unsigned max_age_days)
{
   retention_calls++;
   retention_set[0] = (unsigned)mode;
   retention_set[1] = keep;
   retention_set[2] = max_age_days;
   __real_save_backups_set_retention(mode, keep, max_age_days);
}

/* A value picked from a retention row's list applies the policy once;
 * so does a press on the row. */
static void lane_retention_dropdown(void)
{
   static const enum msg_hash_enums rows[3] = {
      MENU_ENUM_LABEL_SAVE_BACKUP_RETENTION,
      MENU_ENUM_LABEL_SAVE_BACKUP_RETENTION_KEEP,
      MENU_ENUM_LABEL_SAVE_BACKUP_RETENTION_MAX_AGE
   };
   static const unsigned picks[3] = { SAVE_BACKUPS_RETAIN_ALL, 3, 7 };
   unsigned i, before;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *menu_stack    = MENU_LIST_GET(menu_st->entries.list, 0);
   rarch_setting_t *s         = NULL;

   for (i = 0; i < 3; i++)
   {
      menu_file_list_cbs_t cbs;
      char enum_s[16];

      s = menu_setting_find_enum(rows[i]);
      CHECK(s && s->type == ST_UINT,
            "fixture: retention row %u is not an unsigned setting", i);
      if (!s || !menu_stack)
         return;
      memset(&cbs, 0, sizeof(cbs));
      menu_cbs_init_bind_ok(&cbs, NULL, "",
            MENU_SETTING_DROPDOWN_SETTING_UINT_ITEM, 0, "", 0);
      CHECK(cbs.action_ok != NULL, "fixture: no list item OK bound");
      if (!cbs.action_ok)
         return;
      snprintf(enum_s, sizeof(enum_s), "%d", (int)rows[i]);
      /* The list the pick closes */
      menu_entries_append(menu_stack, enum_s, "", MSG_UNKNOWN,
            MENU_SETTING_ACTION, 0, 0, NULL);
      before = retention_calls;
      cbs.action_ok("", enum_s, MENU_SETTING_DROPDOWN_SETTING_UINT_ITEM,
            0, picks[i]);
      CHECK(*s->value.target.unsigned_integer == picks[i],
            "retention row %u: the pick did not set %u", i, picks[i]);
      CHECK(retention_calls - before == 1,
            "retention row %u: a pick set the policy %u times, want 1",
            i, retention_calls - before);
      CHECK(retention_set[i] == picks[i],
            "retention row %u: the policy has %u, want the picked %u",
            i, retention_set[i], picks[i]);
   }

   s      = menu_setting_find_enum(MENU_ENUM_LABEL_SAVE_BACKUP_RETENTION);
   before = retention_calls;
   menu_action_handle_setting(s, 0, MENU_ACTION_RIGHT, false);
   CHECK(retention_calls - before == 1
         && retention_set[0] == SAVE_BACKUPS_RETAIN_NEWEST,
         "retention right press: %u calls, mode %u; want 1, Keep Newest",
         retention_calls - before, retention_set[0]);
}

/* Saving an override reads the base config into a struct of its own;
 * the live policy stays. */
static void lane_retention_override_save(const char *dir)
{
   rarch_system_info_t sys;
   char path[1024];
   unsigned before = retention_calls;

   memset(&sys, 0, sizeof(sys));
   sys.info.library_name = "setting_command_core";
   CHECK(config_save_overrides(OVERRIDE_CORE, &sys, false, NULL) == 1,
         "fixture: the core override was not saved");
   CHECK(retention_calls == before,
         "saving an override set the policy %u times, want 0",
         retention_calls - before);

   snprintf(path, sizeof(path), "%s/setting_command_core/"
         "setting_command_core.cfg", dir);
   filestream_delete(path);
   snprintf(path, sizeof(path), "%s/setting_command_core", dir);
   rmdir(path);
}

/* Reset to Defaults applies the defaults' policy, as the menu then
 * shows it. */
static void lane_retention_reset_defaults(void)
{
   settings_t *settings = config_get_ptr();
   rarch_setting_t *s   = menu_setting_find_enum(
         MENU_ENUM_LABEL_RESET_TO_DEFAULT_CONFIG);
   unsigned before;

   CHECK(s != NULL, "fixture: no Reset to Defaults row");
   if (!s)
      return;
   settings->uints.save_backup_retention = SAVE_BACKUPS_RETAIN_ALL;
   command_event(CMD_EVENT_SAVE_BACKUP_RETENTION_APPLY, NULL);
   before = retention_calls;
   menu_action_handle_setting(s, 0, MENU_ACTION_OK, false);
   CHECK(settings->uints.save_backup_retention != SAVE_BACKUPS_RETAIN_ALL,
         "fixture: Reset to Defaults left the retention row");
   CHECK(retention_calls > before
         && retention_set[0] == settings->uints.save_backup_retention
         && retention_set[1] == settings->uints.save_backup_retention_keep
         && retention_set[2] == settings->uints.save_backup_retention_max_age,
         "reset to defaults: %u calls, policy %u/%u/%u; want the settings'"
         " %u/%u/%u", retention_calls - before, retention_set[0],
         retention_set[1], retention_set[2],
         settings->uints.save_backup_retention,
         settings->uints.save_backup_retention_keep,
         settings->uints.save_backup_retention_max_age);
}

/* A mode past Thin Over Time in a config file loads as Thin Over
 * Time, the default, in the menu's row and the policy alike */
static void lane_retention_out_of_range(const char *dir)
{
   char cfg[1024];
   FILE *fp;
   settings_t *settings = config_get_ptr();
   unsigned before      = retention_calls;

   snprintf(cfg, sizeof(cfg), "%s/retention.cfg", dir);
   if (!(fp = fopen(cfg, "w")))
   {
      CHECK(false, "fixture: cannot write %s", cfg);
      return;
   }
   fputs("save_backup_retention = \"4\"\n", fp);
   fclose(fp);
   path_set(RARCH_PATH_CONFIG, cfg);
   config_load();
   CHECK(   settings->uints.save_backup_retention == SAVE_BACKUPS_RETAIN_THIN
         && retention_calls > before
         && retention_set[0] == SAVE_BACKUPS_RETAIN_THIN,
         "out of range mode: row %u, policy %u; want %u",
         settings->uints.save_backup_retention, retention_set[0],
         (unsigned)SAVE_BACKUPS_RETAIN_THIN);
   remove(cfg);
}

/* With no config file read, the defaults' policy is applied. Leaves
 * the settings at their defaults: the last lane. */
static void lane_retention_no_config(const char *dir)
{
   char missing[1024];
   settings_t *settings = config_get_ptr();
   unsigned before      = retention_calls;

   snprintf(missing, sizeof(missing), "%s/missing.cfg", dir);
   path_set(RARCH_PATH_CONFIG, missing);
   config_load();
   CHECK(retention_calls > before
         && retention_set[0] == settings->uints.save_backup_retention
         && retention_set[1] == settings->uints.save_backup_retention_keep
         && retention_set[2] == settings->uints.save_backup_retention_max_age,
         "no config file: %u calls, policy %u/%u/%u; want the settings'"
         " %u/%u/%u", retention_calls - before, retention_set[0],
         retention_set[1], retention_set[2],
         settings->uints.save_backup_retention,
         settings->uints.save_backup_retention_keep,
         settings->uints.save_backup_retention_max_age);
}

static void lane_minimum_audio_latency(void)
{
   settings_t *settings = config_get_ptr();
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   recording_state_t *rec_st = recording_state_get_ptr();
   const video_poke_interface_t *saved_poke = video_st->poke;
   video_poke_interface_t poke = *saved_poke;
   void *saved_record_data = rec_st->data;
   const record_driver_t *saved_record_driver = rec_st->driver;
   static record_driver_t record_driver;
   static unsigned record_cookie;
   core_info_t *before_core = NULL;
   core_info_t *after_core = NULL;
   unsigned before_video = inits;
   unsigned before_audio = audio_inits;
   unsigned request;
   void *saved_video_data;
#ifdef HAVE_MICROPHONE
   void *(*saved_mic_init)(void) = microphone_null.init;
   unsigned before_mic;
#endif

   settings->bools.audio_enable = true;
   settings->bools.audio_enable_menu = true;
   settings->bools.video_fullscreen = true;
   settings->uints.audio_latency = 64;
   settings->uints.audio_latency_floor = 1;
   runloop_st->audio_latency = 0;
   poke.show_mouse = latency_show_mouse;
   poke.set_aspect_ratio = latency_set_aspect;
   video_st->poke = &poke;
   record_driver.free = latency_record_free;
   rec_st->data = &record_cookie;
   rec_st->driver = &record_driver;
   core_info_get_current_core(&before_core);
#ifdef HAVE_MICROPHONE
   settings->bools.microphone_enable = true;
   settings->uints.microphone_latency = 512;
   strlcpy(settings->arrays.microphone_driver, "null",
         sizeof(settings->arrays.microphone_driver));
   microphone_null.init = latency_mic_init;
   command_event(CMD_EVENT_MICROPHONE_REINIT, NULL);
   before_mic = latency_mic_inits;
#endif

   request = 128;
   CHECK(runloop_environment_cb(RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY, &request),
         "minimum audio latency is supported");
   CHECK(audio_inits == before_audio + 1 && requested_audio_latency == 128,
         "changed latency must reopen audio once, including with menu sounds");
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY, &request);
   CHECK(audio_inits == before_audio + 1, "identical latency must retain audio");
   request = 32;
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY, &request);
   CHECK(audio_inits == before_audio + 2 && requested_audio_latency == 64,
         "latency below the frontend default must use that default");
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY, NULL);
   CHECK(audio_inits == before_audio + 2 && runloop_st->audio_latency == 0,
         "clearing an already-default request must retain audio");
   request = 999;
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY, &request);
   CHECK(audio_inits == before_audio + 3 && requested_audio_latency == 512
         && runloop_st->audio_latency == 512, "latency is capped at 512 ms");
   request = 513;
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY, &request);
   CHECK(audio_inits == before_audio + 3, "the same capped latency must retain audio");
   request = 64;
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY, &request);
   CHECK(audio_inits == before_audio + 4 && requested_audio_latency == 64,
         "lowering latency to the default must reopen audio once");
#ifdef HAVE_MICROPHONE
   CHECK(latency_mic_inits == before_mic,
         "a microphone with an unchanged latency floor must survive");
#endif

   runloop_st->content_switching = true;
   request = 256;
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY, &request);
   CHECK(audio_inits == before_audio + 4 && runloop_st->audio_latency == 256,
         "staged loading must store latency without restarting drivers");
   runloop_st->content_switching = false;
   command_event(CMD_EVENT_AUDIO_REINIT, NULL);
   CHECK(audio_inits == before_audio + 5 && requested_audio_latency == 256,
         "the deferred request must be used when audio starts");
   saved_video_data = video_st->data;
   video_st->data = NULL;
   request = 512;
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY, &request);
   CHECK(audio_inits == before_audio + 5 && runloop_st->audio_latency == 512,
         "a request before driver startup must not open audio early");
   video_st->data = saved_video_data;
   command_event(CMD_EVENT_AUDIO_REINIT, NULL);
   CHECK(audio_inits == before_audio + 6 && requested_audio_latency == 512,
         "audio startup must use the stored request");
   request = 64;
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY, &request);
#ifdef HAVE_MICROPHONE
   settings->uints.microphone_latency = 16;
   command_event(CMD_EVENT_MICROPHONE_REINIT, NULL);
   before_mic = latency_mic_inits;
   request = 128;
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY, &request);
   CHECK(latency_mic_inits == before_mic + 1,
         "a changed microphone latency floor must reopen the microphone");
   request = 32;
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY, &request);
   CHECK(latency_mic_inits == before_mic + 2 && requested_audio_latency == 64,
         "microphone and audio floors must follow their own limits");
   before_audio = audio_inits;
   request = 16;
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY, &request);
   CHECK(latency_mic_inits == before_mic + 3 && audio_inits == before_audio,
         "a microphone-only latency change must retain playback audio");
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY, NULL);
   CHECK(latency_mic_inits == before_mic + 3 && audio_inits == before_audio,
         "unchanged playback and microphone floors must retain both drivers");
   runloop_st->content_switching = true;
   request = 32;
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY, &request);
   CHECK(latency_mic_inits == before_mic + 3 && audio_inits == before_audio
         && runloop_st->audio_latency == 32,
         "staged loading must defer a microphone-only latency change");
   runloop_st->content_switching = false;
   command_event(CMD_EVENT_MICROPHONE_REINIT, NULL);
   saved_video_data = video_st->data;
   video_st->data = NULL;
   request = 64;
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY, &request);
   CHECK(latency_mic_inits == before_mic + 4 && audio_inits == before_audio,
         "microphone-only latency requests must wait for driver startup");
   video_st->data = saved_video_data;
   command_event(CMD_EVENT_MICROPHONE_REINIT, NULL);
   settings->bools.microphone_enable = false;
   request = 128;
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY, &request);
   CHECK(latency_mic_inits == before_mic + 5,
         "a disabled microphone must not be restarted");
   microphone_driver_deinit(false);
   microphone_null.init = saved_mic_init;
#endif


   runloop_st->audio_latency = 64;
   settings->uints.audio_latency_floor = 256;
   command_event(CMD_EVENT_AUDIO_REINIT, NULL);
   before_audio = audio_inits;
   request = 128;
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY, &request);
   request = 256;
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY, &request);
   CHECK(audio_inits == before_audio && requested_audio_latency == 256,
         "requests satisfied by the configured floor must retain audio");
   request = 512;
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY, &request);
   CHECK(audio_inits == before_audio + 1 && requested_audio_latency == 512,
         "a request exceeding the configured floor must reopen audio once");
   request = 128;
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY, &request);
   CHECK(audio_inits == before_audio + 2 && requested_audio_latency == 256,
         "lowering latency must stop at the configured floor");
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY, NULL);
   CHECK(audio_inits == before_audio + 2,
         "clearing a request below the configured floor must retain audio");

   core_info_get_current_core(&after_core);
   CHECK(inits == before_video && before_core && before_core == after_core,
         "minimum latency changes must retain video and core metadata");
   CHECK(latency_cursor_calls == 0 && latency_aspect_calls == 0,
         "minimum latency changes must not change cursor or video aspect");
   CHECK(latency_record_frees == 0 && rec_st->data == &record_cookie
         && rec_st->driver == &record_driver,
         "minimum latency changes must keep the current recording");
   rec_st->data = saved_record_data;
   rec_st->driver = saved_record_driver;
   video_st->poke = saved_poke;
}

static bool disc_ejected;
static bool disc_fail_eject;
static bool disc_fail_select;
static bool disc_long_label;
static bool disc_no_path;
static unsigned disc_index;
static unsigned disc_eject_calls;
static unsigned disc_select_calls;

static bool RETRO_CALLCONV disc_set_eject(bool eject)
{
   disc_eject_calls++;
   if (disc_fail_eject)
      return false;
   disc_ejected = eject;
   return true;
}

static bool RETRO_CALLCONV disc_get_eject(void) { return disc_ejected; }
static unsigned RETRO_CALLCONV disc_get_index(void) { return disc_index; }
static unsigned RETRO_CALLCONV disc_get_count(void) { return 3; }

static bool RETRO_CALLCONV disc_set_index(unsigned index)
{
   disc_select_calls++;
   if (disc_fail_select || !disc_ejected || index >= 3)
      return false;
   disc_index = index;
   return true;
}

static bool RETRO_CALLCONV disc_get_label(unsigned index, char *s, size_t len)
{
   if (disc_long_label)
   {
      /* Longer than every buffer it is written into */
      size_t i;
      for (i = 0; i + 1 < len && i < 300; i++)
         s[i] = 'L';
      s[i] = '\0';
      return true;
   }
   if (index != 2)
      return false;
   strlcpy(s, "VR-Disc", len);
   return true;
}

static bool RETRO_CALLCONV disc_get_path(unsigned index, char *s, size_t len)
{
   if (disc_no_path)
      return false;
   snprintf(s, len, "disc%u.chd", index + 1);
   return true;
}

static bool disc_dropdown_is(const char *a, const char *b, const char *c)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *buf = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
   menu_displaylist_info_t info;
   menu_entries_clear(buf);
   menu_displaylist_info_init(&info);
   info.list = buf;
   if (!menu_displaylist_ctl(DISPLAYLIST_DROPDOWN_LIST_DISK_INDEX, &info,
            config_get_ptr()) || buf->size != 3)
      return false;
   return string_is_equal(buf->list[0].path, a)
       && string_is_equal(buf->list[1].path, b)
       && string_is_equal(buf->list[2].path, c);
}

static bool disc_row_value_is_bounded(void)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *buf = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
   menu_displaylist_info_t info;
   size_t i;
   menu_entries_clear(buf);
   menu_displaylist_info_init(&info);
   info.list = buf;
   if (!menu_displaylist_ctl(DISPLAYLIST_OPTIONS_DISK, &info,
            config_get_ptr()))
      return false;
   for (i = 0; i < buf->size; i++)
      if (string_is_equal(buf->list[i].label, "core_disk_index"))
      {
         static char entry_value_text[NAME_MAX_LENGTH];
         static struct menu_row_view entry;
         MENU_ENTRY_INITIALIZE(entry);
         entry.value_buffer = entry_value_text;
         entry.flags |= MENU_ENTRY_FLAG_VALUE_ENABLED;
         menu_entry_get(&entry, 0, i, NULL, true);
         return strncmp(entry.value, "2: LLL", 6) == 0
             && strlen(entry.value) < NAME_MAX_LENGTH;
      }
   return false;
}

static bool disc_preference(const char *label)
{
   return string_is_equal(label, "menu_auto_insert_disk")
       || string_is_equal(label, "menu_insert_disk_resume");
}

static bool disc_options_has(const char *label)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *buf = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
   menu_displaylist_info_t info;
   size_t i;
   menu_entries_clear(buf);
   menu_displaylist_info_init(&info);
   info.list = buf;
   if (!menu_displaylist_ctl(DISPLAYLIST_OPTIONS_DISK, &info,
            config_get_ptr()))
      return false;
   for (i = 0; i < buf->size; i++)
      if (string_is_equal(buf->list[i].label, label))
         return true;
   return false;
}

static void lane_disc_insert(const char *dir)
{
   runloop_state_t *loop = runloop_state_get_ptr();
   disk_control_interface_t saved = loop->system.disk_control;
   disk_control_interface_t *disk = &loop->system.disk_control;
   rarch_setting_t *automatic = menu_setting_find("menu_auto_insert_disk");
   menu_file_list_cbs_t cbs;
   unsigned index = 1;
   bool quiet = false;
   char path[640];
   config_file_t *conf;
   bool persisted = true;

   CHECK(automatic && automatic->type == ST_BOOL,
         "automatic disc insertion must have a boolean setting");
   if (!automatic || automatic->type != ST_BOOL)
      return;
   CHECK(*automatic->value.target.boolean,
         "automatic disc insertion must default to enabled");
   memset(disk, 0, sizeof(*disk));
   disk->cb.set_eject_state = disc_set_eject;
   disk->cb.get_eject_state = disc_get_eject;
   disk->cb.get_image_index = disc_get_index;
   disk->cb.set_image_index = disc_set_index;
   disk->cb.get_num_images = disc_get_count;
   disk->cb.get_image_label = disc_get_label;
   disk->cb.get_image_path = disc_get_path;

   {
      struct menu_state *menu_st = menu_state_get_ptr();
      settings_t *settings = config_get_ptr();
      bool advanced = settings->bools.menu_show_advanced_settings;
      menu_rows_t *buf = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
      menu_displaylist_info_t info;
      size_t i;
      unsigned preferences = 0;
      bool labelled = false;
      disc_index = 2;
      menu_entries_clear(buf);
      menu_displaylist_info_init(&info);
      info.list = buf;
      CHECK(menu_displaylist_ctl(DISPLAYLIST_OPTIONS_DISK, &info,
               settings), "Disc Control list must build");
      for (i = 0; i < buf->size; i++)
      {
         if (disc_preference(buf->list[i].label))
            preferences++;
         if (string_is_equal(buf->list[i].label, "core_disk_index"))
         {
            static char entry_value_text[NAME_MAX_LENGTH];
            static struct menu_row_view entry;
            MENU_ENTRY_INITIALIZE(entry);
            entry.value_buffer = entry_value_text;
            entry.flags |= MENU_ENTRY_FLAG_VALUE_ENABLED;
            menu_entry_get(&entry, 0, i, NULL, true);
            labelled = string_is_equal(entry.value, "3: VR-Disc");
         }
      }
      CHECK(!preferences, "Disc Control must not list the disc preferences");
      CHECK(labelled, "the current disc must show its number before its label");

      settings->bools.menu_show_advanced_settings = true;
      menu_entries_clear(buf);
      menu_displaylist_info_init(&info);
      info.list = buf;
      CHECK(menu_displaylist_ctl(DISPLAYLIST_USER_INTERFACE_SETTINGS_LIST,
               &info, settings), "User Interface list must build");
      for (i = 0; i < buf->size; i++)
         if (disc_preference(buf->list[i].label))
         {
            static char entry_value_text[NAME_MAX_LENGTH];
            static struct menu_row_view entry;
            MENU_ENTRY_INITIALIZE(entry);
            entry.value_buffer = entry_value_text;
            entry.flags |= MENU_ENTRY_FLAG_VALUE_ENABLED;
            menu_entry_get(&entry, 0, i, NULL, true);
            CHECK(*entry.value, "disc preferences must display their values");
            preferences++;
         }
      settings->bools.menu_show_advanced_settings = advanced;
      CHECK(preferences == 2,
            "User Interface must list both disc preferences with advanced settings");
   }

   disc_ejected = false;
   disc_index = 0;
   CHECK(command_event(CMD_EVENT_DISK_INDEX, &index),
         "automatic selection must succeed with a closed tray");
   CHECK(disc_ejected && disc_index == 1 && disc_eject_calls == 1
         && disc_select_calls == 1 && loop->pending_disk_control_insert,
         "automatic selection must eject, select, and schedule insertion");
   CHECK(disc_options_has("disk_insert_pending")
         && !disc_options_has("disk_tray_insert"),
         "a scheduled insertion must replace the insert entry");
   CHECK(command_event(CMD_EVENT_DISK_EJECT_TOGGLE, &quiet),
         "explicit insertion must succeed");
   CHECK(!disc_ejected && !loop->pending_disk_control_insert,
         "an explicit tray action must cancel automatic insertion");
   CHECK(disc_options_has("disk_tray_eject"),
         "an inserted disc must offer the eject entry");

   disc_ejected = true;
   index = 2;
   CHECK(command_event(CMD_EVENT_DISK_INDEX, &index),
         "automatic selection must succeed with an open tray");
   CHECK(disc_index == 2 && disc_ejected
         && !loop->pending_disk_control_insert,
         "a disc selected with the tray open must be inserted manually");
   CHECK(disc_options_has("disk_tray_insert")
         && !disc_options_has("disk_insert_pending"),
         "an open tray must keep the insert entry");

   disc_ejected = false;
   disc_index = 0;
   memset(&cbs, 0, sizeof(cbs));
   menu_cbs_init_bind_right(&cbs,
         MENU_SETTINGS_CORE_DISK_OPTIONS_DISK_INDEX, MENU_CBS_PARENT_OTHER, MENU_CBS_NAV_DEFAULT);
   CHECK(cbs.action_right && cbs.action_right(
            MENU_SETTINGS_CORE_DISK_OPTIONS_DISK_INDEX, "", false) == 0
         && disc_index == 1 && loop->pending_disk_control_insert,
         "right on Disc Index must select the next disc and schedule insertion");
   memset(&cbs, 0, sizeof(cbs));
   menu_cbs_init_bind_left(&cbs,
         MENU_SETTINGS_CORE_DISK_OPTIONS_DISK_INDEX, MENU_CBS_PARENT_OTHER, MENU_CBS_NAV_DEFAULT);
   CHECK(cbs.action_left && cbs.action_left(
            MENU_SETTINGS_CORE_DISK_OPTIONS_DISK_INDEX, "", false) == 0
         && disc_index == 0 && loop->pending_disk_control_insert,
         "left on Disc Index must keep the scheduled insertion");
   CHECK(command_event(CMD_EVENT_DISK_EJECT_TOGGLE, &quiet) && !disc_ejected,
         "explicit insertion must close the tray");

   *automatic->value.target.boolean = false;
   snprintf(path, sizeof(path), "%s/disc.cfg", dir);
   CHECK(config_save_file(path), "disc preference must save");
   conf = config_file_new(path);
   CHECK(conf && config_get_bool(conf, "menu_auto_insert_disk", &persisted)
         && !persisted, "manual disc mode must persist in configuration");
   if (conf)
      config_file_free(conf);

   index = 1;
   disc_eject_calls = disc_select_calls = 0;
   memset(&cbs, 0, sizeof(cbs));
   menu_cbs_init_bind_ok(&cbs, NULL, "",
         MENU_SETTING_DROPDOWN_ITEM_DISK_INDEX, 0, "", 0);
   CHECK(cbs.action_ok && cbs.action_ok("", "", 0, index, 0) == 0,
         "a refused manual selection must keep the menu open");
   memset(&cbs, 0, sizeof(cbs));
   menu_cbs_init_bind_right(&cbs,
         MENU_SETTINGS_CORE_DISK_OPTIONS_DISK_INDEX, MENU_CBS_PARENT_OTHER, MENU_CBS_NAV_DEFAULT);
   CHECK(cbs.action_right && cbs.action_right(
            MENU_SETTINGS_CORE_DISK_OPTIONS_DISK_INDEX, "", false) == 0,
         "a refused right press must be handled");
   CHECK(disc_index == 0 && !disc_ejected && !disc_eject_calls
         && !disc_select_calls && !loop->pending_disk_control_insert,
         "manual mode must not touch an inserted disc");

   disc_ejected = true;
   memset(&cbs, 0, sizeof(cbs));
   menu_cbs_init_bind_ok(&cbs, NULL, "",
         MENU_SETTING_DROPDOWN_ITEM_DISK_INDEX, 0, "", 0);
   CHECK(cbs.action_ok && cbs.action_ok("", "", 0, index, 0) == 0
         && disc_index == 1 && disc_ejected
         && !loop->pending_disk_control_insert,
         "manual selection must leave the tray open without a pending insert");

   *automatic->value.target.boolean = true;
   disc_ejected = false;
   disc_fail_eject = true;
   disc_eject_calls = disc_select_calls = 0;
   memset(&cbs, 0, sizeof(cbs));
   menu_cbs_init_bind_ok(&cbs, NULL, "",
         MENU_SETTINGS_CORE_DISK_OPTIONS_DISK_CYCLE_TRAY_STATUS, 0, "", 0);
   CHECK(cbs.action_ok && cbs.action_ok("", "", 0, 0, 0) == 0,
         "a failed tray action must keep the menu open");
   index = 0;
   CHECK(!command_event(CMD_EVENT_DISK_INDEX, &index),
         "a failed eject must fail the selection");
   CHECK(!disc_select_calls && !loop->pending_disk_control_insert,
         "a failed eject must not select or schedule insertion");
   disc_fail_eject = false;

   disc_fail_select = true;
   memset(&cbs, 0, sizeof(cbs));
   menu_cbs_init_bind_ok(&cbs, NULL, "",
         MENU_SETTING_DROPDOWN_ITEM_DISK_INDEX, 0, "", 0);
   CHECK(cbs.action_ok && cbs.action_ok("", "", 0, index, 0) == 0,
         "a failed dropdown selection must keep the menu open");
   CHECK(disc_index == 1 && disc_ejected && loop->pending_disk_control_insert,
         "a failed selection from a closed tray must reinsert the disc still in");
   loop->pending_disk_control_insert = 0;
   CHECK(!command_event(CMD_EVENT_DISK_INDEX, &index),
         "a failed selection must reach the caller");
   CHECK(disc_index == 1 && disc_ejected && !loop->pending_disk_control_insert,
         "a failed selection from an open tray must not schedule insertion");
   disc_fail_select = false;

   disc_eject_calls = disc_select_calls = 0;
   index = 1;
   CHECK(command_event(CMD_EVENT_DISK_INDEX, &index),
         "choosing the same disc must be a successful no-op");
   CHECK(!disc_eject_calls && !disc_select_calls
         && !loop->pending_disk_control_insert,
         "choosing the same disc must not eject or insert it");
   disc_ejected = false;
   CHECK(disk_control_set_index_next(disk, false)
         && disc_index == 2 && loop->pending_disk_control_insert,
         "a next-disc hotkey must schedule insertion");
   CHECK(disk_control_set_index_prev(disk, false)
         && disc_index == 1 && loop->pending_disk_control_insert,
         "another disc hotkey must retain automatic insertion");
   loop->pending_disk_control_insert = 0;

   /* Labels are written by the core straight into the entry, the row
    * value and the notification, each cut to its own buffer */
   CHECK(disc_dropdown_is("1", "2", "3: VR-Disc"),
         "the disc list must label only the discs the core names");
   {
      struct menu_state *menu = menu_state_get_ptr();
      menu_rows_t *rows = MENU_LIST_GET_SELECTION(menu->entries.list, 0);
      struct menu_row_view row;
      char storage[MENU_LABEL_MAX_LENGTH];
      size_t previous = menu->selection_ptr;
      size_t found = 0;
      char title[64] = {0};
      if (rows && rows->size > 2)
      {
         char *saved = rows->list[2].label;
         char id[] = "disc-test";
         rows->list[2].label = id;
         MENU_ENTRY_INITIALIZE(row);
         row.flags = MENU_ENTRY_FLAG_LABEL_ENABLED;
         menu_entry_get(&row, 0, 2, rows, false);
         CHECK(row.label == id, "row borrows the internal label");
         menu_entry_keep_label(&row, storage);
         rows->list[2].label = saved;
         id[0] = 0;
         CHECK(row.label == storage && string_is_equal(row.label, "disc-test"),
               "action label survives replacement of the source row");
      }
      CHECK(menu_entries_list_search("vr-disc", &found) && found == 2,
            "search finds the displayed disc name");
      menu->selection_ptr = 2;
      menu_update_fullscreen_thumbnail_label(title, sizeof(title), false, NULL);
      CHECK(string_is_equal(title, "3: VR-Disc"), "disc thumbnail uses the displayed title");
      menu->selection_ptr = previous;
   }
   disc_long_label = true;
   CHECK(disc_row_value_is_bounded(),
         "a long label must be cut to the Disc Index row value");
#ifdef HAVE_GFX_WIDGETS
   {
      dispgfx_widget_t *widgets = dispwidget_get_ptr();
      bool active               = widgets->active;
      int tail = retro_atomic_load_relaxed_int(&widgets->msg_queue_tail);
      disc_ejected     = false;
      disc_fail_select = true;
      widgets->active  = true;
      index            = 0;
      CHECK(!command_event(CMD_EVENT_DISK_INDEX, &index),
            "a failed selection must reach the caller");
      widgets->active  = active;
      disc_fail_select = false;
      if (retro_atomic_load_relaxed_int(&widgets->msg_queue_tail) == tail + 1)
      {
         disp_widget_msg_t *m = widgets->msg_queue[
               (unsigned)tail & (MSG_QUEUE_PENDING_MAX - 1)];
         CHECK(m && m->msg && m->msg_len == strlen(m->msg),
               "a labelled disc notification must report its own length");
         retro_atomic_store_release_int(&widgets->msg_queue_tail, tail);
         /* This plain notification owns its text in the same block. */
         free(m);
      }
      else
         CHECK(false, "a failed selection must be notified");
      loop->pending_disk_control_insert = 0;
   }
#endif
   disc_long_label = false;

   /* The disc index record takes the path from the core in place */
   disk->record_enabled = true;
   disc_ejected = true;
   index = 2;
   CHECK(command_event(CMD_EVENT_DISK_INDEX, &index)
         && disk->index_record.image_index == 2
         && string_is_equal(disk->index_record.image_path, "disc3.chd")
         && disk->index_record.modified,
         "a selection must record its index and path");
   disc_no_path = true;
   index = 0;
   CHECK(command_event(CMD_EVENT_DISK_INDEX, &index)
         && disk->index_record.image_index == 0
         && !*disk->index_record.image_path,
         "a disc without a path must clear the record");
   disc_no_path = false;
   loop->system.disk_control = saved;
}

/* The frontend keeps more than the config beside it. */
static bool nfc_quick_menu_has_row(void)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   enum rarch_core_type kept   = runloop_st->current_core_type;
   bool built;
   menu_rows_t *buf = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
   menu_displaylist_info_t info;
   size_t i;
   menu_entries_clear(buf);
   menu_displaylist_info_init(&info);
   info.list = buf;
   /* The Quick Menu has its rows only with a core that is not the
    * dummy one */
   runloop_st->current_core_type = CORE_TYPE_PLAIN;
   built = menu_displaylist_ctl(DISPLAYLIST_CONTENT_SETTINGS, &info,
         config_get_ptr());
   runloop_st->current_core_type = kept;
   if (!built)
      return false;
   for (i = 0; i < buf->size; i++)
      if (string_is_equal(buf->list[i].label, MENU_ENUM_LABEL_NFC_TAG_STR))
         return true;
   return false;
}

/* What the file browser does with the file picked for a path row */
static void nfc_pick(rarch_setting_t *s, const char *path)
{
   strlcpy(s->value.target.string, path, s->size);
   menu_setting_generic(s, 0, false);
}

/* The Quick Menu's NFC Tag row: there once the core has the reader, a
 * picked tag file is on the reader, Start takes it off, and a file that
 * is no tag leaves the reader and the row empty */
static void lane_nfc_tag(const char *dir)
{
   static uint8_t bytes[541];
   char tag_path[640];
   char bad_path[640];
   struct retro_nfc_interface nfc;
   struct retro_nfc_tag tag;
   menu_file_list_cbs_t cbs;
   config_file_t *conf     = NULL;
   settings_t *settings    = config_get_ptr();
   menu_rows_t *menu_stack = MENU_LIST_GET(
         menu_state_get_ptr()->entries.list, 0);
   rarch_setting_t *s      = menu_setting_find_enum(MENU_ENUM_LABEL_NFC_TAG);

   CHECK(s && s->type == ST_PATH, "nfc tag: no path row");
   CHECK(menu_setting_find_enum(MENU_ENUM_LABEL_NFC_TAG_DIRECTORY) != NULL,
         "nfc tag: no directory row");
   if (!s)
      return;

   snprintf(tag_path, sizeof(tag_path), "%s/tag.bin", dir);
   snprintf(bad_path, sizeof(bad_path), "%s/bad.bin", dir);
   memset(bytes, 0x5a, sizeof(bytes));
   if (     !filestream_write_file(tag_path, bytes, 540)
         || !filestream_write_file(bad_path, bytes, 541))
   {
      CHECK(0, "nfc tag: cannot write %s", dir);
      return;
   }

   CHECK(!nfc_quick_menu_has_row(), "nfc tag: row without a request");

   /* The core asks as cores do, through the environment callback */
   memset(&nfc, 0, sizeof(nfc));
   CHECK(!runloop_environment_cb(RETRO_ENVIRONMENT_GET_NFC_INTERFACE, NULL)
         && !runloop_environment_cb(RETRO_ENVIRONMENT_GET_NFC_INTERFACE, &nfc)
         && !nfc.get_tag && !nfc_quick_menu_has_row(),
         "nfc tag: an invalid request answered");
   nfc.interface_version = RETRO_NFC_INTERFACE_VERSION + 1;
   CHECK(runloop_environment_cb(RETRO_ENVIRONMENT_GET_NFC_INTERFACE, &nfc)
         && nfc.interface_version == RETRO_NFC_INTERFACE_VERSION
         && nfc.get_tag && nfc.commit, "nfc tag: refused");
   if (!nfc.get_tag)
      return;
   CHECK(nfc_quick_menu_has_row(), "nfc tag: no row after the request");

   nfc_pick(s, tag_path);
   memset(&tag, 0, sizeof(tag));
   CHECK(nfc.get_tag(&tag) && tag.size == 540, "nfc tag: not on the reader");
   CHECK(string_is_equal(settings->paths.path_nfc_tag, tag_path),
         "nfc tag: row shows \"%s\"", settings->paths.path_nfc_tag);

   menu_action_handle_setting(s, 0, MENU_ACTION_START, false);
   CHECK(!nfc.get_tag(&tag), "nfc tag: on the reader after Start");
   CHECK(!*settings->paths.path_nfc_tag, "nfc tag: row shows \"%s\" after Start",
         settings->paths.path_nfc_tag);

   /* A file picked in the row's browser, opened from the Quick Menu:
    * on the reader, and the Quick Menu is back on top */
   if (menu_stack)
   {
      size_t depth = menu_stack->size;
      memset(&cbs, 0, sizeof(cbs));
      menu_entries_append(menu_stack, "", MENU_ENUM_LABEL_CONTENT_SETTINGS_STR,
            MSG_UNKNOWN, MENU_SETTING_ACTION, 0, 0, NULL);
      menu_entries_append(menu_stack, dir, MENU_ENUM_LABEL_NFC_TAG_STR,
            MSG_UNKNOWN, FILE_TYPE_DIRECTORY, 0, 0, NULL);
      menu_cbs_init_bind_ok(&cbs, "tag.bin", "", FILE_TYPE_PLAIN, 0,
            MENU_ENUM_LABEL_NFC_TAG_STR, STRLEN_CONST("nfc_tag"));
      CHECK(cbs.action_ok
            && cbs.action_ok("tag.bin", "", FILE_TYPE_PLAIN, 0, 0) == 0,
            "nfc tag: the browser's file refused");
      CHECK(nfc.get_tag(&tag)
            && string_is_equal(settings->paths.path_nfc_tag, tag_path),
            "nfc tag: browser put \"%s\" on the reader",
            settings->paths.path_nfc_tag);
      CHECK(menu_stack->size == depth + 1 && string_is_equal(
               menu_stack->list[menu_stack->size - 1].label,
               MENU_ENUM_LABEL_CONTENT_SETTINGS_STR),
            "nfc tag: %u rows on the stack, \"%s\" on top",
            (unsigned)(menu_stack->size - depth),
            menu_stack->list[menu_stack->size - 1].label);
      while (menu_stack->size > depth)
         menu_entries_pop_stack(NULL, 0, false);
   }

   /* The directory is kept in the configuration, the tag is not */
   strlcpy(settings->paths.directory_nfc_tag, dir,
         sizeof(settings->paths.directory_nfc_tag));
   snprintf(bad_path, sizeof(bad_path), "%s/nfc.cfg", dir);
   CHECK(config_save_file(bad_path), "nfc tag: configuration not saved");
   if ((conf = config_file_new(bad_path)))
   {
      CHECK(config_get_entry(conf, "nfc_tag_directory") != NULL,
            "nfc tag: directory not saved");
      CHECK(!config_get_entry(conf, "nfc_tag"), "nfc tag: tag file saved");
      config_file_free(conf);
   }
   filestream_delete(bad_path);
   *settings->paths.directory_nfc_tag = '\0';
   snprintf(bad_path, sizeof(bad_path), "%s/bad.bin", dir);

   nfc_pick(s, bad_path);
   CHECK(!nfc.get_tag(&tag), "nfc tag: a file that is no tag on the reader");
   CHECK(!*settings->paths.path_nfc_tag, "nfc tag: row shows \"%s\" for no tag",
         settings->paths.path_nfc_tag);

#ifdef HAVE_NFC_LINUX
   /* The physical reader is used only once its row says so */
   {
      rarch_setting_t *hw = menu_setting_find_enum(
            MENU_ENUM_LABEL_NFC_HARDWARE_READER);
      CHECK(hw && !settings->bools.nfc_hardware_reader
            && !(nfc_reader_flags() & NFC_READER_FLAG_HARDWARE),
            "nfc tag: physical reader in use unasked");
      if (hw)
      {
         menu_action_handle_setting(hw, 0, MENU_ACTION_RIGHT, false);
         CHECK(settings->bools.nfc_hardware_reader
               && (nfc_reader_flags() & NFC_READER_FLAG_HARDWARE),
               "nfc tag: physical reader not started by its row");
         menu_action_handle_setting(hw, 0, MENU_ACTION_START, false);
         CHECK(!settings->bools.nfc_hardware_reader
               && !(nfc_reader_flags() & NFC_READER_FLAG_HARDWARE),
               "nfc tag: physical reader not stopped by its row");

         /* Set before the core asks: started by the request, and let go
          * with the core */
         nfc_reader_deinit();
         settings->bools.nfc_hardware_reader = true;
         CHECK(!(nfc_reader_flags() & NFC_READER_FLAG_HARDWARE),
               "nfc tag: physical reader in use with no core asking");
         nfc.interface_version = RETRO_NFC_INTERFACE_VERSION;
         CHECK(runloop_environment_cb(RETRO_ENVIRONMENT_GET_NFC_INTERFACE,
                  &nfc)
               && (nfc_reader_flags() & NFC_READER_FLAG_HARDWARE),
               "nfc tag: physical reader not started by the request");
         nfc_reader_deinit();
         CHECK(!(nfc_reader_flags() & NFC_READER_FLAG_HARDWARE),
               "nfc tag: physical reader kept past the core");
         settings->bools.nfc_hardware_reader = false;
         nfc.interface_version = RETRO_NFC_INTERFACE_VERSION;
         runloop_environment_cb(RETRO_ENVIRONMENT_GET_NFC_INTERFACE, &nfc);
      }
   }
#endif

   nfc_reader_deinit();
   CHECK(!nfc_quick_menu_has_row(), "nfc tag: row after the core left");
   filestream_delete(tag_path);
   filestream_delete(bad_path);
}

static void scratch_remove(const char *dir)
{
   size_t i;
   struct dir_listing *files = dir_paths_new(dir, NULL,
         false, true, false, false);

   for (i = 0; files && i < files->size; i++)
      filestream_delete(files->entries[i].name);
   if (files)
      dir_listing_free(files);
   rmdir(dir);
}

static unsigned decoder_mask;
static bool decoder_get_device(void *data, video_device_info_t *info)
{
   (void)data;
   memset(info, 0, sizeof(*info));
   info->api = VIDEO_DEVICE_VULKAN;
   info->decode_backends = decoder_mask;
   return true;
}

static void lane_hw_decoder_selection(void)
{
   video_driver_state_t *video = video_state_get_ptr();
   const video_poke_interface_t *saved = video->poke;
   video_poke_interface_t poke = *saved;
   rarch_setting_t *setting = menu_setting_find_enum(MENU_ENUM_LABEL_VIDEO_HW_DECODE);
   struct menu_state *menu = menu_state_get_ptr();
   menu_rows_t *list = MENU_LIST_GET_SELECTION(menu->entries.list, 0);
   menu_displaylist_info_t info;
   unsigned mask, backend, saved_value, expected, before;
   char key[24], text[64];
   CHECK(setting && VIDEO_HW_DECODE_OFF == 0 && VIDEO_HW_DECODE_AUTO == 1,
         "hardware decoder retains old config values");
   if (!setting) return;
   saved_value = setting_uint_get(setting);
   poke.get_device = decoder_get_device;
   for (mask = 0; mask < (1u << VIDEO_HW_DECODE_LAST); mask += 4)
   {
      decoder_mask = mask;
      video->poke = &poke;
      for (backend = 0; backend < VIDEO_HW_DECODE_LAST; backend++)
         CHECK(video_driver_hw_decode_offered(backend)
               == (backend <= VIDEO_HW_DECODE_AUTO || !!(mask & (1u << backend))),
               "decoder choices follow the active renderer capabilities");
      CHECK(!video_driver_hw_decode_offered(VIDEO_HW_DECODE_LAST),
            "unknown decoder is not offered");
      setting_uint_set(setting, VIDEO_HW_DECODE_AUTO);
      expected = 0;
      for (backend = 2; backend < VIDEO_HW_DECODE_LAST; backend++)
         if (mask & (1u << backend)) { expected = backend; break; }
      setting->actions->right(setting, 0, true);
      CHECK(setting_uint_get(setting) == expected, "right skips unavailable decoders");
      setting->actions->left(setting, 0, true);
      CHECK(setting_uint_get(setting) == VIDEO_HW_DECODE_AUTO, "left skips unavailable decoders");
      snprintf(key, sizeof(key), "%u", MENU_ENUM_LABEL_VIDEO_HW_DECODE);
      menu_displaylist_info_init(&info);
      info.path = strdup(key); info.list = list;
      CHECK(menu_displaylist_ctl(DISPLAYLIST_DROPDOWN_LIST_SPECIAL, &info, config_get_ptr()),
            "hardware decoder dropdown opens");
      expected = 2;
      for (backend = 2; backend < VIDEO_HW_DECODE_LAST; backend++)
         if (mask & (1u << backend)) expected++;
      CHECK(list->size == expected, "dropdown contains only available decoders, Auto and Off");
      CHECK(setting_uint_get(setting) == VIDEO_HW_DECODE_AUTO,
            "building decoder choices preserves the selection");
      free(info.path); menu_entries_clear(list);
   }
   decoder_mask = 1u << VIDEO_HW_DECODE_D3D11VA;
   video->poke = &poke;
   setting_uint_set(setting, VIDEO_HW_DECODE_AUTO);
   before = inits;
   menu_action_handle_setting(setting, 0, MENU_ACTION_RIGHT, false);
   CHECK(setting_uint_get(setting) == VIDEO_HW_DECODE_D3D11VA && inits == before + 1,
         "selecting a hardware decoder reinitialises video exactly once");
   setting->actions->repr(setting, text, sizeof(text));
   CHECK(!strcmp(text, "D3D11VA"), "decoder name is shown");
   setting_uint_set(setting, saved_value);
   video->poke = saved;
}

static void lane_media_statusbar_settings(void)
{
   settings_t *settings = config_get_ptr();
   unsigned saved = settings->uints.media_player_statusbars, mode;
   menu_rows_t list;
   CHECK(settings->bools.media_player_statusbars_windowed_hide,
         "windowed status bars default to hidden");
   for (mode = 0; mode < 3; mode++)
   {
      size_t parent, child;
      memset(&list, 0, sizeof(list));
      settings->uints.media_player_statusbars = mode;
      menu_displaylist_build_list(&list, settings,
            DISPLAYLIST_MEDIA_PLAYER_SETTINGS_LIST, false);
      parent = hdr_list_find(&list, MENU_ENUM_LABEL_MEDIA_PLAYER_STATUSBARS);
      child = hdr_list_find(&list, MENU_ENUM_LABEL_MEDIA_PLAYER_STATUSBARS_WINDOWED_HIDE);
      CHECK(parent < list.size, "status bars row is present");
      CHECK(mode ? child == list.size : child == parent + 1,
            "windowed status bars row is below Auto-hide only");
      menu_entries_clear(&list); free(list.list);
   }
   settings->uints.media_player_statusbars = saved;
}

/* Numeric options share only identical, unchecked bindings. */
static void lane_numeric_dropdown(void)
{
   menu_rows_t list = {0};
   menu_file_list_cbs_t *first, *selected, *last;
   unsigned i;
   for (i = 0; i < 6; i++)
      if (!menu_entries_append_option(&list, "value", "1",
               MENU_SETTING_DROPDOWN_SETTING_UINT_ITEM, i, i, i == 2))
         break;

   CHECK(list.size == 6, "append numeric options");
   if (list.size == 6)
   {
      first    = (menu_file_list_cbs_t*)list.list[0].actiondata;
      selected = (menu_file_list_cbs_t*)list.list[2].actiondata;
      last     = (menu_file_list_cbs_t*)list.list[5].actiondata;
      CHECK(first && first == list.list[1].actiondata,
            "matching options share callbacks");
      CHECK(!menu_setting_find_enum(MENU_ENUM_LABEL_NO_ITEMS) &&
            first && !first->setting && selected && !selected->setting,
            "the option placeholder has no backing setting");
      CHECK(selected && selected != first && selected != last,
            "checked option has private callbacks");
      if (selected)
         selected->checked = true;
      CHECK(first && last && !first->checked && !last->checked,
            "checkmark stays on the selected option");
      CHECK(last && last == list.list[3].actiondata && last->shared_binding,
            "sharing resumes after the checked option");
      menu_rows_free_actiondata(&list, 4);
      menu_rows_free_actiondata(&list, 3);
      if (last && last->shared_binding)
         CHECK(last->data.binding_refs == 1 && last->action_ok,
               "last reference survives out-of-order release");
   }
   menu_rows_deinitialize(&list);
}

static void lane_string_dropdown(void)
{
   rarch_setting_t *s = menu_setting_find_enum(MENU_ENUM_LABEL_VIDEO_ROTATION);
   CHECK(s, "string dropdown fixture");
   if (s)
   {
      rarch_setting_t saved = *s;
      setting_actions_t actions = {0};
      struct menu_state *menu = menu_state_get_ptr();
      size_t previous = menu->selection_ptr;
      menu_rows_t list = {0};
      menu_displaylist_info_t info;
      char value[] = "two";
      char key[24];
      unsigned i;

      s->actions = &actions;
      s->type = ST_STRING_OPTIONS;
      s->flags = 0;
      s->size = sizeof(value);
      s->value.target.string = value;
      s->aux.values = "one|two|two|end";
      snprintf(key, sizeof(key), "%u", (unsigned)s->enum_idx);
      menu_displaylist_info_init(&info);
      info.list = &list;
      info.path = key;
      for (i = 0; i < 2; i++)
      {
         menu_displaylist_ctl(i ? DISPLAYLIST_DROPDOWN_LIST_SPECIAL
               : DISPLAYLIST_DROPDOWN_LIST, &info, config_get_ptr());
         CHECK(list.size == 4 && menu->selection_ptr == 1,
               "first duplicate option is selected");
         if (list.size == 4)
         {
            menu_file_list_cbs_t *selected = (menu_file_list_cbs_t*)list.list[1].actiondata;
            menu_file_list_cbs_t *other = (menu_file_list_cbs_t*)list.list[2].actiondata;
            CHECK(selected && selected->checked && !selected->shared_binding,
                  "first match has private callbacks");
            CHECK(other && !other->checked && other == list.list[3].actiondata,
                  "later match shares unchecked callbacks");
         }
      }
      *s = saved;
      menu->selection_ptr = previous;
      menu_rows_deinitialize(&list);
   }
}

#ifdef HAVE_LIBRETRODB
static void lane_manual_scan_names(const char *dir)
{
   static const char *files[] = {"Zoo.rdb", "Alpha.extra.rdb", "Ignore.txt"};
   settings_t *settings = config_get_ptr();
   char saved[sizeof(settings->paths.path_content_database)];
   char path[640];
   size_t selection = menu_state_get_ptr()->selection_ptr;
   menu_rows_t list = {0};
   unsigned i;
   strlcpy(saved, settings->paths.path_content_database, sizeof(saved));
   strlcpy(settings->paths.path_content_database, dir,
         sizeof(settings->paths.path_content_database));
   for (i = 0; i < ARRAY_SIZE(files); i++)
   {
      FILE *fp;
      snprintf(path, sizeof(path), "%s/%s", dir, files[i]);
      fp = fopen(path, "wb");
      CHECK(fp, "create manual scan fixture %s", path);
      if (fp)
         fclose(fp);
   }
   for (i = 0; i < 2; i++)
   {
      unsigned fixed = i ? 3 : 2;
      menu_displaylist_build_list(&list, settings, i
            ? DISPLAYLIST_DROPDOWN_LIST_MANUAL_CONTENT_SCAN_SYSTEM_NAME
            : DISPLAYLIST_DROPDOWN_LIST_SCAN_DB_SELECT, false);
      CHECK(list.size == fixed + 2, "manual scan choice count");
      if (list.size == fixed + 2)
      {
         CHECK(string_is_equal(list.list[fixed].path, "Alpha.extra") &&
               string_is_equal(list.list[fixed + 1].path, "Zoo"),
               "manual scan choices preserve order and remove the final extension");
         CHECK(menu_string_store_has(list.strings, list.list[fixed].path) &&
               menu_string_store_has(list.strings, list.list[fixed + 1].path),
               "manual scan choices live in the menu string store");
      }
   }
   menu_rows_deinitialize(&list);
   menu_state_get_ptr()->selection_ptr = selection;
   strlcpy(settings->paths.path_content_database, saved,
         sizeof(settings->paths.path_content_database));
   for (i = 0; i < ARRAY_SIZE(files); i++)
   {
      snprintf(path, sizeof(path), "%s/%s", dir, files[i]);
      remove(path);
   }
}
#endif

static void lane_core_option_dropdown(void)
{
   runloop_state_t *runloop = runloop_state_get_ptr();
   core_option_manager_t *saved = runloop->core_options;
   struct menu_state *menu = menu_state_get_ptr();
   size_t previous = menu->selection_ptr;
   core_option_manager_t manager = {0};
   struct core_option option = {0};
   struct retro_core_option_value elems[6] = {0};
   uint32_t hashes[] = {7, 7, 3, 7, 7, 6};
   char *labels[] = {"", "Other", "Third", "First match", "Duplicate", "Last"};
   char *data[] = {"same", "other", "third", "same", "same", "last"};
   menu_rows_t list = {0};
   menu_displaylist_info_t info;
   unsigned i;

   for (i = 0; i < sizeof(elems) / sizeof(elems[0]); i++)
   {
      elems[i].value = data[i];
      elems[i].label = labels[i];
   }
   option.vals = elems;
   option.num_values = ARRAY_SIZE(elems);
   option.val_hashes = hashes;
   option.index = 4;
   manager.opts = &option;
   manager.size = 1;
   runloop->core_options = &manager;

   menu_displaylist_info_init(&info);
   info.list = &list;
   info.path = "core_option_0";
   menu_displaylist_ctl(DISPLAYLIST_DROPDOWN_LIST, &info, config_get_ptr());
   runloop->core_options = saved;
   CHECK(list.size == 5 && menu->selection_ptr == 2,
         "skip empty labels and select the first visible matching value");
   if (list.size == 5)
   {
      for (i = 0; i < list.size; i++)
      {
         menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)list.list[i].actiondata;
         CHECK(list.list[i].directory_ptr == i + 1 && cbs && cbs->checked == (i == 2),
               "preserve core option IDs and isolate the checkmark");
      }
      CHECK(list.list[0].actiondata == list.list[1].actiondata &&
            list.list[3].actiondata == list.list[4].actiondata,
            "unchecked core options share matching bindings");
   }
   menu->selection_ptr = previous;
   menu_rows_deinitialize(&list);
}

static bool core_option_highlighted(menu_rows_t *list)
{
   struct menu_row_view entry;
   MENU_ENTRY_INITIALIZE(entry);
   entry.flags |= MENU_ENTRY_FLAG_BASELINE_ENABLED;
   menu_entry_get_draw(&entry, 0, list);
   return (entry.flags & MENU_ENTRY_FLAG_BASELINE_DIFFERS) != 0;
}

static void lane_core_option_highlight(void)
{
   settings_t *settings = config_get_ptr();
   runloop_state_t *runloop = runloop_state_get_ptr();
   core_option_manager_t *saved = runloop->core_options;
   int source = settings->ints.menu_changed_setting_source;
   unsigned color = settings->uints.menu_changed_setting_color;
   core_option_manager_t manager = {0};
   struct core_option option = {0};
   struct retro_core_option_value elems[2] = {{"disabled", NULL}, {"enabled", NULL}};
   menu_rows_t list = {0};

   option.vals = elems;
   option.num_values = ARRAY_SIZE(elems);
   option.default_index = 1;
   option.index = 1;
   manager.opts = &option;
   manager.size = 1;
   runloop->core_options = &manager;
   settings->ints.menu_changed_setting_source = MENU_CHANGED_SETTING_SOURCE_DEFAULT;
   settings->uints.menu_changed_setting_color = MENU_CHANGED_SETTING_COLOR_AUTO;
   menu_entries_append(&list, "Option", "", MENU_ENUM_LABEL_CORE_OPTION_ENTRY,
         MENU_SETTINGS_CORE_OPTION_START, 0, 0, NULL);

   CHECK(!core_option_highlighted(&list), "core option at its default is not highlighted");
   option.index = 0;
   CHECK(core_option_highlighted(&list), "core option off its default is highlighted");
   settings->uints.menu_changed_setting_color = MENU_CHANGED_SETTING_COLOR_OFF;
   CHECK(!core_option_highlighted(&list), "highlight color off");
   settings->uints.menu_changed_setting_color = MENU_CHANGED_SETTING_COLOR_AUTO;
   settings->ints.menu_changed_setting_source = MENU_CHANGED_SETTING_SOURCE_CONFIG;
   CHECK(!core_option_highlighted(&list), "core option as saved is not highlighted");
   option.index = 1;
   CHECK(core_option_highlighted(&list), "core option off its saved value is highlighted");

   settings->ints.menu_changed_setting_source = source;
   settings->uints.menu_changed_setting_color = color;
   runloop->core_options = saved;
   menu_rows_deinitialize(&list);
}

/* The saved value follows the options file in use through saves and
 * overrides. */
static void lane_core_option_saved(const char *dir)
{
   static struct retro_core_option_v2_definition defs[] = {
      {"alpha", "Alpha", NULL, NULL, NULL, NULL,
         {{"a", NULL}, {"b", NULL}, {"c", NULL}, {NULL, NULL}}, "a"},
      {"beta", "Beta", NULL, NULL, NULL, NULL,
         {{"a", NULL}, {"b", NULL}, {NULL, NULL}}, "a"},
      {NULL, NULL, NULL, NULL, NULL, NULL, {{NULL, NULL}}, NULL}
   };
   static char conf[PATH_MAX_LENGTH], saved_dir[PATH_MAX_LENGTH];
   struct retro_core_options_v2 options = {NULL, NULL};
   settings_t *settings = config_get_ptr();
   runloop_state_t *runloop = runloop_state_get_ptr();
   core_option_manager_t *saved = runloop->core_options, *opt;
   const char *saved_name = runloop->system.info.library_name;
   const char *base = path_get(RARCH_PATH_BASENAME);
   char *saved_base = strdup(base ? base : "");
   uint32_t flags = runloop->flags;
   int source = settings->ints.menu_changed_setting_source;
   unsigned color = settings->uints.menu_changed_setting_color;
   bool global = settings->bools.global_core_options;
   menu_rows_t list = {0};

   options.definitions = defs;
   strlcpy(saved_dir, settings->paths.directory_menu_config, sizeof(saved_dir));
   strlcpy(settings->paths.directory_menu_config, dir,
         sizeof(settings->paths.directory_menu_config));
   settings->bools.global_core_options = false;
   settings->ints.menu_changed_setting_source = MENU_CHANGED_SETTING_SOURCE_CONFIG;
   settings->uints.menu_changed_setting_color = MENU_CHANGED_SETTING_COLOR_AUTO;
   runloop->system.info.library_name = "saved_core";
   runloop->flags &= ~(RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE | RUNLOOP_FLAG_FOLDER_OPTIONS_ACTIVE);
   path_set(RARCH_PATH_BASENAME, "/games/title");
   path_clear(RARCH_PATH_CORE_OPTIONS);
   fill_pathname_join_special(conf, dir, "saved_core", sizeof(conf));
   path_mkdir(conf);
   fill_pathname_join_special(conf, conf, "saved_core.opt", sizeof(conf));
   filestream_write_file(conf, "alpha = \"b\"\n", 12);

   opt = core_option_manager_new(conf, NULL, &options, false);
   CHECK(opt != NULL, "saved options manager");
   if (opt)
   {
      runloop->core_options = opt;
      menu_entries_append(&list, "Alpha", "", MENU_ENUM_LABEL_CORE_OPTION_ENTRY,
            MENU_SETTINGS_CORE_OPTION_START, 0, 0, NULL);
      CHECK(!core_option_highlighted(&list), "a loaded value is the saved one");
      core_option_manager_set_val(opt, 0, 2, false);
      CHECK(core_option_highlighted(&list), "an unsaved change is highlighted");

      core_options_flush();
      CHECK(!core_option_highlighted(&list), "saving to disk ends the highlight");

      core_option_manager_set_val(opt, 0, 0, false);
      core_option_manager_set_val(opt, 1, 1, false);
      CHECK(core_options_create_override(true), "game override created");
      CHECK(!core_option_highlighted(&list), "a new override holds the current value");

      /* The core's file has no beta once rewritten here */
      filestream_write_file(conf, "alpha = \"b\"\n", 12);
      core_option_manager_set_val(opt, 0, 2, false);
      CHECK(core_options_remove_override(true), "game override removed");
      CHECK(opt->opts[0].index == 1 && !core_option_highlighted(&list),
            "removing an override returns to the parent file");
      CHECK(opt->opts[1].index == 1 && opt->opts[1].saved_index == 0,
            "an option the parent file lacks is saved as its default");

      filestream_delete(conf);
      CHECK(core_options_create_override(true) && core_options_remove_override(true),
            "override over no parent file");
      CHECK(core_option_highlighted(&list), "without a file the defaults are saved");
      menu_rows_deinitialize(&list);
      core_option_manager_free(opt);
   }

   runloop->core_options = saved;
   runloop->system.info.library_name = saved_name;
   runloop->flags = flags;
   path_set(RARCH_PATH_BASENAME, saved_base ? saved_base : "");
   free(saved_base);
   path_clear(RARCH_PATH_CORE_OPTIONS);
   strlcpy(settings->paths.directory_menu_config, saved_dir,
         sizeof(settings->paths.directory_menu_config));
   settings->bools.global_core_options = global;
   settings->ints.menu_changed_setting_source = source;
   settings->uints.menu_changed_setting_color = color;
}

/* A row outliving a shorter option set names no option. The slot past
 * the end is one the row would show as a changed switch. */
static void lane_core_option_stale(void)
{
   struct menu_row_view entry;
   settings_t *settings = config_get_ptr();
   runloop_state_t *runloop = runloop_state_get_ptr();
   core_option_manager_t *saved = runloop->core_options;
   int source = settings->ints.menu_changed_setting_source;
   unsigned color = settings->uints.menu_changed_setting_color;
   core_option_manager_t manager = {0};
   struct core_option options[2] = {{0}};
   struct retro_core_option_value elems[2] = {{"disabled", "OFF"}, {"enabled", "ON"}};
   menu_rows_t list = {0};

   options[1].vals = elems;
   options[1].num_values = ARRAY_SIZE(elems);
   options[1].index = 1;
   manager.opts = options;
   manager.size = 1;
   runloop->core_options = &manager;
   settings->ints.menu_changed_setting_source = MENU_CHANGED_SETTING_SOURCE_DEFAULT;
   settings->uints.menu_changed_setting_color = MENU_CHANGED_SETTING_COLOR_AUTO;
   menu_entries_append(&list, "Option", "", MENU_ENUM_LABEL_CORE_OPTION_ENTRY,
         MENU_SETTINGS_CORE_OPTION_START + 1, 0, 0, NULL);

   MENU_ENTRY_INITIALIZE(entry);
   entry.flags |= MENU_ENTRY_FLAG_BASELINE_ENABLED;
   menu_entry_get_draw(&entry, 0, &list);
   CHECK(entry.setting_type != ST_BOOL
         && !(entry.flags & MENU_ENTRY_FLAG_BASELINE_DIFFERS),
         "a row past the option set reads no option");

   settings->ints.menu_changed_setting_source = source;
   settings->uints.menu_changed_setting_color = color;
   runloop->core_options = saved;
   menu_rows_deinitialize(&list);
}

/* Draws borrow the option's own strings and match the copies that the
 * layout measures. Text a copy would truncate is not lent. */
static void lane_core_option_borrow(void)
{
   static char draw_help[MENU_LABEL_MAX_LENGTH], copy_help[MENU_LABEL_MAX_LENGTH];
   static char long_help[MENU_LABEL_MAX_LENGTH + 64];
   static char long_text[NAME_MAX_LENGTH + 64];
   char draw_value[NAME_MAX_LENGTH], copy_value[NAME_MAX_LENGTH];
   char draw_path[NAME_MAX_LENGTH], copy_path[NAME_MAX_LENGTH];
   char info[] = "Help", categorized[] = "Category help";
   struct menu_row_view draw, copy;
   runloop_state_t *runloop = runloop_state_get_ptr();
   core_option_manager_t *saved = runloop->core_options;
   core_option_manager_t manager = {0};
   struct core_option option = {0};
   struct retro_core_option_value elems[2] = {{"disabled", "OFF"}, {"enabled", "ON"}};
   unsigned i;

   memset(long_help, 'h', sizeof(long_help) - 1);
   memset(long_text, 't', sizeof(long_text) - 1);
   option.vals = elems;
   option.num_values = ARRAY_SIZE(elems);
   option.index = 1;
   manager.opts = &option;
   manager.size = 1;
   runloop->core_options = &manager;

   /* 0: legacy help, 1: category help, 2: long help, 3: long value,
    * 4: long name */
   for (i = 0; i < 5; i++)
   {
      const char *path;
      menu_rows_t list = {0};
      option.info = i == 2 ? long_help : info;
      option.info_categorized = i == 1 ? categorized : NULL;
      elems[1].label = i == 3 ? long_text : "ON";
      menu_entries_append(&list, i == 4 ? long_text : "Option", "",
            MENU_ENUM_LABEL_CORE_OPTION_ENTRY,
            MENU_SETTINGS_CORE_OPTION_START, 0, 0, NULL);

      MENU_ENTRY_INITIALIZE(draw);
      draw.path_buffer = draw_path;
      draw.value_buffer = draw_value;
      draw.sublabel_buffer = draw_help;
      draw.flags |= MENU_ENTRY_FLAG_PATH_ENABLED | MENU_ENTRY_FLAG_VALUE_ENABLED;
      copy = draw;
      copy.path_buffer = copy_path;
      copy.value_buffer = copy_value;
      copy.sublabel_buffer = copy_help;
      path = menu_entry_get_draw(&draw, 0, &list);
      menu_entry_get(&copy, 0, 0, &list, true);

      CHECK(string_is_equal(path, copy.path)
            && string_is_equal(draw.value, copy.value)
            && string_is_equal(draw.sublabel, copy.sublabel)
            && draw.spacing == copy.spacing && draw.setting_type == copy.setting_type,
            "core option draw and copy agree");
      CHECK(copy.path == copy_path && copy.value == copy_value
            && copy.sublabel == copy_help, "core option snapshots own their text");
      CHECK((path == list.list[0].path) == (i < 3), "core option name lend");
      CHECK((draw.value == elems[1].label) == (i < 3), "core option value lend");
      CHECK((draw.sublabel == (i == 1 ? categorized : option.info)) == (i != 2),
            "core option help lend");
      menu_rows_deinitialize(&list);
   }
   runloop->core_options = saved;
}

static void lane_setting_meter(void)
{
   struct menu_row_view entry = {0};
   rarch_setting_t *s = menu_setting_find_enum(MENU_ENUM_LABEL_INPUT_ANALOG_DEADZONE);
   CHECK(s && s->type == ST_FLOAT && s->value.target.fraction, "deadzone fixture");
   if (s && s->type == ST_FLOAT && s->value.target.fraction)
   {
      float saved = *s->value.target.fraction;
      entry.setting_type = ST_FLOAT;
      entry.enum_idx = MENU_ENUM_LABEL_INPUT_ANALOG_DEADZONE;
      *s->value.target.fraction = 0.0f;
      CHECK(menu_setting_meter_fraction(&entry) == 0.0f, "empty meter");
      *s->value.target.fraction = 0.5f;
      CHECK(menu_setting_meter_fraction(&entry) == 0.5f, "half meter");
      *s->value.target.fraction = 1.0f;
      CHECK(menu_setting_meter_fraction(&entry) == 1.0f, "full meter");
      *s->value.target.fraction = -1.0f;
      CHECK(menu_setting_meter_fraction(&entry) < 0.0f, "invalid meter suppressed");
      *s->value.target.fraction = saved;
      entry.enum_idx = MENU_ENUM_LABEL_VIDEO_ASPECT_RATIO;
      CHECK(menu_setting_meter_fraction(&entry) < 0.0f, "ignore unrelated floats");
   }
}

static void lane_settings_search(void)
{
   settings_t *settings = config_get_ptr();
   menu_search_terms_t terms = {0};
   menu_rows_t list = {0};
   unsigned users = settings->uints.input_max_users;
   bool show_video = settings->bools.settings_show_video;
   bool show_audio = settings->bools.settings_show_audio;
   size_t i;
   terms.size = 1;
   settings->bools.settings_show_video = true;
   settings->bools.settings_show_audio = true;
   menu_search_set_term(&terms, 0, "audio latency");
   menu_settings_search_build(&list, settings, &terms);
   {
      size_t hits = 0;
      for (i = 0; i < list.size; i++)
      {
         const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)
               list.list[i].actiondata;
         if (cbs && cbs->enum_idx == MENU_ENUM_LABEL_AUDIO_LATENCY)
            hits++;
      }
      CHECK(hits == 1,
            "audio latency appears once across Output and Latency");
   }
   menu_rows_deinitialize(&list);
   menu_search_set_term(&terms, 0, "scaling pixel edges");
   menu_settings_search_build(&list, settings, &terms);
   i = hdr_list_find(&list, MENU_ENUM_LABEL_VIDEO_SMOOTH);
   CHECK(i < list.size && list.list[i].alt &&
         strstr(list.list[i].alt, "Video / Scaling"),
         "match category and static help, keep the full breadcrumb");
   menu_rows_deinitialize(&list);
   settings->uints.input_max_users = 2;
   menu_search_set_term(&terms, 0, "hotkeys");
   menu_settings_search_build(&list, settings, &terms);
   CHECK(list.size > 1 && list.strings,
         "multiple search results share string storage");
   CHECK(hdr_list_find(&list, MENU_ENUM_LABEL_INPUT_HOTKEY_BLOCK_DELAY) < list.size,
         "hotkey controls are searchable");
   for (i = 0; i < list.size; i++)
   {
      const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)
            list.list[i].actiondata;
      if (cbs && cbs->setting && cbs->setting->type == ST_BIND && cbs->action_select)
         break;
   }
   CHECK(i < list.size, "hotkey bindings retain the select callback");
   if (i < list.size)
   {
      const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)list.list[i].actiondata;
      unsigned id = cbs->setting->detail.bind_type - MENU_SETTINGS_BIND_BEGIN;
      struct retro_keybind *bind = input_config_bind_edit(cbs->setting->index_offset, id);
      struct retro_keybind saved = *bind;
      char entry_value_text[NAME_MAX_LENGTH];
      struct menu_row_view entry;
      bind->joykey = 16;
      RETRO_KEYBIND_SET_KEY(bind, RETROK_F1);
      MENU_ENTRY_INITIALIZE(entry);
      entry.value_buffer = entry_value_text;
      entry.flags |= MENU_ENTRY_FLAG_VALUE_ENABLED;
      menu_entry_get_draw(&entry, i, &list);
      CHECK(entry.bind_key == MENU_SYMBOL_KEY_F1 && strstr(entry.value, "16")
            && !strstr(entry.value, "f1"), "mixed binding keeps button 16 beside F1: %s", entry.value);
      menu_entry_get(&entry, 0, i, &list, true);
      CHECK(!entry.bind_key && strstr(entry.value, "f1"), "text consumers still get the key name");
      {
         static const unsigned buttons[] = {
            RETRO_DEVICE_ID_MOUSE_LEFT, RETRO_DEVICE_ID_MOUSE_RIGHT,
            RETRO_DEVICE_ID_MOUSE_MIDDLE, RETRO_DEVICE_ID_MOUSE_BUTTON_4,
            RETRO_DEVICE_ID_MOUSE_BUTTON_5
         };
         unsigned n;
         RETRO_KEYBIND_SET_KEY(bind, RETROK_ESCAPE);
         for (n = 0; n < ARRAY_SIZE(buttons); n++)
         {
            RETRO_KEYBIND_SET_MBUTTON(bind, buttons[n]);
            menu_entry_get_draw(&entry, i, &list);
            CHECK(entry.bind_key == (((MENU_SYMBOL_MOUSE_1 + n) << 8) | MENU_SYMBOL_KEY_ESC)
                  && strstr(entry.value, "16") && !strstr(entry.value, "Mouse"),
                  "pad, mouse and keyboard survive a mixed binding");
         }
         menu_entry_get(&entry, 0, i, &list, true);
         CHECK(!entry.bind_key && strstr(entry.value,
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_MOUSE_BUTTON5)),
               "text consumers still get mouse names");
      }
      RETRO_KEYBIND_SET_KEY(bind, RETROK_UNKNOWN);
      menu_entry_get_draw(&entry, i, &list);
      CHECK(entry.bind_key == (MENU_SYMBOL_MOUSE_5 << 8) && strstr(entry.value, "16"),
            "clearing a key keeps mouse and pad bindings");
      RETRO_KEYBIND_SET_MBUTTON(bind, RETRO_KEYBIND_MBUTTON_NONE);
      menu_entry_get_draw(&entry, i, &list);
      CHECK(!entry.bind_key && strstr(entry.value, "16"), "clearing the mouse keeps the pad binding");
      *bind = saved;
   }
   menu_rows_deinitialize(&list);
   terms.size = 2;
   menu_search_set_term(&terms, 0, "  port   1 ");
   menu_search_set_term(&terms, 1, " controls  ");
   menu_settings_search_build(&list, settings, &terms);
   for (i = 0; i < list.size; i++)
   {
      const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)
            list.list[i].actiondata;
      if (cbs && cbs->setting && cbs->setting->type == ST_BIND &&
            cbs->setting->index_offset == 0 && cbs->action_select)
         break;
   }
   CHECK(i < list.size, "player one bindings resolve to the correct port");
   if (i < list.size)
   {
      const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)list.list[i].actiondata;
      unsigned id = cbs->setting->detail.bind_type - MENU_SETTINGS_BIND_BEGIN;
      struct retro_keybind *bind = input_config_bind_edit(0, id);
      struct retro_keybind saved = *bind;
      char entry_value_text[NAME_MAX_LENGTH];
      struct menu_row_view entry;
      RETRO_KEYBIND_SET_KEY(bind, RETROK_h);
      MENU_ENTRY_INITIALIZE(entry);
      entry.value_buffer = entry_value_text;
      entry.flags |= MENU_ENTRY_FLAG_VALUE_ENABLED;
      menu_entry_get_draw(&entry, i, &list);
      CHECK(entry.bind_key == MENU_SYMBOL_KEY_A + 7, "player one bind draws a keyboard H");
      {
         unsigned j, pad = settings->uints.input_joypad_index[0];
         struct retro_keybind *profile = input_autoconf_bind_edit(0, 0);
         struct retro_keybind backup[RARCH_ANALOG_BIND_LIST_END];
         settings->uints.input_joypad_index[0] = 0;
         memcpy(backup, profile, sizeof(backup));
         for (j = 0; j < RARCH_ANALOG_BIND_LIST_END; j++)
         {
            profile[j].joykey  = NO_BTN;
            profile[j].joyaxis = AXIS_NONE;
         }
         bind->joykey  = NO_BTN;
         bind->joyaxis = AXIS_NEG(0);
         profile[RARCH_ANALOG_RIGHT_Y_PLUS].joyaxis = AXIS_NEG(0);
         menu_entry_get_draw(&entry, i, &list);
         CHECK((entry.bind_key >> 16) == MENU_SYMBOL_AXIS_R_DOWN
               && (entry.bind_key & 255) == MENU_SYMBOL_KEY_A + 7
               && strstr(entry.value, "-0"), "inverted physical stick keeps sign and key");
         profile[RARCH_ANALOG_LEFT_X_MINUS].joyaxis = AXIS_NEG(0);
         menu_entry_get_draw(&entry, i, &list);
         CHECK((entry.bind_key >> 16) == MENU_SYMBOL_AXIS_GENERIC,
               "ambiguous axis has no guessed direction");
         bind->joyaxis = AXIS_POS(4);
         profile[RETRO_DEVICE_ID_JOYPAD_L2].joyaxis = AXIS_POS(4);
         menu_entry_get_draw(&entry, i, &list);
         CHECK((entry.bind_key >> 16) == MENU_SYMBOL_AXIS_L2, "physical left trigger");
         bind->joykey = 16;
         menu_entry_get_draw(&entry, i, &list);
         CHECK(!(entry.bind_key >> 16), "explicit button takes precedence");
         bind->joykey  = NO_BTN;
         bind->joyaxis = AXIS_NONE;
         profile[id].joyaxis = profile[RARCH_ANALOG_LEFT_Y_MINUS].joyaxis = AXIS_NEG(1);
         menu_entry_get_draw(&entry, i, &list);
         CHECK((entry.bind_key >> 16) == MENU_SYMBOL_AXIS_L_UP
               && strstr(entry.value, "-1 (Auto)"), "automatic axis retains its source");
         memcpy(profile, backup, sizeof(backup));
         settings->uints.input_joypad_index[0] = pad;
      }
      *bind = saved;
   }
   menu_rows_deinitialize(&list);
   terms.size = 1;
   menu_search_set_term(&terms, 0, "port 2 controls");
   menu_settings_search_build(&list, settings, &terms);
   {
      size_t binds = 0;
      for (i = 0; i < list.size; i++)
      {
         const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)
               list.list[i].actiondata;
         if (cbs && cbs->setting && cbs->setting->type == ST_BIND)
         {
            CHECK(cbs->setting->index_offset == 1, "port two search isolates bindings: %s %s", list.list[i].alt, cbs->setting->name);
            binds++;
         }
      }
      CHECK(binds > 0, "player two bindings are present");
   }
   settings->uints.input_max_users = users;
   menu_rows_deinitialize(&list);
   menu_search_set_term(&terms, 0, "video_smooth");
   menu_settings_search_build(&list, settings, &terms);
   i = hdr_list_find(&list, MENU_ENUM_LABEL_VIDEO_SMOOTH);
   CHECK(i < list.size, "find nested setting by config key");
   if (i < list.size)
   {
      menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)list.list[i].actiondata;
      rarch_setting_t *s = menu_setting_find_enum(MENU_ENUM_LABEL_VIDEO_SMOOTH);
      struct menu_state *menu = menu_state_get_ptr();
      menu_rows_t *stack = MENU_LIST_GET(menu->entries.list, 0);
      CHECK(cbs->setting == s && cbs->action_select, "search keeps setting callbacks");
      {
         char row_path_text[NAME_MAX_LENGTH];
         char row_value_text[NAME_MAX_LENGTH];
         struct menu_row_view row;
         char help[MENU_LABEL_MAX_LENGTH];
         const char *name;
         MENU_ENTRY_INITIALIZE(row);
         row.path_buffer = row_path_text;
         row.value_buffer = row_value_text;
         row.flags = MENU_ENTRY_FLAG_PATH_ENABLED | MENU_ENTRY_FLAG_VALUE_ENABLED;
         row.sublabel_buffer = help;
         name = menu_entry_get_draw(&row, i, &list);
         CHECK(name == msg_hash_to_str(s->enum_value_idx) && !row.path[0],
               "draw borrows the translated setting name");
         CHECK(row.sublabel == msg_hash_to_str(MENU_ENUM_SUBLABEL_VIDEO_SMOOTH)
               && !help[0], "draw borrows static help without filling scratch");
         menu_entry_get(&row, 0, i, &list, true);
         CHECK(row.sublabel == help && string_is_equal(help,
               msg_hash_to_str(MENU_ENUM_SUBLABEL_VIDEO_SMOOTH)),
               "snapshot writes static help to caller storage");
         CHECK(string_is_equal(row.path, name),
               "snapshot owns the same translated setting name");
      }
      if (menu_entries_append(stack, "Settings", "settings", MSG_UNKNOWN,
               MENU_SETTING_ACTION, 0, 0, NULL))
      {
         struct menu_row_view entry = {0};
         char sublabel_text[MENU_LABEL_MAX_LENGTH];
         menu_file_list_cbs_t *frame = (menu_file_list_cbs_t*)
               stack->list[stack->size - 1].actiondata;
         terms.settings_scope = true;
         frame->data.search = &terms;
         {
            menu_displaylist_info_t info;
            menu_rows_t results = {0};
            menu_displaylist_info_init(&info);
            info.list = &results;
            info.path = strdup("1");
            menu_displaylist_ctl(DISPLAYLIST_USER_BINDS_LIST, &info, settings);
            CHECK(hdr_list_find(&results, MENU_ENUM_LABEL_VIDEO_SMOOTH) < results.size,
                  "search from Port Controls reaches video settings");
            frame->data.search = NULL;
            menu_displaylist_ctl(DISPLAYLIST_USER_BINDS_LIST, &info, settings);
            CHECK(results.size && hdr_list_find(&results, MENU_ENUM_LABEL_VIDEO_SMOOTH)
                  == results.size, "leaving search restores the port list");
            frame->data.search = &terms;
            menu_displaylist_info_free(&info);
            menu_rows_deinitialize(&results);
         }
         menu_entries_get_title(sublabel_text, sizeof(sublabel_text));
         CHECK(strstr(sublabel_text, "Settings > video_smooth"),
               "results title shows the active global query");
         entry.flags = 0;
         entry.sublabel_buffer = sublabel_text;
         menu_entry_get(&entry, 0, i, &list, true);
         CHECK(strstr(entry.sublabel, "Video / Scaling") &&
               strstr(entry.sublabel, "pixel edges"), "breadcrumb preserves help");
         frame->data.search = NULL;
         menu_rows_pop(stack, NULL);
      }
      else
         CHECK(false, "create a search frame");
      if (s && s == cbs->setting)
      {
         bool before = *s->value.target.boolean;
         menu_action_handle_setting(cbs->setting, 0, MENU_ACTION_OK, false);
         CHECK(*s->value.target.boolean != before, "edit from search");
         menu_action_handle_setting(cbs->setting, 0, MENU_ACTION_OK, false);
      }
   }
   menu_rows_deinitialize(&list);
   settings->bools.settings_show_video = false;
   menu_settings_search_build(&list, settings, &terms);
   CHECK(hdr_list_find(&list, MENU_ENUM_LABEL_NO_SETTINGS_FOUND) == 0,
         "hidden Video category excluded");
   menu_rows_deinitialize(&list);
   settings->bools.settings_show_video = show_video;
   settings->bools.settings_show_audio = show_audio;
}

/* The caller-owned driver list must match the allocating API, including
 * its NULL / empty distinction, with no writes beyond the supplied span. */
static void lane_driver_options_buffer(void)
{
   static const enum driver_option_type types[] = {
      STRING_LIST_MENU_DRIVERS, STRING_LIST_CAMERA_DRIVERS,
      STRING_LIST_LOCATION_DRIVERS, STRING_LIST_AUDIO_DRIVERS,
#ifdef HAVE_BLUETOOTH
      STRING_LIST_BLUETOOTH_DRIVERS,
#endif
#ifdef HAVE_WIFI
      STRING_LIST_WIFI_DRIVERS,
#endif
#ifdef HAVE_COMPANION_WIMP
      STRING_LIST_UI_COMPANION_DRIVERS,
#endif
#ifdef HAVE_MICROPHONE
      STRING_LIST_MICROPHONE_DRIVERS,
#endif
      STRING_LIST_AUDIO_RESAMPLER_DRIVERS, STRING_LIST_VIDEO_DRIVERS,
      STRING_LIST_INPUT_DRIVERS, STRING_LIST_INPUT_JOYPAD_DRIVERS,
      STRING_LIST_INPUT_HID_DRIVERS, STRING_LIST_RECORD_DRIVERS,
      STRING_LIST_CLOUD_SYNC_DRIVERS, STRING_LIST_MIDI_DRIVERS
   };
   size_t i;
   for (i = 0; i < sizeof(types) / sizeof(types[0]); i++)
   {
      char buffer[2048];
      const char *expected = char_list_new_special(types[i], NULL);
      const char *actual;
      size_t n = expected ? strlen(expected) + 1 : 0;
      size_t written = 0;
      memset(buffer, 0x5a, sizeof(buffer));
      actual = char_list_special_into(types[i], buffer, sizeof(buffer) - 1, &written);
      if (n >= sizeof(buffer))
      {
         CHECK(!actual, "oversized driver options are rejected");
         CHECK(buffer[sizeof(buffer) - 1] == 0x5a,
               "oversized options stay in bounds");
         free((void*)expected);
         continue;
      }
      CHECK((!expected && !actual) || (expected && actual &&
               !strcmp(expected, actual)), "driver option buffer matches");
      CHECK(!actual || written == n, "driver option length matches");
      CHECK(buffer[sizeof(buffer) - 1] == 0x5a,
            "driver option buffer stays in bounds");
      if (n)
      {
         memset(buffer, 0x5a, sizeof(buffer));
         written = 0;
         actual = char_list_special_into(types[i], buffer, n, &written);
         CHECK(actual && written == n && !strcmp(actual, expected),
               "exact driver option buffer fits");
         CHECK(buffer[n] == 0x5a, "exact buffer stays in bounds");
      }
      if (n > 1)
      {
         memset(buffer, 0x5a, sizeof(buffer));
         actual = char_list_special_into(types[i], buffer, n - 1, NULL);
         CHECK(!actual, "short driver option buffer is rejected");
         CHECK(buffer[n - 1] == 0x5a, "short buffer stays in bounds");
      }
      free((void*)expected);
   }
}


#if defined(HAVE_NETWORKING) && defined(HAVE_NETWORK_CMD)
/* The network list is indexed with one user, then built with all users.
 * Its rows and inline labels must still fit after the setting changes. */
static void lane_network_growth(void)
{
   settings_t *settings = config_get_ptr();
   rarch_setting_t *token, *row;
   unsigned users = 0;
   settings->uints.input_max_users = 1;
#ifdef HAVE_SMBCLIENT
   settings->bools.settings_show_smb_client = false;
#endif
   token = menu_setting_new();
   CHECK(token != NULL, "network growth index built");
   if (!token)
      return;
   settings->uints.input_max_users = MAX_USERS;
#ifdef HAVE_SMBCLIENT
   settings->bools.settings_show_smb_client = true;
#endif
   row = menu_setting_find_enum(MENU_ENUM_LABEL_NETWORK_CMD_PORT);
   CHECK(row != NULL, "network growth list built");
   if (row)
   {
      for (; row->type != ST_NONE; row++)
         if (row->enum_idx >= MENU_ENUM_LABEL_NETWORK_REMOTE_USER_1_ENABLE
               && row->enum_idx < MENU_ENUM_LABEL_NETWORK_REMOTE_USER_1_ENABLE + MAX_USERS)
         {
            CHECK(row->name && row->short_description,
                  "network user labels are present");
            users++;
         }
      CHECK(users == MAX_USERS, "all network users are present");
   }
   menu_setting_free(token);
   free(token);
}
#endif

/* One port does not need a string pool. Several port labels must stay
 * valid while the list owns and later releases their storage. */
static void lane_input_port_rows(void)
{
   settings_t *settings = config_get_ptr();
   unsigned saved = settings->uints.input_max_users;
   unsigned pass;
   for (pass = 0; pass < 3; pass++)
   {
      menu_rows_t list = {0};
      unsigned users = pass == 0 ? 0 : pass == 1 ? 1 :
            (MAX_USERS < 3 ? MAX_USERS : 3);
      unsigned count;
      size_t i;
      list.userdata_free = free;
      settings->uints.input_max_users = users;
      count = menu_displaylist_build_list(&list, settings,
            DISPLAYLIST_INPUT_RETROPAD_BINDS_LIST, false);
      CHECK(count == users && list.size == users, "input port row count");
      CHECK(users > 1 ? list.strings != NULL : list.strings == NULL,
            "input port string pool follows list size");
      for (i = 0; i < list.size; i++)
         CHECK(list.list[i].path && *list.list[i].path &&
               list.list[i].label && *list.list[i].label,
               "input port strings remain valid");
      menu_rows_deinitialize(&list);
   }
   settings->uints.input_max_users = saved;
}

/* Hotkeys and numbered network rows keep labels in their destination
 * list when there is more than one, including with a driver destructor. */
static void lane_generated_settings_rows(void)
{
   settings_t *settings = config_get_ptr();
   bool advanced = settings->bools.menu_show_advanced_settings;
   unsigned saved = settings->uints.input_max_users;
   rarch_setting_t *token;
   menu_rows_t hotkeys = {0};
   settings->uints.input_max_users = MAX_USERS;
   token = menu_setting_new();
   CHECK(token != NULL, "generated settings index built");
   if (token)
   {
      hotkeys.userdata_free = free;
      menu_displaylist_build_list(&hotkeys, settings,
            DISPLAYLIST_INPUT_HOTKEY_BINDS_LIST, false);
      CHECK(hotkeys.size > 1 && hotkeys.strings, "hotkey labels share storage");
      menu_rows_deinitialize(&hotkeys);
      menu_setting_free(token);
      free(token);
   }
#if defined(HAVE_NETWORKING) && defined(HAVE_NETWORK_CMD)
   {
      unsigned pass;
      settings->bools.menu_show_advanced_settings = true;
      for (pass = 0; pass < 3; pass++)
      {
         menu_rows_t list = {0};
         unsigned users = pass == 0 ? 0 : pass == 1 ? 1 :
               (MAX_USERS < 3 ? MAX_USERS : 3);
         unsigned count;
         settings->uints.input_max_users = users;
         token = menu_setting_new();
         CHECK(token != NULL, "network settings index built");
         if (!token)
            continue;
         list.userdata_free = free;
         count = menu_displaylist_build_list(&list, settings,
               DISPLAYLIST_NETWORK_REMOTE_USERS_LIST, false);
         CHECK(count == users && list.size == users, "network user row count");
         CHECK(users > 1 ? list.strings != NULL : list.strings == NULL,
               "network user string pool follows list size");
         menu_rows_deinitialize(&list);
         menu_setting_free(token);
         free(token);
      }
   }
#endif
#ifdef HAVE_NETWORKING
   {
      menu_rows_t list = {0};
      unsigned count;
      settings->uints.input_max_users = MAX_USERS;
      settings->bools.menu_show_advanced_settings = true;
      token = menu_setting_new();
      CHECK(token != NULL, "netplay settings index built");
      if (token)
      {
         list.userdata_free = free;
         count = menu_displaylist_build_list(&list, settings,
               DISPLAYLIST_NETPLAY_REQUEST_DEVICES_LIST, false);
         CHECK(count == MAX_USERS && list.size == MAX_USERS, "netplay request row count");
         CHECK(MAX_USERS > 1 ? list.strings != NULL : list.strings == NULL,
               "netplay request strings share storage");
         menu_rows_deinitialize(&list);
         menu_setting_free(token);
         free(token);
      }
   }
#endif
   settings->uints.input_max_users = saved;
   settings->bools.menu_show_advanced_settings = advanced;
}

/* Only Ozone and MaterialUI expose the extra sublabel selection row.
 * Keep that conditional row while reserving the surrounding list. */
static void lane_menu_views_sublabel(void)
{
   static const char *names[] = { "ozone", "glui", "rgui" };
   struct menu_state *menu = menu_state_get_ptr();
   const menu_ctx_driver_t *saved = menu->driver_ctx;
   settings_t *settings = config_get_ptr();
   bool show = settings->bools.menu_show_sublabels;
   bool advanced = settings->bools.menu_show_advanced_settings;
   menu_ctx_driver_t fake;
   unsigned i;
   if (!saved)
      return;
   fake = *saved;
   menu->driver_ctx = &fake;
   settings->bools.menu_show_sublabels = true;
   settings->bools.menu_show_advanced_settings = true;
   for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
   {
      menu_rows_t list = {0};
      size_t row;
      fake.ident = names[i];
      menu_displaylist_build_list(&list, settings,
            DISPLAYLIST_MENU_VIEWS_SETTINGS_LIST, false);
      row = hdr_list_find(&list, MENU_ENUM_LABEL_MENU_SHOW_SUBLABELS_CURRENT_SELECTION_ONLY);
      CHECK((row < list.size) == (i < 2), "driver-specific sublabel row");
      menu_rows_deinitialize(&list);
   }
   settings->bools.menu_show_sublabels = show;
   settings->bools.menu_show_advanced_settings = advanced;
   menu->driver_ctx = saved;
}

/* Conditional rows still follow the live settings after capacity is
 * reserved, and global search can see disabled rewind options. */
static void lane_conditional_settings_rows(void)
{
   settings_t *settings = config_get_ptr();
   bool saved_vsync = settings->bools.video_vsync;
   bool saved_rewind = settings->bools.rewind_enable;
   bool saved_advanced = settings->bools.menu_show_advanced_settings;
   unsigned pass;
   settings->bools.menu_show_advanced_settings = true;
   for (pass = 0; pass < 2; pass++)
   {
      menu_rows_t list = {0};
      size_t row;
      settings->bools.video_vsync = pass != 0;
      menu_displaylist_build_list(&list, settings,
            DISPLAYLIST_VIDEO_SYNCHRONIZATION_SETTINGS_LIST, false);
      row = hdr_list_find(&list, MENU_ENUM_LABEL_VIDEO_SWAP_INTERVAL);
      CHECK((row < list.size) == (pass != 0),
            "swap interval follows vsync");
      menu_rows_deinitialize(&list);
   }
   if (menu_setting_find_enum(MENU_ENUM_LABEL_REWIND_BUFFER_SIZE))
   {
      for (pass = 0; pass < 3; pass++)
      {
         menu_rows_t list = {0};
         size_t row;
         settings->bools.rewind_enable = pass == 2;
         menu_displaylist_build_list(&list, settings,
               DISPLAYLIST_REWIND_SETTINGS_LIST, pass == 1);
         row = hdr_list_find(&list, MENU_ENUM_LABEL_REWIND_BUFFER_SIZE);
         CHECK((row < list.size) == (pass != 0),
               "rewind options follow enable and search mode");
         menu_rows_deinitialize(&list);
      }
   }
   settings->bools.video_vsync = saved_vsync;
   settings->bools.rewind_enable = saved_rewind;
   settings->bools.menu_show_advanced_settings = saved_advanced;
}

/* The reserved playlist table still follows its three live toggles,
 * while global search can see rows hidden by those toggles. */
static void lane_playlist_and_sensor_rows(void)
{
   settings_t *settings = config_get_ptr();
   bool saved_advanced = settings->bools.menu_show_advanced_settings;
   bool saved_history = settings->bools.history_list_enable;
   bool saved_sublabels = settings->bools.playlist_show_sublabels;
   bool saved_truncate = settings->bools.ozone_truncate_playlist_name;
   unsigned pass;
   settings->bools.menu_show_advanced_settings = true;
   for (pass = 0; pass < 3; pass++)
   {
      menu_rows_t list = {0};
      bool show = pass == 2;
      bool search = pass == 1;
      settings->bools.history_list_enable = show;
      settings->bools.playlist_show_sublabels = show;
      settings->bools.ozone_truncate_playlist_name = show;
      menu_displaylist_build_list(&list, settings,
            DISPLAYLIST_PLAYLIST_SETTINGS_LIST, search);
      CHECK((hdr_list_find(&list, MENU_ENUM_LABEL_CONTENT_HISTORY_SIZE) < list.size)
               == (show || search), "history size follows playlist settings");
      CHECK((hdr_list_find(&list, MENU_ENUM_LABEL_PLAYLIST_SUBLABEL_RUNTIME_TYPE) < list.size)
               == (show || search), "runtime sublabel follows playlist settings");
      if (menu_setting_find_enum(MENU_ENUM_LABEL_OZONE_SORT_AFTER_TRUNCATE_PLAYLIST_NAME))
         CHECK((hdr_list_find(&list, MENU_ENUM_LABEL_OZONE_SORT_AFTER_TRUNCATE_PLAYLIST_NAME) < list.size)
                  == (show || search), "truncated sorting follows playlist settings");
      menu_rows_deinitialize(&list);
   }
   if (menu_setting_find_enum(MENU_ENUM_LABEL_INPUT_SENSORS_ENABLE))
   {
      menu_rows_t list = {0};
      size_t enable, accel, gyro;
      menu_displaylist_build_list(&list, settings,
            DISPLAYLIST_INPUT_SENSOR_SETTINGS_LIST, false);
      enable = hdr_list_find(&list, MENU_ENUM_LABEL_INPUT_SENSORS_ENABLE);
      accel = hdr_list_find(&list, MENU_ENUM_LABEL_INPUT_SENSOR_ACCELEROMETER_SENSITIVITY);
      gyro = hdr_list_find(&list, MENU_ENUM_LABEL_INPUT_SENSOR_GYROSCOPE_SENSITIVITY);
      CHECK(enable < accel && accel < gyro && gyro < list.size,
            "sensor settings retain their order");
      menu_rows_deinitialize(&list);
   }
   settings->bools.menu_show_advanced_settings = saved_advanced;
   settings->bools.history_list_enable = saved_history;
   settings->bools.playlist_show_sublabels = saved_sublabels;
   settings->bools.ozone_truncate_playlist_name = saved_truncate;
}

int main(int argc, char *argv[])
{
   char dir[512];
   static char cfg_path[640];
   char *rarch_argv[8];
   int rarch_argc = 0;
   FILE *cfg;

   (void)argc;
   (void)argv;

   /* Every init, the reinit a press performs included, takes this. */
   audio_null.init = harness_audio_init;
   null_init       = video_null.init;
   video_null.init = harness_init;

   /* TMPDIR, then TEMP (Windows), then /tmp. */
   {
      const char *tmp = getenv("TMPDIR");
      if (!tmp || !*tmp)
         tmp = getenv("TEMP");
      if (!tmp || !*tmp)
         tmp = "/tmp";
      snprintf(dir, sizeof(dir), "%s/setting_command_%ld",
            tmp, (long)getpid());
   }
   if (!path_mkdir(dir))
      return 1;

   rarch_argv[rarch_argc++] = (char*)"retroarch";
   rarch_argv[rarch_argc++] = (char*)"--menu";
   rarch_argv[rarch_argc++] = (char*)"--config";
   rarch_argv[rarch_argc++] = cfg_path;

   config_file_set_io_default(config_file_io_filestream());
   rtime_init();
   retroarch_config_init();
   retroarch_ctl(RARCH_CTL_STATE_FREE, NULL);
   frontend_driver_init_first(NULL);

   snprintf(cfg_path, sizeof(cfg_path), "%s/harness.cfg", dir);
   if ((cfg = fopen(cfg_path, "wb")))
   {
      fprintf(cfg, "video_driver = \"null\"\n");
      fprintf(cfg, "audio_driver = \"null\"\n");
      fprintf(cfg, "input_driver = \"null\"\n");
      fprintf(cfg, "input_joypad_driver = \"null\"\n");
      fprintf(cfg, "menu_driver = \"rgui\"\n");
      fprintf(cfg, "video_threaded = \"false\"\n");
      fprintf(cfg, "video_fullscreen = \"false\"\n");
      fprintf(cfg, "input_overlay_enable = \"false\"\n");
      fprintf(cfg, "overlay_directory = \"%s\"\n", dir);
      fprintf(cfg, "osk_overlay_directory = \"%s\"\n", dir);
      fprintf(cfg, "rgui_config_directory = \"%s\"\n", dir);
      fclose(cfg);
   }

   if (!retroarch_main_init(rarch_argc, rarch_argv))
   {
      fprintf(stderr, "FAIL: retroarch_main_init failed\n");
      return 1;
   }

   retroarch_menu_running();
   CHECK(inits > 0, "fixture: the counting init never ran");

#if defined(HAVE_NETWORKING) && defined(HAVE_NETWORK_CMD)
   if (argc > 1 && !strcmp(argv[1], "--network-growth"))
   {
      lane_network_growth();
      scratch_remove(dir);
      return failures ? 1 : 0;
   }
#endif

   if (argc > 1 && !strcmp(argv[1], "--generated-rows"))
   {
      lane_generated_settings_rows();
      scratch_remove(dir);
      return failures ? 1 : 0;
   }

   lane_input_port_rows();
   lane_menu_views_sublabel();
   lane_conditional_settings_rows();
   lane_playlist_and_sensor_rows();
   lane_numeric_dropdown();
   lane_string_dropdown();
#ifdef HAVE_LIBRETRODB
   lane_manual_scan_names(dir);
#endif
   lane_core_option_dropdown();
   lane_core_option_highlight();
   lane_core_option_saved(dir);
   lane_core_option_stale();
   lane_core_option_borrow();
   lane_setting_meter();
   lane_settings_search();
   if (argc > 1 && !strcmp(argv[1], "--settings-search"))
      return failures ? 1 : 0;
   lane(MENU_ENUM_LABEL_VIDEO_SMOOTH, "video_smooth", false);
   lane_icon_resolution();
   lane(MENU_ENUM_LABEL_MENU_TEXTURE_MIPMAPPING,
         "menu_texture_mipmapping", true);
#ifndef RARCH_MOBILE
   /* Mobile has no window scale row */
   lane_start_picks(MENU_ENUM_LABEL_VIDEO_SCALE, "video_scale");
#endif
#ifdef HAVE_OVERLAY
   lane_overlay_preset_start(MENU_ENUM_LABEL_OVERLAY_PRESET,
         "input_overlay", OVERLAY_DEFAULT);
   lane_overlay_preset_start(MENU_ENUM_LABEL_OSK_OVERLAY_PRESET,
         "input_osk_overlay", OSK_OVERLAY_DEFAULT);
   lane_overlay_opacity_start();
#endif

   lane_driver_options_buffer();
   lane_fullscreen();
#ifndef RARCH_MOBILE
   lane_window_scale();
#endif

   lane_hdr_restart_scope();
   lane_hdr_brightness_pokes();
#ifdef HAVE_VIDEO_WINDOWS
   lane_hdr_main_own_mode();
   lane_hdr_hold();
   lane_hdr_display_capability();
   lane_hdr_list_over_latch();
   lane_hdr_display_page_mode();
#endif
   lane_hw_decoder_selection();
   lane_media_statusbar_settings();
   lane_hdr_latch_capability();
   lane_hdr_no_hdr_path();
   lane_hdr_mode_kept();
   lane_hdr_outcome_cleared();
   lane_hdr_outcome_text();
#ifdef HAVE_VIDEO_WINDOWS
   lane_hdr_outcome_rows();
#endif
   lane_hdr_outcome_mode_row();
   lane_input_restart_scope();
   lane_font_fallback();
   lane_minimum_audio_latency();
   lane_disc_insert(dir);
   lane_nfc_tag(dir);
   /* Each starts the core again, which changes the core metadata
    * other lanes compare */
   lane_hdr_hold_core_init();
   lane_hdr_source_next_core();
   /* Last: they leave the settings at their defaults */
   lane_retention_dropdown();
   lane_retention_override_save(dir);
   lane_retention_reset_defaults();
   lane_retention_out_of_range(dir);
   lane_retention_no_config(dir);

   scratch_remove(dir);

   if (failures)
   {
      fprintf(stderr, "FAILURES (%u)\n", failures);
      return 1;
   }
   printf("setting_command: all lanes passed\n");
   return 0;
}
