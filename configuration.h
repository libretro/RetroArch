/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2016 - Daniel De Matteis
 *  Copyright (C) 2014-2016 - Jean-André Santoni
 *  Copyright (C) 2016-2019 - Brad Parker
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

#ifndef __RARCH_CONFIGURATION_H__
#define __RARCH_CONFIGURATION_H__

#include <stdint.h>

#include <boolean.h>
#include <libretro.h>
#include <retro_common_api.h>
#include <retro_miscellaneous.h>
#include <file/config_file.h>

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "input/input_defines.h"
#include "gfx/video_defines.h"
#include "gfx/gfx_media_layout.h"
#include "settings/widget_defaults.h"
#include "led/led_defines.h"

#ifdef HAVE_LAKKA
#include "os/lakka/lakka.h"
#endif

#include "msg_hash.h"
#ifdef __MACH__
#include <TargetConditionals.h>
#endif

#define configuration_set_float(settings, var, newvar) \
{ \
   settings->flags |= SETTINGS_FLG_MODIFIED; \
   var              = newvar; \
}

#define configuration_set_bool(settings, var, newvar) \
{ \
   settings->flags |= SETTINGS_FLG_MODIFIED; \
   var              = newvar; \
}

#define configuration_set_uint(settings, var, newvar) \
{ \
   settings->flags |= SETTINGS_FLG_MODIFIED; \
   var              = newvar; \
}

#define configuration_set_int(settings, var, newvar) \
{ \
   settings->flags |= SETTINGS_FLG_MODIFIED; \
   var              = newvar; \
}

#define configuration_set_string(settings, var, newvar) \
{ \
   settings->flags |= SETTINGS_FLG_MODIFIED; \
   strlcpy(var, newvar, sizeof(var)); \
}

RETRO_BEGIN_DECLS

enum crt_switch_type
{
   CRT_SWITCH_NONE = 0,
   CRT_SWITCH_15KHZ,
   CRT_SWITCH_31KHZ,
   CRT_SWITCH_32_120,
   CRT_SWITCH_INI,
   CRT_SWITCH_EDID,
   CRT_SWITCH_LCD
};

/* The rate the menu runs at while content is loaded */
enum menu_frame_rate_mode
{
   MENU_FRAME_RATE_DISPLAY = 0,
   MENU_FRAME_RATE_CONTENT
};

enum video_sdl_display_server_mode
{
   VIDEO_SDL_DISPLAY_SERVER_OFF = 0,
   VIDEO_SDL_DISPLAY_SERVER_AUTO,
   VIDEO_SDL_DISPLAY_SERVER_ALWAYS
};

/* Files that go with a core and its content, on a share that did not
 * answer as the content was started, or in a folder that is gone with its
 * drive */
enum config_missed_kind
{
   CONFIG_MISSED_OVERRIDES = 0,
   CONFIG_MISSED_REMAPS,
   CONFIG_MISSED_SCREENS,
   CONFIG_MISSED_OPTIONS,
   CONFIG_MISSED_PRESETS,
   CONFIG_MISSED_KINDS
};

/* Whether the one at @path is not to be written over: what is in it is not
 * among the settings in use. */
bool config_file_is_missed(const char *path);

void config_missed_add(enum config_missed_kind kind, const char *path);

/* Before those of @kind are looked for again */
void config_missed_clear(enum config_missed_kind kind);

/* path_presence_soon() for one of them, which is missed when that is not
 * known */
int config_missed_presence(enum config_missed_kind kind, const char *path);

/* Whether any of @kind are missed, which it says on the screen */
bool config_missed_notify(enum config_missed_kind kind,
      enum msg_hash_enums label);

/* A folder for what is saved that was not there when the config was
 * loaded, as on a drive that is not plugged in, stays in the config while
 * another is used. As a content starts: uses those that are back, and says
 * on the screen which are not. */
void config_dirs_away_check(void);

enum override_type
{
   OVERRIDE_NONE = 0,
   OVERRIDE_AS,
   OVERRIDE_CORE,
   OVERRIDE_CONTENT_DIR,
   OVERRIDE_GAME
};

enum cloud_sync_mode_type
{
   CLOUD_SYNC_MODE_AUTOMATIC = 0,
   CLOUD_SYNC_MODE_MANUAL,
   CLOUD_SYNC_MODE_LAST
};

enum settings_glob_flags
{
   SETTINGS_FLG_MODIFIED              = (1 << 0),
   SETTINGS_FLG_SKIP_WINDOW_POSITIONS = (1 << 1)
};

/* Narrator (TTS) engine for the Linux/Unix accessibility path.
 * espeak is index 0 / default so existing setups are unaffected. */
enum accessibility_narrator_engine_enum
{
   ACCESSIBILITY_NARRATOR_ENGINE_ESPEAK = 0,
   ACCESSIBILITY_NARRATOR_ENGINE_SPEECH_DISPATCHER,
   ACCESSIBILITY_NARRATOR_ENGINE_LAST
};

/* Requested output sample format for audio drivers that can negotiate it
 * (WASAPI, DirectSound, XAudio2, ALSA, SDL2, ...). A hint only: drivers that
 * support just one format ignore it, and any driver may fall back if the
 * device rejects the requested format. */
enum audio_format_negotiation_enum
{
   AUDIO_FORMAT_NEGOTIATION_INT16 = 0,
   AUDIO_FORMAT_NEGOTIATION_FLOAT,
   AUDIO_FORMAT_NEGOTIATION_LAST
};

typedef struct settings
{
   /* sizes, video_vp_custom and the ints group live below, after
    * uints: video_vp_custom and the crt_switch adjust ints are read
    * every frame by video_driver_build_info, and at the head of the
    * struct they sat ~7.2 KB (a page boundary) away from the other
    * per-frame reads at the tail of uints and in floats/bools.
    * Declaration order only -- every access is by member name. */
   struct
   {
      unsigned placeholder;

      unsigned input_split_joycon[MAX_USERS];
      unsigned input_joypad_index[MAX_USERS];
      unsigned input_mouse_index[MAX_USERS];
      /* The keyboard a port reads, where the input driver can tell
       * keyboards apart: 0 for all of them as one (the default), N
       * for the Nth the driver lists. */
      unsigned input_keyboard_index[MAX_USERS];
      /* 0 off, 1 the left stick, 2 the right: enum input_aim_stick */
      unsigned input_aim_stick[MAX_USERS];
      /* 0 off, 1 a touchscreen, 2 a mouse: enum input_touchpad */
      unsigned input_touchpad[MAX_USERS];
      /* the RetroPad buttons the touchpad's halves press, in its
       * Buttons mode */
      unsigned input_touchpad_left[MAX_USERS];
      unsigned input_touchpad_right[MAX_USERS];

      unsigned input_libretro_device[MAX_USERS];
      unsigned input_analog_dpad_mode[MAX_USERS];
      unsigned input_device_reservation_type[MAX_USERS];

      unsigned input_remap_ports[MAX_USERS];
      unsigned input_remap_ids[MAX_USERS][RARCH_CUSTOM_BIND_LIST_END];
      unsigned input_keymapper_ids[MAX_USERS][RARCH_CUSTOM_BIND_LIST_END];
      unsigned input_remap_port_map[MAX_USERS][MAX_USERS + 1];

      unsigned led_map[MAX_LEDS];

      unsigned audio_output_sample_rate;
      unsigned audio_output_layout;
      unsigned audio_latency;
      /* The floor applied to audio_latency before any driver sees it,
       * in milliseconds. Eight by default, which is what it was fixed
       * at; lower it and an exclusive-mode driver that can negotiate a
       * shorter period with the device will. Never zero - zero is the
       * value that reached the drivers before this floor existed, and
       * each did something different with it. */
      unsigned audio_latency_floor;
      unsigned audio_format_negotiation;

#ifdef HAVE_WASAPI
      unsigned audio_wasapi_sh_buffer_length;
#endif
#ifdef HAVE_ASIO
      unsigned audio_asio_output_channel;
#endif

#ifdef HAVE_MICROPHONE
      unsigned microphone_sample_rate;
      unsigned microphone_block_frames;
      unsigned microphone_latency;
      unsigned microphone_resampler_quality;
#ifdef HAVE_WASAPI
      unsigned microphone_wasapi_sh_buffer_length;
#endif
#endif

      unsigned fps_update_interval;
      unsigned memory_update_interval;
      unsigned video_time_show;

      unsigned input_block_timeout;

      unsigned audio_resampler_quality;

      unsigned input_turbo_period;
      unsigned input_turbo_duty_cycle;
      unsigned input_turbo_mode;
      unsigned input_turbo_button;

      unsigned input_bind_timeout;
      unsigned input_bind_hold;
#ifdef GEKKO
      unsigned input_mouse_scale;
#endif
      unsigned input_touch_scale;
      /* Indexed by bind ID in memory, by stable action name on disk. */
      uint8_t input_hotkey_direct[(RARCH_BIND_LIST_END + 7) / 8];
      unsigned input_hotkey_block_delay;
      unsigned input_hotkey_tap_delay;
      unsigned input_quit_gamepad_combo;
      unsigned input_menu_toggle_gamepad_combo;
      unsigned input_keyboard_gamepad_mapping_type;
      unsigned input_poll_type_behavior;
      unsigned input_assign_ports_keyboard;
      unsigned input_rotation;
      unsigned input_socd_horizontal;
      unsigned input_socd_vertical;
      unsigned input_rumble_gain;
      unsigned input_auto_game_focus;
      unsigned input_max_users;

      unsigned netplay_port;
      unsigned netplay_max_connections;
      unsigned netplay_max_ping;
      unsigned netplay_chat_color_name;
      unsigned netplay_chat_color_msg;
      unsigned netplay_input_latency_frames_min;
      unsigned netplay_input_latency_frames_range;
      unsigned netplay_share_digital;
      unsigned netplay_share_analog;
      unsigned tls_verify_mode;
      unsigned bundle_assets_extract_version_current;
      unsigned bundle_assets_extract_last_version;
      unsigned content_history_size;
      unsigned frontend_log_level;
      unsigned libretro_log_level;
      unsigned rewind_granularity;
      unsigned rewind_buffer_size_step;
      unsigned autosave_interval;
      unsigned savestate_automatic_interval;
      unsigned replay_checkpoint_interval;
      unsigned replay_max_keep;
      unsigned savestate_max_keep;
      unsigned savestate_slot_size;
      unsigned save_compression_codec;
      unsigned network_cmd_port;
      unsigned mcp_server_port;
      unsigned network_remote_base_port;
      unsigned keymapper_port;
      unsigned cloud_sync_sync_mode;
      unsigned video_window_opacity;
      unsigned crt_switch_resolution;
      unsigned crt_switch_resolution_super;
      unsigned video_sdl_display_server;
      unsigned screen_brightness;
      unsigned video_monitor_index;
      unsigned video_fullscreen_x;
      unsigned video_fullscreen_y;
      unsigned video_scale;
      unsigned video_scale_integer_axis;
      unsigned video_scale_integer_scaling;
      unsigned video_max_swapchain_images;
      unsigned video_filter_threads;
      unsigned video_swap_interval;
      unsigned video_driver_pacing;
      unsigned video_temporal_upscaler;
      unsigned video_temporal_upscaler_quality;
      unsigned video_temporal_upscaler_preset;
      unsigned video_temporal_upscaler_sharpness;
      unsigned video_dlss_nr_preset;
      unsigned video_dlss_nr_style;
      unsigned video_dlss_nr_intensity;
      unsigned video_dlss_nr_local_structure;
      unsigned video_dlss_nr_local_tone;
      unsigned video_hard_sync_frames;
      unsigned video_frame_delay;
      unsigned video_scanline_sync_offset;
      unsigned video_viwidth;
      unsigned video_ps2_mode;
      unsigned video_gamma;
      unsigned video_flicker_filter;
      unsigned video_aspect_ratio_idx;
      unsigned video_rotation;
      unsigned video_stereo_mode;
      unsigned video_screen_layout;
      unsigned video_screen_small_position;
      unsigned video_screen_small_size;
      unsigned video_screen_gap;
      unsigned video_screen_rotation;
      unsigned video_split_screens;
      unsigned video_split_gap;
      unsigned video_screen_corner[RETRO_VIDEO_VIEWS_MAX];
      unsigned video_screen_size[RETRO_VIDEO_VIEWS_MAX];
      unsigned video_screen_opacity[RETRO_VIDEO_VIEWS_MAX];
#ifdef HAVE_VIDEO_WINDOWS
      unsigned video_screen_window_pos[RETRO_VIDEO_VIEWS_MAX];
      unsigned video_screen_window_dims[RETRO_VIDEO_VIEWS_MAX];
      unsigned video_menu_follows;
      unsigned video_notifications_window;
      unsigned video_blank_unused_screens;
      unsigned video_hdr_display_mode[VIDEO_HDR_DISPLAYS_MAX];
#endif
      unsigned video_openxr_refresh_rate;
      unsigned video_openxr_controllers;
      unsigned video_openxr_laser;
      unsigned video_openxr_laser_beam;
      unsigned video_openxr_edit_snap_angles;
      unsigned video_openxr_edit_hinge_gap;
      unsigned video_openxr_edit_smoothing;
      unsigned video_openxr_touch_hands;
      unsigned video_openxr_touch_button;
      unsigned video_openxr_placement;
      unsigned video_fse_negotiation;
      unsigned video_hw_decode;
      unsigned screen_orientation;
      unsigned widget_tracker_position;
      unsigned widget_tracker_score_color;
      unsigned widget_tracker_progress_color;
      unsigned widget_unlock_title_color;
      unsigned widget_unlock_name_color;
      unsigned widget_shot_position;
      unsigned widget_shot_title_color;
      unsigned widget_shot_name_color;
      unsigned widget_load_position;
      unsigned widget_notification_position;
      unsigned widget_load_title_color;
      unsigned widget_load_system_color;
      unsigned widget_notification_color;
      unsigned widget_playback_position;
      unsigned widget_status_position;
      unsigned widget_playback_color;
      unsigned widget_status_color;
      unsigned widget_stats_position;
      unsigned widget_stats_color;
      unsigned widget_core_message_position;
      unsigned widget_core_message_color;
      unsigned widget_volume_position;
      unsigned widget_volume_height;
      unsigned widget_volume_rounding;
      unsigned widget_volume_red;
      unsigned widget_volume_green;
      unsigned widget_volume_blue;
      unsigned video_msg_bgcolor_red;
      unsigned video_msg_bgcolor_green;
      unsigned video_msg_bgcolor_blue;
      unsigned video_stream_port;
      unsigned video_record_quality;
      unsigned video_stream_quality;
      unsigned video_record_scale_factor;
      unsigned video_stream_scale_factor;
      unsigned video_3ds_display_mode;
      unsigned video_dingux_ipu_filter_type;
      unsigned video_dingux_refresh_rate;
      unsigned video_dingux_rs90_softfilter_type;
#ifdef GEKKO
      unsigned video_overscan_correction_top;
      unsigned video_overscan_correction_bottom;
#endif
      unsigned video_shader_delay;
      unsigned video_shader_simulated_input_resolution_width;
      unsigned video_shader_simulated_input_resolution_height;
#if defined(HAVE_RSLC) && defined(HAVE_GLSLANG)
      unsigned video_shader_compiler;
#endif
#ifdef HAVE_SCREENSHOTS
      unsigned notification_show_screenshot_duration;
      unsigned notification_show_screenshot_flash;
#endif

      /* Accessibility */
      unsigned accessibility_narrator_speech_speed;
      unsigned accessibility_narrator_engine;

      unsigned menu_timedate_style;
      unsigned menu_timedate_mode;
      unsigned menu_frame_rate;
      unsigned menu_timedate_date_separator;
      unsigned gfx_thumbnails;
      unsigned menu_left_thumbnails;
      unsigned menu_icon_thumbnails;
      unsigned gfx_thumbnail_upscale_threshold;
      unsigned menu_thumbnail_preview_threads;
      unsigned media_player_game_share;
      unsigned media_player_side_volume;
      unsigned media_player_pip_corner;
      unsigned media_player_pip_divisor;
      unsigned media_player_seek_seconds;
      unsigned media_player_controls_scale;
      unsigned ozone_grid_slider;
      unsigned ozone_grid_slider_track;
      unsigned xmb_core_slider_thumb;
      unsigned xmb_core_slider_track;
      unsigned ozone_core_slider_thumb;
      unsigned ozone_core_slider_track;
      unsigned ozone_image_layout[10];
      unsigned media_control_layout[MEDIA_SLOT_COUNT];
      unsigned media_control_appearance[MEDIA_SLOT_COUNT];
      unsigned media_control_shortcut[MEDIA_SHORTCUTS];
      unsigned media_control_style;
      unsigned media_player_controls_timeout;
      unsigned media_player_statusbars;
      unsigned media_player_visualizer_resolution;
      unsigned menu_rgui_thumbnail_downscaler;
      unsigned menu_rgui_thumbnail_delay;
      unsigned menu_rgui_color_theme;
      unsigned menu_xmb_animation_opening_main_menu;
      unsigned menu_xmb_animation_horizontal_highlight;
      unsigned menu_xmb_animation_move_up_down;
      unsigned menu_xmb_layout;
      unsigned xmb_playlist_layout;
      unsigned xmb_main_hidden;
      unsigned xmb_main_icon_size;
      unsigned xmb_main_row_height;
      unsigned xmb_main_spacing;
      unsigned menu_xmb_controls;
      unsigned menu_xmb_shader_pipeline;
      unsigned menu_xmb_alpha_factor;
      unsigned menu_xmb_ribbon_opacity;
      unsigned menu_xmb_current_menu_icon;
      unsigned menu_xmb_theme;
      unsigned menu_xmb_color_theme;
      unsigned menu_xmb_thumbnail_scale_factor;
      unsigned menu_xmb_vertical_fade_factor;
      unsigned menu_materialui_color_theme;
      unsigned menu_materialui_cutie_highlight;
      unsigned menu_materialui_transition_animation;
      unsigned menu_materialui_thumbnail_view_portrait;
      unsigned menu_materialui_thumbnail_view_landscape;
      unsigned menu_materialui_landscape_layout_optimization;
      unsigned ozone_home_thumbnail_size;
      unsigned ozone_home_button_shapes;
      unsigned ozone_classic_hidden;
      unsigned ozone_classic_icon_size;
      unsigned ozone_classic_row_height;
      unsigned ozone_classic_spacing;
      unsigned menu_ozone_main_menu_layout;
      unsigned menu_ozone_header_icon;
      unsigned menu_ozone_header_separator;
      unsigned menu_ozone_font_scale;
      unsigned menu_font_color_red;
      unsigned menu_font_color_green;
      unsigned menu_font_color_blue;
      unsigned menu_changed_setting_color;
      unsigned menu_rgui_internal_upscale_level;
      unsigned menu_rgui_aspect_ratio;
      unsigned menu_rgui_aspect_ratio_lock;
      unsigned menu_rgui_particle_effect;
      unsigned menu_pix16_layout;
      unsigned menu_pix16_button_style;
      unsigned menu_pix16_transition;
      unsigned menu_pix16_background;
      unsigned menu_pix16_palette;
      unsigned menu_ticker_type;
      unsigned menu_scroll_delay;
      unsigned desktop_menu_view_type;
      unsigned desktop_menu_thumbnail_type;
      unsigned desktop_menu_last_tab;
      unsigned desktop_menu_thumbnail_cache_limit;
      unsigned desktop_menu_thumbnail_max_size;
      unsigned desktop_menu_thumbnail_quality;
      unsigned desktop_menu_icon_view_zoom;
      unsigned desktop_menu_all_playlists_list_max_count;
      unsigned desktop_menu_all_playlists_grid_max_count;
      unsigned desktop_menu_theme;
      /* Window geometry, two packed words (was a Qt QByteArray blob).
       * 0 = unset. Both writers clamp the origin at zero, so it fits
       * VIDEO_POS_PACK's range without ever going negative, and the
       * setting rows bound every axis to 32767. */
      unsigned desktop_menu_window_pos;
      unsigned desktop_menu_window_dims;
      unsigned menu_content_show_add_entry;
      unsigned menu_content_show_contentless_cores;
      unsigned menu_content_show_netplay;
      unsigned menu_screensaver_timeout;
      unsigned menu_screensaver_animation;
      unsigned menu_remember_selection;
      unsigned menu_startup_page;
      unsigned menu_file_browser_remote_video;
      unsigned menu_file_browser_view;
      unsigned menu_icon_resolution;
      unsigned menu_file_browser_tile_density;
      unsigned menu_file_browser_sort;
      unsigned menu_file_browser_extension_display;

      unsigned playlist_entry_remove_enable;
      unsigned playlist_entry_action;
      unsigned playlist_show_inline_core_name;
      unsigned playlist_show_history_icons;
      unsigned playlist_sublabel_runtime_type;
      unsigned playlist_sublabel_last_played_style;

      /* In VIDEO_SCALE_PACK's layout. Runtime only: no config key and
       * no menu row binds either axis. */
      unsigned camera_dims;

#ifdef HAVE_OVERLAY
      unsigned input_osk_overlay_theme;
      unsigned input_overlay_show_inputs;
      unsigned input_overlay_show_inputs_port;
      unsigned input_overlay_dpad_diagonal_sensitivity;
      unsigned input_overlay_abxy_diagonal_sensitivity;
      unsigned input_overlay_editor_map_size;
      unsigned input_overlay_editor_map_corner;
      unsigned input_overlay_editor_grid_divisions;
      unsigned input_overlay_editor_snap_radius;
      unsigned input_overlay_analog_recenter_zone;
      unsigned input_overlay_dpad_method;
      unsigned input_overlay_abxy_method;
      unsigned input_overlay_contact_scale;
      unsigned input_overlay_lightgun_trigger_delay;
      unsigned input_overlay_lightgun_two_touch_input;
      unsigned input_overlay_lightgun_three_touch_input;
      unsigned input_overlay_lightgun_four_touch_input;
      unsigned input_overlay_mouse_hold_msec;
      unsigned input_overlay_mouse_dtap_msec;
      unsigned input_overlay_mouse_alt_two_touch_input;
#endif

      unsigned run_ahead_frames;

      unsigned midi_volume;
      unsigned streaming_mode;

      /* Where the window sits, in VIDEO_POS_PACK's layout: a
       * display left of or above the primary one puts an axis
       * negative, so both halves sign-extend on the way back out. */
      unsigned window_position_pos;
      /* The windowed-mode size, and the ceiling auto-resize honours,
       * each a pair in VIDEO_SCALE_PACK's layout. The config file
       * keeps a key per axis and the menu a row per axis; both carry
       * which half they are. */
      unsigned window_position_dims;
      unsigned window_auto_dims_max;
      unsigned video_window_fit_aspect_ratio_idx;
      unsigned video_window_fit_margin;

      unsigned video_record_threads;
      unsigned video_record_fifo_frames;

      unsigned libnx_overclock;
      unsigned ai_service_mode;
      unsigned ai_service_target_lang;
      unsigned ai_service_source_lang;

      unsigned core_updater_auto_backup_history_size;
      unsigned video_black_frame_insertion;
      unsigned video_bfi_dark_frames;
      unsigned video_shader_subframes;
      unsigned video_autoswitch_refresh_rate;
      unsigned video_hdr_mode;
      unsigned video_swapchain_bit_depth;
      unsigned video_hdr_subpixel_layout;
      unsigned video_hdr_expand_gamut;

      unsigned quit_on_close_content;

#ifdef HAVE_LAKKA
      unsigned cpu_scaling_mode;
      unsigned cpu_min_freq;
      unsigned cpu_max_freq;
#endif
#ifdef HAVE_LAKKA_SWITCH
      /* enum r2p_payload_kind; paired with reboot_payload_name */
      unsigned reboot_payload_kind;
#endif

#ifdef HAVE_MIST
      unsigned steam_rich_presence_format;
#endif

      unsigned camera_pip_corner;
      unsigned camera_pip_size;
      unsigned cheevos_appearance_anchor;
      unsigned cheevos_visibility_summary;

#ifdef HAVE_SMBCLIENT
      unsigned smb_client_auth_mode;
      unsigned smb_client_num_contexts;
      unsigned smb_client_timeout;
      unsigned smb_client_readahead;
#endif
#ifdef HAVE_NFSCLIENT
      unsigned nfs_timeout;
      unsigned nfs_num_contexts;
      unsigned nfs_port;
      unsigned nfs_mount_port;
      unsigned nfs_version;
      unsigned nfs_readahead;
#endif
      unsigned input_sensor_orientation;
#ifdef ANDROID
      unsigned input_stylus_pressure_sensitivity;
#endif
   } uints;

   struct
   {
      size_t placeholder;
      size_t rewind_buffer_size;
   } sizes;

   video_viewport_settings_t video_vp_custom_vertical;
   video_viewport_settings_t video_vp_custom; /* int alignment */

   struct
   {
      int placeholder;
      int netplay_check_frames;
      int location_update_interval_ms;
      int location_update_interval_distance;
      int state_slot;
      int replay_slot;
      int crt_switch_center_adjust;
      int crt_switch_porch_adjust;
      int crt_switch_vertical_adjust;
      int video_max_frame_latency;
      int video_dlss_nr_skin_structure;
#ifdef HAVE_VULKAN
      int vulkan_gpu_index;
#endif
#ifdef HAVE_EGL
      int gl_gpu_index;
#endif
#ifdef HAVE_D3D10
      int d3d10_gpu_index;
#endif
#ifdef HAVE_D3D11
      int d3d11_gpu_index;
#endif
#ifdef HAVE_D3D12
      int d3d12_gpu_index;
#endif
#ifdef HAVE_METAL
      int metal_gpu_index;
#endif
#ifdef HAVE_WINDOW_OFFSET
      int video_window_offset_x;
      int video_window_offset_y;
#endif
      int content_favorites_size;
#ifdef _3DS
      int bottom_font_color_red;
      int bottom_font_color_green;
      int bottom_font_color_blue;
      int bottom_font_color_opacity;
#endif
#ifdef HAVE_XMB
      int menu_xmb_title_margin;
      int menu_xmb_title_margin_horizontal_offset;
#endif
#ifdef HAVE_OVERLAY
      int input_overlay_lightgun_port;
#endif
      int input_turbo_bind;
      int media_player_subtitle_delay;
      int menu_changed_setting_source;
   } ints;

   struct
   {
      float placeholder;
      float video_screen_xr_x[RETRO_VIDEO_VIEWS_MAX];
      float video_screen_xr_y[RETRO_VIDEO_VIEWS_MAX];
      float video_screen_xr_z[RETRO_VIDEO_VIEWS_MAX];
      float video_screen_xr_yaw[RETRO_VIDEO_VIEWS_MAX];
      float video_screen_xr_pitch[RETRO_VIDEO_VIEWS_MAX];
      float video_screen_xr_roll[RETRO_VIDEO_VIEWS_MAX];
      float video_screen_xr_scale[RETRO_VIDEO_VIEWS_MAX];
      float video_openxr_menu_xr_x;
      float video_openxr_menu_xr_y;
      float video_openxr_menu_xr_z;
      float video_openxr_menu_xr_yaw;
      float video_openxr_menu_xr_pitch;
      float video_openxr_menu_xr_roll;
      float video_openxr_menu_xr_scale;

      float video_aspect_ratio;
      float video_vp_bias_x;
      float video_vp_bias_y;
#ifdef HAVE_COCOATOUCH
      float video_ios_margin_left;
      float video_ios_margin_right;
      float video_ios_margin_top;
      float video_ios_margin_bottom;
#endif
#if defined(RARCH_MOBILE)
      float video_vp_bias_portrait_x;
      float video_vp_bias_portrait_y;
#endif
      float video_refresh_rate;
      float video_autoswitch_pal_threshold;
      float crt_video_refresh_rate;
      float video_font_size;
      float video_msg_pos_x;
      float video_msg_pos_y;
      float video_msg_color_r;
      float video_msg_color_g;
      float video_msg_color_b;
      float video_msg_bgcolor_opacity;
      float video_hdr_menu_nits;
      float video_hdr_paper_white_nits;
      float video_hdr_max_nits;
#ifdef HAVE_VIDEO_WINDOWS
      /* 0 follows Video > HDR */
      float video_hdr_display_paper_white_nits[VIDEO_HDR_DISPLAYS_MAX];
      float video_hdr_display_menu_nits[VIDEO_HDR_DISPLAYS_MAX];
#endif
      float video_screen_ratio;
      float video_openxr_distance;
      float video_openxr_width;

      float menu_scale_factor;
      float menu_widget_scale_factor;
      float menu_widget_scale_factor_windowed;
      float menu_wallpaper_opacity;
      float menu_framebuffer_opacity;
      float menu_footer_opacity;
      float menu_header_opacity;
      float menu_ticker_speed;
      float menu_rgui_particle_effect_speed;
      float menu_screensaver_animation_speed;
      float ozone_padding_factor;
      /* All Games, Playlists, Core Downloader and Load Core. */
      float ozone_grid_layout[4][3];
      /* Core Downloader and Load Core: grid zoom, icon size, list zoom. */
      float xmb_core_layout[2][3];
      float ozone_thumbnail_scale_factor;
      float ozone_font_scale_factor_global;
      float ozone_font_scale_factor_title;
      float ozone_font_scale_factor_sidebar;
      float ozone_font_scale_factor_label;
      float ozone_font_scale_factor_sublabel;
      float ozone_font_scale_factor_time;
      float ozone_font_scale_factor_footer;

      float cheevos_appearance_padding_h;
      float cheevos_appearance_padding_v;

      float audio_max_timing_skew;
      float audio_rate_control_delta;
      float audio_volume; /* dB scale. */
      float audio_mixer_volume; /* dB scale. */

      float input_overlay_opacity;
      float input_osk_overlay_opacity;

      float input_overlay_scale_landscape;
      float input_overlay_aspect_adjust_landscape;
      float input_overlay_x_separation_landscape;
      float input_overlay_y_separation_landscape;
      float input_overlay_x_offset_landscape;
      float input_overlay_y_offset_landscape;

      float input_overlay_scale_portrait;
      float input_overlay_aspect_adjust_portrait;
      float input_overlay_x_separation_portrait;
      float input_overlay_y_separation_portrait;
      float input_overlay_x_offset_portrait;
      float input_overlay_y_offset_portrait;

      float input_overlay_mouse_speed;
      float input_overlay_mouse_swipe_threshold;

      float slowmotion_ratio;
      float fastforward_ratio;
      float input_analog_deadzone;
      float input_analog_trigger_deadzone;
      float input_analog_outer_deadzone;
      float input_analog_anti_deadzone;
      float input_analog_response_curve;
      float input_axis_threshold; /* Legacy fallback for unconfigured ports. */
      float input_player_axis_threshold[MAX_USERS];
      float input_player_analog_deadzone[MAX_USERS];
      float input_player_analog_trigger_deadzone[MAX_USERS];
      float input_player_analog_outer_deadzone[MAX_USERS];
      float input_player_analog_anti_deadzone[MAX_USERS];
      float input_player_analog_response_curve[MAX_USERS];
      float input_player_analog_sensitivity[MAX_USERS];
      float input_analog_sensitivity;
      float input_sensor_accelerometer_sensitivity;
      float input_sensor_gyroscope_sensitivity;
      float desktop_menu_quick_menu_opacity;
#ifdef _3DS
      float bottom_font_scale;
#endif
   } floats;

   /* Kept adjacent to floats: these two groups hold nearly every
    * per-frame read (video_driver_build_info alone takes 26 bools and
    * 11 floats every frame), and previously sat ~111KB apart with the
    * cold path and array string storage in between. Declaration order
    * only -- every access is by member name. */
   struct
   {
      bool placeholder;
      bool video_screen_xr_visible[RETRO_VIDEO_VIEWS_MAX];
      bool video_openxr_menu_placed;
#ifdef HAVE_VIDEO_WINDOWS
      bool video_windows_enable;
      bool video_screen_window_fullscreen[RETRO_VIDEO_VIEWS_MAX];
      bool video_screen_window_pos_set[RETRO_VIDEO_VIEWS_MAX];
#endif

      /* Video */
      bool video_fullscreen;
      bool video_windowed_fullscreen;
      bool video_dxgi_present;
      bool video_vsync;
      bool video_adaptive_vsync;
      bool video_gl_direct_spirv;
      bool video_scanline_sync;
      bool video_hard_sync;
      bool video_waitable_swapchains;
      bool video_vfilter;
      bool video_soft_filter;
      bool video_pal60_enable;
      bool video_smooth;
      bool video_stereo_swap_eyes;
      bool video_screen_swap;
      bool video_layout_next_vertical;
      bool video_layout_next_horizontal;
      bool video_layout_next_auto;
      bool video_layout_next_large_small;
      bool video_layout_next_hybrid;
      bool video_layout_next_single;
      bool video_openxr_enable;
      bool video_openxr_menu_follow;
      bool video_openxr_perf_boost;
      bool video_openxr_edit_pause;
      bool video_openxr_edit_snap;
      bool video_openxr_touch_passthrough;
      bool video_ctx_scaling;
      bool video_force_aspect;
      bool video_frame_delay_auto;
      bool video_frame_time_sample_gated;
      bool video_frame_time_sample_from_display;
      bool video_crop_overscan;
      bool video_aspect_ratio_auto;
      bool video_dingux_ipu_keep_aspect;
      bool video_scale_integer;
      bool video_shader_enable;
      bool video_shader_simulated_input_resolution;
      bool video_shader_deferred_loading;
      bool video_shader_watch_files;
      bool video_shader_remember_last_dir;
      bool video_shader_preset_save_reference_enable;
      bool video_scan_subframes;
      bool video_threaded;
      bool video_threaded_present_repeat;
      bool video_threaded_display_pacing;
      bool video_threaded_pacing_vblank;
      bool video_d3d9ex_present;
      bool video_present_timing_from_display;
      bool video_skip_dupe_frames;
      bool video_font_enable;
      bool video_disable_composition;
      bool video_post_filter_record;
      bool video_gpu_record;
#ifdef HAVE_PYROWAVE
      bool pyrowave_discovery_enable;
      bool pyrowave_full_output;
#endif
      bool video_record_allow_frame_drop;
      bool video_record_game_only;
      bool video_record_hw_encoder;
      bool video_gpu_screenshot;
      bool video_allow_rotate;
      bool video_custom_viewport_vertical;
      bool video_shared_context;
      bool video_force_srgb_disable;
      bool video_fps_show;
      bool video_statistics_show;
      bool video_statistics_hide_in_menu;
      bool video_framecount_show;
      bool video_memory_show;
      bool video_msg_bgcolor_enable;
      bool video_filter_enable;
#ifdef _3DS
      bool video_3ds_lcd_bottom;
#endif
      bool video_wiiu_prefer_drc;
      bool video_notch_write_over_enable;
      bool video_hdr_scanlines;
      bool video_dlss_nr_enable;
      bool video_dlss_nr_auto_mask;
      bool video_hdr_use_display_peak;
      bool video_hdr_send_luminance;
      bool video_use_metal_arg_buffers;

      /* Accessibility */
      bool accessibility_enable;

      /* Audio */
      bool audio_enable;
      bool audio_enable_menu;
      bool audio_enable_menu_ok;
      bool audio_enable_menu_cancel;
      bool audio_enable_menu_notice;
      bool audio_enable_menu_bgm;
      bool audio_enable_menu_scroll;
      bool audio_sync;
      bool audio_headphone_virtual_surround;
      bool audio_sink_rate_estimation;
      bool audio_threaded_pipeline;
      bool audio_pipeline_fill_cap;
      bool audio_thread_priority;
      bool audio_rate_control;
      bool audio_fastforward_mute;
      bool audio_fastforward_speedup;
      bool audio_fastforward_callback;
      bool audio_fastpath_s16;
      bool audio_resampler_hq_oversampling;
      bool audio_rewind_mute;
#if TARGET_OS_IPHONE
      bool audio_respect_silent_mode;
#endif

#ifdef HAVE_WASAPI
      bool audio_wasapi_exclusive_mode;
      bool audio_wasapi_mmcss;
#endif

#ifdef HAVE_MICROPHONE
      /* Microphone */
      bool microphone_enable;
#ifdef HAVE_WASAPI
      bool microphone_wasapi_exclusive_mode;
      bool microphone_wasapi_float_format;
#endif
#endif

      /* Input */
      bool input_remap_binds_enable;
      bool input_remap_sort_by_controller_enable;
      bool input_assign_ports_on_button_press;
      bool input_trigger_full_range;
      bool input_player_trigger_full_range[MAX_USERS];
      bool input_autodetect_enable;
      bool input_sensors_enable;
#ifdef ANDROID
      bool input_android_system_keyboard;
#endif
#ifdef HAVE_SDL3
      bool input_sdl3_system_keyboard;
#endif
      bool input_overlay_enable;
      bool input_overlay_enable_autopreferred;
      bool input_overlay_behind_menu;
      bool input_overlay_touch_screen;
      bool input_overlay_hide_in_menu;
      bool input_overlay_hide_when_gamepad_connected;
      bool input_overlay_show_mouse_cursor;
      bool input_overlay_allow_animated_images;
      bool input_overlay_editor_labels;
      bool input_overlay_auto_rotate;
      bool input_overlay_auto_scale;
      bool input_osk_overlay_auto_scale;
      bool input_overlay_pointer_enable;
      bool input_overlay_lightgun_trigger_on_touch;
      bool input_overlay_lightgun_allow_offscreen;
      bool input_overlay_mouse_hold_to_drag;
      bool input_overlay_mouse_dtap_to_drag;
      bool input_descriptor_label_show;
      bool input_descriptor_hide_unbound;
      bool input_all_users_control_menu;
      bool input_menu_singleclick_playlists;
      bool input_menu_allow_tabs_back;
      bool input_menu_swap_ok_cancel_buttons;
      bool input_menu_swap_scroll_buttons;
      bool input_backtouch_enable;
      bool input_backtouch_toggle;
      bool input_small_keyboard_enable;
      bool input_keyboard_gamepad_enable;
      bool input_auto_mouse_grab;
      bool input_joypad_background;
      bool input_keyboard_background;
      bool input_turbo_enable;
      bool input_turbo_allow_dpad;
      bool input_hotkey_device_merge;
      bool input_hotkey_follows_player1;
#if defined(HAVE_DINPUT) || defined(HAVE_WINRAWINPUT)
      bool input_nowinkey_enable;
      bool input_winraw_xinput_enable;
      bool input_winraw_player_lights;
#endif
#ifdef UDEV_TOUCH_SUPPORT
      bool input_touch_vmouse_pointer;
      bool input_touch_vmouse_mouse;
      bool input_touch_vmouse_touchpad;
      bool input_touch_vmouse_trackball;
      bool input_touch_vmouse_gesture;
#endif

      /* Frame time counter */
      bool frame_time_counter_auto_reset;

      /* Menu */
      bool menu_enable_widgets;
      bool menu_show_load_content_animation;
      bool notification_show_autoconfig;
      bool notification_show_autoconfig_fails;
      bool notification_show_cheats_applied;
      bool notification_show_patch_applied;
#ifdef HAVE_CORE_SIGNING_TEST_KEY
      bool notification_show_core_signing_test_key;
#endif
      bool notification_show_remap_load;
      bool notification_show_config_override_load;
      bool notification_show_set_initial_disk;
      bool notification_show_disk_control;
      bool notification_show_save_state;
      bool notification_show_fast_forward;
#ifdef HAVE_SCREENSHOTS
      bool notification_show_screenshot;
#endif
      bool notification_show_refresh_rate;
      bool notification_show_netplay_extra;
#ifdef HAVE_MENU
      bool notification_show_when_menu_is_alive;
#endif
      bool menu_widget_scale_auto;
      bool menu_show_start_screen;
      bool menu_pause_libretro;
      bool menu_quick_classic;
      bool menu_savestate_resume;
      bool menu_insert_disk_resume;
      bool menu_auto_insert_disk;
      bool menu_timedate_enable;
      bool menu_timedate_12hour;
      bool menu_battery_level_enable;
      bool menu_core_enable;
      bool qr_code_enable;
      bool menu_show_sublabels;
      bool menu_show_sublabels_current_selection_only;
      bool menu_show_confirm;
      bool menu_dynamic_wallpaper_enable;
      bool menu_mouse_enable;
      bool menu_pointer_enable;
      bool menu_navigation_wraparound_enable;
      bool menu_file_browser_folder_previews;
      bool menu_file_browser_list_autoplay;
      bool menu_file_browser_tile_autoplay;
      bool menu_file_browser_descending;
      bool menu_navigation_browser_filter_supported_extensions_enable;
      bool menu_show_advanced_settings;
      bool menu_linear_filter;
      bool menu_texture_mipmapping;
      bool menu_backdrop_blur;
      bool menu_horizontal_animation;
      bool menu_scroll_quick;
      bool menu_scroll_fast;
      bool menu_show_online_updater;
      bool menu_show_full_paths;
#ifdef HAVE_MIST
      bool menu_show_core_manager_steam;
#endif
      bool menu_show_core_updater;
      bool menu_show_load_core;
      bool menu_show_load_content;
      bool menu_show_start_session;
      bool menu_show_load_disc;
      bool menu_show_dump_disc;
#ifdef HAVE_LAKKA
      bool menu_show_eject_disc;
#endif
      bool menu_show_information;
      bool menu_show_configurations;
      bool menu_show_quit_retroarch;
      bool menu_show_restart_retroarch;
      bool menu_show_reboot;
      bool menu_show_shutdown;
      bool menu_show_latency;
      bool menu_show_rewind;
      bool menu_show_overlays;
      bool menu_materialui_icons_enable;
      bool menu_materialui_playlist_icons_enable;
      bool menu_materialui_switch_icons;
      bool menu_materialui_custom_icons;
      bool menu_materialui_show_nav_bar;
      bool menu_materialui_auto_rotate_nav_bar;
      bool menu_materialui_dual_thumbnail_list_view_enable;
      bool menu_materialui_thumbnail_background_enable;
      bool menu_thumbnail_background_enable;
      bool menu_thumbnail_preview_audio;
      bool menu_rgui_background_filler_thickness_enable;
      bool menu_rgui_border_filler_thickness_enable;
      bool menu_rgui_border_filler_enable;
      bool menu_rgui_full_width_layout;
      bool menu_rgui_transparency;
      bool menu_rgui_shadows;
      bool menu_pix16_boot_screen;
      bool menu_pix16_start_screen;
      bool menu_pix16_reduced_motion;
      bool menu_rgui_inline_thumbnails;
      bool menu_rgui_swap_thumbnails;
      bool menu_rgui_thumbnail_dither;
      bool menu_rgui_extended_ascii;
      bool menu_rgui_switch_icons;
      bool menu_rgui_particle_effect_screensaver;
      bool menu_xmb_controls_auto;
      bool menu_xmb_shadows_enable;
      bool menu_xmb_selection_glow;
      bool menu_xmb_plastic_effect_enable;
      bool menu_xmb_ribbon_bloom_enable;
      bool menu_xmb_ribbon_particles_enable;
      bool menu_xmb_show_horizontal_list;
      bool menu_xmb_submenu_background_icons;
      bool menu_xmb_show_title_header;
      bool menu_xmb_title_icons;
      bool menu_xmb_entry_icons;
      bool menu_xmb_switch_icons;
      bool menu_xmb_vertical_thumbnails;
      bool menu_content_show_settings;
      bool menu_content_show_favorites;
      bool menu_content_show_favorites_first;
      bool menu_content_show_images;
      bool menu_content_show_music;
      bool menu_content_show_video;
      bool menu_content_show_history;
      bool menu_content_show_playlists;
      bool menu_content_show_playlist_tabs;
      bool menu_content_show_explore;
      bool menu_use_preferred_system_color_theme;
      bool menu_preferred_system_color_theme_set;
      bool menu_unified_controls;
      bool menu_disable_info_button;
      bool menu_disable_search_button;
      bool menu_disable_left_analog;
      bool menu_disable_right_analog;
      bool menu_ticker_smooth;
      bool menu_ignore_missing_assets;
      bool settings_show_drivers;
      bool settings_show_video;
      bool settings_show_audio;
      bool settings_show_input;
      bool settings_show_latency;
      bool settings_show_core;
      bool settings_show_configuration;
      bool settings_show_saving;
      bool settings_show_logging;
      bool settings_show_file_browser;
      bool settings_show_frame_throttle;
      bool settings_show_recording;
      bool settings_show_camera;
      bool settings_show_onscreen_display;
      bool settings_show_user_interface;
      bool settings_show_ai_service;
      bool settings_show_accessibility;
      bool settings_show_power_management;
      bool settings_show_achievements;
      bool settings_show_bluetooth;
      bool settings_show_network;
      bool settings_show_playlists;
      bool settings_show_user;
      bool settings_show_directory;
#ifdef HAVE_MIST
      bool settings_show_steam;
#endif
#ifdef HAVE_SMBCLIENT
      bool settings_show_smb_client;
#endif
      bool quick_menu_show_resume_content;
      bool quick_menu_show_restart_content;
      bool quick_menu_show_close_content;
#if defined(HAVE_RUNAHEAD) && defined(HAVE_DYNAMIC)
      bool quick_menu_show_session_start_with_content;
#endif
      bool quick_menu_show_take_screenshot;
#ifdef HAVE_PYROWAVE
      bool quick_menu_show_pyrowave_devices;
#endif
      bool quick_menu_show_savestate_submenu;
      bool quick_menu_show_save_load_state;
      bool quick_menu_show_replay;
      bool quick_menu_show_undo_save_load_state;
      bool quick_menu_show_add_to_favorites;
      bool quick_menu_show_add_to_playlist;
      bool quick_menu_show_start_recording;
      bool quick_menu_show_start_streaming;
      bool quick_menu_show_set_core_association;
      bool quick_menu_show_reset_core_association;
      bool quick_menu_show_options;
      bool quick_menu_show_core_options_flush;
      bool quick_menu_show_controls;
      bool quick_menu_show_scaling;
      bool quick_menu_show_hdr;
      bool quick_menu_show_game_screens;
      bool quick_menu_show_cheats;
      bool quick_menu_show_shaders;
      bool quick_menu_show_save_core_overrides;
      bool quick_menu_show_save_game_overrides;
      bool quick_menu_show_save_content_dir_overrides;
      bool quick_menu_show_information;
      bool quick_menu_show_recording;
      bool quick_menu_show_streaming;
      bool quick_menu_show_download_thumbnails;
      bool kiosk_mode_enable;

      bool crt_switch_custom_refresh_enable;
      bool crt_switch_hires_menu;

      /* Netplay */
      bool netplay_show_only_connectable;
      bool netplay_show_only_installed_cores;
      bool netplay_show_passworded;
      bool netplay_public_announce;
      bool netplay_start_as_spectator;
      bool netplay_fade_chat;
      bool netplay_allow_pausing;
      bool netplay_analog_joypads;
      bool netplay_lockstep;
      bool netplay_link;
      bool netplay_allow_slaves;
      bool netplay_require_slaves;
      bool netplay_nat_traversal;
      bool netplay_use_mitm_server;
      bool netplay_request_devices[MAX_USERS];
      bool netplay_ping_show;

      /* Network */
      bool network_buildbot_auto_extract_archive;
      bool keep_assets_in_zip;
      bool core_updater_categories;
      bool network_buildbot_show_experimental_cores;
      bool network_on_demand_thumbnails;
      bool core_updater_auto_backup;
      bool core_updater_auto_backup_compress;

      /* UI */
      bool ui_menubar_enable;
      bool ui_suspend_screensaver_enable;
      bool ui_companion_start_on_boot;
      bool ui_companion_enable;
      bool ui_companion_toggle;
      bool desktop_menu_enable;
      bool desktop_menu_suggest_loaded_core_first;
      bool desktop_menu_save_last_tab;
      bool desktop_menu_toggle_cycle;
      bool desktop_menu_save_geometry;
      bool desktop_menu_save_dock_positions;
      bool desktop_menu_show_welcome_screen;
      bool desktop_menu_scan_finish_confirm;

      /* Cheevos */
      bool cheevos_enable;
      bool cheevos_test_unofficial;
      bool cheevos_hardcore_mode_enable;
      bool cheevos_richpresence_enable;
      bool cheevos_badges_enable;
      bool cheevos_verbose_enable;
      bool cheevos_auto_screenshot;
      bool cheevos_start_active;
      bool cheevos_unlock_sound_enable;
      bool cheevos_challenge_indicators;
      bool cheevos_appearance_padding_auto;
      bool cheevos_visibility_unlock;
      bool cheevos_visibility_mastery;
      bool cheevos_visibility_account;
      bool cheevos_visibility_lboard_start;
      bool cheevos_visibility_lboard_submit;
      bool cheevos_visibility_lboard_cancel;
      bool cheevos_visibility_lboard_trackers;
      bool cheevos_visibility_progress_tracker;

      /* Camera */
      bool camera_allow;
      bool camera_pip;

      /* Bluetooth */
      bool bluetooth_allow;

      /* WiFi */
      bool wifi_allow;
      bool wifi_enabled;

      /* Location */
      bool location_allow;

      /* Multimedia */
      bool multimedia_builtin_mediaplayer_enable;
      bool multimedia_builtin_imageviewer_enable;
      bool media_player_beside_menu;
      bool media_player_split_game;
      bool media_player_swap_panes;
      bool media_player_split_queue;
      bool media_player_continuous;
      bool media_player_crt_switch;
      bool media_player_refresh_rate;
      bool media_player_controls_top;
      bool media_player_statusbars_windowed_hide;
      bool media_player_subtitles;
      bool media_player_visualizer_lod;

      /* Bundle */
      bool bundle_finished;
      bool bundle_assets_extract_enable;

      /* Driver */
      bool driver_switch_enable;

#ifdef HAVE_MIST
      /* Steam */
      bool steam_rich_presence_enable;
#endif

      /* Cloud Sync */
      bool cloud_sync_enable;
      bool cloud_sync_destructive;
      bool cloud_sync_sync_save_files;
      bool cloud_sync_sync_save_states;
      bool cloud_sync_sync_configs;
      bool cloud_sync_sync_thumbs;
      bool cloud_sync_sync_system;

      /* Misc. */
      bool discord_enable;
      bool threaded_data_runloop_enable;
      bool thread_prefer_fast_cores;
      bool video_thread_priority;
      bool main_thread_priority;
      bool set_supports_no_game_enable;
      bool auto_screenshot_filename;
      bool history_list_enable;
      bool playlist_entry_rename;
      bool rewind_enable;
      bool fastforward_frameskip;
      bool vrr_runloop_enable;
      bool apply_cheats_after_toggle;
      bool apply_cheats_after_load;
      bool run_ahead_enabled;
      bool run_ahead_secondary_instance;
      bool run_ahead_hide_warnings;
      bool preemptive_frames_enable;
      bool pause_nonactive;
      bool pause_on_disconnect;
      bool block_sram_overwrite;
      bool replay_auto_index;
      bool savestate_auto_index;
      bool savestate_auto_save;
      bool savestate_auto_load;
      bool savestate_thumbnail_enable;
      bool save_file_compression;
      bool savestate_file_compression;
      bool network_cmd_enable;
      bool mcp_server_enable;
#ifdef HAVE_SWITCH_MTP
      bool switch_mtp_enable;
#endif
      bool stdin_cmd_enable;
      bool keymapper_enable;
      bool network_remote_enable;
      bool network_remote_enable_user[MAX_USERS];
      bool network_remote_first_sender;
      bool load_dummy_on_core_shutdown;
      bool core_option_category_enable;
      bool load_core_categories;
      bool core_info_cache_enable;
      bool core_firmware_notification_enable;
      bool core_info_savestate_bypass;
#ifndef HAVE_DYNAMIC
      bool always_reload_core_on_run_content;
#endif

      bool game_specific_options;
      bool auto_overrides_enable;
      bool auto_remaps_enable;
      bool initial_disk_change_enable;
      bool global_core_options;
      bool auto_shaders_enable;

      bool sort_savefiles_enable;
      bool sort_savestates_enable;
      bool sort_savefiles_by_content_enable;
      bool sort_savefiles_by_content_subfolders_enable;
      bool sort_savefiles_by_content_parent_lookup_enable;
      bool sort_savestates_by_content_enable;
      bool sort_savestates_by_content_subfolders_enable;
      bool sort_screenshots_by_content_enable;
      bool config_save_on_exit;
      bool config_save_minimal;
      bool remap_save_on_exit;

      bool show_hidden_files;
      bool filter_by_current_core;
      bool use_last_start_directory;
      bool core_suggest_always;

      bool savefiles_in_content_dir;
      bool savestates_in_content_dir;
      bool screenshots_in_content_dir;
      bool systemfiles_in_content_dir;
#ifdef HAVE_LAKKA_SWITCH
      bool switch_oc;
      bool switch_cec;
      bool bluetooth_ertm_disable;
      /* When an update is staged, reboot back into the running
       * Lakka entry instead of the selected payload so the
       * initramfs installs it. */
      bool reboot_force_self_on_update;
#endif
#ifdef HAVE_LAKKA
      bool ssh_enable;
      bool samba_enable;
      bool bluetooth_enable;
#ifdef HAVE_RETROFLAG
      bool safeshutdown_enable;
#endif
      bool localap_enable;
#endif

      bool video_window_show_decorations;
      bool video_window_save_positions;
      bool video_windowed_vrr_workaround;
      bool video_window_custom_size_enable;
      bool video_window_fit_display;

      bool sustained_performance_mode;
      bool playlist_use_old_format;
      bool playlist_compression;
      bool content_runtime_log;
      bool content_runtime_log_aggregate;

      bool playlist_sort_alphabetical;
      bool playlist_show_sublabels;
      bool playlist_show_entry_idx;
      bool playlist_fuzzy_archive_match;
      bool playlist_portable_paths;
      bool playlist_use_filename;
      bool playlist_allow_non_png;
      bool playlist_thumbnail_other_regions;

      bool confirm_quit;
      bool confirm_close;
      bool confirm_reset;
      bool vibrate_on_keypress;
      bool enable_device_vibration;
      bool ozone_playlist_cover_list;
      bool ozone_reduce_motion;
      bool ozone_collapse_sidebar;
      bool ozone_custom_icons;
      bool ozone_show_sidebar;
      bool ozone_truncate_playlist_name;
      bool ozone_sort_after_truncate_playlist_name;
      bool ozone_scroll_content_metadata;

      bool log_to_file;
      bool log_to_file_timestamp;

      bool scan_without_core_match;
      bool scan_serial_and_crc;

      bool ai_service_enable;
      bool ai_service_pause;
      bool nfc_hardware_reader;

      bool gamemode_enable;
      bool win32_power_plan;
      bool win32_power_plan_idle_disable;
#ifdef HAVE_BSV_MOVIE
      bool replay_checkpoint_deserialize;
#endif

#ifdef _3DS
      bool new3ds_speedup_enable;
      bool bottom_font_enable;
#endif

#ifdef ANDROID
      bool android_input_disconnect_workaround;
      bool input_stylus_enable;
      bool input_stylus_require_contact_for_click;
      bool input_stylus_hover_moves_pointer;
      bool input_stylus_hide_overlay;
#endif

#if defined(HAVE_COCOATOUCH)
      bool gcdwebserver_alert;
#endif

#ifdef HAVE_GAME_AI
      bool quick_menu_show_game_ai;
      bool game_ai_override_p1;
      bool game_ai_override_p2;
      bool game_ai_show_debug;
#endif

#ifdef HAVE_SMBCLIENT
      bool smb_client_enable;
#endif
      bool audio_time_stretch;
      bool audio_time_stretch_lowpass;
   } bools;

   struct
   {
      char placeholder;

      char video_driver[32];
      char record_driver[32];
      char camera_driver[32];
      char bluetooth_driver[32];
      char wifi_driver[32];
      char led_driver[32];
      char location_driver[32];
      char cloud_sync_driver[32];
      char menu_driver[32];
      char menu_ozone_color_theme[32];
      char ozone_home_shortcuts[32];
      char ozone_net_layout[12][32];
      char ozone_classic_order[33];
      char xmb_main_order[33];
      char menu_quick_order[2048];
      char menu_shader_favorites[4096];
      char cheevos_username[32];
      char cheevos_token[32];
      char cheevos_leaderboards_enable[32];
      char video_context_driver[32];
      char audio_driver[32];
      char audio_resampler[32];
      char input_driver[32];
      char input_joypad_driver[32];
      char midi_driver[32];
      char ui_companion_driver[32];
      char desktop_menu_hidden_playlists[PATH_MAX_LENGTH]; /* comma-separated .lpl names */
      char desktop_menu_highlight_color[32];              /* "#rrggbb" */
      char midi_input[NAME_MAX_LENGTH];
      char midi_output[NAME_MAX_LENGTH];
      char ai_service_backend[32];
      char sort_savefiles_precedence[32];
      char sort_savestates_precedence[32];
#ifdef HAVE_LAKKA
      char cpu_main_gov[32];
      char cpu_menu_gov[32];
#endif
#ifdef HAVE_LAKKA_SWITCH
      char reboot_payload_name[64]; /* R2P_NAME_MAXLEN */
#endif
#ifdef HAVE_MICROPHONE
      char microphone_driver[32];
      char microphone_resampler[32];
#endif
      char input_keyboard_layout[64];
      char cheevos_custom_host[64];

#ifdef HAVE_LAKKA
      char timezone[TIMEZONE_LENGTH];
#endif

      char cheevos_password[NAME_MAX_LENGTH];
#ifdef HAVE_MICROPHONE
      char microphone_device[NAME_MAX_LENGTH];
#endif
#ifdef ANDROID
      char input_android_physical_keyboard[NAME_MAX_LENGTH];
#endif
      /* Controllers the user leaves out, as SDL's
       * SDL_GAMECONTROLLER_IGNORE_DEVICES writes them: "054c/09cc,..." */
      char input_ignore_devices[512];
      char audio_device[NAME_MAX_LENGTH];
      /* Desktop companion dock layout, one plain row per dock:
       * "<area>,<shown>,<width>,<height>,<tabbed_with>,<raised>" - see
       * ui/drivers/ui_qt.cpp qt_dock_state_*. Toolkit-neutral so the
       * native companions can honour the same rows. */
      char desktop_menu_dock_search[64];
      char desktop_menu_dock_playlists[64];
      char desktop_menu_dock_core[64];
      char desktop_menu_dock_boxart[64];
      char desktop_menu_dock_title[64];
      char desktop_menu_dock_screenshot[64];
      char desktop_menu_dock_logo[64];
      char desktop_menu_dock_core_info[64];
      char desktop_menu_dock_log[64];
      /* The Shortcuts dock (ui/companion/companion_core.h): button
       * order and removed built-ins as comma lists of keys, Qt's
       * pinned Settings pages as "category.duplicate.page" ids. */
      char desktop_menu_shortcuts_order[1024];
      char desktop_menu_shortcuts_removed[256];
      char desktop_menu_shortcuts_pins[2048];
      char desktop_menu_dock_shortcuts[64];
      /* Utility windows, "x,y,w,h" (companion_window_row()). */
      char desktop_menu_core_options_window[48];
      char desktop_menu_shader_params_window[48];
      char desktop_menu_controls_window[48];
      char desktop_menu_cheats_window[48];
      /* The companion's View Options window: "x,y,w,h", honoured when
       * desktop_menu_save_geometry is on. */
      char desktop_menu_options_window[48];
      char camera_device[NAME_MAX_LENGTH];
      /* Address the network command interface binds to. Empty means
       * every interface (the historical behaviour); 127.0.0.1 limits
       * it to this machine. */
      char network_cmd_bind_address[NAME_MAX_LENGTH];
#ifdef HAVE_NETWORKGAMEPAD
      char remote_pad_recent[3][32];
      char remote_pad_names[3][28];
      char remote_pad_name[28];
      char remote_pad_auto[32];
#endif
      char mcp_server_bind_address[NAME_MAX_LENGTH];
      char mcp_server_token[NAME_MAX_LENGTH];
      char netplay_mitm_server[NAME_MAX_LENGTH];
#ifdef HAVE_NETWORKING
#ifdef HAVE_CLOUDSYNC
      char webdav_url[NAME_MAX_LENGTH];
      char webdav_username[NAME_MAX_LENGTH];
      char webdav_password[NAME_MAX_LENGTH];
      char google_drive_refresh_token[2048];
#ifdef HAVE_S3
      char s3_url[NAME_MAX_LENGTH];
      char access_key_id[128];
      char secret_access_key[186]; /* TODO/RESEARCH - check size, ex https://github.com/winscp/winscp/pull/15/files */
#endif
#endif
#endif

      char crt_switch_timings[NAME_MAX_LENGTH];
      char input_reserved_devices[MAX_USERS][NAME_MAX_LENGTH];
      /* the keyboard a port is given, by what it is: see
       * input/common/input_device_pins.h */
      char input_keyboard_device[MAX_USERS][64];
      /* and the mouse */
      char input_mouse_device[MAX_USERS][64];
      /* Each screen's display, by video_windows_display_key(); empty
       * for Auto, VIDEO_WINDOW_DISPLAY_OFF for none */
      char video_screen_display[RETRO_VIDEO_VIEWS_MAX][64];
#ifdef HAVE_VIDEO_WINDOWS
      /* The menu's display when it follows no screen; empty for Auto */
      char video_menu_display[64];
      /* Each HDR slot's display, by video_windows_display_key(); empty
       * when the slot is free */
      char video_hdr_display_name[VIDEO_HDR_DISPLAYS_MAX][64];
      /* The main window's display, as last seen */
      char video_hdr_main_display[64];
#endif

      char youtube_stream_key[PATH_MAX_LENGTH];
      char twitch_stream_key[PATH_MAX_LENGTH];
      char facebook_stream_key[PATH_MAX_LENGTH];
      char kick_stream_key[PATH_MAX_LENGTH];
      /* The device each GPU index named when it was chosen, so a list
       * that has changed order since is noticed rather than silently
       * selecting another GPU. */
      char video_gpu_name_vulkan[NAME_MAX_LENGTH];
      char video_gpu_name_gl[NAME_MAX_LENGTH];
      char video_gpu_name_d3d10[NAME_MAX_LENGTH];
      char video_gpu_name_d3d11[NAME_MAX_LENGTH];
      char video_gpu_name_d3d12[NAME_MAX_LENGTH];
      char video_gpu_name_metal[NAME_MAX_LENGTH];
      char discord_app_id[PATH_MAX_LENGTH];
      char ai_service_url[PATH_MAX_LENGTH];

      char translation_service_url[2048]; /* TODO/FIXME - check size */
#ifdef HAVE_SMBCLIENT
      char smb_client_server_address[256];
      char smb_client_share[256];
      char smb_client_subdir[PATH_MAX_LENGTH];
      char smb_client_username[128];
      char smb_client_password[128];
      char smb_client_workgroup[64];
      char smb_client_realm[128];
      char smb_client_kdc[256];
#endif
#ifdef HAVE_NFSCLIENT
      char nfs_server[256];
      char nfs_export[PATH_MAX_LENGTH];
      char nfs_subdir[PATH_MAX_LENGTH];
#ifdef HAVE_CLOUDSYNC
      char cloud_sync_nfs_subdir[PATH_MAX_LENGTH];
#endif
#endif
#ifdef HAVE_PYROWAVE
      char pyrowave_device_name[64];
#endif
} arrays;

   struct
   {
      char placeholder;

      char username[32];

      char netplay_password[128];
      char netplay_spectate_password[128];

      char streaming_title[512]; /* TODO/FIXME - check size */

      char netplay_server[NAME_MAX_LENGTH];
      char netplay_custom_mitm_server[NAME_MAX_LENGTH];
      char network_buildbot_url[NAME_MAX_LENGTH];
      char network_buildbot_assets_url[NAME_MAX_LENGTH];
      char menu_content_show_settings_password[NAME_MAX_LENGTH];
      char kiosk_mode_password[NAME_MAX_LENGTH];

      char bundle_assets_dst_subdir[DIR_MAX_LENGTH];
      char directory_audio_filter[DIR_MAX_LENGTH];
      char directory_autoconfig[DIR_MAX_LENGTH];
      char directory_video_filter[DIR_MAX_LENGTH];
      char directory_video_shader[DIR_MAX_LENGTH];
      char directory_libretro[DIR_MAX_LENGTH];
      char directory_input_remapping[DIR_MAX_LENGTH];
      char directory_overlay[DIR_MAX_LENGTH];
      char directory_osk_overlay[DIR_MAX_LENGTH];
      char directory_screenshot[DIR_MAX_LENGTH];
      char directory_system[DIR_MAX_LENGTH];
      char directory_nfc_tag[DIR_MAX_LENGTH];
      char directory_dlss[DIR_MAX_LENGTH];
      char directory_fsr[DIR_MAX_LENGTH];
      char directory_xess[DIR_MAX_LENGTH];
      char directory_cache[DIR_MAX_LENGTH];
      char directory_playlist[DIR_MAX_LENGTH];
      char directory_content_favorites[DIR_MAX_LENGTH];
      char directory_content_history[DIR_MAX_LENGTH];
      char directory_content_image_history[DIR_MAX_LENGTH];
      char directory_content_music_history[DIR_MAX_LENGTH];
      char directory_content_video_history[DIR_MAX_LENGTH];
      char directory_runtime_log[DIR_MAX_LENGTH];
      char directory_core_assets[DIR_MAX_LENGTH];
      char directory_assets[DIR_MAX_LENGTH];
#ifdef HAVE_PYROWAVE
      char directory_pyrowave_shaders[DIR_MAX_LENGTH];
#endif
      char directory_dynamic_wallpapers[DIR_MAX_LENGTH];
      char directory_thumbnails[DIR_MAX_LENGTH];
      char directory_menu_config[DIR_MAX_LENGTH];
      char directory_menu_content[DIR_MAX_LENGTH];
#ifdef _3DS
      char directory_bottom_assets[DIR_MAX_LENGTH];
#endif
      char log_dir[DIR_MAX_LENGTH];

#ifdef HAVE_TEST_DRIVERS
      char test_input_file_joypad[PATH_MAX_LENGTH];
      char test_input_file_general[PATH_MAX_LENGTH];
#endif
      char bundle_assets_src[PATH_MAX_LENGTH];
      char bundle_assets_dst[PATH_MAX_LENGTH];
      char path_menu_xmb_font[PATH_MAX_LENGTH];
      char path_menu_ozone_font[PATH_MAX_LENGTH];
      char path_cheat_database[PATH_MAX_LENGTH];
      char path_cheat_user[PATH_MAX_LENGTH];
      char path_content_database[PATH_MAX_LENGTH];
      char path_overlay[PATH_MAX_LENGTH];
#if defined(HAVE_NETWORKGAMEPAD) && defined(HAVE_OVERLAY)
      char remote_pad_overlay[PATH_MAX_LENGTH];
#endif
      char path_osk_overlay[PATH_MAX_LENGTH];
      char path_record_config[PATH_MAX_LENGTH];
      char path_stream_config[PATH_MAX_LENGTH];
      char path_menu_wallpaper[PATH_MAX_LENGTH];
      char path_audio_dsp_plugin[PATH_MAX_LENGTH];
      char path_softfilter_plugin[PATH_MAX_LENGTH];
      char path_nfc_tag[PATH_MAX_LENGTH];
      char path_core_options[PATH_MAX_LENGTH];
      char path_content_favorites[PATH_MAX_LENGTH];
      char desktop_menu_initial_playlist[PATH_MAX_LENGTH];
      char desktop_menu_custom_theme[PATH_MAX_LENGTH];
      char path_content_history[PATH_MAX_LENGTH];
      char path_content_image_history[PATH_MAX_LENGTH];
      char path_content_music_history[PATH_MAX_LENGTH];
      char path_content_video_history[PATH_MAX_LENGTH];
      char path_libretro_info[PATH_MAX_LENGTH];
      char path_cheat_settings[PATH_MAX_LENGTH];
      char path_font[PATH_MAX_LENGTH];
      char path_rgui_theme_preset[PATH_MAX_LENGTH];
#ifdef HAVE_VULKAN_CUSTOM_DRIVER
      char path_vulkan_driver[PATH_MAX_LENGTH];
#endif
      char app_icon[PATH_MAX_LENGTH];

      char browse_url[4096];      /* TODO/FIXME - check size */
      char path_stream_url[8192]; /* TODO/FIXME - check size */
   } paths;



   uint8_t flags;

   /* Owned by the live configuration. */
   gfx_media_shortcut_t *media_extra;
   unsigned media_extra_count;
} settings_t;

/* State slots run 0..999 at most; 'Save State: Slot Size' sets how
 * many of them the hotkeys and the menu reach */
#define SAVESTATE_SLOT_COUNT_MAX 1000
/* A hand-edited 0 or a count past SAVESTATE_SLOT_COUNT_MAX reads as
 * the maximum: the slot dropdown's date table has that many rows */
#define SETTINGS_SAVESTATE_SLOT_SIZE(s) \
   (((s)->uints.savestate_slot_size - 1u < SAVESTATE_SLOT_COUNT_MAX) \
    ? (int)(s)->uints.savestate_slot_size : SAVESTATE_SLOT_COUNT_MAX)

/**
 * config_get_default_camera:
 *
 * Gets default camera driver.
 *
 * Returns: Default camera driver.
 **/
const char *config_get_default_camera(void);

/**
 * config_get_default_bluetooth:
 *
 * Gets default bluetooth driver.
 *
 * Returns: Default bluetooth driver.
 **/
const char *config_get_default_bluetooth(void);

/**
 * config_get_default_wifi:
 *
 * Gets default wifi driver.
 *
 * Returns: Default wifi driver.
 **/
const char *config_get_default_wifi(void);

/**
 * config_get_default_location:
 *
 * Gets default location driver.
 *
 * Returns: Default location driver.
 **/
const char *config_get_default_location(void);

/**
 * config_get_default_video:
 *
 * Gets default video driver.
 *
 * Returns: Default video driver.
 **/
const char *config_get_default_video(void);

/**
 * config_get_default_audio:
 *
 * Gets default audio driver.
 *
 * Returns: Default audio driver.
 **/
const char *config_get_default_audio(void);

#if defined(HAVE_MICROPHONE)
/**
 * config_get_default_microphone:
 *
 * Gets default microphone driver.
 *
 * Returns: Default microphone driver.
 **/
const char *config_get_default_microphone(void);
#endif

/**
 * config_get_default_audio_resampler:
 *
 * Gets default audio resampler driver.
 *
 * Returns: Default audio resampler driver.
 **/
const char *config_get_default_audio_resampler(void);

/**
 * config_get_default_input:
 *
 * Gets default input driver.
 *
 * Returns: Default input driver.
 **/
const char *config_get_default_input(void);

/**
 * config_get_default_joypad:
 *
 * Gets default input joypad driver.
 *
 * Returns: Default input joypad driver.
 **/
const char *config_get_default_joypad(void);

/**
 * config_get_default_menu:
 *
 * Gets default menu driver.
 *
 * Returns: Default menu driver.
 **/
const char *config_get_default_menu(void);

const char *config_get_default_midi(void);
const char *config_get_midi_driver_options(void);

const char *config_get_default_record(void);

#ifdef HAVE_CONFIGFILE
/**
 * config_load_override:
 *
 * Tries to append game-specific and core-specific configuration.
 * These settings will always have precedence, thus this feature
 * can be used to enforce overrides.
 *
 * Returns: false if there was an error or no action was performed.
 *
 */
bool config_load_override(void *data);

/**
 * config_load_override_file:
 *
 * Tries to load specified configuration file.
 * These settings will always have precedence, thus this feature
 * can be used to enforce overrides.
 *
 * Returns: false if there was an error or no action was performed.
 *
 */
bool config_load_override_file(const char *path);

/**
 * config_unload_override:
 *
 * Unloads configuration overrides if overrides are active.
 *
 *
 * Returns: false if there was an error.
 */
bool config_unload_override(void);

/**
 * config_load_remap:
 *
 * Tries to append game-specific and core-specific remap files.
 *
 * Returns: false if there was an error or no action was performed.
 *
 */
bool config_load_remap(const char *directory_input_remapping,
      void *data);

/**
 * config_get_autoconf_profile_filename:
 * @device_name       : Input device name
 * @user              : Controller number to save
 * Fills buf with the autoconf profile file name (including driver dir if needed).
 **/

void config_get_autoconf_profile_filename(
      const char *device_name, unsigned user, char *s, size_t len);
/**
 * config_save_autoconf_profile:
 * @device_name       : Input device name
 * @user              : Port whose binds are saved
 * Writes a controller autoconf file to disk for the
 * device assigned to @user.
 **/
bool config_save_autoconf_profile(const char *device_name, unsigned user);

/**
 * config_save_file:
 * @path            : Path that shall be written to.
 *
 * Writes a config file to disk.
 *
 * Returns: true (1) on success, otherwise returns false (0).
 **/
bool config_save_file(const char *path);

#if defined(HAVE_KEYCHAIN) && defined(HAVE_CRYPTO) && defined(HAVE_CONFIGFILE)
/* After a keychain unlock: open the credentials sealed on another
 * machine and put them into the running settings. Returns how many. */
unsigned config_keychain_reapply(void);
#endif

/**
 * config_save_overrides:
 * @path            : Path that shall be written to.
 *
 * Writes a config file override to disk.
 *
 * Returns: true (1) on success, (-1) if nothing to write, (-2) if there may
 * be one that could not be read as the content was started, which is left
 * as it is, otherwise returns false (0).
 **/
int8_t config_save_overrides(enum override_type type,
      void *data, bool remove, const char *path);

/* Replaces currently loaded configuration file with
 * another one. Will load a dummy core to flush state
 * properly. */
bool config_replace(bool config_save_on_exit, char *path);
#endif

bool config_overlay_enable_default(void);

#if defined(__APPLE__) && defined(HAVE_VULKAN)
bool config_metal_arg_buffers_default(void);
#endif

void config_reset_video_screen_xr(settings_t *settings, unsigned first, unsigned count);

/* The headset's menu back in front of screen 1. */
void config_reset_video_menu_xr(settings_t *settings);

struct video_screen_xr;
/* Edit Screens' reads and writes of a screen's place, or the menu's,
 * as the Headset rows keep them. A write normalises, marks
 * the settings modified (a views core's screen: its own store) and
 * leaves Visible alone; NULL writes a screen's built-in placement and
 * Visible, as Reset Screen does, or puts the menu back in front of
 * screen 1. The menu's read is false while it follows screen 1. */
void config_get_video_screen_xr(unsigned screen, struct video_screen_xr *out);
bool config_get_video_menu_xr(struct video_screen_xr *out);
void config_set_video_screen_xr(unsigned screen,
      const struct video_screen_xr *values);
void config_set_video_menu_xr(const struct video_screen_xr *values);

#ifdef HAVE_CONFIGFILE
struct video_layout_set;
struct video_screen_prefs;
struct video_screen_shaders;
/* $CONFIG/<library_name>/<library_name>.screens.cfg, $CONFIG as
 * overrides and core options find it, into @prefs, which the caller has
 * cleared: each valid entry marked set, the default layout's under the
 * global settings' keys and a display's under video_layout_display%u_;
 * layouts_in_use when the file has a layout, in_use when it has a screen's
 * key, valid or not. A Shader's path goes to @shaders as written; NULL
 * @shaders: a path is no entry. False with no file or no name. */
bool config_load_video_screen_prefs(const char *library_name,
      struct video_screen_prefs *prefs, struct video_screen_shaders *shaders);

/* @prefs to that file when it or its layouts are dirty: only the entries
 * set, a File Shader as its path in @shaders, making the core's directory
 * first; with none set, the file is removed. Clears both once written.
 * True when that was done; false when neither was dirty or it failed. */
bool config_save_video_screen_prefs(const char *library_name,
      struct video_screen_prefs *prefs,
      const struct video_screen_shaders *shaders);

/* $CONFIG/<library_name>/layouts/<game>.layouts.cfg into @set, which the
 * caller has cleared: the layouts alone, under the keys they have in the
 * core's file. False, @set still clear, without a usable value or a name. */
bool config_load_video_game_layouts(const char *library_name,
      const char *game, struct video_layout_set *set);

/* @set to that file when dirty, creating its directory on write only.
 * With nothing set, removes the file. Clears dirty on a successful write
 * or removal, including confirmed absence. False on failure.
 * Writing confirms <game>.layouts.cfg.tmp absent or unlinked and stages
 * via fopen_utf8, requiring a native filesystem $CONFIG (including
 * Android's ordinary native Config path); a $CONFIG backed by an Android
 * Storage Access Framework document tree cannot confirm an absent .tmp or
 * stage fopen_utf8 writes and fails closed (existing loose files there
 * still load and remove). */
bool config_save_video_game_layouts(const char *library_name,
      const char *game, struct video_layout_set *set);
#endif

void config_set_defaults(settings_t *target);

#ifdef ANDROID
/* Defined in frontend/drivers/platform_unix.c.  Sets the drivers and
 * audio latency the device is best served by, as the settings' own
 * values over the built-in defaults: on a fresh install's first start,
 * and on "Reset to Default Configuration". */
void android_apply_device_defaults(settings_t *settings);
#endif

void config_load(void);

#if !defined(HAVE_DYNAMIC)
/* Salamander config file contains a single
 * entry (libretro_path), which is linked to
 * RARCH_PATH_CORE
 * > Used to select which core to load
 *   when launching a salamander build */
void config_load_file_salamander(void);
void config_save_file_salamander(void);
void config_clear_salamander_pending(void);
#endif

void retroarch_config_init(void);

void retroarch_config_deinit(void);

#ifdef HAVE_OVERLAY
const char *config_overlay_path(void);
const char *config_overlay_directory(void);
unsigned config_overlay_area_method(bool abxy, unsigned *sensitivity);
#ifdef HAVE_NETWORKGAMEPAD
const char *config_remote_overlay_path(void);
void config_set_remote_overlay_path(const char *path);
#endif
void config_set_overlay_path(const char *path);
#endif

settings_t *config_get_ptr(void);

/* Select by content orientation, independent of display rotation.
 * Keep the caller's const qualification on the selected viewport. */
#define VIDEO_CUSTOM_VIEWPORT(settings, core_rotation) \
   (((settings)->bools.video_custom_viewport_vertical && ((core_rotation) & 1u)) \
      ? &(settings)->video_vp_custom_vertical : &(settings)->video_vp_custom)

#ifdef HAVE_LAKKA
const char *config_get_all_timezones(void);
void config_set_timezone(char *timezone);
#endif

bool input_config_bind_map_get_valid(unsigned bind_index);

void input_config_parse_joy_button(
      char *s,
      void *data, const char *prefix,
      const char *btn, void *bind_data,
      void *label_data);

void input_config_parse_joy_axis(
      char *s,
      void *conf_data, const char *prefix,
      const char *axis, void *bind_data,
      void *label_data);

struct retro_keybind;
struct input_bind_label;

/* The users some key of @conf_data (a config_file_t) names, as bits; the
 * first always counts. @names, if given: whether any bind is named. */
uint32_t input_config_users_named(const void *conf_data, bool *names);

/* Writes the key @user's bind @id has in a configuration file. Returns
 * its length, or 0 when the file has none for it. */
size_t input_config_bind_key(char *s, size_t len, unsigned user, unsigned id);

/* Reads that bind over @bind: the key code under @key, the rest under
 * @key with an ending written after its @_len. @names, if given, gets
 * copies of the button's and the axis' name, where the file has them. */
void input_config_read_bind(void *conf_data, char *key, size_t _len,
      size_t len, struct retro_keybind *bind, struct input_bind_label *names);

void input_config_get_prefix(char *s, char len, char user, bool meta);

RETRO_END_DECLS

#endif
