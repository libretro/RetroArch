/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2014-2017 - Jean-André Santoni
 *  Copyright (C) 2015-2019 - Andrés Suárez (input remapping + other things)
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

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <ctype.h>
#include <float.h>
#include <math.h>

#include <libretro.h>
#include <file/archive_mount.h>
#include <file/config_file.h>
#include <file/file_path.h>
#include <retro_atomic.h>
#include <compat/strl.h>
#include <compat/posix_string.h>
#include <string/stdstring.h>
#include <streams/file_stream.h>
#include <streams/rzip_stream.h>
#include <vfs/vfs_implementation.h>

#ifdef HAVE_SSL
#include <net/net_socket_ssl.h>
#endif

#include "file_path_special.h"
#include "input/overlay_v2_builtin.h"
#include "command.h"
#include "configuration.h"
#include "settings/player_analog.h"
#ifdef HAVE_DSHOW_CAMERA
#include "camera/drivers/mf_camera.h"
#endif
#include "configuration_baseline.h"
#include "gfx/video_views.h"
#include "gfx/video_windows.h"
#include "content.h"
#include "config.def.h"
#include "config.features.h"
#include "input/input_keymaps.h"
#include "input/input_remapping.h"
#include "input/input_driver.h"
#ifdef HAVE_MENU
#include "setting_list.h"
#include "menu/menu_driver.h"
#endif
#include "led/led_defines.h"
#include "msg_hash_lbl_str.h"
#include "defaults.h"
#include "core.h"
#include "core_session.h"
#include "paths.h"
#include "retroarch.h"
#include "verbosity.h"

#include "audio/audio_driver.h"
#include "record/record_driver.h"
#include "gfx/gfx_animation.h"

#include "tasks/task_content.h"

#ifdef __PS3__
#include "frontend/drivers/platform_ps3_paths.h"
#endif

/* The keychain seals values with libretro-common/crypto, which the
 * small consoles leave out; without it the file stays in the clear. */
#if defined(HAVE_KEYCHAIN) && !defined(HAVE_CRYPTO)
#undef HAVE_KEYCHAIN
#endif
#if defined(HAVE_CONFIGFILE) && defined(HAVE_KEYCHAIN)
#include <file/keychain.h>
#endif
#include "tasks/tasks_internal.h"
#include "accessibility.h"
#ifdef ANDROID
/* Defined in frontend/drivers/platform_unix.c; declared here rather
 * than via platform_unix.h, whose JNI includes host-side tooling
 * cannot preprocess. */
void android_app_set_window_settings(bool notch_write_over,
      bool auto_mouse_grab);
#endif

#include "list_special.h"

#if defined(__WINRT__) || defined(WINAPI_FAMILY) && WINAPI_FAMILY == WINAPI_FAMILY_PHONE_APP
#include "os/uwp/uwp_func.h"
#endif

#include "os/lakka/lakka.h"

#ifdef HAVE_LAKKA_SWITCH
#include "os/lakka/lakka-switch.h"
#endif

#if defined(HAVE_LIBNX)
#include "os/libnx/switch_performance_profiles.h"
#endif

#if __APPLE__
#include "ui/drivers/cocoa/apple_platform.h"
#endif
#include "ui/ui_companion_driver.h"

#ifdef HAVE_LAKKA
#include <time.h>
#ifdef __MACH__
#include <TargetConditionals.h>
#endif
#endif

#ifdef HAVE_VIDEO_WINDOWS
/* While an override loads or unloads, the per-display HDR slots are
 * left as they are: neither the defaults nor a file's keys touch them,
 * so an edit made while one is active is kept. App thread only. */
static bool config_hdr_displays_held;
#endif

/* Compile-time upper bounds for setting array sizes.
 * These must be >= the actual count returned by the corresponding
 * populate_settings_* functions, including the +MAX_USERS slack in
 * populate_settings_array.  They are used so each populate function
 * can do a single exact-size malloc instead of the old
 * sizeof(struct)/sizeof(placeholder) over-estimate. */
#define SETTINGS_BOOL_COUNT_MAX   640
#define SETTINGS_INT_COUNT_MAX     64
#define SETTINGS_UINT_COUNT_MAX   512
#define SETTINGS_FLOAT_COUNT_MAX  128
#define SETTINGS_SIZE_COUNT_MAX     8
/* (three a user: the reserved device, and the keyboard and the mouse
 * a port is pinned to) */
#define SETTINGS_ARRAY_COUNT_MAX  (128 + 3 * MAX_USERS)
#define SETTINGS_PATH_COUNT_MAX   128

enum video_driver_enum
{
   VIDEO_GL                 = 0,
   VIDEO_GL1,
   VIDEO_GL_CORE,
   VIDEO_VULKAN,
   VIDEO_METAL,
   VIDEO_DRM,
   VIDEO_XVIDEO,
   VIDEO_SDL,
   VIDEO_SDL2,
   VIDEO_SDL3,
   VIDEO_SDL_DINGUX,
   VIDEO_SDL_RS90,
   VIDEO_EXT,
   VIDEO_WII,
   VIDEO_WIIU,
   VIDEO_XENON360,
   VIDEO_PSP1,
   VIDEO_GXM,
   VIDEO_PS2,
   VIDEO_CTR,
   VIDEO_SWITCH,
   VIDEO_D3D8,
   VIDEO_D3D9_CG,
   VIDEO_D3D9_HLSL,
   VIDEO_D3D10,
   VIDEO_D3D11,
   VIDEO_D3D12,
   VIDEO_VG,
   VIDEO_OMAP,
   VIDEO_EXYNOS,
   VIDEO_SUNXI,
   VIDEO_DISPMANX,
   VIDEO_CACA,
   VIDEO_GDI,
   VIDEO_VGA,
   VIDEO_FPGA,
   VIDEO_RSX,
   VIDEO_NULL
};

enum audio_driver_enum
{
   AUDIO_RSOUND             = VIDEO_NULL + 1,
   AUDIO_AUDIOIO,
   AUDIO_OSS,
   AUDIO_ALSA,
   AUDIO_TINYALSA,
   AUDIO_ROAR,
   AUDIO_AL,
   AUDIO_SL,
   AUDIO_JACK,
   AUDIO_SDL,
   AUDIO_SDL2,
   AUDIO_SDL3,
   AUDIO_XAUDIO,
   AUDIO_PULSE,
   AUDIO_EXT,
   AUDIO_DSOUND,
   AUDIO_WAVEOUT,
   AUDIO_WASAPI,
   AUDIO_COREAUDIO,
   AUDIO_PS3,
   AUDIO_XENON360,
   AUDIO_WII,
   AUDIO_WIIU,
   AUDIO_RWEBAUDIO,
   AUDIO_AUDIOWORKLET,
   AUDIO_PSP,
   AUDIO_PS2,
   AUDIO_CTR,
   AUDIO_SWITCH,
   AUDIO_PIPEWIRE,
   AUDIO_NULL
};

enum microphone_driver_enum
{
   MICROPHONE_ALSA = AUDIO_NULL + 1,
   MICROPHONE_SDL2,
   MICROPHONE_SDL3,
   MICROPHONE_WASAPI,
   MICROPHONE_PIPEWIRE,
   MICROPHONE_PULSE,
   MICROPHONE_JACK,
   MICROPHONE_OPENAL,
   MICROPHONE_TINYALSA,
   MICROPHONE_AAUDIO,
   MICROPHONE_COREAUDIO,
   MICROPHONE_OPENSL,
   MICROPHONE_OSS,
   MICROPHONE_AUDIOIO,
   MICROPHONE_WAVEIN,
   MICROPHONE_VITA,
   MICROPHONE_SWITCH,
   MICROPHONE_WEBAUDIO,
   MICROPHONE_NULL
};

enum audio_resampler_driver_enum
{
   AUDIO_RESAMPLER_CC       = MICROPHONE_NULL + 1,
   AUDIO_RESAMPLER_SINC,
   AUDIO_RESAMPLER_NEAREST,
   AUDIO_RESAMPLER_NULL
};

enum input_driver_enum
{
   INPUT_ANDROID            = AUDIO_RESAMPLER_NULL + 1,
   INPUT_SDL,
   INPUT_SDL2,
   INPUT_SDL3,
   INPUT_SDL_DINGUX,
   INPUT_X,
   INPUT_WAYLAND,
   INPUT_DINPUT,
   INPUT_PS4,
   INPUT_PS3,
   INPUT_PSP,
   INPUT_PS2,
   INPUT_CTR,
   INPUT_SWITCH,
   INPUT_XENON360,
   INPUT_WII,
   INPUT_WIIU,
   INPUT_XINPUT,
   INPUT_UWP,
   INPUT_UDEV,
   INPUT_LINUXRAW,
   INPUT_COCOA,
   INPUT_QNX,
   INPUT_RWEBINPUT,
   INPUT_DOS,
   INPUT_WINRAW,
   INPUT_WIN32,
   INPUT_NULL
};

enum joypad_driver_enum
{
   JOYPAD_PS3               = INPUT_NULL + 1,
   JOYPAD_XINPUT,
   JOYPAD_GX,
   JOYPAD_WIIU,
   JOYPAD_XDK,
   JOYPAD_PS4,
   JOYPAD_PSP,
   JOYPAD_PS2,
   JOYPAD_CTR,
   JOYPAD_SWITCH,
   JOYPAD_DINPUT,
   JOYPAD_WINMM,
   JOYPAD_UDEV,
   JOYPAD_LINUXRAW,
   JOYPAD_ANDROID,
   JOYPAD_SDL,
   JOYPAD_SDL_DINGUX,
   JOYPAD_DOS,
   JOYPAD_HID,
   JOYPAD_QNX,
   JOYPAD_RWEBPAD,
   JOYPAD_MFI,
   JOYPAD_WINRAW,
   JOYPAD_NULL
};

enum camera_driver_enum
{
   CAMERA_V4L2              = JOYPAD_NULL + 1,
   CAMERA_RWEBCAM,
   CAMERA_ANDROID,
   CAMERA_AVFOUNDATION,
   CAMERA_PIPEWIRE,
   CAMERA_FFMPEG,
   CAMERA_DSHOW,
   CAMERA_NULL
};

enum bluetooth_driver_enum
{
   BLUETOOTH_BLUETOOTHCTL   = CAMERA_NULL + 1,
   BLUETOOTH_BLUEZ,
   BLUETOOTH_WINDOWS,
   BLUETOOTH_NULL
};

enum wifi_driver_enum
{
   WIFI_CONNMANCTL          = BLUETOOTH_NULL + 1,
   WIFI_NMCLI,
   WIFI_NULL
};

enum location_driver_enum
{
   LOCATION_ANDROID         = WIFI_NULL + 1,
   LOCATION_CORELOCATION,
   LOCATION_NULL
};

enum osk_driver_enum
{
   OSK_PS3                  = LOCATION_NULL + 1,
   OSK_NULL
};

enum menu_driver_enum
{
   MENU_RGUI                = OSK_NULL + 1,
   MENU_MATERIALUI,
   MENU_XMB,
   MENU_STRIPES,
   MENU_OZONE,
   MENU_PIX16,
   MENU_NULL
};

enum record_driver_enum
{
   RECORD_FFMPEG            = MENU_NULL + 1,
   RECORD_MEDIACODEC,
   RECORD_WAV,
   RECORD_NULL
};

enum midi_driver_enum
{
   MIDI_WINMM               = RECORD_NULL + 1,
   MIDI_ALSA,
   MIDI_COREMIDI,
   MIDI_PIPEWIRE,
   MIDI_NULL
};

#define DECLARE_BIND(base, bind, desc) { #base, desc, 0, bind, true, sizeof(#base) }
#define DECLARE_META_BIND(level, base, bind, desc) { #base, desc, level, bind, true, sizeof(#base) }

const struct input_bind_map input_config_bind_map[RARCH_BIND_LIST_END_NULL] = {
   DECLARE_BIND(b,                             RETRO_DEVICE_ID_JOYPAD_B,     MENU_ENUM_LABEL_VALUE_INPUT_JOYPAD_B),
   DECLARE_BIND(y,                             RETRO_DEVICE_ID_JOYPAD_Y,     MENU_ENUM_LABEL_VALUE_INPUT_JOYPAD_Y),
   DECLARE_BIND(select,                        RETRO_DEVICE_ID_JOYPAD_SELECT,MENU_ENUM_LABEL_VALUE_INPUT_JOYPAD_SELECT),
   DECLARE_BIND(start,                         RETRO_DEVICE_ID_JOYPAD_START, MENU_ENUM_LABEL_VALUE_INPUT_JOYPAD_START),
   DECLARE_BIND(up,                            RETRO_DEVICE_ID_JOYPAD_UP,    MENU_ENUM_LABEL_VALUE_INPUT_JOYPAD_UP),
   DECLARE_BIND(down,                          RETRO_DEVICE_ID_JOYPAD_DOWN,  MENU_ENUM_LABEL_VALUE_INPUT_JOYPAD_DOWN),
   DECLARE_BIND(left,                          RETRO_DEVICE_ID_JOYPAD_LEFT,  MENU_ENUM_LABEL_VALUE_INPUT_JOYPAD_LEFT),
   DECLARE_BIND(right,                         RETRO_DEVICE_ID_JOYPAD_RIGHT, MENU_ENUM_LABEL_VALUE_INPUT_JOYPAD_RIGHT),
   DECLARE_BIND(a,                             RETRO_DEVICE_ID_JOYPAD_A,     MENU_ENUM_LABEL_VALUE_INPUT_JOYPAD_A),
   DECLARE_BIND(x,                             RETRO_DEVICE_ID_JOYPAD_X,     MENU_ENUM_LABEL_VALUE_INPUT_JOYPAD_X),
   DECLARE_BIND(l,                             RETRO_DEVICE_ID_JOYPAD_L,     MENU_ENUM_LABEL_VALUE_INPUT_JOYPAD_L),
   DECLARE_BIND(r,                             RETRO_DEVICE_ID_JOYPAD_R,     MENU_ENUM_LABEL_VALUE_INPUT_JOYPAD_R),
   DECLARE_BIND(l2,                            RETRO_DEVICE_ID_JOYPAD_L2,    MENU_ENUM_LABEL_VALUE_INPUT_JOYPAD_L2),
   DECLARE_BIND(r2,                            RETRO_DEVICE_ID_JOYPAD_R2,    MENU_ENUM_LABEL_VALUE_INPUT_JOYPAD_R2),
   DECLARE_BIND(l3,                            RETRO_DEVICE_ID_JOYPAD_L3,    MENU_ENUM_LABEL_VALUE_INPUT_JOYPAD_L3),
   DECLARE_BIND(r3,                            RETRO_DEVICE_ID_JOYPAD_R3,    MENU_ENUM_LABEL_VALUE_INPUT_JOYPAD_R3),
   DECLARE_BIND(l_x_plus,                      RARCH_ANALOG_LEFT_X_PLUS,     MENU_ENUM_LABEL_VALUE_INPUT_ANALOG_LEFT_X_PLUS),
   DECLARE_BIND(l_x_minus,                     RARCH_ANALOG_LEFT_X_MINUS,    MENU_ENUM_LABEL_VALUE_INPUT_ANALOG_LEFT_X_MINUS),
   DECLARE_BIND(l_y_plus,                      RARCH_ANALOG_LEFT_Y_PLUS,     MENU_ENUM_LABEL_VALUE_INPUT_ANALOG_LEFT_Y_PLUS),
   DECLARE_BIND(l_y_minus,                     RARCH_ANALOG_LEFT_Y_MINUS,    MENU_ENUM_LABEL_VALUE_INPUT_ANALOG_LEFT_Y_MINUS),
   DECLARE_BIND(r_x_plus,                      RARCH_ANALOG_RIGHT_X_PLUS,    MENU_ENUM_LABEL_VALUE_INPUT_ANALOG_RIGHT_X_PLUS),
   DECLARE_BIND(r_x_minus,                     RARCH_ANALOG_RIGHT_X_MINUS,   MENU_ENUM_LABEL_VALUE_INPUT_ANALOG_RIGHT_X_MINUS),
   DECLARE_BIND(r_y_plus,                      RARCH_ANALOG_RIGHT_Y_PLUS,    MENU_ENUM_LABEL_VALUE_INPUT_ANALOG_RIGHT_Y_PLUS),
   DECLARE_BIND(r_y_minus,                     RARCH_ANALOG_RIGHT_Y_MINUS,   MENU_ENUM_LABEL_VALUE_INPUT_ANALOG_RIGHT_Y_MINUS),

   DECLARE_BIND(gun_trigger,                   RARCH_LIGHTGUN_TRIGGER,       MENU_ENUM_LABEL_VALUE_INPUT_LIGHTGUN_TRIGGER),
   DECLARE_BIND(gun_offscreen_shot,            RARCH_LIGHTGUN_RELOAD,        MENU_ENUM_LABEL_VALUE_INPUT_LIGHTGUN_RELOAD),
   DECLARE_BIND(gun_aux_a,                     RARCH_LIGHTGUN_AUX_A,         MENU_ENUM_LABEL_VALUE_INPUT_LIGHTGUN_AUX_A),
   DECLARE_BIND(gun_aux_b,                     RARCH_LIGHTGUN_AUX_B,         MENU_ENUM_LABEL_VALUE_INPUT_LIGHTGUN_AUX_B),
   DECLARE_BIND(gun_aux_c,                     RARCH_LIGHTGUN_AUX_C,         MENU_ENUM_LABEL_VALUE_INPUT_LIGHTGUN_AUX_C),
   DECLARE_BIND(gun_start,                     RARCH_LIGHTGUN_START,         MENU_ENUM_LABEL_VALUE_INPUT_LIGHTGUN_START),
   DECLARE_BIND(gun_select,                    RARCH_LIGHTGUN_SELECT,        MENU_ENUM_LABEL_VALUE_INPUT_LIGHTGUN_SELECT),
   DECLARE_BIND(gun_dpad_up,                   RARCH_LIGHTGUN_DPAD_UP,       MENU_ENUM_LABEL_VALUE_INPUT_LIGHTGUN_DPAD_UP),
   DECLARE_BIND(gun_dpad_down,                 RARCH_LIGHTGUN_DPAD_DOWN,     MENU_ENUM_LABEL_VALUE_INPUT_LIGHTGUN_DPAD_DOWN),
   DECLARE_BIND(gun_dpad_left,                 RARCH_LIGHTGUN_DPAD_LEFT,     MENU_ENUM_LABEL_VALUE_INPUT_LIGHTGUN_DPAD_LEFT),
   DECLARE_BIND(gun_dpad_right,                RARCH_LIGHTGUN_DPAD_RIGHT,    MENU_ENUM_LABEL_VALUE_INPUT_LIGHTGUN_DPAD_RIGHT),

   DECLARE_BIND(turbo,                         RARCH_TURBO_ENABLE,           MENU_ENUM_LABEL_VALUE_INPUT_TURBO),
   DECLARE_BIND(hold,                          RARCH_HOLD_ENABLE,            MENU_ENUM_LABEL_VALUE_INPUT_HOLD),

   DECLARE_META_BIND(2, enable_hotkey,         RARCH_ENABLE_HOTKEY,          MENU_ENUM_LABEL_VALUE_INPUT_META_ENABLE_HOTKEY),
   DECLARE_META_BIND(1, menu_toggle,           RARCH_MENU_TOGGLE,            MENU_ENUM_LABEL_VALUE_INPUT_META_MENU_TOGGLE),
#ifdef HAVE_LAKKA
   DECLARE_META_BIND(2, exit_emulator,         RARCH_QUIT_KEY,               MENU_ENUM_LABEL_VALUE_INPUT_META_RESTART_KEY),
#else
   DECLARE_META_BIND(2, exit_emulator,         RARCH_QUIT_KEY,               MENU_ENUM_LABEL_VALUE_INPUT_META_QUIT_KEY),
#endif
   DECLARE_META_BIND(2, close_content,         RARCH_CLOSE_CONTENT_KEY,      MENU_ENUM_LABEL_VALUE_INPUT_META_CLOSE_CONTENT_KEY),
   DECLARE_META_BIND(2, reset,                 RARCH_RESET,                  MENU_ENUM_LABEL_VALUE_INPUT_META_RESET),
   DECLARE_META_BIND(1, toggle_fast_forward,   RARCH_FAST_FORWARD_KEY,       MENU_ENUM_LABEL_VALUE_INPUT_META_FAST_FORWARD_KEY),
   DECLARE_META_BIND(2, hold_fast_forward,     RARCH_FAST_FORWARD_HOLD_KEY,  MENU_ENUM_LABEL_VALUE_INPUT_META_FAST_FORWARD_HOLD_KEY),
   DECLARE_META_BIND(1, toggle_slowmotion,     RARCH_SLOWMOTION_KEY,         MENU_ENUM_LABEL_VALUE_INPUT_META_SLOWMOTION_KEY),
   DECLARE_META_BIND(2, hold_slowmotion,       RARCH_SLOWMOTION_HOLD_KEY,    MENU_ENUM_LABEL_VALUE_INPUT_META_SLOWMOTION_HOLD_KEY),
   DECLARE_META_BIND(1, rewind,                RARCH_REWIND,                 MENU_ENUM_LABEL_VALUE_INPUT_META_REWIND),
   DECLARE_META_BIND(2, pause_toggle,          RARCH_PAUSE_TOGGLE,           MENU_ENUM_LABEL_VALUE_INPUT_META_PAUSE_TOGGLE),
   DECLARE_META_BIND(2, frame_advance,         RARCH_FRAMEADVANCE,           MENU_ENUM_LABEL_VALUE_INPUT_META_FRAMEADVANCE),

   DECLARE_META_BIND(2, audio_mute,            RARCH_MUTE,                   MENU_ENUM_LABEL_VALUE_INPUT_META_MUTE),
   DECLARE_META_BIND(2, volume_up,             RARCH_VOLUME_UP,              MENU_ENUM_LABEL_VALUE_INPUT_META_VOLUME_UP),
   DECLARE_META_BIND(2, volume_down,           RARCH_VOLUME_DOWN,            MENU_ENUM_LABEL_VALUE_INPUT_META_VOLUME_DOWN),

   DECLARE_META_BIND(1, load_state,            RARCH_LOAD_STATE_KEY,         MENU_ENUM_LABEL_VALUE_INPUT_META_LOAD_STATE_KEY),
   DECLARE_META_BIND(1, save_state,            RARCH_SAVE_STATE_KEY,         MENU_ENUM_LABEL_VALUE_INPUT_META_SAVE_STATE_KEY),
   DECLARE_META_BIND(2, state_slot_increase,   RARCH_STATE_SLOT_PLUS,        MENU_ENUM_LABEL_VALUE_INPUT_META_STATE_SLOT_PLUS),
   DECLARE_META_BIND(2, state_slot_decrease,   RARCH_STATE_SLOT_MINUS,       MENU_ENUM_LABEL_VALUE_INPUT_META_STATE_SLOT_MINUS),

   DECLARE_META_BIND(1, play_replay,           RARCH_PLAY_REPLAY_KEY,        MENU_ENUM_LABEL_VALUE_INPUT_META_PLAY_REPLAY_KEY),
   DECLARE_META_BIND(1, record_replay,         RARCH_RECORD_REPLAY_KEY,      MENU_ENUM_LABEL_VALUE_INPUT_META_RECORD_REPLAY_KEY),
   DECLARE_META_BIND(1, halt_replay,           RARCH_HALT_REPLAY_KEY,        MENU_ENUM_LABEL_VALUE_INPUT_META_HALT_REPLAY_KEY),
   DECLARE_META_BIND(1, save_replay_checkpoint,RARCH_SAVE_REPLAY_CHECKPOINT_KEY, MENU_ENUM_LABEL_VALUE_INPUT_META_SAVE_REPLAY_CHECKPOINT_KEY),
   DECLARE_META_BIND(1, prev_replay_checkpoint,RARCH_PREV_REPLAY_CHECKPOINT_KEY, MENU_ENUM_LABEL_VALUE_INPUT_META_PREV_REPLAY_CHECKPOINT_KEY),
   DECLARE_META_BIND(1, next_replay_checkpoint,RARCH_NEXT_REPLAY_CHECKPOINT_KEY, MENU_ENUM_LABEL_VALUE_INPUT_META_NEXT_REPLAY_CHECKPOINT_KEY),
   DECLARE_META_BIND(2, replay_slot_increase,  RARCH_REPLAY_SLOT_PLUS,       MENU_ENUM_LABEL_VALUE_INPUT_META_REPLAY_SLOT_PLUS),
   DECLARE_META_BIND(2, replay_slot_decrease,  RARCH_REPLAY_SLOT_MINUS,      MENU_ENUM_LABEL_VALUE_INPUT_META_REPLAY_SLOT_MINUS),

   DECLARE_META_BIND(2, disk_eject_toggle,     RARCH_DISK_EJECT_TOGGLE,      MENU_ENUM_LABEL_VALUE_INPUT_META_DISK_EJECT_TOGGLE),
   DECLARE_META_BIND(2, disk_next,             RARCH_DISK_NEXT,              MENU_ENUM_LABEL_VALUE_INPUT_META_DISK_NEXT),
   DECLARE_META_BIND(2, disk_prev,             RARCH_DISK_PREV,              MENU_ENUM_LABEL_VALUE_INPUT_META_DISK_PREV),

   DECLARE_META_BIND(2, shader_toggle,         RARCH_SHADER_TOGGLE,          MENU_ENUM_LABEL_VALUE_INPUT_META_SHADER_TOGGLE),
   DECLARE_META_BIND(2, shader_hold,           RARCH_SHADER_HOLD,            MENU_ENUM_LABEL_VALUE_INPUT_META_SHADER_HOLD),
   DECLARE_META_BIND(2, shader_next,           RARCH_SHADER_NEXT,            MENU_ENUM_LABEL_VALUE_INPUT_META_SHADER_NEXT),
   DECLARE_META_BIND(2, shader_prev,           RARCH_SHADER_PREV,            MENU_ENUM_LABEL_VALUE_INPUT_META_SHADER_PREV),

   DECLARE_META_BIND(2, cheat_toggle,          RARCH_CHEAT_TOGGLE,           MENU_ENUM_LABEL_VALUE_INPUT_META_CHEAT_TOGGLE),
   DECLARE_META_BIND(2, cheat_index_plus,      RARCH_CHEAT_INDEX_PLUS,       MENU_ENUM_LABEL_VALUE_INPUT_META_CHEAT_INDEX_PLUS),
   DECLARE_META_BIND(2, cheat_index_minus,     RARCH_CHEAT_INDEX_MINUS,      MENU_ENUM_LABEL_VALUE_INPUT_META_CHEAT_INDEX_MINUS),

   DECLARE_META_BIND(2, screenshot,            RARCH_SCREENSHOT,             MENU_ENUM_LABEL_VALUE_INPUT_META_SCREENSHOT),
   DECLARE_META_BIND(2, recording_toggle,      RARCH_RECORDING_TOGGLE,       MENU_ENUM_LABEL_VALUE_INPUT_META_RECORDING_TOGGLE),
   DECLARE_META_BIND(2, streaming_toggle,      RARCH_STREAMING_TOGGLE,       MENU_ENUM_LABEL_VALUE_INPUT_META_STREAMING_TOGGLE),

   DECLARE_META_BIND(2, turbo_fire_toggle,     RARCH_TURBO_FIRE_TOGGLE,      MENU_ENUM_LABEL_VALUE_INPUT_META_TURBO_FIRE_TOGGLE),
   DECLARE_META_BIND(2, grab_mouse_toggle,     RARCH_GRAB_MOUSE_TOGGLE,      MENU_ENUM_LABEL_VALUE_INPUT_META_GRAB_MOUSE_TOGGLE),
   DECLARE_META_BIND(2, game_focus_toggle,     RARCH_GAME_FOCUS_TOGGLE,      MENU_ENUM_LABEL_VALUE_INPUT_META_GAME_FOCUS_TOGGLE),
   DECLARE_META_BIND(2, toggle_fullscreen,     RARCH_FULLSCREEN_TOGGLE_KEY,  MENU_ENUM_LABEL_VALUE_INPUT_META_FULLSCREEN_TOGGLE_KEY),
   DECLARE_META_BIND(2, desktop_menu_toggle,   RARCH_UI_COMPANION_TOGGLE,    MENU_ENUM_LABEL_VALUE_INPUT_META_UI_COMPANION_TOGGLE),
   DECLARE_META_BIND(2, blank_unused_toggle,   RARCH_BLANK_UNUSED_TOGGLE,    MENU_ENUM_LABEL_VALUE_INPUT_META_BLANK_UNUSED_TOGGLE),
   DECLARE_META_BIND(2, swap_screens,          RARCH_SWAP_SCREENS,           MENU_ENUM_LABEL_VALUE_INPUT_META_SWAP_SCREENS),
   DECLARE_META_BIND(2, screen_layout_next,    RARCH_SCREEN_LAYOUT_NEXT,     MENU_ENUM_LABEL_VALUE_INPUT_META_SCREEN_LAYOUT_NEXT),

   DECLARE_META_BIND(2, toggle_vrr_runloop,    RARCH_VRR_RUNLOOP_TOGGLE,     MENU_ENUM_LABEL_VALUE_INPUT_META_VRR_RUNLOOP_TOGGLE),
   DECLARE_META_BIND(2, runahead_toggle,       RARCH_RUNAHEAD_TOGGLE,        MENU_ENUM_LABEL_VALUE_INPUT_META_RUNAHEAD_TOGGLE),
   DECLARE_META_BIND(2, preempt_toggle,        RARCH_PREEMPT_TOGGLE,         MENU_ENUM_LABEL_VALUE_INPUT_META_PREEMPT_TOGGLE),
   DECLARE_META_BIND(2, video_filter_toggle,   RARCH_VIDEO_FILTER_TOGGLE,    MENU_ENUM_LABEL_VALUE_INPUT_META_VIDEO_FILTER_TOGGLE),
   DECLARE_META_BIND(2, headset_recenter,      RARCH_HEADSET_RECENTER,       MENU_ENUM_LABEL_VALUE_INPUT_META_HEADSET_RECENTER),
   DECLARE_META_BIND(2, laser_pointer_toggle,  RARCH_LASER_POINTER_TOGGLE,   MENU_ENUM_LABEL_VALUE_INPUT_META_LASER_POINTER_TOGGLE),
   DECLARE_META_BIND(2, headset_view_toggle,   RARCH_HEADSET_VIEW_TOGGLE,    MENU_ENUM_LABEL_VALUE_INPUT_META_HEADSET_VIEW_TOGGLE),
   DECLARE_META_BIND(2, headset_edit_screens,  RARCH_HEADSET_EDIT_SCREENS,   MENU_ENUM_LABEL_VALUE_INPUT_META_HEADSET_EDIT_SCREENS),
   DECLARE_META_BIND(2, fps_toggle,            RARCH_FPS_TOGGLE,             MENU_ENUM_LABEL_VALUE_INPUT_META_FPS_TOGGLE),
   DECLARE_META_BIND(2, toggle_statistics,     RARCH_STATISTICS_TOGGLE,      MENU_ENUM_LABEL_VALUE_INPUT_META_STATISTICS_TOGGLE),
   DECLARE_META_BIND(2, ai_service,            RARCH_AI_SERVICE,             MENU_ENUM_LABEL_VALUE_INPUT_META_AI_SERVICE),

   DECLARE_META_BIND(2, netplay_ping_toggle,   RARCH_NETPLAY_PING_TOGGLE,    MENU_ENUM_LABEL_VALUE_INPUT_META_NETPLAY_PING_TOGGLE),
   DECLARE_META_BIND(2, netplay_host_toggle,   RARCH_NETPLAY_HOST_TOGGLE,    MENU_ENUM_LABEL_VALUE_INPUT_META_NETPLAY_HOST_TOGGLE),
   DECLARE_META_BIND(2, netplay_game_watch,    RARCH_NETPLAY_GAME_WATCH,     MENU_ENUM_LABEL_VALUE_INPUT_META_NETPLAY_GAME_WATCH),
   DECLARE_META_BIND(2, netplay_player_chat,   RARCH_NETPLAY_PLAYER_CHAT,    MENU_ENUM_LABEL_VALUE_INPUT_META_NETPLAY_PLAYER_CHAT),
   DECLARE_META_BIND(2, netplay_fade_chat_toggle, RARCH_NETPLAY_FADE_CHAT_TOGGLE, MENU_ENUM_LABEL_VALUE_INPUT_META_NETPLAY_FADE_CHAT_TOGGLE),

   /* Hidden in displaylist */
   DECLARE_META_BIND(2, overlay_next,          RARCH_OVERLAY_NEXT,           MENU_ENUM_LABEL_VALUE_INPUT_META_OVERLAY_NEXT),

   DECLARE_META_BIND(2, osk_toggle,            RARCH_OSK,                    MENU_ENUM_LABEL_VALUE_INPUT_META_OSK),
   DECLARE_META_BIND(2, side_player_focus,     RARCH_SIDE_PLAYER_FOCUS,      MENU_ENUM_LABEL_VALUE_INPUT_META_SIDE_PLAYER_FOCUS),
};

#if defined(HAVE_METAL)
#if defined(HAVE_VULKAN)
#if defined(__APPLE__)
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_METAL;
#else
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_VULKAN;
#endif
#else
/* iOS supports both the OpenGL and Metal video drivers; default to OpenGL since Metal support is preliminary */
#if defined(HAVE_COCOATOUCH) && defined(HAVE_OPENGL)
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_GL;
#else
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_METAL;
#endif
#endif
#elif defined(HAVE_D3D11) || defined(__WINRT__) || (defined(WINAPI_FAMILY) && WINAPI_FAMILY == WINAPI_FAMILY_PHONE_APP)
/* Default to D3D11 in UWP, even when its compiled with ANGLE, since ANGLE is just calling D3D anyway.*/
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_D3D11;
#elif defined(HAVE_GXM)
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_GXM;
#elif defined(__SWITCH2__) && defined(HAVE_VULKAN)
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_VULKAN;
#elif defined(HAVE_OPENGL) || defined(HAVE_OPENGLES) || defined(HAVE_PSGL)
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_GL;
#elif defined(HAVE_OPENGL_CORE) && !defined(__HAIKU__)
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_GL_CORE;
#elif defined(HAVE_D3D9) && defined(HAVE_HLSL)
#define GFX_VIDEO_DRIVER_DEFAULT "d3d9_hlsl"
#elif defined(HAVE_OPENGL1)
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_GL1;
#elif defined(HAVE_VULKAN)
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_VULKAN;
#elif defined(GEKKO)
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_WII;
#elif defined(WIIU)
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_WIIU;
#elif defined(XENON)
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_XENON360;
#elif defined(HAVE_D3D12)
/* FIXME/WARNING: DX12 performance on Xbox is horrible for
 * some reason. For now, we will default to D3D11 when possible. */
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_D3D12;
#elif defined(HAVE_D3D10)
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_D3D10;
#elif defined(HAVE_D3D9)
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_D3D9;
#elif defined(HAVE_D3D8)
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_D3D8;
#elif defined(HAVE_VG)
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_VG;
#elif defined(PSP)
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_PSP1;
#elif defined(PS2)
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_PS2;
#elif defined(_3DS)
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_CTR;
#elif defined(SWITCH)
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_SWITCH;
#elif defined(HAVE_XVIDEO)
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_XVIDEO;
#elif defined(HAVE_SDL3)
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_SDL3;
#elif defined(HAVE_SDL) && !defined(HAVE_SDL_DINGUX)
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_SDL;
#elif defined(HAVE_SDL2)
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_SDL2;
#elif defined(HAVE_SDL_DINGUX)
#if defined(RS90) || defined(MIYOO)
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_SDL_RS90;
#else
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_SDL_DINGUX;
#endif
#elif defined(_WIN32) && !defined(_XBOX)
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_GDI;
#elif defined(DJGPP)
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_VGA;
#elif defined(HAVE_FPGA)
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_FPGA;
#elif defined(HAVE_DYLIB) && !defined(ANDROID)
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_EXT;
#elif defined(__PSL1GHT__)
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_RSX;
#else
static const enum video_driver_enum VIDEO_DEFAULT_DRIVER = VIDEO_NULL;
#endif

#if defined(XENON)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_XENON360;
#elif defined(GEKKO)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_WII;
#elif defined(WIIU)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_WIIU;
#elif defined(PSP) || defined(VITA) || defined(ORBIS)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_PSP;
#elif defined(PS2)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_PS2;
#elif defined(__PS3__)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_PS3;
#elif defined(_3DS)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_CTR;
#elif defined(SWITCH)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_SWITCH;
#elif (defined(DINGUX_BETA) || defined(MIYOO)) && defined(HAVE_ALSA)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_ALSA;
#elif defined(DINGUX) && defined(HAVE_AL)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_AL;
#elif defined(HAVE_PULSE)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_PULSE;
#elif defined(HAVE_PIPEWIRE)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_PIPEWIRE;
#elif defined(HAVE_ALSA)
/* Was AUDIO_ALSATHREAD when built with threads. That driver is gone and
 * the threaded pipeline, on by default, does what it did from the audio
 * thread - and more, since the resampler moves off the frame too. */
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_ALSA;
#elif defined(HAVE_TINYALSA)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_TINYALSA;
#elif defined(HAVE_AUDIOIO)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_AUDIOIO;
#elif defined(HAVE_OSS)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_OSS;
#elif defined(HAVE_JACK)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_JACK;
#elif defined(HAVE_COREAUDIO)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_COREAUDIO;
#elif defined(HAVE_WASAPI)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_WASAPI;
#elif defined(HAVE_XAUDIO)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_XAUDIO;
#elif defined(HAVE_DSOUND)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_DSOUND;
#elif defined(HAVE_WAVEOUT)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_WAVEOUT;
#elif defined(HAVE_AL)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_AL;
#elif defined(HAVE_SL)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_SL;
#elif defined(HAVE_AUDIOWORKLET)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_AUDIOWORKLET;
#elif defined(HAVE_RWEBAUDIO)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_RWEBAUDIO;
#elif defined(HAVE_SDL3)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_SDL3;
#elif defined(HAVE_SDL)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_SDL;
#elif defined(HAVE_SDL2)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_SDL2;
#elif defined(HAVE_RSOUND)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_RSOUND;
#elif defined(HAVE_ROAR)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_ROAR;
#elif defined(HAVE_DYLIB) && !defined(ANDROID)
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_EXT;
#else
static const enum audio_driver_enum AUDIO_DEFAULT_DRIVER = AUDIO_NULL;
#endif

#if defined(HAVE_MICROPHONE)
#if defined(HAVE_WASAPI)
/* The default mic driver on Windows is WASAPI if it's available. */
static const enum microphone_driver_enum MICROPHONE_DEFAULT_DRIVER = MICROPHONE_WASAPI;
#elif defined(HAVE_ALSA)
/* Was MICROPHONE_ALSATHREAD when built with threads. That driver is
 * gone: the frontend's threaded capture, on by default, does what its
 * worker did - and for every microphone driver that can wait on its
 * device, not just this one. */
static const enum microphone_driver_enum MICROPHONE_DEFAULT_DRIVER = MICROPHONE_ALSA;
#elif defined(HAVE_PIPEWIRE)
static const enum microphone_driver_enum MICROPHONE_DEFAULT_DRIVER = MICROPHONE_PIPEWIRE;
#elif defined(HAVE_COREAUDIO)
static const enum microphone_driver_enum MICROPHONE_DEFAULT_DRIVER = MICROPHONE_COREAUDIO;
#elif defined(HAVE_SDL3)
static const enum microphone_driver_enum MICROPHONE_DEFAULT_DRIVER = MICROPHONE_SDL3;
#elif defined(HAVE_SDL2)
/* The default fallback driver is SDL2, if available. */
static const enum microphone_driver_enum MICROPHONE_DEFAULT_DRIVER = MICROPHONE_SDL2;
#elif defined(HAVE_PULSE)
static const enum microphone_driver_enum MICROPHONE_DEFAULT_DRIVER = MICROPHONE_PULSE;
#elif defined(HAVE_JACK)
static const enum microphone_driver_enum MICROPHONE_DEFAULT_DRIVER = MICROPHONE_JACK;
#elif defined(HAVE_AL)
static const enum microphone_driver_enum MICROPHONE_DEFAULT_DRIVER = MICROPHONE_OPENAL;
#elif defined(HAVE_TINYALSA)
static const enum microphone_driver_enum MICROPHONE_DEFAULT_DRIVER = MICROPHONE_TINYALSA;
#elif defined(HAVE_AAUDIO)
static const enum microphone_driver_enum MICROPHONE_DEFAULT_DRIVER = MICROPHONE_AAUDIO;
#elif defined(HAVE_SL) && defined(ANDROID)
static const enum microphone_driver_enum MICROPHONE_DEFAULT_DRIVER = MICROPHONE_OPENSL;
#elif defined(HAVE_OSS) || defined(HAVE_OSS_BSD)
static const enum microphone_driver_enum MICROPHONE_DEFAULT_DRIVER = MICROPHONE_OSS;
#elif defined(HAVE_AUDIOIO)
static const enum microphone_driver_enum MICROPHONE_DEFAULT_DRIVER = MICROPHONE_AUDIOIO;
#elif defined(HAVE_WAVEOUT)
static const enum microphone_driver_enum MICROPHONE_DEFAULT_DRIVER = MICROPHONE_WAVEIN;
#elif defined(VITA)
static const enum microphone_driver_enum MICROPHONE_DEFAULT_DRIVER = MICROPHONE_VITA;
#elif defined(SWITCH) && defined(HAVE_LIBNX)
static const enum microphone_driver_enum MICROPHONE_DEFAULT_DRIVER = MICROPHONE_SWITCH;
#elif defined(__EMSCRIPTEN__)
static const enum microphone_driver_enum MICROPHONE_DEFAULT_DRIVER = MICROPHONE_WEBAUDIO;
#else
static const enum microphone_driver_enum MICROPHONE_DEFAULT_DRIVER = MICROPHONE_NULL;
#endif
#endif

#if defined(RS90) || defined(MIYOO)
static const enum audio_resampler_driver_enum AUDIO_DEFAULT_RESAMPLER_DRIVER = AUDIO_RESAMPLER_NEAREST;
#elif defined(PSP) || (defined(__EMSCRIPTEN__) && defined(HAVE_CC_RESAMPLER))
static const enum audio_resampler_driver_enum AUDIO_DEFAULT_RESAMPLER_DRIVER = AUDIO_RESAMPLER_CC;
#else
static const enum audio_resampler_driver_enum AUDIO_DEFAULT_RESAMPLER_DRIVER = AUDIO_RESAMPLER_SINC;
#endif

#if defined(__ANDROID__) && defined(HAVE_RECORD_MEDIACODEC)
static const enum record_driver_enum RECORD_DEFAULT_DRIVER = RECORD_MEDIACODEC;
#elif defined(HAVE_FFMPEG)
static const enum record_driver_enum RECORD_DEFAULT_DRIVER = RECORD_FFMPEG;
#else
static const enum record_driver_enum RECORD_DEFAULT_DRIVER = RECORD_WAV;
#endif

#ifdef HAVE_WINMM
static const enum midi_driver_enum MIDI_DEFAULT_DRIVER = MIDI_WINMM;
#elif defined(HAVE_COREMIDI)
static const enum midi_driver_enum MIDI_DEFAULT_DRIVER = MIDI_COREMIDI;
#elif defined(HAVE_ALSA) && !defined(HAVE_HAKCHI) && !defined(HAVE_SEGAM) && !defined(DINGUX)
static const enum midi_driver_enum MIDI_DEFAULT_DRIVER = MIDI_ALSA;
#elif defined(HAVE_PIPEWIRE) && !defined(HAVE_HAKCHI) && !defined(HAVE_SEGAM) && !defined(DINGUX)
static const enum midi_driver_enum MIDI_DEFAULT_DRIVER = MIDI_PIPEWIRE;
#else
static const enum midi_driver_enum MIDI_DEFAULT_DRIVER = MIDI_NULL;
#endif

#if defined(HAVE_STEAM) && defined(__linux__) && defined(HAVE_SDL3)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_SDL3;
#elif defined(HAVE_STEAM) && defined(__linux__) && defined(HAVE_SDL2)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_SDL2;
#elif defined(__WINRT__) || defined(WINAPI_FAMILY) && WINAPI_FAMILY == WINAPI_FAMILY_PHONE_APP
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_UWP;
#elif defined(XENON)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_XENON360;
#elif defined(_XBOX360) || defined(_XBOX) || defined(HAVE_XINPUT2) || defined(HAVE_XINPUT_XBOX1)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_XINPUT;
#elif defined(ANDROID)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_ANDROID;
#elif defined(__EMSCRIPTEN__) && defined(HAVE_SDL2)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_SDL2;
#elif defined(WEBOS) && defined(HAVE_SDL2)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_SDL2;
#elif defined(WEBOS) && defined(HAVE_SDL3)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_SDL3;
#elif defined(WEBOS) && defined(HAVE_WAYLAND)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_WAYLAND;
#elif defined(__EMSCRIPTEN__)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_RWEBINPUT;
#elif defined(_WIN32) && defined(HAVE_DINPUT)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_DINPUT;
#elif defined(_WIN32) && !defined(HAVE_DINPUT) && _WIN32_WINNT >= 0x0501
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_WINRAW;
#elif defined(_WIN32) && defined(HAVE_WIN32INPUT)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_WIN32;
#elif defined(PS2)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_PS2;
#elif defined(__PS3__)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_PS3;
#elif defined(ORBIS)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_PS4;
#elif defined(PSP) || defined(VITA)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_PSP;
#elif defined(_3DS)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_CTR;
#elif defined(SWITCH)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_SWITCH;
#elif defined(GEKKO)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_WII;
#elif defined(WIIU)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_WIIU;
#elif defined(DINGUX) && defined(HAVE_SDL_DINGUX)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_SDL_DINGUX;
#elif defined(HAVE_X11)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_X;
#elif defined(HAVE_UDEV)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_UDEV;
#elif defined(__linux__) && !defined(ANDROID)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_LINUXRAW;
#elif defined(HAVE_WAYLAND)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_WAYLAND;
#elif defined(HAVE_COCOA) || defined(HAVE_COCOATOUCH)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_COCOA;
#elif defined(__QNX__)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_QNX;
#elif defined(HAVE_SDL3)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_SDL3;
#elif defined(HAVE_SDL)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_SDL;
#elif defined(HAVE_SDL2)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_SDL2;
#elif defined(DJGPP)
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_DOS;
#else
static const enum input_driver_enum INPUT_DEFAULT_DRIVER = INPUT_NULL;
#endif

#if defined(HAVE_STEAM) && defined(__linux__) && (defined(HAVE_SDL2) || defined(HAVE_SDL3))
static const enum joypad_driver_enum JOYPAD_DEFAULT_DRIVER = JOYPAD_SDL;
#elif defined(HAVE_XINPUT)
static const enum joypad_driver_enum JOYPAD_DEFAULT_DRIVER = JOYPAD_XINPUT;
#elif defined(GEKKO)
static const enum joypad_driver_enum JOYPAD_DEFAULT_DRIVER = JOYPAD_GX;
#elif defined(WIIU)
static const enum joypad_driver_enum JOYPAD_DEFAULT_DRIVER = JOYPAD_WIIU;
#elif defined(WEBOS)
static const enum joypad_driver_enum JOYPAD_DEFAULT_DRIVER = JOYPAD_SDL;
#elif defined(_XBOX)
static const enum joypad_driver_enum JOYPAD_DEFAULT_DRIVER = JOYPAD_XDK;
#elif defined(PS2)
static const enum joypad_driver_enum JOYPAD_DEFAULT_DRIVER = JOYPAD_PS2;
#elif defined(__PS3__) || defined(__PSL1GHT__)
static const enum joypad_driver_enum JOYPAD_DEFAULT_DRIVER = JOYPAD_PS3;
#elif defined(ORBIS)
static const enum joypad_driver_enum JOYPAD_DEFAULT_DRIVER = JOYPAD_PS4;
#elif defined(PSP) || defined(VITA)
static const enum joypad_driver_enum JOYPAD_DEFAULT_DRIVER = JOYPAD_PSP;
#elif defined(_3DS)
static const enum joypad_driver_enum JOYPAD_DEFAULT_DRIVER = JOYPAD_CTR;
#elif defined(SWITCH)
static const enum joypad_driver_enum JOYPAD_DEFAULT_DRIVER = JOYPAD_SWITCH;
#elif defined(DINGUX) && defined(HAVE_SDL_DINGUX)
static const enum joypad_driver_enum JOYPAD_DEFAULT_DRIVER = JOYPAD_SDL_DINGUX;
#elif defined(HAVE_DINPUT)
static const enum joypad_driver_enum JOYPAD_DEFAULT_DRIVER = JOYPAD_DINPUT;
#elif defined(HAVE_WINMM_JOYPAD)
static const enum joypad_driver_enum JOYPAD_DEFAULT_DRIVER = JOYPAD_WINMM;
#elif defined(HAVE_UDEV)
static const enum joypad_driver_enum JOYPAD_DEFAULT_DRIVER = JOYPAD_UDEV;
#elif defined(__linux) && !defined(ANDROID)
static const enum joypad_driver_enum JOYPAD_DEFAULT_DRIVER = JOYPAD_LINUXRAW;
#elif defined(HAVE_WINRAWINPUT)
static const enum joypad_driver_enum JOYPAD_DEFAULT_DRIVER = JOYPAD_WINRAW;
#elif defined(ANDROID)
static const enum joypad_driver_enum JOYPAD_DEFAULT_DRIVER = JOYPAD_ANDROID;
#elif defined(HAVE_MFI)
static const enum joypad_driver_enum JOYPAD_DEFAULT_DRIVER = JOYPAD_MFI;
#elif defined(HAVE_SDL) || defined(HAVE_SDL2) || defined(HAVE_SDL3)
static const enum joypad_driver_enum JOYPAD_DEFAULT_DRIVER = JOYPAD_SDL;
#elif defined(DJGPP)
static const enum joypad_driver_enum JOYPAD_DEFAULT_DRIVER = JOYPAD_DOS;
#elif defined(HAVE_HID)
static const enum joypad_driver_enum JOYPAD_DEFAULT_DRIVER = JOYPAD_HID;
#elif defined(__QNX__)
static const enum joypad_driver_enum JOYPAD_DEFAULT_DRIVER = JOYPAD_QNX;
#elif defined(__EMSCRIPTEN__)
static const enum joypad_driver_enum JOYPAD_DEFAULT_DRIVER = JOYPAD_RWEBPAD;
#else
static const enum joypad_driver_enum JOYPAD_DEFAULT_DRIVER = JOYPAD_NULL;
#endif

#if defined(HAVE_V4L2)
static const enum camera_driver_enum CAMERA_DEFAULT_DRIVER = CAMERA_V4L2;
#elif defined(__EMSCRIPTEN__)
static const enum camera_driver_enum CAMERA_DEFAULT_DRIVER = CAMERA_RWEBCAM;
#elif defined(ANDROID)
static const enum camera_driver_enum CAMERA_DEFAULT_DRIVER = CAMERA_ANDROID;
#elif defined(HAVE_PIPEWIRE)
static const enum camera_driver_enum CAMERA_DEFAULT_DRIVER = CAMERA_PIPEWIRE;
#elif defined(HAVE_DSHOW_CAMERA)
static const enum camera_driver_enum CAMERA_DEFAULT_DRIVER = CAMERA_DSHOW;
#elif defined(HAVE_FFMPEG)
static const enum camera_driver_enum CAMERA_DEFAULT_DRIVER = CAMERA_FFMPEG;
#elif defined(HAVE_AVF)
static const enum camera_driver_enum CAMERA_DEFAULT_DRIVER = CAMERA_AVFOUNDATION;
#else
static const enum camera_driver_enum CAMERA_DEFAULT_DRIVER = CAMERA_NULL;
#endif

#if defined(HAVE_BLUETOOTH)
# if defined(_WIN32)
static const enum bluetooth_driver_enum BLUETOOTH_DEFAULT_DRIVER = BLUETOOTH_WINDOWS;
# elif defined(HAVE_DBUS)
static const enum bluetooth_driver_enum BLUETOOTH_DEFAULT_DRIVER = BLUETOOTH_BLUEZ;
# else
static const enum bluetooth_driver_enum BLUETOOTH_DEFAULT_DRIVER = BLUETOOTH_BLUETOOTHCTL;
# endif
#else
static const enum bluetooth_driver_enum BLUETOOTH_DEFAULT_DRIVER = BLUETOOTH_NULL;
#endif

#if defined(HAVE_LAKKA)
static const enum wifi_driver_enum WIFI_DEFAULT_DRIVER = WIFI_CONNMANCTL;
#else
static const enum wifi_driver_enum WIFI_DEFAULT_DRIVER = WIFI_NULL;
#endif

#if defined(ANDROID)
static const enum location_driver_enum LOCATION_DEFAULT_DRIVER = LOCATION_ANDROID;
#elif defined(HAVE_CORELOCATION)
static const enum location_driver_enum LOCATION_DEFAULT_DRIVER = LOCATION_CORELOCATION;
#else
static const enum location_driver_enum LOCATION_DEFAULT_DRIVER = LOCATION_NULL;
#endif

#if (defined(_3DS) || defined(DINGUX)) && defined(HAVE_RGUI)
static const enum menu_driver_enum MENU_DEFAULT_DRIVER = MENU_RGUI;
#elif TARGET_OS_IPHONE && !TARGET_OS_TV
#define MENU_DEFAULT_DRIVER (ios_running_on_ipad() ? MENU_OZONE : MENU_MATERIALUI)
#elif defined(HAVE_MATERIALUI) && defined(RARCH_MOBILE)
static const enum menu_driver_enum MENU_DEFAULT_DRIVER = MENU_MATERIALUI;
#elif defined(HAVE_OZONE)
static const enum menu_driver_enum MENU_DEFAULT_DRIVER = MENU_OZONE;
#elif defined(HAVE_XMB) && !defined(_XBOX)
static const enum menu_driver_enum MENU_DEFAULT_DRIVER = MENU_XMB;
#elif defined(HAVE_RGUI)
static const enum menu_driver_enum MENU_DEFAULT_DRIVER = MENU_RGUI;
#else
static const enum menu_driver_enum MENU_DEFAULT_DRIVER = MENU_NULL;
#endif

/* All config related settings go here. */
enum config_bool_flags
{
   CFG_BOOL_FLG_DEF_ENABLE = (1 << 0),
   CFG_BOOL_FLG_HANDLE     = (1 << 1),
   CFG_BOOL_FLG_SENSITIVE  = (1 << 2)
};

struct config_bool_setting
{
   const char *ident;
   bool *ptr;
   enum rarch_override_setting override;
   uint8_t flags;
   bool def;
};

struct config_int_setting
{
   const char *ident;
   int *ptr;
   int def;
   enum rarch_override_setting override;
   uint8_t flags;
   /* CFG_HALF_*: when set, ptr addresses a packed word and this row
    * is one half of it. The config file keeps a key per half either
    * way, so a file written before the pair was packed still loads. */
   uint8_t half;
};

struct config_uint_setting
{
   const char *ident;
   unsigned *ptr;
   unsigned def;
   enum rarch_override_setting override;
   uint8_t flags;
   uint8_t half;   /* CFG_HALF_*, as for config_int_setting */
};

#define CFG_HALF_NONE 0
#define CFG_HALF_HI   1
#define CFG_HALF_LO   2

/* A row's value, whole word or half of one. The signed pair rides
 * VIDEO_POS_PACK's layout and the unsigned pair VIDEO_SCALE_PACK's,
 * so the halves come back out through the same macros the rest of
 * the tree reads them with. */
static INLINE unsigned cfg_uint_at(const struct config_uint_setting *s,
      const unsigned *p)
{
   if (s->half == CFG_HALF_HI)
      return VIDEO_SCALE_W(*p);
   if (s->half == CFG_HALF_LO)
      return VIDEO_SCALE_H(*p);
   return *p;
}

static INLINE unsigned cfg_uint_get(const struct config_uint_setting *s)
{
   return cfg_uint_at(s, s->ptr);
}

static INLINE void cfg_uint_set(const struct config_uint_setting *s,
      unsigned v)
{
   if (s->half == CFG_HALF_HI)
      VIDEO_SCALE_PUT_W(*s->ptr, v);
   else if (s->half == CFG_HALF_LO)
      VIDEO_SCALE_PUT_H(*s->ptr, v);
   else
      *s->ptr = v;
}

static INLINE int cfg_int_at(const struct config_int_setting *s,
      const int *p)
{
   if (s->half == CFG_HALF_HI)
      return VIDEO_POS_X(*p);
   if (s->half == CFG_HALF_LO)
      return VIDEO_POS_Y(*p);
   return *p;
}

static INLINE int cfg_int_get(const struct config_int_setting *s)
{
   return cfg_int_at(s, s->ptr);
}

static INLINE void cfg_int_set(const struct config_int_setting *s, int v)
{
   if (s->half == CFG_HALF_HI)
      VIDEO_POS_PUT_X(*s->ptr, v);
   else if (s->half == CFG_HALF_LO)
      VIDEO_POS_PUT_Y(*s->ptr, v);
   else
      *s->ptr = v;
}

struct config_size_setting
{
   const char *ident;
   size_t *ptr;
   size_t def;
   enum rarch_override_setting override;
   uint8_t flags;
};

struct config_float_setting
{
   const char *ident;
   float *ptr;
   float def;
   enum rarch_override_setting override;
   uint8_t flags;
};

struct config_array_setting
{
   const char *ident;
   const char *def;
   char *ptr;
   enum rarch_override_setting override;
   unsigned array_len; /* bytes at ptr */
   uint8_t flags;
};

struct config_path_setting
{
   const char *ident;
   char *ptr;
   const char *def;
   unsigned path_len; /* bytes at ptr */
   uint8_t flags;
};

/* Whether a row's storage is in @s. A few rows of the live settings
 * stand for frontend state instead (the threaded flag, the mutes, the
 * language, the save and recording directories), and only the live
 * settings may write it. */
static bool config_row_in(const settings_t *s, const void *ptr)
{
   uintptr_t start = (uintptr_t)s;
   uintptr_t at    = (uintptr_t)ptr;
   return at >= start && at - start < sizeof(*s);
}

/* The field of @to that a row of @from addresses with @ptr, or NULL
 * when the row's storage is frontend state. */
static void *config_row_twin(const settings_t *from, settings_t *to,
      const void *ptr)
{
   if (!to || !config_row_in(from, ptr))
      return NULL;
   return (uint8_t*)to + ((uintptr_t)ptr - (uintptr_t)from);
}

static void config_settings_list_full(const char *key, unsigned cap)
{
   RARCH_ERR("[Config] No room for the setting \"%s\": its list holds %u."
         " It is neither loaded nor saved. Raise the list's"
         " SETTINGS_*_COUNT_MAX in configuration.c.\n", key, cap);
}

/* Rows the settings/ def files generate, and hand-written ones keyed
 * by a menu label: the key, the value's offset in settings_t and its
 * default, copied into a list by config_*_rows_add() where the rows
 * stood. With the menu, a key is its label's offset in the packed
 * label blob, which needs no relocation. A row whose label the blob
 * lacks fails to compile here; register such a setting by hand, as
 * microphone_block_frames is. */
#ifdef HAVE_MENU
#define CFG_ROW(field, T, d) \
   { (uint32_t)offsetof(settings_t, field), \
     (uint16_t)offsetof(struct msg_hash_us_lbl_blob_s, \
        m_MENU_ENUM_LABEL_##T), \
     (d) }
#define CFG_ROW_KEY(r) ((const char*)&msg_hash_us_lbl_blob + (r)->key)
#define CFG_ROW_STRUCT(kind, type) \
struct config_##kind##_row \
{ \
   uint32_t offset; \
   uint16_t key; \
   type def; \
};
typedef char config_row_key_fits[
      (sizeof(struct msg_hash_us_lbl_blob_s) <= 0x10000) ? 1 : -1];
#else
#define CFG_ROW(field, T, d) \
   { MENU_ENUM_LABEL_##T##_STR, (uint32_t)offsetof(settings_t, field), (d) }
#define CFG_ROW_KEY(r) ((r)->key)
#define CFG_ROW_STRUCT(kind, type) \
struct config_##kind##_row \
{ \
   const char *key; \
   uint32_t offset; \
   type def; \
};
#endif

CFG_ROW_STRUCT(bool, bool)
CFG_ROW_STRUCT(float, float)
CFG_ROW_STRUCT(uint, unsigned)
CFG_ROW_STRUCT(int, int)

/* The tables end in an empty row, so that none is empty. */
#define CONFIG_ROWS_ADD(kind, type) \
static unsigned config_##kind##_rows_add( \
      struct config_##kind##_setting *tmp, unsigned count, unsigned cap, \
      settings_t *settings) \
{ \
   const struct config_##kind##_row *r = config_##kind##_rows; \
   size_t n = ARRAY_SIZE(config_##kind##_rows) - 1; \
   size_t i; \
   if (n > cap - count) \
   { \
      for (i = cap - count; i < n; i++) \
         config_settings_list_full(CFG_ROW_KEY(&r[i]), cap); \
      n = cap - count; \
   } \
   tmp += count; \
   for (i = 0; i < n; i++) \
   { \
      tmp[i].ident = CFG_ROW_KEY(&r[i]); \
      tmp[i].ptr   = (type*)((uint8_t*)settings + r[i].offset); \
      tmp[i].flags = CFG_BOOL_FLG_DEF_ENABLE; \
      tmp[i].def   = r[i].def; \
   } \
   return count + (unsigned)n; \
}

/* A setting is added to the list being made, which holds @cap of
 * them (the SETTINGS_*_COUNT_MAX the list was allocated with).
 *
 * The lists are of a fixed size, and adding a setting used to write
 * to the next place whether there was one or not: one setting too
 * many for its list wrote past the end of the allocation, and the
 * process died of heap corruption at the next allocation - at
 * startup, on every run. A setting there is no room for is now left
 * out and said so, loudly; tools/settings_capacity_check.c, in CI,
 * counts what each list is given against what it holds, so that it
 * is found before anything is run. */
#define GENERAL_SETTING(key, configval, default_enable, default_setting, type, handle_setting) \
{ \
   if (count < cap) \
   { \
      tmp[count].ident      = key; \
      tmp[count].ptr        = configval; \
      if (default_enable) \
      { \
         tmp[count].flags |= CFG_BOOL_FLG_DEF_ENABLE; \
         tmp[count].def    = default_setting; \
      } \
      if (handle_setting) \
         tmp[count].flags |= CFG_BOOL_FLG_HANDLE; \
      count++; \
   } \
   else \
      config_settings_list_full(key, cap); \
}

#define SETTING_BOOL(key, configval, default_enable, default_setting, handle_setting) \
   GENERAL_SETTING(key, configval, default_enable, default_setting, struct config_bool_setting, handle_setting)

#define SETTING_FLOAT(key, configval, default_enable, default_setting, handle_setting) \
   GENERAL_SETTING(key, configval, default_enable, default_setting, struct config_float_setting, handle_setting)

#define SETTING_INT(key, configval, default_enable, default_setting, handle_setting) \
   GENERAL_SETTING(key, configval, default_enable, default_setting, struct config_int_setting, handle_setting)

#define SETTING_UINT(key, configval, default_enable, default_setting, handle_setting) \
   GENERAL_SETTING(key, configval, default_enable, default_setting, struct config_uint_setting, handle_setting)

/* A row that is one half of a packed word: 'which' is CFG_HALF_HI or
 * CFG_HALF_LO and configval addresses the whole word. */
#define SETTING_UINT_HALF(key, configval, which, default_enable, default_setting, handle_setting) \
{ \
   GENERAL_SETTING(key, configval, default_enable, default_setting, struct config_uint_setting, handle_setting) \
   tmp[count - 1].half = (which); \
}

#define SETTING_INT_HALF(key, configval, which, default_enable, default_setting, handle_setting) \
{ \
   GENERAL_SETTING(key, configval, default_enable, default_setting, struct config_int_setting, handle_setting) \
   tmp[count - 1].half = (which); \
}

#define SETTING_SIZE(key, configval, default_enable, default_setting, handle_setting) \
   GENERAL_SETTING(key, configval, default_enable, default_setting, struct config_size_setting, handle_setting)

/* As SETTING_ARRAY, for a field whose size the row cannot take from
 * sizeof() because @configval is a pointer to it */
#define SETTING_PATH_LEN(key, configval, len, default_enable, default_setting, handle_setting) \
   GENERAL_SETTING(key, configval, default_enable, default_setting, struct config_path_setting, handle_setting) \
   if (count && tmp[count - 1].ptr == (configval)) \
      tmp[count - 1].path_len = (unsigned)(len);

#define SETTING_PATH(key, configval, default_enable, default_setting, handle_setting) \
   SETTING_PATH_LEN(key, configval, sizeof(configval), default_enable, default_setting, handle_setting)

/* Records the field's size, which most are far below PATH_MAX_LENGTH;
 * only when the row went in, so a full list leaves the last row be */
#define SETTING_ARRAY(key, configval, default_enable, default_setting, handle_setting) \
   GENERAL_SETTING(key, configval, default_enable, default_setting, struct config_array_setting, handle_setting) \
   if (count && tmp[count - 1].ptr == (configval)) \
      tmp[count - 1].array_len = (unsigned)sizeof(configval);

#define SETTING_OVERRIDE(override_setting) \
   tmp[count-1].override = override_setting

/* As SETTING_OVERRIDE, for the row of @field wherever it was added;
 * the override is only read once set, so only then is it looked for. */
#define SETTING_OVERRIDE_FOR(field, override_setting) \
   do \
   { \
      unsigned j; \
      if (retroarch_override_setting_is_set(override_setting, NULL)) \
         for (j = 0; j < count; j++) \
            if (tmp[j].ptr == &settings->field) \
            { \
               tmp[j].override = override_setting; \
               break; \
            } \
   } while (0)

#define SETTING_SENSITIVE() \
   tmp[count-1].flags |= CFG_BOOL_FLG_SENSITIVE

#define SETTING_ARRAY_SENSITIVE(key, configval, default_enable, default_setting, handle_setting) \
   SETTING_ARRAY(key, configval, default_enable, default_setting, handle_setting) \
   SETTING_SENSITIVE()

#define SETTING_PATH_SENSITIVE(key, configval, default_enable, default_setting, handle_setting) \
   SETTING_PATH(key, configval, default_enable, default_setting, handle_setting) \
   SETTING_SENSITIVE()

/* The files that go with a core and its content, of each kind, which
 * could not be read as it was started: settings made without them do not
 * replace them. Of the presets, there is one to each place and type. */
#define CONFIG_MISSED_FILES 24
static char *config_missed[CONFIG_MISSED_KINDS][CONFIG_MISSED_FILES];

void config_missed_clear(enum config_missed_kind kind)
{
   unsigned i;
   for (i = 0; i < CONFIG_MISSED_FILES; i++)
   {
      free(config_missed[kind][i]);
      config_missed[kind][i] = NULL;
   }
}

static char **config_missed_find(const char *path)
{
   unsigned i;
   char **files = config_missed[0];
   for (i = 0; i < CONFIG_MISSED_KINDS * CONFIG_MISSED_FILES; i++)
      if (files[i] && string_is_equal(files[i], path))
         return &files[i];
   return NULL;
}

/* The folder these files are kept in, when it went with its drive, in
 * @dir: that of the config files, or of the remaps. 0 when it did not. */
static unsigned config_missed_folder_away(const char *path,
      char *dir, size_t len)
{
   unsigned i;
   for (i = 1; i < 3; i++)
   {
      size_t _len;
      *dir = '\0';
      if (i == 1)
         fill_pathname_application_special(dir, len,
               APPLICATION_SPECIAL_DIRECTORY_CONFIG);
      else
         strlcpy(dir, config_get_ptr()->paths.directory_input_remapping, len);
      _len = strlen(dir);
      if (     _len && string_starts_with_size(path, dir, _len)
            && path_dir_is_away(dir))
         return i;
   }
   return 0;
}

static bool config_missed_is_away(const char *path)
{
   char dir[DIR_MAX_LENGTH];
   return config_missed_folder_away(path, dir, sizeof(dir)) != 0;
}

void config_missed_add(enum config_missed_kind kind, const char *path)
{
   unsigned i;
   RARCH_WARN("[Config] Not read, its %s: \"%s\".\n", path_is_share(path)
         ? "share does not answer" : "folder is not there", path);
   if (config_missed_find(path))
      return;
   for (i = 0; i < CONFIG_MISSED_FILES; i++)
   {
      if (!config_missed[kind][i])
      {
         config_missed[kind][i] = strdup(path);
         break;
      }
   }
}

int config_missed_presence(enum config_missed_kind kind, const char *path)
{
   int there = path_is_share(path) ? path_presence_soon(path)
         : path_is_valid(path);
   if (!there && config_missed_is_away(path))
      there = -1;
   if (there < 0)
      config_missed_add(kind, path);
   return there;
}

bool config_file_is_missed(const char *path)
{
   char **missed = config_missed_find(path);
   if (!missed)
      return false;
   /* There is none, after all */
   if (!path_presence(path) && !config_missed_is_away(path))
   {
      free(*missed);
      *missed = NULL;
      return false;
   }
   RARCH_ERR("[Config] \"%s\" could not be read when the content was started, and is left as it is.\n",
         path);
   return true;
}

bool config_missed_notify(enum config_missed_kind kind,
      enum msg_hash_enums label)
{
   /* The folders that are gone and were told of: it is one cause for all
    * that is kept in them */
   static uint8_t told;
   char dir[DIR_MAX_LENGTH];
   char away[DIR_MAX_LENGTH + 256];
   const char *msg;
   unsigned i, folder;
   for (i = 0; !config_missed[kind][i]; i++)
      if (i == CONFIG_MISSED_FILES - 1)
      {
         if (kind == CONFIG_MISSED_OVERRIDES)
            told &= ~1;
         else if (kind == CONFIG_MISSED_REMAPS)
            told &= ~2;
         return false;
      }
   msg = msg_hash_to_str(label);
   if ((folder = config_missed_folder_away(config_missed[kind][i],
               dir, sizeof(dir))))
   {
      if (told & folder)
         return true;
      told |= folder;
      snprintf(away, sizeof(away), "%s \"%s\"",
            msg_hash_to_str(MSG_CONFIG_DIRECTORY_AWAY), dir);
      msg   = away;
   }
   runloop_msg_queue_push(msg, strlen(msg), 2, 360, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
   return true;
}

/* The folders for what is saved that were not there as the config was
 * loaded, and what is used instead */
enum config_dir_away_type
{
   CONFIG_DIR_AWAY_SAVEFILE = 0,
   CONFIG_DIR_AWAY_SAVESTATE,
   CONFIG_DIR_AWAY_SCREENSHOT,
   CONFIG_DIRS_AWAY
};

static struct
{
   char *path;
   char *used;
} config_dirs_away[CONFIG_DIRS_AWAY];

static void config_dir_away_set(enum config_dir_away_type type,
      const char *path, const char *used)
{
   free(config_dirs_away[type].path);
   free(config_dirs_away[type].used);
   config_dirs_away[type].path = path ? strdup(path) : NULL;
   config_dirs_away[type].used = path ? strdup(used) : NULL;
}

static bool config_dir_away_is_used(enum config_dir_away_type type,
      const char *value)
{
   return config_dirs_away[type].path && config_dirs_away[type].used
         && string_is_equal(config_dirs_away[type].used, value);
}

void config_dirs_away_check(void)
{
   int i;
   settings_t *settings = config_get_ptr();
   for (i = 0; i < CONFIG_DIRS_AWAY; i++)
   {
      const char *path = config_dirs_away[i].path;
      const char *used = (i == CONFIG_DIR_AWAY_SCREENSHOT)
            ? settings->paths.directory_screenshot
            : dir_get_ptr((i == CONFIG_DIR_AWAY_SAVEFILE)
                  ? RARCH_DIR_SAVEFILE : RARCH_DIR_SAVESTATE);
      /* One that went since: a folder for the core is not to be made where
       * its drive was mounted, with the saves in it */
      if (     i != CONFIG_DIR_AWAY_SCREENSHOT && used && *used
            && !config_dir_away_is_used((enum config_dir_away_type)i, used)
            && !path_is_share(used) && !path_is_directory(used))
      {
         char def[DIR_MAX_LENGTH];
         fill_pathname_expand_special(def, g_defaults.dirs[
               (i == CONFIG_DIR_AWAY_SAVEFILE)
               ? DEFAULT_DIR_SRAM : DEFAULT_DIR_SAVESTATE], sizeof(def));
         if (!string_is_equal(used, def))
         {
            RARCH_WARN("[Config] \"%s\" is gone, using \"%s\".\n", used, def);
            config_dir_away_set((enum config_dir_away_type)i, used, def);
            path = config_dirs_away[i].path;
            dir_set((i == CONFIG_DIR_AWAY_SAVEFILE)
                  ? RARCH_DIR_SAVEFILE : RARCH_DIR_SAVESTATE, def);
         }
      }
      if (!config_dir_away_is_used((enum config_dir_away_type)i, used))
         continue;
      if (path_is_directory(path))
      {
         RARCH_LOG("[Config] \"%s\" is there again.\n", path);
         if (i == CONFIG_DIR_AWAY_SCREENSHOT)
            strlcpy(settings->paths.directory_screenshot, path,
                  sizeof(settings->paths.directory_screenshot));
         else
            dir_set((i == CONFIG_DIR_AWAY_SAVEFILE)
                  ? RARCH_DIR_SAVEFILE : RARCH_DIR_SAVESTATE, path);
         config_dir_away_set((enum config_dir_away_type)i, NULL, NULL);
      }
      else if (i != CONFIG_DIR_AWAY_SCREENSHOT)
      {
         char msg[512];
         size_t _len = strlcpy(msg, msg_hash_to_str(
                  (i == CONFIG_DIR_AWAY_SAVEFILE)
                  ? MSG_SAVEFILE_DIRECTORY_AWAY
                  : MSG_SAVESTATE_DIRECTORY_AWAY), sizeof(msg));
         if (_len < sizeof(msg))
            _len += snprintf(msg + _len, sizeof(msg) - _len, " \"%s\"", path);
         if (_len >= sizeof(msg))
            _len = sizeof(msg) - 1;
         runloop_msg_queue_push(msg, _len, 2, 360, false, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
      }
   }
}

/* Forward declarations */
#ifdef HAVE_CONFIGFILE
/* What the config is to have for a setting whose folder is away: not what
 * is used instead, unless the player chose another one since */
static const char *config_dir_away_value(const char *ident, const char *value)
{
   static const char *const idents[CONFIG_DIRS_AWAY] = {
      "savefile_directory", "savestate_directory", "screenshot_directory" };
   int i;
   for (i = 0; i < CONFIG_DIRS_AWAY; i++)
      if (     config_dir_away_is_used((enum config_dir_away_type)i, value)
            && string_is_equal(ident, idents[i]))
         return config_dirs_away[i].path;
   return value;
}

static void config_parse_file(void);
#ifdef HAVE_MENU
static void config_baseline_capture_defaults(void);
static void config_baseline_global_changed(config_file_t *conf);
static void config_baseline_deinit(void);
#endif
/* The main config when it is there and could not be read: the settings
 * are not the user's, and are not saved over it. The credentials' file is
 * by its side. */
static char *config_unread;

/* Reads one of them. A share that does not answer is not waited for by
 * each. */
static config_file_t *config_missed_open(enum config_missed_kind kind,
      const char *path)
{
   bool unread         = path_is_unanswered(path);
   config_file_t *conf = unread ? NULL : config_file_new_present(path, &unread);
   char **missed;
   if (!conf && (unread || config_missed_is_away(path)))
      config_missed_add(kind, path);
   else if ((missed = config_missed_find(path)))
   {
      free(*missed);
      *missed = NULL;
   }
   return conf;
}

static bool config_credentials_unread;
static size_t config_get_credentials_path(char *s, size_t len);
static bool config_save_credentials(
      config_file_t *main_conf,
      const struct config_array_setting *array_settings,
      int array_settings_size,
      const struct config_path_setting *path_settings,
      int path_settings_size);

/* Every ident that is marked SETTING_*_SENSITIVE in any build.
 * Kept unconditional so a build without a feature still moves
 * that feature's secrets out of retroarch.cfg instead of
 * carrying them over as unknown entries. */
static const char *config_sensitive_keys[] = {
   "cheevos_username",
   "cheevos_password",
   "cheevos_token",
   "webdav_username",
   "webdav_password",
   "google_drive_refresh_token",
   "access_key_id",
   "secret_access_key",
   "youtube_stream_key",
   "twitch_stream_key",
   "facebook_stream_key",
   "kick_stream_key",
   "smb_client_username",
   "smb_client_password",
   "mcp_server_token",
   "netplay_password",
   "netplay_spectate_password",
   "kiosk_mode_password",
   "content_show_settings_password"
};

#ifdef HAVE_KEYCHAIN
/**
 * config_keychain_init:
 *
 * Derives the keychain master key from the per-install key file that
 * sits beside retroarch.cfg. Idempotent. Logging is left to the
 * callers: the first config load runs before file logging is up.
 *
 * Returns: true when sealed values can be opened and written.
 **/
static bool config_keychain_init(void)
{
   char keyfile_path[PATH_MAX_LENGTH];
   char config_directory[DIR_MAX_LENGTH];

   if (keychain_is_ready())
      return true;
   if (path_is_empty(RARCH_PATH_CONFIG))
      return false;

   fill_pathname_basedir(config_directory,
#ifdef __PS3__
         g_defaults.path_config,
#else
         path_get(RARCH_PATH_CONFIG),
#endif
         sizeof(config_directory));
   fill_pathname_join_special(keyfile_path, config_directory,
         "retroarch-keychain.key", sizeof(keyfile_path));
   return keychain_init(keyfile_path);
}

/**
 * config_keychain_open_entries:
 *
 * Replaces every sealed sensitive value in @conf with its plaintext so
 * the rest of the loader reads it like any other setting. A value that
 * cannot be opened (sealed on another machine or install, tampered)
 * is left in place: the loader ignores it as an unknown value and the
 * next save carries it through untouched, so nothing is destroyed by
 * a key file that is temporarily out of reach.
 *
 * Returns: number of values that could not be opened.
 **/
/* Bit i set: config_sensitive_keys[i] was sealed and could not be
 * opened at the last load. Only those are carried through a save
 * untouched; any other empty value really is empty, and clearing a
 * password has to reach the file. */
static uint32_t config_keychain_unopened = 0;
/* one bit per sensitive key: fails to compile past 32 of them */
typedef char config_sensitive_keys_fit_mask[
   (sizeof(config_sensitive_keys) / sizeof(config_sensitive_keys[0]) <= 32) ? 1 : -1];

static int config_sensitive_key_index(const char *key)
{
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(config_sensitive_keys); i++)
      if (string_is_equal(config_sensitive_keys[i], key))
         return (int)i;
   return -1;
}

static unsigned config_keychain_open_entries(config_file_t *conf)
{
   unsigned i;
   unsigned failed = 0;

   for (i = 0; i < ARRAY_SIZE(config_sensitive_keys); i++)
   {
      char *plain;
      const char *key = config_sensitive_keys[i];
      struct config_entry_list *entry = config_get_entry(conf, key);
      config_keychain_unopened &= ~((uint32_t)1 << i);
      if (!entry || !keychain_value_is_sealed(entry->value))
         continue;
      if (!(plain = keychain_open_alloc(key, entry->value)))
      {
         config_keychain_unopened |= (uint32_t)1 << i;
         /* Drop it from what the loader sees, or the blob itself
          * would be read as the setting's value. The file on disk
          * still has it; config_keychain_set() keeps it there. */
         config_unset(conf, key);
         failed++;
         continue;
      }
      config_set_string(conf, key, plain);
      free(plain);
   }
   return failed;
}

/* Sealed values the last save carried through unopened. */
static unsigned config_keychain_carried = 0;
/* Values set while the keychain was locked, left out of the save. */
static unsigned config_keychain_withheld = 0;

/**
 * config_keychain_set:
 *
 * Writes @value for @key into the keychain file being built, sealed
 * when the keychain is ready. An empty @value does not overwrite a
 * sealed blob already in the file: that is the value this machine
 * could not open at load time, and it belongs to whoever can.
 **/
static void config_keychain_set(config_file_t *conf,
      const char *key, const char *value, bool from_settings)
{
   char *sealed;
   const struct config_entry_list *have = config_get_entry(conf, key);

   if (string_is_empty(value) && have
         && keychain_value_is_sealed(have->value))
   {
      int idx = config_sensitive_key_index(key);
      if (idx >= 0 && (config_keychain_unopened & ((uint32_t)1 << idx)))
      {
         config_keychain_carried++;
         return;
      }
   }

   /* A locked keychain (wrapped on another machine, passphrase not
    * yet given) can seal nothing. A value set here in the meantime is
    * not written in the clear; it is left out until the keychain is
    * unlocked, and whatever the file held for it stays. Plaintext
    * carried over from retroarch.cfg was already in the clear. */
   if (from_settings && keychain_is_locked())
   {
      if (!string_is_empty(value))
         config_keychain_withheld++;
      return;
   }

   if (keychain_is_ready() && (sealed = keychain_seal_alloc(key, value)))
   {
      config_set_string(conf, key, sealed);
      free(sealed);
   }
   else
      config_set_string(conf, key, value);
}
#else
#define config_keychain_set(conf, key, value, from_settings) config_set_string(conf, key, value)
#endif
#endif

struct defaults g_defaults;

static settings_t *config_st = NULL;

#ifdef HAVE_OVERLAY
const char *config_overlay_path(void)
{
   return config_st->paths.path_overlay;
}

const char *config_overlay_directory(void)
{
   return config_st->paths.directory_overlay;
}

unsigned config_overlay_area_method(bool abxy, unsigned *sensitivity)
{
   *sensitivity = abxy ? config_st->uints.input_overlay_abxy_diagonal_sensitivity
         : config_st->uints.input_overlay_dpad_diagonal_sensitivity;
   return abxy ? config_st->uints.input_overlay_abxy_method
         : config_st->uints.input_overlay_dpad_method;
}

#ifdef HAVE_NETWORKGAMEPAD
const char *config_remote_overlay_path(void)
{
   return config_st->paths.remote_pad_overlay;
}

void config_set_remote_overlay_path(const char *path)
{
   configuration_set_string(config_st, config_st->paths.remote_pad_overlay, path);
}
#endif

void config_set_overlay_path(const char *path)
{
   configuration_set_string(config_st, config_st->paths.path_overlay, path);
}
#endif

settings_t *config_get_ptr(void)
{
   return config_st;
}

/**
 * config_get_default_audio:
 *
 * Gets default audio driver.
 *
 * Returns: Default audio driver.
 **/
const char *config_get_default_audio(void)
{
   enum audio_driver_enum default_driver = AUDIO_DEFAULT_DRIVER;

   switch (default_driver)
   {
      case AUDIO_RSOUND:
         return "rsound";
      case AUDIO_AUDIOIO:
         return "audioio";
      case AUDIO_OSS:
         return "oss";
      case AUDIO_ALSA:
         return "alsa";
      case AUDIO_TINYALSA:
         return "tinyalsa";
      case AUDIO_ROAR:
         return "roar";
      case AUDIO_COREAUDIO:
         return "coreaudio";
      case AUDIO_AL:
         return "openal";
      case AUDIO_SL:
         return "opensl";
      case AUDIO_SDL:
         return "sdl";
      case AUDIO_SDL2:
         return "sdl2";
      case AUDIO_SDL3:
         return "sdl3";
      case AUDIO_DSOUND:
         return "dsound";
      case AUDIO_WAVEOUT:
         return "waveout";
      case AUDIO_WASAPI:
         return "wasapi";
      case AUDIO_XAUDIO:
         return "xaudio";
      case AUDIO_PULSE:
         return "pulse";
      case AUDIO_PIPEWIRE:
         return "pipewire";
      case AUDIO_EXT:
         return "ext";
      case AUDIO_XENON360:
         return "xenon360";
      case AUDIO_PS3:
         return "ps3";
      case AUDIO_WII:
         return "gx";
      case AUDIO_WIIU:
         return "AX";
      case AUDIO_PSP:
#if defined(VITA)
         return "vita";
#elif defined(ORBIS)
         return "orbis";
#else
         return "psp";
#endif
      case AUDIO_PS2:
         return "ps2";
      case AUDIO_CTR:
         return "dsp";
      case AUDIO_SWITCH:
#if defined(HAVE_LIBNX)
         /* Was "switch_audren_thread". That driver is gone and this one
          * reaches the same decoupling through the threaded pipeline,
          * which also takes the resampler off the frame. */
         return "switch_audren";
#else
         return "switch";
#endif
      case AUDIO_RWEBAUDIO:
         return "rwebaudio";
      case AUDIO_AUDIOWORKLET:
         return "audioworklet";
      case AUDIO_JACK:
         return "jack";
      case AUDIO_NULL:
         break;
   }

   return "null";
}

#if defined(HAVE_MICROPHONE)
/**
 * config_get_default_microphone:
 *
 * Gets default microphone driver.
 *
 * Returns: Default microphone driver.
 **/
const char *config_get_default_microphone(void)
{
   enum microphone_driver_enum default_driver = MICROPHONE_DEFAULT_DRIVER;

   switch (default_driver)
   {
      case MICROPHONE_ALSA:
         return "alsa";
      case MICROPHONE_AAUDIO:
         return "aaudio";
      case MICROPHONE_OPENSL:
         return "opensl";
      case MICROPHONE_OSS:
         return "oss";
      case MICROPHONE_AUDIOIO:
         return "audioio";
      case MICROPHONE_WAVEIN:
         return "wavein";
      case MICROPHONE_VITA:
         return "vita";
      case MICROPHONE_SWITCH:
         return "switch";
      case MICROPHONE_WEBAUDIO:
         return "webaudio";
      case MICROPHONE_TINYALSA:
         return "tinyalsa";
      case MICROPHONE_OPENAL:
         return "openal";
      case MICROPHONE_JACK:
         return "jack";
      case MICROPHONE_PULSE:
         return "pulse";
      case MICROPHONE_PIPEWIRE:
         return "pipewire";
      case MICROPHONE_WASAPI:
         return "wasapi";
      case MICROPHONE_SDL2:
         return "sdl2";
      case MICROPHONE_SDL3:
         return "sdl3";
      case MICROPHONE_COREAUDIO:
         return "coreaudio";
      case MICROPHONE_NULL:
         break;
   }

   return "null";
}
#endif


const char *config_get_default_record(void)
{
   enum record_driver_enum default_driver = RECORD_DEFAULT_DRIVER;

   switch (default_driver)
   {
      case RECORD_FFMPEG:
         return "ffmpeg";
      case RECORD_MEDIACODEC:
         return "mediacodec";
      case RECORD_WAV:
         return "wav";
      case RECORD_NULL:
         break;
   }

   return "null";
}

/**
 * config_get_default_audio_resampler:
 *
 * Gets default audio resampler driver.
 *
 * Returns: Default audio resampler driver.
 **/
const char *config_get_default_audio_resampler(void)
{
   enum audio_resampler_driver_enum default_driver = AUDIO_DEFAULT_RESAMPLER_DRIVER;

   switch (default_driver)
   {
      case AUDIO_RESAMPLER_CC:
         return "cc";
      case AUDIO_RESAMPLER_SINC:
         return "sinc";
      case AUDIO_RESAMPLER_NEAREST:
         return "nearest";
      case AUDIO_RESAMPLER_NULL:
         break;
   }

   return "null";
}

/**
 * config_get_default_video:
 *
 * Gets default video driver.
 *
 * Returns: Default video driver.
 **/
const char *config_get_default_video(void)
{
   enum video_driver_enum default_driver = VIDEO_DEFAULT_DRIVER;

   switch (default_driver)
   {
      case VIDEO_GL:
         return "gl";
      case VIDEO_GL1:
         return "gl1";
      case VIDEO_GL_CORE:
         return "glcore";
      case VIDEO_VULKAN:
         return "vulkan";
      case VIDEO_METAL:
         return "metal";
      case VIDEO_DRM:
         return "drm";
      case VIDEO_WII:
         return "gx";
      case VIDEO_WIIU:
         return "gx2";
      case VIDEO_XENON360:
         return "xenon360";
      case VIDEO_D3D8:
         return "d3d8";
      case VIDEO_D3D9_CG:
         return "d3d9_cg";
      case VIDEO_D3D9_HLSL:
         return "d3d9_hlsl";
      case VIDEO_D3D10:
         return "d3d10";
      case VIDEO_D3D11:
         return "d3d11";
      case VIDEO_D3D12:
         return "d3d12";
      case VIDEO_PSP1:
         return "psp1";
      case VIDEO_PS2:
         return "ps2";
      case VIDEO_GXM:
         return "vita2d";
      case VIDEO_CTR:
         return "ctr";
      case VIDEO_SWITCH:
         return "switch";
      case VIDEO_XVIDEO:
         return "xvideo";
      case VIDEO_SDL_DINGUX:
         return "sdl_dingux";
      case VIDEO_SDL_RS90:
         return "sdl_rs90";
      case VIDEO_SDL:
         return "sdl";
      case VIDEO_SDL2:
         return "sdl2";
      case VIDEO_SDL3:
         return "sdl3";
      case VIDEO_EXT:
         return "ext";
      case VIDEO_VG:
         return "vg";
      case VIDEO_OMAP:
         return "omap";
      case VIDEO_EXYNOS:
         return "exynos";
      case VIDEO_DISPMANX:
         return "dispmanx";
      case VIDEO_SUNXI:
         return "sunxi";
      case VIDEO_CACA:
         return "caca";
      case VIDEO_GDI:
         return "gdi";
      case VIDEO_VGA:
         return "vga";
      case VIDEO_FPGA:
         return "fpga";
      case VIDEO_RSX:
         return "rsx";
      case VIDEO_NULL:
         break;
   }

   return "null";
}

/**
 * config_get_default_input:
 *
 * Gets default input driver.
 *
 * Returns: Default input driver.
 **/
const char *config_get_default_input(void)
{
   enum input_driver_enum default_driver = INPUT_DEFAULT_DRIVER;

   switch (default_driver)
   {
      case INPUT_ANDROID:
         return "android";
      case INPUT_PS4:
         return "ps4";
      case INPUT_PS3:
         return "ps3";
      case INPUT_PSP:
#ifdef VITA
         return "vita";
#else
         return "psp";
#endif
      case INPUT_PS2:
         return "ps2";
      case INPUT_CTR:
         return "ctr";
      case INPUT_SWITCH:
         return "switch";
      case INPUT_SDL:
         return "sdl";
      case INPUT_SDL2:
         return "sdl2";
      case INPUT_SDL3:
         return "sdl3";
      case INPUT_SDL_DINGUX:
         return "sdl_dingux";
      case INPUT_DINPUT:
         return "dinput";
      case INPUT_WIN32:
         return "win32";
      case INPUT_WINRAW:
         return "raw";
      case INPUT_X:
         return "x";
      case INPUT_WAYLAND:
         return "wayland";
      case INPUT_XENON360:
         return "xenon360";
      case INPUT_XINPUT:
         return "xinput";
      case INPUT_UWP:
         return "uwp";
      case INPUT_WII:
         return "gx";
      case INPUT_WIIU:
         return "wiiu";
      case INPUT_LINUXRAW:
         return "linuxraw";
      case INPUT_UDEV:
         return "udev";
      case INPUT_COCOA:
         return "cocoa";
      case INPUT_QNX:
          return "qnx_input";
      case INPUT_RWEBINPUT:
          return "rwebinput";
      case INPUT_DOS:
         return "dos";
      case INPUT_NULL:
          break;
   }

   return "null";
}

/**
 * config_get_default_joypad:
 *
 * Gets default input joypad driver.
 *
 * Returns: Default input joypad driver.
 **/
const char *config_get_default_joypad(void)
{
   enum joypad_driver_enum default_driver = JOYPAD_DEFAULT_DRIVER;

   switch (default_driver)
   {
      case JOYPAD_PS4:
         return "ps4";
      case JOYPAD_PS3:
         return "ps3";
      case JOYPAD_XINPUT:
         return "xinput";
      case JOYPAD_GX:
         return "gx";
      case JOYPAD_WIIU:
         return "wiiu";
      case JOYPAD_XDK:
         return "xdk";
      case JOYPAD_PSP:
#ifdef VITA
         return "vita";
#else
         return "psp";
#endif
      case JOYPAD_PS2:
         return "ps2";
      case JOYPAD_CTR:
         return "ctr";
      case JOYPAD_SWITCH:
         return "switch";
      case JOYPAD_DINPUT:
         return "dinput";
      case JOYPAD_WINMM:
         return "winmm";
      case JOYPAD_UDEV:
         return "udev";
      case JOYPAD_LINUXRAW:
         return "linuxraw";
      case JOYPAD_ANDROID:
         return "android";
      case JOYPAD_SDL:
#ifdef HAVE_SDL3
         return "sdl3";
#elif defined(HAVE_SDL2)
         return "sdl2";
#else
         return "sdl";
#endif
      case JOYPAD_SDL_DINGUX:
         return "sdl_dingux";
      case JOYPAD_HID:
         return "hid";
      case JOYPAD_QNX:
         return "qnx";
      case JOYPAD_RWEBPAD:
         return "rwebpad";
      case JOYPAD_DOS:
         return "dos";
      case JOYPAD_MFI:
         return "mfi";
      case JOYPAD_WINRAW:
         return "winraw";
      case JOYPAD_NULL:
         break;
   }

   return "null";
}

/**
 * config_get_default_camera:
 *
 * Gets default camera driver.
 *
 * Returns: Default camera driver.
 **/
const char *config_get_default_camera(void)
{
   enum camera_driver_enum default_driver = CAMERA_DEFAULT_DRIVER;

   switch (default_driver)
   {
      case CAMERA_V4L2:
         return "video4linux2";
      case CAMERA_RWEBCAM:
         return "rwebcam";
      case CAMERA_ANDROID:
         return "android";
      case CAMERA_AVFOUNDATION:
         return "avfoundation";
      case CAMERA_PIPEWIRE:
         return "pipewire";
      case CAMERA_DSHOW:
#ifdef HAVE_MF_CAMERA
         if (camera_mf_available())
            return "mf";
#endif
         return "dshow";
      case CAMERA_FFMPEG:
         return "ffmpeg";
      case CAMERA_NULL:
         break;
   }

   return "null";
}

/**
 * config_get_default_bluetooth:
 *
 * Gets default bluetooth driver.
 *
 * Returns: Default bluetooth driver.
 **/
const char *config_get_default_bluetooth(void)
{
   enum bluetooth_driver_enum default_driver = BLUETOOTH_DEFAULT_DRIVER;

   switch (default_driver)
   {
      case BLUETOOTH_BLUETOOTHCTL:
         return "bluetoothctl";
      case BLUETOOTH_BLUEZ:
         return "bluez";
      case BLUETOOTH_WINDOWS:
         return "windows";
      case BLUETOOTH_NULL:
         break;
   }

   return "null";
}

/**
 * config_get_default_wifi:
 *
 * Gets default wifi driver.
 *
 * Returns: Default wifi driver.
 **/
const char *config_get_default_wifi(void)
{
   enum wifi_driver_enum default_driver = WIFI_DEFAULT_DRIVER;

   switch (default_driver)
   {
      case WIFI_CONNMANCTL:
         return "connmanctl";
      case WIFI_NMCLI:
         return "nmcli";
      case WIFI_NULL:
         break;
   }

   return "null";
}

/**
 * config_get_default_led:
 *
 * Gets default led driver.
 *
 * Returns: Default led driver.
 **/
const char *config_get_default_led(void)
{
   return "null";
}

/**
 * config_get_default_cloudsync:
 *
 * Gets default cloud sync driver.
 *
 * Returns: Default cloud sync driver.
 **/
const char *config_get_default_cloudsync(void)
{
   return "null";
}

/**
 * config_get_default_location:
 *
 * Gets default location driver.
 *
 * Returns: Default location driver.
 **/
const char *config_get_default_location(void)
{
   enum location_driver_enum default_driver = LOCATION_DEFAULT_DRIVER;

   switch (default_driver)
   {
      case LOCATION_ANDROID:
         return "android";
      case LOCATION_CORELOCATION:
         return "corelocation";
      case LOCATION_NULL:
         break;
   }

   return "null";
}

/**
 * config_get_default_menu:
 *
 * Gets default menu driver.
 *
 * Returns: Default menu driver.
 **/
const char *config_get_default_menu(void)
{
#ifdef HAVE_MENU
   enum menu_driver_enum default_driver = MENU_DEFAULT_DRIVER;

   if (*g_defaults.settings_menu)
      return g_defaults.settings_menu;

   switch (default_driver)
   {
      case MENU_RGUI:
         return "rgui";
      case MENU_OZONE:
         return "ozone";
      case MENU_MATERIALUI:
         return "glui";
      case MENU_XMB:
         return "xmb";
      case MENU_STRIPES:
         return "stripes";
      case MENU_PIX16:
         return "pix16";
      case MENU_NULL:
         break;
   }
#endif

   return "null";
}

const char *config_get_default_midi(void)
{
   enum midi_driver_enum default_driver = MIDI_DEFAULT_DRIVER;

   switch (default_driver)
   {
      case MIDI_WINMM:
         return "winmm";
      case MIDI_ALSA:
         return "alsa";
      case MIDI_COREMIDI:
         return "coremidi";
      case MIDI_PIPEWIRE:
         return "pipewire";
      case MIDI_NULL:
         break;
   }

   return "null";
}

const char *config_get_midi_driver_options(void)
{
   return char_list_new_special(STRING_LIST_MIDI_DRIVERS, NULL);
}

#ifdef HAVE_LAKKA
void config_set_timezone(char *timezone)
{
   setenv("TZ", timezone, 1);
   tzset();
}

const char *config_get_all_timezones(void)
{
   return char_list_new_special(STRING_LIST_TIMEZONES, NULL);
}

static void load_timezone(char *s, size_t len)
{
   char haystack[TIMEZONE_LENGTH+32];
   RFILE *tzfp             = filestream_open(LAKKA_TIMEZONE_PATH,
                       RETRO_VFS_FILE_ACCESS_READ,
                       RETRO_VFS_FILE_ACCESS_HINT_NONE);
   if (tzfp)
   {
      static char *needle = "TIMEZONE=";
      char *start = NULL;

      filestream_gets(tzfp, haystack, sizeof(haystack)-1);
      filestream_close(tzfp);

      if ((start = strstr(haystack, needle)))
         strlcpy(s, start + STRLEN_CONST("TIMEZONE="), len);
      else
         strlcpy(s, DEFAULT_TIMEZONE, len);
   }
   else
      strlcpy(s, DEFAULT_TIMEZONE, len);
   config_set_timezone(s);
}
#endif

bool config_overlay_enable_default(void)
{
   if (g_defaults.overlay_set)
      return g_defaults.overlay_enable;
#if defined(RARCH_MOBILE) && !TARGET_OS_TV
   return true;
#else
   return false;
#endif
}

static struct config_array_setting *populate_settings_array_into(
      settings_t *settings, int *size, struct config_array_setting *tmp)
{
   unsigned i                           = 0;
   unsigned count                       = 0;
   unsigned cap                         = SETTINGS_ARRAY_COUNT_MAX;

   if (!tmp)
      return NULL;

#ifdef HAVE_PYROWAVE
   SETTING_ARRAY("pyrowave_device_name", settings->arrays.pyrowave_device_name, false, NULL, true);
#endif
   /* Arrays */
   SETTING_ARRAY("audio_driver",                 settings->arrays.audio_driver, false, NULL, true);
#ifdef HAVE_COMPANION_WIMP
   SETTING_ARRAY("desktop_menu_dock_search",     settings->arrays.desktop_menu_dock_search, false, NULL, true);
   SETTING_ARRAY("desktop_menu_dock_playlists",  settings->arrays.desktop_menu_dock_playlists, false, NULL, true);
   SETTING_ARRAY("desktop_menu_dock_core",       settings->arrays.desktop_menu_dock_core, false, NULL, true);
   SETTING_ARRAY("desktop_menu_dock_boxart",     settings->arrays.desktop_menu_dock_boxart, false, NULL, true);
   SETTING_ARRAY("desktop_menu_dock_title",      settings->arrays.desktop_menu_dock_title, false, NULL, true);
   SETTING_ARRAY("desktop_menu_dock_screenshot", settings->arrays.desktop_menu_dock_screenshot, false, NULL, true);
   SETTING_ARRAY("desktop_menu_dock_logo",       settings->arrays.desktop_menu_dock_logo, false, NULL, true);
   SETTING_ARRAY("desktop_menu_dock_core_info",  settings->arrays.desktop_menu_dock_core_info, false, NULL, true);
   SETTING_ARRAY("desktop_menu_dock_log",        settings->arrays.desktop_menu_dock_log, false, NULL, true);
   SETTING_ARRAY("desktop_menu_dock_shortcuts",  settings->arrays.desktop_menu_dock_shortcuts, false, NULL, true);
   SETTING_ARRAY("desktop_menu_shortcuts_order", settings->arrays.desktop_menu_shortcuts_order, false, NULL, true);
   SETTING_ARRAY("desktop_menu_shortcuts_removed", settings->arrays.desktop_menu_shortcuts_removed, false, NULL, true);
   SETTING_ARRAY("desktop_menu_shortcuts_pins",  settings->arrays.desktop_menu_shortcuts_pins, false, NULL, true);
   SETTING_ARRAY("desktop_menu_core_options_window", settings->arrays.desktop_menu_core_options_window, false, NULL, true);
   SETTING_ARRAY("desktop_menu_shader_params_window", settings->arrays.desktop_menu_shader_params_window, false, NULL, true);
   SETTING_ARRAY("desktop_menu_controls_window", settings->arrays.desktop_menu_controls_window, false, NULL, true);
   SETTING_ARRAY("desktop_menu_cheats_window", settings->arrays.desktop_menu_cheats_window, false, NULL, true);
   SETTING_ARRAY("desktop_menu_options_window",  settings->arrays.desktop_menu_options_window, false, NULL, true);
#endif
   SETTING_ARRAY("audio_device",                 settings->arrays.audio_device, false, NULL, true);
   SETTING_ARRAY("audio_resampler",              settings->arrays.audio_resampler, false, NULL, true);
#ifdef HAVE_MICROPHONE
   SETTING_ARRAY("microphone_device",            settings->arrays.microphone_device, false, NULL, true);
   SETTING_ARRAY("microphone_driver",            settings->arrays.microphone_driver, false, NULL, true);
   SETTING_ARRAY("microphone_resampler",         settings->arrays.microphone_resampler, false, NULL, true);
#endif
   SETTING_ARRAY("midi_driver",                  settings->arrays.midi_driver, false, NULL, true);
   SETTING_ARRAY("ui_companion_driver",          settings->arrays.ui_companion_driver, false, NULL, true);
   SETTING_ARRAY("desktop_menu_hidden_playlists", settings->arrays.desktop_menu_hidden_playlists, false, NULL, true);
   SETTING_ARRAY("desktop_menu_highlight_color",  settings->arrays.desktop_menu_highlight_color, false, NULL, true);
   SETTING_ARRAY("midi_input",                   settings->arrays.midi_input, true, DEFAULT_MIDI_INPUT, true);
   SETTING_ARRAY("midi_output",                  settings->arrays.midi_output, true, DEFAULT_MIDI_OUTPUT, true);
   SETTING_ARRAY("ai_service_backend",           settings->arrays.ai_service_backend, false, NULL, true);
   SETTING_ARRAY("sort_savefiles_precedence",    settings->arrays.sort_savefiles_precedence, false, NULL, true);
   SETTING_ARRAY("sort_savestates_precedence",   settings->arrays.sort_savestates_precedence, false, NULL, true);

   SETTING_ARRAY("video_driver",                 settings->arrays.video_driver, false, NULL, true);
   SETTING_ARRAY("video_context_driver",         settings->arrays.video_context_driver, false, NULL, true);
   SETTING_ARRAY("crt_switch_timings",           settings->arrays.crt_switch_timings, false, NULL, true);

   SETTING_ARRAY("input_driver",                 settings->arrays.input_driver, false, NULL, true);
   SETTING_ARRAY("input_joypad_driver",          settings->arrays.input_joypad_driver, false, NULL, true);
   SETTING_ARRAY("input_keyboard_layout",        settings->arrays.input_keyboard_layout, false, NULL, true);
   SETTING_ARRAY("input_ignore_devices",         settings->arrays.input_ignore_devices, false, NULL, true);
#ifdef ANDROID
   SETTING_ARRAY("input_android_physical_keyboard", settings->arrays.input_android_physical_keyboard, false, NULL, true);
#endif

   {
      /* Use static storage for per-user key strings to avoid strdup/free overhead */
      static char reserved_keys[MAX_USERS][32];
      for (i = 0; i < MAX_USERS; i++)
      {
         size_t _len  = strlcpy_lit(reserved_keys[i], "input_player", sizeof(reserved_keys[i]));
         _len += snprintf(reserved_keys[i] + _len, sizeof(reserved_keys[i]) - _len, "%u", i + 1);
         strlcpy_lit(reserved_keys[i] + _len, "_reserved_device", sizeof(reserved_keys[i]) - _len);
         SETTING_ARRAY(reserved_keys[i], settings->arrays.input_reserved_devices[i], false, NULL, true);
      }
   }
   {
      /* input_playerN_keyboard_device: the keyboard the port is given,
       * by its identity; input_playerN_keyboard_index follows from it */
      static char keyboard_keys[MAX_USERS][40];
      for (i = 0; i < MAX_USERS; i++)
      {
         size_t _len  = strlcpy_lit(keyboard_keys[i], "input_player", sizeof(keyboard_keys[i]));
         _len += snprintf(keyboard_keys[i] + _len, sizeof(keyboard_keys[i]) - _len, "%u", i + 1);
         strlcpy_lit(keyboard_keys[i] + _len, "_keyboard_device", sizeof(keyboard_keys[i]) - _len);
         SETTING_ARRAY(keyboard_keys[i], settings->arrays.input_keyboard_device[i], false, NULL, true);
      }
   }
   {
      /* input_playerN_mouse_device: the same for the port's mouse,
       * set when a mouse is chosen for the port by hand */
      static char mouse_keys[MAX_USERS][40];
      for (i = 0; i < MAX_USERS; i++)
      {
         size_t _len  = strlcpy_lit(mouse_keys[i], "input_player", sizeof(mouse_keys[i]));
         _len += snprintf(mouse_keys[i] + _len, sizeof(mouse_keys[i]) - _len, "%u", i + 1);
         strlcpy_lit(mouse_keys[i] + _len, "_mouse_device", sizeof(mouse_keys[i]) - _len);
         SETTING_ARRAY(mouse_keys[i], settings->arrays.input_mouse_device[i], false, NULL, true);
      }
   }

#ifdef HAVE_MENU
   SETTING_ARRAY("menu_shader_favorites", settings->arrays.menu_shader_favorites, true, "", true);
   SETTING_ARRAY("menu_quick_order", settings->arrays.menu_quick_order, true, "", true);
   SETTING_ARRAY("menu_driver",                  settings->arrays.menu_driver, false, NULL, true);
#ifdef HAVE_XMB
   SETTING_ARRAY("xmb_main_order", settings->arrays.xmb_main_order, true, "", true);
#endif
#ifdef HAVE_OZONE
   SETTING_ARRAY("ozone_classic_order", settings->arrays.ozone_classic_order, true, "", true);
   SETTING_ARRAY("ozone_netplay_layout", settings->arrays.ozone_net_layout[0], true, "", true);
   SETTING_ARRAY("ozone_link_play_layout", settings->arrays.ozone_net_layout[1], true, "", true);
   SETTING_ARRAY("ozone_retropad_layout", settings->arrays.ozone_net_layout[3], true, "", true);
   SETTING_ARRAY("ozone_receiver_layout", settings->arrays.ozone_net_layout[4], true, "", true);
   SETTING_ARRAY("ozone_pyrowave_layout", settings->arrays.ozone_net_layout[5], true, "", true);
   SETTING_ARRAY("ozone_host_layout", settings->arrays.ozone_net_layout[6], true, "", true);
   SETTING_ARRAY("ozone_room_filters_layout", settings->arrays.ozone_net_layout[7], true, "", true);
   SETTING_ARRAY("ozone_controller_picker_layout", settings->arrays.ozone_net_layout[8], true, "", true);
   SETTING_ARRAY("ozone_overlay_picker_layout", settings->arrays.ozone_net_layout[9], true, "", true);
   SETTING_ARRAY("ozone_layout_actions", settings->arrays.ozone_net_layout[11], true, "", true);
   SETTING_ARRAY("ozone_overlays_layout", settings->arrays.ozone_net_layout[10], true, "", true);
   SETTING_ARRAY("ozone_rooms_layout", settings->arrays.ozone_net_layout[2], true, "", true);
   SETTING_ARRAY("ozone_home_shortcuts", settings->arrays.ozone_home_shortcuts, true, "", true);
   SETTING_ARRAY("ozone_menu_color_theme",       settings->arrays.menu_ozone_color_theme, false, NULL, false);
#endif
#endif

   SETTING_ARRAY("record_driver",                settings->arrays.record_driver, false, NULL, true);
   SETTING_ARRAY("camera_driver",                settings->arrays.camera_driver, false, NULL, true);
   SETTING_ARRAY("camera_device",                settings->arrays.camera_device, false, NULL, true);
   SETTING_ARRAY("bluetooth_driver",             settings->arrays.bluetooth_driver, false, NULL, true);
   SETTING_ARRAY("wifi_driver",                  settings->arrays.wifi_driver, false, NULL, true);
   SETTING_ARRAY("led_driver",                   settings->arrays.led_driver, false, NULL, true);
   SETTING_ARRAY("location_driver",              settings->arrays.location_driver, false, NULL, true);
   SETTING_ARRAY("cloud_sync_driver",            settings->arrays.cloud_sync_driver, false, NULL, true);

#ifdef HAVE_CHEEVOS
   SETTING_ARRAY("cheevos_custom_host",                   settings->arrays.cheevos_custom_host, false, NULL, true);
   SETTING_ARRAY_SENSITIVE("cheevos_username",            settings->arrays.cheevos_username, false, NULL, true);
   SETTING_ARRAY_SENSITIVE("cheevos_password",            settings->arrays.cheevos_password, false, NULL, true);
   SETTING_ARRAY_SENSITIVE("cheevos_token",               settings->arrays.cheevos_token, false, NULL, true);
   SETTING_ARRAY("cheevos_leaderboards_enable",           settings->arrays.cheevos_leaderboards_enable, true, "", true); /* deprecated */
#endif

#ifdef HAVE_NETWORKING
#ifdef HAVE_NETWORKGAMEPAD
   SETTING_ARRAY("remote_pad_name", settings->arrays.remote_pad_name, true, "", true);
   SETTING_ARRAY("remote_pad_auto", settings->arrays.remote_pad_auto, true, "", true);
   SETTING_ARRAY("remote_pad_name_1", settings->arrays.remote_pad_names[0], true, "", true);
   SETTING_ARRAY("remote_pad_name_2", settings->arrays.remote_pad_names[1], true, "", true);
   SETTING_ARRAY("remote_pad_name_3", settings->arrays.remote_pad_names[2], true, "", true);
   SETTING_ARRAY("remote_pad_recent_1", settings->arrays.remote_pad_recent[0], true, "", true);
   SETTING_ARRAY("remote_pad_recent_2", settings->arrays.remote_pad_recent[1], true, "", true);
   SETTING_ARRAY("remote_pad_recent_3", settings->arrays.remote_pad_recent[2], true, "", true);
#endif
   SETTING_ARRAY("network_cmd_bind_address",              settings->arrays.network_cmd_bind_address, false, NULL, true);
   SETTING_ARRAY("mcp_server_bind_address",               settings->arrays.mcp_server_bind_address, false, NULL, true);
   SETTING_ARRAY_SENSITIVE("mcp_server_token",            settings->arrays.mcp_server_token, false, NULL, true);
   SETTING_ARRAY("netplay_mitm_server",                   settings->arrays.netplay_mitm_server, false, NULL, true);
#ifdef HAVE_CLOUDSYNC
   SETTING_ARRAY("webdav_url",                            settings->arrays.webdav_url, false, NULL, true);
   SETTING_ARRAY_SENSITIVE("webdav_username",             settings->arrays.webdav_username, false, NULL, true);
   SETTING_ARRAY_SENSITIVE("webdav_password",             settings->arrays.webdav_password, false, NULL, true);
   SETTING_ARRAY_SENSITIVE("google_drive_refresh_token",  settings->arrays.google_drive_refresh_token, false, NULL, true);
#ifdef HAVE_S3
   SETTING_ARRAY("s3_url",                                settings->arrays.s3_url, false, NULL, true);
   SETTING_ARRAY_SENSITIVE("access_key_id",               settings->arrays.access_key_id, false, NULL, true);
   SETTING_ARRAY_SENSITIVE("secret_access_key",           settings->arrays.secret_access_key, false, NULL, true);
#endif
#endif
   SETTING_ARRAY_SENSITIVE("youtube_stream_key",          settings->arrays.youtube_stream_key, true, NULL, true);
   SETTING_ARRAY_SENSITIVE("twitch_stream_key",           settings->arrays.twitch_stream_key, true, NULL, true);
   SETTING_ARRAY_SENSITIVE("facebook_stream_key",         settings->arrays.facebook_stream_key, true, NULL, true);
   SETTING_ARRAY_SENSITIVE("kick_stream_key",             settings->arrays.kick_stream_key, true, NULL, true);
   SETTING_ARRAY("video_gpu_name_vulkan",                 settings->arrays.video_gpu_name_vulkan, false, NULL, true);
   SETTING_ARRAY("video_gpu_name_gl",                     settings->arrays.video_gpu_name_gl, false, NULL, true);
   SETTING_ARRAY("video_gpu_name_d3d10",                  settings->arrays.video_gpu_name_d3d10, false, NULL, true);
   SETTING_ARRAY("video_gpu_name_d3d11",                  settings->arrays.video_gpu_name_d3d11, false, NULL, true);
   SETTING_ARRAY("video_gpu_name_d3d12",                  settings->arrays.video_gpu_name_d3d12, false, NULL, true);
   SETTING_ARRAY("video_gpu_name_metal",                  settings->arrays.video_gpu_name_metal, false, NULL, true);
   SETTING_ARRAY("discord_app_id",                        settings->arrays.discord_app_id, true, DEFAULT_DISCORD_APP_ID, true);
   SETTING_ARRAY("ai_service_url",                        settings->arrays.ai_service_url, true, DEFAULT_AI_SERVICE_URL, true);
#endif

#ifdef HAVE_SMBCLIENT
   SETTING_ARRAY("smb_client_server_address",             settings->arrays.smb_client_server_address, false, NULL, true);
   SETTING_ARRAY("smb_client_share",                      settings->arrays.smb_client_share, false, NULL, true);
   SETTING_ARRAY("smb_client_subdir",                     settings->arrays.smb_client_subdir, false, NULL, true);
#endif
#ifdef HAVE_NFSCLIENT
   SETTING_ARRAY("nfs_server",                            settings->arrays.nfs_server, false, NULL, true);
   SETTING_ARRAY("nfs_export",                            settings->arrays.nfs_export, false, NULL, true);
   SETTING_ARRAY("nfs_subdir",                            settings->arrays.nfs_subdir, false, NULL, true);
#ifdef HAVE_CLOUDSYNC
   SETTING_ARRAY("cloud_sync_nfs_subdir",                 settings->arrays.cloud_sync_nfs_subdir, false, NULL, true);
#endif
#endif
#ifdef HAVE_SMBCLIENT
   SETTING_ARRAY_SENSITIVE("smb_client_username",         settings->arrays.smb_client_username, false, NULL, true);
   SETTING_ARRAY_SENSITIVE("smb_client_password",         settings->arrays.smb_client_password, false, NULL, true);
   SETTING_ARRAY("smb_client_workgroup",                  settings->arrays.smb_client_workgroup, false, NULL, true);
   SETTING_ARRAY("smb_client_realm",                      settings->arrays.smb_client_realm, false, NULL, true);
   SETTING_ARRAY("smb_client_kdc",                        settings->arrays.smb_client_kdc, false, NULL, true);
#endif

#ifdef HAVE_LAKKA
   SETTING_ARRAY("cpu_main_gov",                 settings->arrays.cpu_main_gov, false, NULL, true);
   SETTING_ARRAY("cpu_menu_gov",                 settings->arrays.cpu_menu_gov, false, NULL, true);
#endif
#ifdef HAVE_LAKKA_SWITCH
   SETTING_ARRAY("reboot_payload_name",          settings->arrays.reboot_payload_name, false, NULL, true);
#endif

   *size = count;

   return tmp;
}

#ifdef HAVE_KEYCHAIN
static struct config_array_setting *populate_settings_array(
      settings_t *settings, int *size)
{
   return populate_settings_array_into(settings, size,
         (struct config_array_setting*)calloc(SETTINGS_ARRAY_COUNT_MAX,
               sizeof(struct config_array_setting)));
}
#endif

static struct config_path_setting *populate_settings_path_into(
      settings_t *settings, int *size, struct config_path_setting *tmp)
{
   unsigned count = 0;
   recording_state_t *recording_st     = recording_state_get_ptr();
   unsigned cap                         = SETTINGS_PATH_COUNT_MAX;

   if (!tmp)
      return NULL;

   /* Paths */
#if !defined(ANDROID)
   /* On Android the bundle asset paths come from the launch intent
    * (see platform_unix.c) and are not user configuration. */
   SETTING_PATH("bundle_assets_src_path",        settings->paths.bundle_assets_src, false, NULL, true);
   SETTING_PATH("bundle_assets_dst_path",        settings->paths.bundle_assets_dst, false, NULL, true);
   SETTING_PATH("bundle_assets_dst_path_subdir", settings->paths.bundle_assets_dst_subdir, false, NULL, true);
#endif
   SETTING_PATH("core_updater_buildbot_cores_url",  settings->paths.network_buildbot_url, false, NULL, true);
   SETTING_PATH("core_updater_buildbot_assets_url", settings->paths.network_buildbot_assets_url, false, NULL, true);
   SETTING_PATH("libretro_directory",            settings->paths.directory_libretro, false, NULL, false);
#ifdef HAVE_PYROWAVE
   SETTING_PATH("pyrowave_shader_directory", settings->paths.directory_pyrowave_shaders, false, NULL, true);
#endif
   SETTING_PATH("core_options_path",             settings->paths.path_core_options, false, NULL, true);
   SETTING_PATH("libretro_info_path",            settings->paths.path_libretro_info, false, NULL, true);
   SETTING_PATH("playlist_directory",            settings->paths.directory_playlist, true, NULL, true);
   SETTING_PATH("cheat_database_path",           settings->paths.path_cheat_database, false, NULL, true);
   SETTING_PATH("cheat_user_path",               settings->paths.path_cheat_user, false, NULL, true);
   SETTING_PATH("system_directory",              settings->paths.directory_system, true, NULL, true);
   SETTING_PATH("nfc_tag_directory",             settings->paths.directory_nfc_tag, true, NULL, true);
   SETTING_PATH("cache_directory",               settings->paths.directory_cache, false, NULL, true);
   SETTING_PATH("audio_dsp_plugin",              settings->paths.path_audio_dsp_plugin, false, NULL, true);
   SETTING_PATH("audio_filter_dir",              settings->paths.directory_audio_filter, true, NULL, true);
   SETTING_PATH("video_shader_dir",              settings->paths.directory_video_shader, true, NULL, true);
   SETTING_PATH("video_filter_dir",              settings->paths.directory_video_filter, true, NULL, true);
#ifdef HAVE_TEMPORAL_UPSCALER
   SETTING_PATH("video_dlss_directory",          settings->paths.directory_dlss, true, NULL, true);
   SETTING_PATH("video_fsr_directory",           settings->paths.directory_fsr, true, NULL, true);
   SETTING_PATH("video_xess_directory",          settings->paths.directory_xess, true, NULL, true);
#endif
   SETTING_PATH("video_filter",                  settings->paths.path_softfilter_plugin, false, NULL, true);
   SETTING_PATH("video_font_path",               settings->paths.path_font, false, NULL, true);
#ifdef HAVE_VULKAN_CUSTOM_DRIVER
   SETTING_PATH("video_vulkan_driver_path",      settings->paths.path_vulkan_driver, false, NULL, true);
#endif
   SETTING_PATH("video_record_config",           settings->paths.path_record_config, false, NULL, true);
   SETTING_PATH("video_stream_config",           settings->paths.path_stream_config, false, NULL, true);
   SETTING_PATH("video_stream_url",              settings->paths.path_stream_url, false, NULL, true);
   SETTING_PATH("input_remapping_directory",     settings->paths.directory_input_remapping, false, NULL, true);
   SETTING_PATH("core_assets_directory",         settings->paths.directory_core_assets, true, NULL, true);
   SETTING_PATH("assets_directory",              settings->paths.directory_assets, true, NULL, true);
   SETTING_PATH("dynamic_wallpapers_directory",  settings->paths.directory_dynamic_wallpapers, true, NULL, true);
   SETTING_PATH("thumbnails_directory",          settings->paths.directory_thumbnails, true, NULL, true);
   SETTING_PATH("runtime_log_directory",         settings->paths.directory_runtime_log, true, NULL, true);
   SETTING_PATH("joypad_autoconfig_dir",         settings->paths.directory_autoconfig, false, NULL, true);
   SETTING_PATH_LEN("savefile_directory",        dir_get_ptr(RARCH_DIR_SAVEFILE), DIR_MAX_LENGTH, true, NULL, false);
   SETTING_PATH_LEN("savestate_directory",       dir_get_ptr(RARCH_DIR_SAVESTATE), DIR_MAX_LENGTH, true, NULL, false);
   SETTING_PATH("screenshot_directory",          settings->paths.directory_screenshot, true, NULL, true);
   SETTING_PATH("recording_output_directory",    recording_st->output_dir, false, NULL, true);
   SETTING_PATH("recording_config_directory",    recording_st->config_dir, false, NULL, true);

   SETTING_PATH("content_database_path",           settings->paths.path_content_database, false, NULL, true);
   SETTING_PATH("content_favorites_path",          settings->paths.path_content_favorites, false, NULL, true);
   SETTING_PATH("content_history_path",            settings->paths.path_content_history, false, NULL, true);
   SETTING_PATH("desktop_menu_initial_playlist",    settings->paths.desktop_menu_initial_playlist, false, NULL, true);
   SETTING_PATH("desktop_menu_custom_theme",        settings->paths.desktop_menu_custom_theme, false, NULL, true);
   SETTING_PATH("content_image_history_path",      settings->paths.path_content_image_history, false, NULL, true);
   SETTING_PATH("content_music_history_path",      settings->paths.path_content_music_history, false, NULL, true);
   SETTING_PATH("content_video_history_path",      settings->paths.path_content_video_history, false, NULL, true);
   SETTING_PATH("content_favorites_directory",     settings->paths.directory_content_favorites, true, NULL, true);
   SETTING_PATH("content_history_directory",       settings->paths.directory_content_history, true, NULL, true);
   SETTING_PATH("content_image_history_directory", settings->paths.directory_content_image_history, true, NULL, true);
   SETTING_PATH("content_music_history_directory", settings->paths.directory_content_music_history, true, NULL, true);
   SETTING_PATH("content_video_directory",         settings->paths.directory_content_video_history, true, NULL, true);

#ifdef HAVE_MENU
   SETTING_PATH_SENSITIVE("content_show_settings_password", settings->paths.menu_content_show_settings_password, false, NULL, true);
   SETTING_PATH_SENSITIVE("kiosk_mode_password", settings->paths.kiosk_mode_password, false, NULL, true);
   SETTING_PATH("menu_wallpaper",                settings->paths.path_menu_wallpaper, false, NULL, true);
#ifdef HAVE_RGUI
   SETTING_PATH("rgui_menu_theme_preset",        settings->paths.path_rgui_theme_preset, false, NULL, true);
#endif
   /* Browser and config directories are not RGUI dependent, but name is kept to avoid config file change */
   SETTING_PATH("rgui_browser_directory",        settings->paths.directory_menu_content, true, NULL, true);
   SETTING_PATH("rgui_config_directory",         settings->paths.directory_menu_config, true, NULL, true);
#ifdef HAVE_XMB
   SETTING_PATH("xmb_font",                      settings->paths.path_menu_xmb_font, false, NULL, true);
#endif
#ifdef HAVE_OZONE
   SETTING_PATH("ozone_font",                    settings->paths.path_menu_ozone_font, false, NULL, true);
#endif
#endif /* HAVE_MENU */

#ifdef HAVE_OVERLAY
#if defined(HAVE_NETWORKGAMEPAD) && defined(HAVE_OVERLAY)
   SETTING_PATH("remote_pad_overlay", settings->paths.remote_pad_overlay, true, "", true);
#endif
   SETTING_PATH("input_overlay",                 settings->paths.path_overlay, false, NULL, true);
   SETTING_PATH("input_osk_overlay",             settings->paths.path_osk_overlay, false, NULL, true);
   SETTING_PATH("overlay_directory",             settings->paths.directory_overlay, true, NULL, true);
   SETTING_PATH("osk_overlay_directory",         settings->paths.directory_osk_overlay, true, NULL, true);
#endif

#ifdef HAVE_NETWORKING
   SETTING_PATH("netplay_ip_address",                     settings->paths.netplay_server, false, NULL, true);
   SETTING_PATH("netplay_custom_mitm_server",             settings->paths.netplay_custom_mitm_server, false, NULL, true);
   SETTING_PATH("netplay_nickname",                       settings->paths.username, false, NULL, true);
   SETTING_PATH_SENSITIVE("netplay_password",             settings->paths.netplay_password, false, NULL, true);
   SETTING_PATH_SENSITIVE("netplay_spectate_password",    settings->paths.netplay_spectate_password, false, NULL, true);
#endif

#ifdef _3DS
   SETTING_PATH("bottom_assets_directory",       settings->paths.directory_bottom_assets, true, NULL, true);
#endif

#ifdef HAVE_TEST_DRIVERS
   SETTING_PATH("test_input_file_joypad",        settings->paths.test_input_file_joypad,  false, NULL, true);
   SETTING_PATH("test_input_file_general",       settings->paths.test_input_file_general, false, NULL, true);
#endif

   SETTING_PATH("log_dir",                       settings->paths.log_dir, true, NULL, true);
   SETTING_PATH("app_icon",                      settings->paths.app_icon, true, NULL, true);

   *size = count;

   return tmp;
}

#ifdef HAVE_KEYCHAIN
static struct config_path_setting *populate_settings_path(
      settings_t *settings, int *size)
{
   return populate_settings_path_into(settings, size,
         (struct config_path_setting*)calloc(SETTINGS_PATH_COUNT_MAX,
               sizeof(struct config_path_setting)));
}
#endif

#if defined(__APPLE__) && defined(HAVE_VULKAN)
bool config_metal_arg_buffers_default(void)
{
   if (__builtin_available(macOS 12.0, iOS 13.0, tvOS 12.0, *))
      return true;
   return false;
}
#endif

/* ---------------------------------------------------------------------------
 * SETTINGS_*_COUNT_MAX constants are defined above the populate functions.
 * Compile-time check (via negative array) can be added here if needed.
 * -------------------------------------------------------------------------- */

static const struct config_bool_row config_bool_rows[] = {
/* GENERATED: single-source setting rows (bool kind emits here) */
#define S_BOOL(f, T, n, d, sd, df, c, us, sub) \
   CFG_ROW(bools.f, T, d),
#define S_BOOL_NS(f, T, n, d, sd, df, c, us) \
   CFG_ROW(bools.f, T, d),
#define S_UINT(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, us, sub)
#define S_UINT_NS(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, us)
#define S_INT(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, us, sub)
#define S_INT_NS(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, us)
#define S_FLOAT(f, T, n, d, rnd, sd, df, c, mn, mx, st, ok, rp, us, sub)
#define S_FLOAT_NS(f, T, n, d, rnd, sd, df, c, mn, mx, st, ok, rp, us)
#define S_STRING(f, T, n, d, sd, c, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_STRING_NS(f, T, n, d, sd, c, ok, rp, sta, sel, lf, rt, ui, us)
#define S_DIR(f, T, n, d, el, sd, c, sta, us, sub)
#define S_DIR_NS(f, T, n, d, el, sd, c, sta, us)
#define S_STRING_P(f, T, n, d, sd, c, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_STRING_P_NS(f, T, n, d, sd, c, ok, rp, sta, sel, lf, rt, ui, us)
#define S_PATH(f, T, n, d, sd, c, vals, rp, ui, us, sub)
#define S_PATH_NS(f, T, n, d, sd, c, vals, rp, ui, us)
#define S_PATH_DS(f, T, n, df2, sd, c, vals, rp, ui, us, sub)
#define S_PATH_DS_NS(f, T, n, df2, sd, c, vals, rp, ui, us)
#define S_ACTION(T, n, us, sub)
#define S_ACTION_NS(T, n, us)
#define S_BOOL_EX(f, T, n, d, sd, df, c, ok, rp, sta, sel, lf, rt, ui, us, sub) \
   CFG_ROW(bools.f, T, d),
#define S_BOOL_EX_NS(f, T, n, d, sd, df, c, ok, rp, sta, sel, lf, rt, ui, us) \
   CFG_ROW(bools.f, T, d),
#define S_UINT_EX(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_UINT_EX_NS(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, sta, sel, lf, rt, ui, us)
#define S_INT_EX(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_INT_EX_NS(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, sta, sel, lf, rt, ui, us)
#define S_FLOAT_EX(f, T, n, d, rnd, sd, df, c, mn, mx, st, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_FLOAT_EX_NS(f, T, n, d, rnd, sd, df, c, mn, mx, st, ok, rp, sta, sel, lf, rt, ui, us)
#define S_ACTION_EX(T, n, sd, ok, rp, c, us, sub)
#define S_ACTION_EX_NS(T, n, sd, ok, rp, c, us)
#define S_BOOL_LV(f, T, TV, n, d, sd, df, c, us, sub) \
   CFG_ROW(bools.f, T, d),
#define S_BOOL_LV_NS(f, T, TV, n, d, sd, df, c, us) \
   CFG_ROW(bools.f, T, d),
#define S_FLOAT_LV(f, T, TV, n, d, rnd, sd, df, c, us, sub)
#define S_FLOAT_LV_NS(f, T, TV, n, d, rnd, sd, df, c, us)
#define S_STRING_LV(f, T, TV, n, d, sd, c, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_STRING_LV_NS(f, T, TV, n, d, sd, c, ok, rp, sta, sel, lf, rt, ui, us)
#define S_ACTION_LV(T, TV, n, sd, ok, rp, c, us, sub)
#define S_ACTION_LV_NS(T, TV, n, sd, ok, rp, c, us)
#define S_INT_AT(offs, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, us, sub)
#define S_INT_AT_NS(offs, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, us)
#define S_UINT_AT_EX(offs, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_UINT_AT_EX_NS(offs, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, sta, sel, lf, rt, ui, us)
#define SETTINGS_DEF_CONFIG_PASS
#include "settings/settings_def_video_fullscreen.h"
#include "settings/settings_def_video_sync.h"
#ifdef HAVE_GAME_AI
#include "settings/settings_def_game_ai.h"
#endif
#include "settings/settings_def_services_actions.h"
#include "settings/settings_def_video_driver_actions.h"
#include "settings/settings_def_gpu_index_metal.h"
#include "settings/settings_def_gpu_index_d3d12.h"
#include "settings/settings_def_gpu_index_d3d11.h"
#include "settings/settings_def_gpu_index_d3d10.h"
#include "settings/settings_def_gpu_index_egl_gl.h"
#include "settings/settings_def_aspect_ratio.h"
#include "settings/settings_def_viewport_size.h"
#include "settings/settings_def_quit_visibility.h"
#include "settings/settings_def_widget_scale_fullscreen.h"
#ifdef HAVE_MENU
#include "settings/settings_def_widget_scale.h"
#endif
#include "settings/settings_def_cheevos_account.h"
#include "settings/settings_def_menu_show_restart.h"
#include "settings/settings_def_quit_restart.h"
#include "settings/settings_def_menu_frame_rate.h"
#include "settings/settings_def_video_ctx_scaling.h"
#include "settings/settings_def_input_sensors_extra.h"
#ifdef HAVE_NETWORKING
#include "settings/settings_def_netplay_advanced.h"
#endif
#include "settings/settings_def_menu_main_state.h"
#include "settings/settings_def_playlist_management.h"
#ifdef HAVE_MENU
#include "settings/settings_def_menu_privacy.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_menu_landscape.h"
#endif
#endif
#include "settings/settings_def_cloud_sync_general.h"
#ifdef HAVE_OVERLAY
#include "settings/settings_def_overlay_appearance.h"
#endif
#include "settings/settings_def_notification_views.h"
#ifdef HAVE_MENU
#ifdef HAVE_OZONE
#include "settings/settings_def_ozone_typography.h"
#endif
#endif
#include "settings/settings_def_saving.h"
#include "settings/settings_def_notification_positions.h"
#include "settings/settings_def_menu_main_lists_4.h"
#include "settings/settings_def_menu_main_lists_3.h"
#ifdef HAVE_MENU
#ifdef HAVE_MATERIALUI
#include "settings/settings_def_ozone_extras.h"
#endif
#endif
#include "settings/settings_def_menu_main_lists_2.h"
#ifdef HAVE_OVERLAY
#include "settings/settings_def_overlay_mouse.h"
#endif
#ifdef HAVE_OVERLAY
#include "settings/settings_def_overlay_lightgun.h"
#endif
#include "settings/settings_def_input_turbo_fire.h"
#ifdef _3DS
#include "settings/settings_def_ui_appearance.h"
#endif
#include "settings/settings_def_menu_entry_display.h"
#include "settings/settings_def_crt_switchres.h"
#include "settings/settings_def_video_sdl_display_server.h"
#include "settings/settings_def_audio_state.h"
#include "settings/settings_def_analog_deadzone.h"
#include "settings/settings_def_desktop_menu.h"
#include "settings/settings_def_audio_device.h"
#include "settings/settings_def_ai_service_options.h"
#include "settings/settings_def_video_output_misc.h"
#ifdef HAVE_NETWORKING
#include "settings/settings_def_netplay_visibility.h"
#endif
#ifdef HAVE_MICROPHONE
#include "settings/settings_def_microphone_general.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_startup.h"
#endif
#include "settings/settings_def_accessibility.h"
#include "settings/settings_def_video_refresh_rate.h"
#ifdef HAVE_MENU
#if defined(HAVE_MATERIALUI) || defined(HAVE_XMB) || defined(HAVE_OZONE)
#include "settings/settings_def_menu_header_footer.h"
#endif
#endif
#include "settings/settings_def_logging.h"
#include "settings/settings_def_frame_throttle_general.h"
#include "settings/settings_def_refresh_autoswitch.h"
#include "settings/settings_def_audio_skew.h"
#include "settings/settings_def_wifi.h"
#ifdef HAVE_MIST
#include "settings/settings_def_steam_presence.h"
#endif
#include "settings/settings_def_playlist_sorting.h"
#ifdef HAVE_MENU
#if defined(HAVE_OZONE) || defined(HAVE_XMB)
#include "settings/settings_def_playlist_flags.h"
#endif
#endif
#include "settings/settings_def_notification_enable.h"
#ifdef HAVE_MENU
#include "settings/settings_def_rgui_particle_effect.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_savestate_resume.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_framebuffer_opacity.h"
#endif
#include "settings/settings_def_input_haptics.h"
#include "settings/settings_def_input_general.h"
#ifdef HAVE_MENU
#include "settings/settings_def_ozone_appearance.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_XMB
#include "settings/settings_def_rgui_appearance.h"
#endif
#endif
#include "settings/settings_def_playlist_display.h"
#ifdef HAVE_CHEEVOS
#include "settings/settings_def_cheevos_general.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_appearance.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_visibility.h"
#endif
#ifdef HAVE_NETWORKING
#include "settings/settings_def_netplay_sync.h"
#endif
#ifdef HAVE_MICROPHONE
#ifdef HAVE_WASAPI
#include "settings/settings_def_mic_wasapi.h"
#endif
#endif
#ifdef HAVE_MENU
#ifdef HAVE_OZONE
#include "settings/settings_def_ozone_sidebar.h"
#endif
#endif
#include "settings/settings_def_input_bind_timeouts.h"
#include "settings/settings_def_video_hdr_toggles.h"
#include "settings/settings_def_video_upscaler.h"
#include "settings/settings_def_vulkan_driver_path.h"
#include "settings/settings_def_video_stereo.h"
#include "settings/settings_def_video_headset.h"
#include "settings/settings_def_rewind.h"
#include "settings/settings_def_playlist_history.h"
#ifdef HAVE_MENU
#include "settings/settings_def_menu_scroll.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_XMB
#include "settings/settings_def_menu_thumbnails.h"
#endif
#endif
#include "settings/settings_def_input_turbo.h"
#include "settings/settings_def_frame_delay.h"
#ifdef HAVE_WASAPI
#include "settings/settings_def_audio_wasapi.h"
#endif
#include "settings/settings_def_audio_resampler_quality.h"
#ifdef HAVE_MENU
#include "settings/settings_def_wallpaper_opacity.h"
#endif
#ifdef HAVE_OVERLAY
#include "settings/settings_def_overlay_opacity.h"
#endif
#ifdef HAVE_MENU
#if !(defined(RARCH_CONSOLE) || defined(RARCH_MOBILE))
#include "settings/settings_def_widget_scale_windowed.h"
#endif
#endif
#include "settings/settings_def_video_hdr.h"
#ifdef HAVE_WINDOW_OFFSET
#include "settings/settings_def_video_window_offset.h"
#endif
#include "settings/settings_def_vulkan_gpu_index.h"
#ifdef HAVE_SMBCLIENT
#include "settings/settings_def_smb_client_auth.h"
#endif
#include "settings/settings_def_midi_volume.h"
#ifdef HAVE_NETWORKING
#include "settings/settings_def_netplay_ports.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_rgui_thumbnail_downscale.h"
#endif
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_thumbnail_upscale.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_XMB
#include "settings/settings_def_xmb_color_theme.h"
#endif
#endif
#include "settings/settings_def_xmb_shader_pipeline.h"
#include "settings/settings_def_xmb_animations.h"
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_rgui_color_theme.h"
#endif
#endif
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_rgui_aspect.h"
#endif
#endif
#ifdef HAVE_MENU
#ifdef HAVE_PIX16
#include "settings/settings_def_pix16.h"
#endif
#endif
#include "settings/settings_def_record_threads.h"
#include "settings/settings_def_stream_quality.h"
#include "settings/settings_def_record_quality.h"
#include "settings/settings_def_input_touch_scale.h"
#ifdef GEKKO
#include "settings/settings_def_input_mouse_scale.h"
#endif
#include "settings/settings_def_black_frame_insertion.h"
#include "settings/settings_def_shader_delay.h"
#include "settings/settings_def_shader_simulated_resolution.h"
#include "settings/settings_def_screen_brightness.h"
#include "settings/settings_def_video_rotation.h"
#include "settings/settings_def_video_monitor_index.h"
#include "settings/settings_def_rewind_step.h"
#ifdef ANDROID
#include "settings/settings_def_frame_throttle_slowmotion.h"
#endif
#include "settings/settings_def_frame_throttle_fastforward.h"
#if defined(DINGUX)
#if defined(RS90) || defined(MIYOO)
#include "settings/settings_def_dingux_rs90.h"
#endif
#endif
#if defined(DINGUX)
#if defined(DINGUX_BETA)
#include "settings/settings_def_dingux_refresh_rate.h"
#endif
#endif
#if defined(DINGUX)
#include "settings/settings_def_dingux_ipu.h"
#endif
#include "settings/settings_def_ai_service.h"
#include "settings/settings_def_video_window_custom_size.h"
#include "settings/settings_def_video_window_save_position.h"
#include "settings/settings_def_user_language_action.h"
#ifdef _3DS
#include "settings/settings_def_3ds_bottom_lcd.h"
#endif
#ifdef HAVE_OVERLAY
#include "settings/settings_def_overlay_auto_scale.h"
#endif
#include "settings/settings_def_notification_widgets.h"
#ifdef HAVE_SMBCLIENT
#include "settings/settings_def_smb_client.h"
#endif
#ifdef HAVE_NETWORKING
#ifdef HAVE_NETWORKGAMEPAD
#include "settings/settings_def_netplay_stateless.h"
#endif
#endif
#include "settings/settings_def_audio_format.h"
#include "settings/settings_def_menu_main_actions_12.h"
#include "settings/settings_def_menu_main_actions_11.h"
#include "settings/settings_def_menu_main_actions_10.h"
#include "settings/settings_def_audio_asio_action.h"
#if defined(HAVE_COMMAND) || defined(HAVE_SWITCH_MTP)
#include "settings/settings_def_netplay_nat.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_ex_pilot.h"
#endif
#include "settings/settings_def_accounts_streaming.h"
#include "settings/settings_def_accounts_cheevos.h"
#include "settings/settings_def_power_action.h"
#include "settings/settings_def_netplay_action.h"
#include "settings/settings_def_video_actions_5.h"
#include "settings/settings_def_video_actions_3.h"
#include "settings/settings_def_input_actions.h"
#include "settings/settings_def_video_actions_2.h"
#include "settings/settings_def_video_actions_1.h"
#include "settings/settings_def_saving_actions.h"
#include "settings/settings_def_menu_main_actions_9.h"
#include "settings/settings_def_menu_main_actions_8.h"
#include "settings/settings_def_menu_main_actions_7.h"
#include "settings/settings_def_menu_main_actions_6.h"
#include "settings/settings_def_menu_main_actions_5.h"
#include "settings/settings_def_menu_main_actions_4.h"
#include "settings/settings_def_menu_main_actions_2.h"
#include "settings/settings_def_menu_main_actions_3.h"
#include "settings/settings_def_menu_main_actions_1.h"
#include "settings/settings_def_user_identity.h"
#include "settings/settings_def_netplay_passwords.h"
#include "settings/settings_def_netplay_server.h"
#include "settings/settings_def_recording_paths.h"
#include "settings/settings_def_streaming_paths.h"
#include "settings/settings_def_settings_password.h"
#include "settings/settings_def_kiosk_password.h"
#include "settings/settings_def_ozone_font_path.h"
#include "settings/settings_def_xmb_font_path.h"
#include "settings/settings_def_rgui_theme_path.h"
#include "settings/settings_def_overlay_preset_path.h"
#include "settings/settings_def_notification_font_path.h"
#include "settings/settings_def_menu_wallpaper_path.h"
#include "settings/settings_def_audio_dsp_path.h"
#include "settings/settings_def_nfc_tag_path.h"
#include "settings/settings_def_video_filter_path.h"
#include "settings/settings_def_dir_user.h"
#include "settings/settings_def_dir_core.h"
#include "settings/settings_def_dir_cache_log.h"
#include "settings/settings_def_cloud_sync_s3.h"
#include "settings/settings_def_cloud_sync_webdav.h"
#ifdef HAVE_MICROPHONE
#include "settings/settings_def_microphone_block.h"
#endif
#include "settings/settings_def_updater_backup.h"
#include "settings/settings_def_updater_experimental.h"
#include "settings/settings_def_updater_extract.h"
#include "settings/settings_def_gamemode.h"
#include "settings/settings_def_sustained_performance.h"
#include "settings/settings_def_power_plan.h"
#ifdef HAVE_MENU
#include "settings/settings_def_quick_menu_shaders_view.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_online_updater_view.h"
#endif
#if defined(HAVE_MENU) && defined(HAVE_SMBCLIENT)
#include "settings/settings_def_settings_show_smb.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_MIST
#include "settings/settings_def_settings_show_steam.h"
#endif
#endif
#ifdef HAVE_NETWORKING
#include "settings/settings_def_network_ondemand_thumbnails.h"
#endif
#include "settings/settings_def_network_stdin_cmd.h"
#include "settings/settings_def_privacy_discord.h"
#include "settings/settings_def_privacy_location.h"
#include "settings/settings_def_privacy_camera.h"
#ifdef HAVE_MENU
#include "settings/settings_def_menu_core_updater_view.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_restart_view.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_thumbnail_background.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_menu_start_screen.h"
#endif
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_content_settings_view.h"
#endif
#ifdef HAVE_THREADS
#include "settings/settings_def_menu_threaded_data.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_wraparound.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_horizontal_animation.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_show_full_paths.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_menu_rgui_transparency.h"
#endif
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_wallpaper.h"
#endif
#include "settings/settings_def_runahead_warnings.h"
#include "settings/settings_def_input_auto_mouse_grab.h"
#if defined(HAVE_DINPUT) || defined(HAVE_WINRAWINPUT)
#include "settings/settings_def_input_nowinkey.h"
#endif
#include "settings/settings_def_overlay_enable.h"
#ifdef HAVE_MICROPHONE
#include "settings/settings_def_microphone.h"
#endif
#include "settings/settings_def_audio_sync.h"
#include "settings/settings_def_audio_enable.h"
#include "settings/settings_def_ui_menubar.h"
#include "settings/settings_def_video_window_decorations.h"
#include "settings/settings_def_video_srgb.h"
#ifdef WIIU
#include "settings/settings_def_video_wiiu_drc.h"
#endif
#include "settings/settings_def_shader_watch.h"
#if defined(DINGUX)
#include "settings/settings_def_video_dingux_ipu.h"
#endif
#include "settings/settings_def_video_notch.h"
#ifdef HAVE_MENU
#ifdef HAVE_MIST
#include "settings/settings_def_menu_steam.h"
#endif
#endif
#ifdef ANDROID
#include "settings/settings_def_input_android_workaround.h"
#endif
#include "settings/settings_def_video_frame_time_sample.h"
#include "settings/settings_def_video_adaptive_vsync.h"
#include "settings/settings_def_video_gl_direct_spirv.h"
#include "settings/settings_def_shader_compiler.h"
#include "settings/settings_def_video_smooth.h"
#include "settings/settings_def_frame_time_counter.h"
#include "settings/settings_def_menu_filebrowser.h"
#include "settings/settings_def_video_filter_rotation.h"
#ifdef HAVE_CHEEVOS
#include "settings/settings_def_cheevos.h"
#endif
#include "settings/settings_def_video_suspend_screensaver.h"
#ifdef HAVE_CHEEVOS
#include "settings/settings_def_cheevos_visibility.h"
#endif
#include "settings/settings_def_ui_focus.h"
#include "settings/settings_def_multimedia.h"
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_menu_rgui_thumbnails.h"
#endif
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_power_views.h"
#endif
#include "settings/settings_def_recording_video.h"
#include "settings/settings_def_input_backtouch.h"
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_menu_rgui_layout.h"
#endif
#endif
#include "settings/settings_def_cheats_apply.h"
#include "settings/settings_def_shader_preset.h"
#ifdef UDEV_TOUCH_SUPPORT
#include "settings/settings_def_input_vmouse.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_desktop.h"
#endif
#ifdef GEKKO
#include "settings/settings_def_video_gamecube.h"
#endif
#include "settings/settings_def_menu_sounds.h"
#ifdef HAVE_MENU
#include "settings/settings_def_menu_main_views.h"
#include "settings/settings_def_menu_quick_views.h"
#include "settings/settings_def_menu_settings_views.h"
#endif
#include "settings/settings_def_video_bias.h"
#include "settings/settings_def_video_window.h"
#undef SETTINGS_DEF_CONFIG_PASS
#undef S_BOOL
#undef S_BOOL_NS
#undef S_BOOL_H
#undef S_BOOL_NS_H
#undef S_UINT
#undef S_UINT_NS
#undef S_UINT_H
#undef S_UINT_NS_H
#undef S_INT
#undef S_INT_NS
#undef S_INT_H
#undef S_INT_NS_H
#undef S_FLOAT
#undef S_FLOAT_NS
#undef S_FLOAT_H
#undef S_FLOAT_NS_H
#undef S_STRING
#undef S_STRING_NS
#undef S_STRING_H
#undef S_STRING_NS_H
#undef S_DIR
#undef S_DIR_NS
#undef S_DIR_H
#undef S_DIR_NS_H
#undef S_STRING_P
#undef S_STRING_P_NS
#undef S_STRING_P_H
#undef S_STRING_P_NS_H
#undef S_PATH
#undef S_PATH_NS
#undef S_PATH_H
#undef S_PATH_NS_H
#undef S_PATH_DS
#undef S_PATH_DS_NS
#undef S_PATH_DS_H
#undef S_PATH_DS_NS_H
#undef S_ACTION
#undef S_ACTION_NS
#undef S_ACTION_H
#undef S_ACTION_NS_H
#undef S_BOOL_EX
#undef S_BOOL_EX_NS
#undef S_BOOL_EX_H
#undef S_BOOL_EX_NS_H
#undef S_UINT_EX
#undef S_UINT_EX_NS
#undef S_UINT_EX_H
#undef S_UINT_EX_NS_H
#undef S_INT_EX
#undef S_INT_EX_NS
#undef S_INT_EX_H
#undef S_INT_EX_NS_H
#undef S_FLOAT_EX
#undef S_FLOAT_EX_NS
#undef S_FLOAT_EX_H
#undef S_FLOAT_EX_NS_H
#undef S_ACTION_EX
#undef S_ACTION_EX_NS
#undef S_ACTION_EX_H
#undef S_ACTION_EX_NS_H
#undef S_BOOL_LV
#undef S_BOOL_LV_NS
#undef S_BOOL_LV_H
#undef S_BOOL_LV_NS_H
#undef S_FLOAT_LV
#undef S_FLOAT_LV_NS
#undef S_FLOAT_LV_H
#undef S_FLOAT_LV_NS_H
#undef S_STRING_LV
#undef S_STRING_LV_NS
#undef S_STRING_LV_H
#undef S_STRING_LV_NS_H
#undef S_ACTION_LV
#undef S_ACTION_LV_NS
#undef S_ACTION_LV_H
#undef S_ACTION_LV_NS_H
#undef S_INT_AT
#undef S_INT_AT_NS
#undef S_INT_AT_H
#undef S_INT_AT_NS_H
#undef S_UINT_AT_EX
#undef S_UINT_AT_EX_NS
#undef S_UINT_AT_EX_H
#undef S_UINT_AT_EX_NS_H
   CFG_ROW(bools.auto_overrides_enable, AUTO_OVERRIDES_ENABLE, DEFAULT_AUTO_OVERRIDES_ENABLE),
   CFG_ROW(bools.auto_remaps_enable, AUTO_REMAPS_ENABLE, DEFAULT_AUTO_REMAPS_ENABLE),
   CFG_ROW(bools.auto_shaders_enable, AUTO_SHADERS_ENABLE, DEFAULT_AUTO_SHADERS_ENABLE),
   CFG_ROW(bools.block_sram_overwrite, BLOCK_SRAM_OVERWRITE, DEFAULT_BLOCK_SRAM_OVERWRITE),
   CFG_ROW(bools.config_save_minimal, CONFIG_SAVE_MINIMAL, DEFAULT_CONFIG_SAVE_MINIMAL),
   CFG_ROW(bools.config_save_on_exit, CONFIG_SAVE_ON_EXIT, DEFAULT_CONFIG_SAVE_ON_EXIT),
   CFG_ROW(bools.core_info_savestate_bypass, CORE_INFO_SAVESTATE_BYPASS, DEFAULT_CORE_INFO_SAVESTATE_BYPASS),
   CFG_ROW(bools.core_option_category_enable, CORE_OPTION_CATEGORY_ENABLE, DEFAULT_CORE_OPTION_CATEGORY_ENABLE),
   CFG_ROW(bools.driver_switch_enable, DRIVER_SWITCH_ENABLE, DEFAULT_DRIVER_SWITCH_ENABLE),
   CFG_ROW(bools.game_specific_options, GAME_SPECIFIC_OPTIONS, DEFAULT_GAME_SPECIFIC_OPTIONS),
   CFG_ROW(bools.global_core_options, GLOBAL_CORE_OPTIONS, DEFAULT_GLOBAL_CORE_OPTIONS),
   CFG_ROW(bools.initial_disk_change_enable, INITIAL_DISK_CHANGE_ENABLE, DEFAULT_INITIAL_DISK_CHANGE_ENABLE),
   CFG_ROW(bools.input_descriptor_hide_unbound, INPUT_DESCRIPTOR_HIDE_UNBOUND, DEFAULT_INPUT_DESCRIPTOR_HIDE_UNBOUND),
   CFG_ROW(bools.input_descriptor_label_show, INPUT_DESCRIPTOR_LABEL_SHOW, DEFAULT_INPUT_DESCRIPTOR_LABEL_SHOW),
   CFG_ROW(bools.remap_save_on_exit, REMAP_SAVE_ON_EXIT, DEFAULT_REMAP_SAVE_ON_EXIT),
   CFG_ROW(bools.savestate_auto_load, SAVESTATE_AUTO_LOAD, DEFAULT_SAVESTATE_AUTO_LOAD),
   CFG_ROW(bools.savestate_auto_save, SAVESTATE_AUTO_SAVE, DEFAULT_SAVESTATE_AUTO_SAVE),
   CFG_ROW(bools.sort_savefiles_by_content_enable, SORT_SAVEFILES_BY_CONTENT_ENABLE, DEFAULT_SORT_SAVEFILES_BY_CONTENT_ENABLE),
   CFG_ROW(bools.sort_savefiles_by_content_parent_lookup_enable, SORT_SAVEFILES_BY_CONTENT_PARENT_LOOKUP_ENABLE, DEFAULT_SORT_SAVEFILES_BY_CONTENT_PARENT_LOOKUP_ENABLE),
   CFG_ROW(bools.sort_savefiles_by_content_subfolders_enable, SORT_SAVEFILES_BY_CONTENT_SUBFOLDERS_ENABLE, DEFAULT_SORT_SAVEFILES_BY_CONTENT_SUBFOLDERS_ENABLE),
   CFG_ROW(bools.sort_savefiles_enable, SORT_SAVEFILES_ENABLE, DEFAULT_SORT_SAVEFILES_ENABLE),
   CFG_ROW(bools.sort_savestates_by_content_enable, SORT_SAVESTATES_BY_CONTENT_ENABLE, DEFAULT_SORT_SAVESTATES_BY_CONTENT_ENABLE),
   CFG_ROW(bools.sort_savestates_by_content_subfolders_enable, SORT_SAVESTATES_BY_CONTENT_SUBFOLDERS_ENABLE, DEFAULT_SORT_SAVESTATES_BY_CONTENT_SUBFOLDERS_ENABLE),
   CFG_ROW(bools.sort_savestates_enable, SORT_SAVESTATES_ENABLE, DEFAULT_SORT_SAVESTATES_ENABLE),
   CFG_ROW(bools.sort_screenshots_by_content_enable, SORT_SCREENSHOTS_BY_CONTENT_ENABLE, DEFAULT_SORT_SCREENSHOTS_BY_CONTENT_ENABLE),
   CFG_ROW(bools.video_allow_rotate, VIDEO_ALLOW_ROTATE, DEFAULT_ALLOW_ROTATE),
   CFG_ROW(bools.video_shared_context, VIDEO_SHARED_CONTEXT, DEFAULT_VIDEO_SHARED_CONTEXT),
#ifdef HAVE_PSGL
   CFG_ROW(bools.video_pal60_enable, PAL60_ENABLE, DEFAULT_PAL60_ENABLE),
#endif
#ifdef HAVE_MENU
   CFG_ROW(bools.menu_scroll_fast, MENU_SCROLL_FAST, DEFAULT_MENU_SCROLL_FAST),
   CFG_ROW(bools.menu_show_quit_retroarch, MENU_SHOW_QUIT_RETROARCH, DEFAULT_MENU_SHOW_QUIT),
#endif
#ifdef HAVE_CHEEVOS
   CFG_ROW(bools.cheevos_appearance_padding_auto, CHEEVOS_APPEARANCE_PADDING_AUTO, DEFAULT_CHEEVOS_APPEARANCE_PADDING_AUTO),
   CFG_ROW(bools.cheevos_enable, CHEEVOS_ENABLE, DEFAULT_CHEEVOS_ENABLE),
   CFG_ROW(bools.cheevos_hardcore_mode_enable, CHEEVOS_HARDCORE_MODE_ENABLE, true),
   CFG_ROW(bools.cheevos_visibility_lboard_trackers, CHEEVOS_VISIBILITY_LBOARD_TRACKERS, DEFAULT_CHEEVOS_VISIBILITY_LBOARD_TRACKERS),
#endif
#ifdef HAVE_OVERLAY
   CFG_ROW(bools.input_osk_overlay_auto_scale, INPUT_OSK_OVERLAY_AUTO_SCALE, DEFAULT_INPUT_OVERLAY_AUTO_SCALE),
   CFG_ROW(bools.input_overlay_editor_labels, INPUT_OVERLAY_EDITOR_LABELS, true),
   CFG_ROW(bools.input_overlay_auto_rotate, INPUT_OVERLAY_AUTO_ROTATE, DEFAULT_OVERLAY_AUTO_ROTATE),
   CFG_ROW(bools.input_overlay_touch_screen, INPUT_OVERLAY_TOUCH_SCREEN, DEFAULT_OVERLAY_TOUCH_SCREEN),
#endif
   { 0 }
};
CONFIG_ROWS_ADD(bool, bool)

static struct config_bool_setting *populate_settings_bool_into(
      settings_t *settings, int *size, struct config_bool_setting *tmp)
{
   unsigned cap                         = SETTINGS_BOOL_COUNT_MAX;
   unsigned count                      = 0;

   if (!tmp)
      return NULL;

   SETTING_BOOL("load_core_categories", &settings->bools.load_core_categories, true, true, false);
   SETTING_BOOL("accessibility_enable",          &settings->bools.accessibility_enable, true, DEFAULT_ACCESSIBILITY_ENABLE, false);
   SETTING_BOOL("load_dummy_on_core_shutdown",   &settings->bools.load_dummy_on_core_shutdown, true, DEFAULT_LOAD_DUMMY_ON_CORE_SHUTDOWN, false);
#if defined(__WINRT__) || defined(WINAPI_FAMILY) && WINAPI_FAMILY == WINAPI_FAMILY_PHONE_APP
   SETTING_BOOL("core_info_cache_enable",        &settings->bools.core_info_cache_enable, false, DEFAULT_CORE_INFO_CACHE_ENABLE, false);
#else
   SETTING_BOOL("core_info_cache_enable",        &settings->bools.core_info_cache_enable, true, DEFAULT_CORE_INFO_CACHE_ENABLE, false);
#endif
   SETTING_BOOL("core_firmware_notification_enable", &settings->bools.core_firmware_notification_enable, true, true, false);
   SETTING_BOOL("core_set_supports_no_game_enable", &settings->bools.set_supports_no_game_enable, true, true, false);
#ifndef HAVE_DYNAMIC
   SETTING_BOOL("always_reload_core_on_run_content", &settings->bools.always_reload_core_on_run_content, true, DEFAULT_ALWAYS_RELOAD_CORE_ON_RUN_CONTENT, false);
#endif
   SETTING_BOOL("builtin_mediaplayer_enable",    &settings->bools.multimedia_builtin_mediaplayer_enable, true, DEFAULT_BUILTIN_MEDIAPLAYER_ENABLE, false);
   SETTING_BOOL("builtin_imageviewer_enable",    &settings->bools.multimedia_builtin_imageviewer_enable, true, DEFAULT_BUILTIN_IMAGEVIEWER_ENABLE, false);
   SETTING_BOOL("bundle_assets_extract_enable",  &settings->bools.bundle_assets_extract_enable, true, DEFAULT_BUNDLE_ASSETS_EXTRACT_ENABLE, false);
   SETTING_BOOL("auto_screenshot_filename",      &settings->bools.auto_screenshot_filename, true, DEFAULT_AUTO_SCREENSHOT_FILENAME, false);
   SETTING_BOOL("video_filter_enable",           &settings->bools.video_filter_enable, true, true, false);
   SETTING_BOOL("apply_cheats_after_toggle",     &settings->bools.apply_cheats_after_toggle, true, DEFAULT_APPLY_CHEATS_AFTER_TOGGLE, false);
   SETTING_BOOL("apply_cheats_after_load",       &settings->bools.apply_cheats_after_load, true, DEFAULT_APPLY_CHEATS_AFTER_LOAD, false);
   SETTING_BOOL("run_ahead_enabled",             &settings->bools.run_ahead_enabled, true, false, false);
   SETTING_BOOL("run_ahead_secondary_instance",  &settings->bools.run_ahead_secondary_instance, true, DEFAULT_RUN_AHEAD_SECONDARY_INSTANCE, false);
   SETTING_BOOL("preemptive_frames_enable",      &settings->bools.preemptive_frames_enable, true, false, false);
#if HAVE_MENU
   SETTING_BOOL("kiosk_mode_enable",             &settings->bools.kiosk_mode_enable, true, DEFAULT_KIOSK_MODE_ENABLE, false);
#endif
   SETTING_BOOL("savestate_thumbnail_enable",    &settings->bools.savestate_thumbnail_enable, true, DEFAULT_SAVESTATE_THUMBNAIL_ENABLE, false);
   SETTING_BOOL("savestates_in_content_dir",     &settings->bools.savestates_in_content_dir, true, DEFAULT_SAVESTATES_IN_CONTENT_DIR, false);
   SETTING_BOOL("savefiles_in_content_dir",      &settings->bools.savefiles_in_content_dir, true, DEFAULT_SAVEFILES_IN_CONTENT_DIR, false);
   SETTING_BOOL("systemfiles_in_content_dir",    &settings->bools.systemfiles_in_content_dir, true, DEFAULT_SYSTEMFILES_IN_CONTENT_DIR, false);
   SETTING_BOOL("screenshots_in_content_dir",    &settings->bools.screenshots_in_content_dir, true, DEFAULT_SCREENSHOTS_IN_CONTENT_DIR, false);
   SETTING_BOOL("show_hidden_files",             &settings->bools.show_hidden_files, true, DEFAULT_SHOW_HIDDEN_FILES, false);
#ifndef HAVE_LAKKA
   SETTING_BOOL("gamemode_enable",               &settings->bools.gamemode_enable, true, DEFAULT_GAMEMODE_ENABLE, false);
#endif
#ifdef HAVE_LAKKA_SWITCH
   SETTING_BOOL("switch_oc",                     &settings->bools.switch_oc, true, DEFAULT_SWITCH_OC, false);
   SETTING_BOOL("switch_cec",                    &settings->bools.switch_cec, true, DEFAULT_SWITCH_CEC, false);
   SETTING_BOOL("bluetooth_ertm_disable",        &settings->bools.bluetooth_ertm_disable, true, DEFAULT_BLUETOOTH_ERTM, false);
   SETTING_BOOL("reboot_force_self_on_update",   &settings->bools.reboot_force_self_on_update, true, DEFAULT_REBOOT_FORCE_SELF_ON_UPDATE, false);
#endif
   SETTING_BOOL("audio_rate_control",            &settings->bools.audio_rate_control, true, DEFAULT_RATE_CONTROL, false);
   SETTING_BOOL("audio_enable_menu_ok",          &settings->bools.audio_enable_menu_ok, true, DEFAULT_AUDIO_ENABLE_MENU_OK, false);
   SETTING_BOOL("audio_enable_menu_cancel",      &settings->bools.audio_enable_menu_cancel, true, DEFAULT_AUDIO_ENABLE_MENU_CANCEL, false);
   SETTING_BOOL("audio_enable_menu_notice",      &settings->bools.audio_enable_menu_notice, true, DEFAULT_AUDIO_ENABLE_MENU_NOTICE, false);
   SETTING_BOOL("audio_enable_menu_bgm",         &settings->bools.audio_enable_menu_bgm, true, DEFAULT_AUDIO_ENABLE_MENU_BGM, false);
   SETTING_BOOL("audio_enable_menu_scroll",      &settings->bools.audio_enable_menu_scroll, true, DEFAULT_AUDIO_ENABLE_MENU_SCROLL, false);
   SETTING_BOOL("audio_mute_enable",             audio_get_bool_ptr(AUDIO_ACTION_MUTE_ENABLE), true, false, false);
#ifdef HAVE_AUDIOMIXER
   SETTING_BOOL("audio_mixer_mute_enable",       audio_get_bool_ptr(AUDIO_ACTION_MIXER_MUTE_ENABLE), true, false, false);
#endif



   SETTING_BOOL("video_shader_deferred_loading", &settings->bools.video_shader_deferred_loading, true, DEFAULT_SHADER_DEFERRED_LOADING, false);
   SETTING_BOOL("video_shader_preset_save_reference_enable", &settings->bools.video_shader_preset_save_reference_enable, true, DEFAULT_VIDEO_SHADER_PRESET_SAVE_REFERENCE_ENABLE, false);

   /* Let implementation decide if automatic, or 1:1 PAR. */
   SETTING_BOOL("video_aspect_ratio_auto",       &settings->bools.video_aspect_ratio_auto, true, DEFAULT_ASPECT_RATIO_AUTO, false);


   SETTING_BOOL("video_force_aspect",            &settings->bools.video_force_aspect, true, DEFAULT_FORCE_ASPECT, false);
   SETTING_BOOL("video_threaded",                video_driver_get_threaded(), true, DEFAULT_VIDEO_THREADED, false);
   /* Rows with no default in the configuration table: what an override
    * says of one stays when that is unloaded, where the main config does
    * not have the key, so there has to be a reason. The generated grammar
    * always applies a default, so these are registered here instead and
    * excluded from the configuration pass in their
    * settings/ def file, the same as accessibility_enable. */
   SETTING_BOOL("rgui_show_start_screen",        &settings->bools.menu_show_start_screen, false, DEFAULT_MENU_SHOW_START_SCREEN, false);
#ifdef HAVE_NETWORKING
   SETTING_BOOL("netplay_start_as_spectator",    &settings->bools.netplay_start_as_spectator, true, DEFAULT_NETPLAY_START_AS_SPECTATOR, false);
#endif
#ifdef HAVE_NETWORKGAMEPAD
   SETTING_BOOL("network_remote_enable",         &settings->bools.network_remote_enable, true, false, false);
#endif
#ifdef HAVE_COMPANION_WIMP
   SETTING_BOOL("ui_companion_toggle",           &settings->bools.ui_companion_toggle, false, DEFAULT_UI_COMPANION_TOGGLE, false);
   SETTING_BOOL("desktop_menu_save_dock_positions", &settings->bools.desktop_menu_save_dock_positions, true, DEFAULT_DESKTOP_MENU_SAVE_DOCK_POSITIONS, false);
#endif
   count = config_bool_rows_add(tmp, count, cap, settings);
   SETTING_BOOL("video_notch_write_over_enable", &settings->bools.video_notch_write_over_enable, true, DEFAULT_NOTCH_WRITE_OVER_ENABLE, false);
#if defined(_XBOX1) || defined(HW_RVL)
   SETTING_BOOL("soft_filter_enable",            &settings->bools.video_soft_filter, true, DEFAULT_SOFT_FILTER, false);
#endif
#if defined(__APPLE__) && defined(HAVE_VULKAN)
   SETTING_BOOL("video_use_metal_arg_buffers",   &settings->bools.video_use_metal_arg_buffers, true, config_metal_arg_buffers_default(), false);
#endif
   SETTING_BOOL("video_window_save_positions",   &settings->bools.video_window_save_positions, true, DEFAULT_WINDOW_SAVE_POSITIONS, false);

   SETTING_BOOL("menu_enable_widgets",           &settings->bools.menu_enable_widgets, true, DEFAULT_MENU_ENABLE_WIDGETS, false);

#ifdef HAVE_MENU
   SETTING_BOOL("menu_unified_controls",         &settings->bools.menu_unified_controls, true, false, false);
   SETTING_BOOL("menu_disable_info_button",      &settings->bools.menu_disable_info_button, true, false, false);
   SETTING_BOOL("menu_disable_search_button",    &settings->bools.menu_disable_search_button, true, false, false);
   SETTING_BOOL("menu_disable_left_analog",      &settings->bools.menu_disable_left_analog, true, false, false);
   SETTING_BOOL("menu_disable_right_analog",     &settings->bools.menu_disable_right_analog, true, false, false);
   SETTING_BOOL("menu_ignore_missing_assets",    &settings->bools.menu_ignore_missing_assets, true, DEFAULT_MENU_IGNORE_MISSING_ASSETS, false);

   /* Actually Quick Menu items, but too late to change without breaking old confs */
   SETTING_BOOL("menu_show_latency",             &settings->bools.menu_show_latency, true, DEFAULT_QUICK_MENU_SHOW_LATENCY, false);
   SETTING_BOOL("menu_show_rewind",              &settings->bools.menu_show_rewind, true, DEFAULT_QUICK_MENU_SHOW_REWIND, false);
   SETTING_BOOL("menu_show_overlays",            &settings->bools.menu_show_overlays, true, DEFAULT_QUICK_MENU_SHOW_OVERLAYS, false);

   SETTING_BOOL("filter_by_current_core",        &settings->bools.filter_by_current_core, true, DEFAULT_FILTER_BY_CURRENT_CORE, false);
#ifdef HAVE_RGUI
   SETTING_BOOL("rgui_background_filler_thickness_enable", &settings->bools.menu_rgui_background_filler_thickness_enable, true, true, false);
   SETTING_BOOL("rgui_border_filler_thickness_enable",     &settings->bools.menu_rgui_border_filler_thickness_enable, true, true, false);
   SETTING_BOOL("rgui_border_filler_enable",               &settings->bools.menu_rgui_border_filler_enable, true, true, false);
#endif
#endif /* HAVE_MENU */

#ifdef HAVE_OVERLAY
   SETTING_BOOL("input_overlay_enable",          &settings->bools.input_overlay_enable, true, config_overlay_enable_default(), false);
   SETTING_BOOL("input_overlay_enable_autopreferred", &settings->bools.input_overlay_enable_autopreferred, true, DEFAULT_OVERLAY_ENABLE_AUTOPREFERRED, false);
   SETTING_BOOL("input_overlay_behind_menu",     &settings->bools.input_overlay_behind_menu, true, DEFAULT_OVERLAY_BEHIND_MENU, false);
   SETTING_BOOL("input_overlay_hide_in_menu",    &settings->bools.input_overlay_hide_in_menu, true, DEFAULT_OVERLAY_HIDE_IN_MENU, false);
   SETTING_BOOL("input_overlay_hide_when_gamepad_connected", &settings->bools.input_overlay_hide_when_gamepad_connected, true, DEFAULT_OVERLAY_HIDE_WHEN_GAMEPAD_CONNECTED, false);
   SETTING_BOOL("input_overlay_show_mouse_cursor", &settings->bools.input_overlay_show_mouse_cursor, true, DEFAULT_OVERLAY_SHOW_MOUSE_CURSOR, false);
   SETTING_BOOL("input_overlay_allow_animated_images", &settings->bools.input_overlay_allow_animated_images, true, DEFAULT_OVERLAY_ALLOW_ANIMATED_IMAGES, false);
#endif
#if defined(VITA)
   SETTING_BOOL("input_backtouch_enable",        &settings->bools.input_backtouch_enable, true, DEFAULT_INPUT_BACKTOUCH_ENABLE, false);
   SETTING_BOOL("input_backtouch_toggle",        &settings->bools.input_backtouch_toggle, true, DEFAULT_INPUT_BACKTOUCH_TOGGLE, false);
#endif
#if TARGET_OS_IPHONE
   SETTING_BOOL("small_keyboard_enable",         &settings->bools.input_small_keyboard_enable, true, false, false);
#endif
   SETTING_BOOL("keyboard_gamepad_enable",       &settings->bools.input_keyboard_gamepad_enable, true, DEFAULT_INPUT_KEYBOARD_GAMEPAD_ENABLE, false);
#ifdef HAVE_MENU
   SETTING_BOOL("menu_swap_ok_cancel_buttons",   &settings->bools.input_menu_swap_ok_cancel_buttons, true, DEFAULT_MENU_SWAP_OK_CANCEL_BUTTONS, false);
   SETTING_BOOL("menu_swap_scroll_buttons",      &settings->bools.input_menu_swap_scroll_buttons, true, DEFAULT_MENU_SWAP_SCROLL_BUTTONS, false);
#endif
#ifdef ANDROID
   SETTING_BOOL("input_android_system_keyboard", &settings->bools.input_android_system_keyboard, true, DEFAULT_INPUT_ANDROID_SYSTEM_KEYBOARD, false);
#endif
#ifdef HAVE_SDL3
   SETTING_BOOL("input_sdl3_system_keyboard",    &settings->bools.input_sdl3_system_keyboard, true, DEFAULT_INPUT_SDL3_SYSTEM_KEYBOARD, false);
#endif



#ifdef HAVE_COMMAND
   SETTING_BOOL("stdin_cmd_enable",              &settings->bools.stdin_cmd_enable, true, DEFAULT_STDIN_CMD_ENABLE, false);
#endif

#ifdef HAVE_NETWORKING
   SETTING_BOOL("netplay_request_device_p1",     &settings->bools.netplay_request_devices[0], true, false, false);
   SETTING_BOOL("netplay_request_device_p2",     &settings->bools.netplay_request_devices[1], true, false, false);
   SETTING_BOOL("netplay_request_device_p3",     &settings->bools.netplay_request_devices[2], true, false, false);
   SETTING_BOOL("netplay_request_device_p4",     &settings->bools.netplay_request_devices[3], true, false, false);
   SETTING_BOOL("netplay_request_device_p5",     &settings->bools.netplay_request_devices[4], true, false, false);
   SETTING_BOOL("netplay_request_device_p6",     &settings->bools.netplay_request_devices[5], true, false, false);
   SETTING_BOOL("netplay_request_device_p7",     &settings->bools.netplay_request_devices[6], true, false, false);
   SETTING_BOOL("netplay_request_device_p8",     &settings->bools.netplay_request_devices[7], true, false, false);
   SETTING_BOOL("netplay_request_device_p9",     &settings->bools.netplay_request_devices[8], true, false, false);
   SETTING_BOOL("netplay_request_device_p10",    &settings->bools.netplay_request_devices[9], true, false, false);
   SETTING_BOOL("netplay_request_device_p11",    &settings->bools.netplay_request_devices[10], true, false, false);
   SETTING_BOOL("netplay_request_device_p12",    &settings->bools.netplay_request_devices[11], true, false, false);
   SETTING_BOOL("netplay_request_device_p13",    &settings->bools.netplay_request_devices[12], true, false, false);
   SETTING_BOOL("netplay_request_device_p14",    &settings->bools.netplay_request_devices[13], true, false, false);
   SETTING_BOOL("netplay_request_device_p15",    &settings->bools.netplay_request_devices[14], true, false, false);
   SETTING_BOOL("netplay_request_device_p16",    &settings->bools.netplay_request_devices[15], true, false, false);
#endif

#ifdef ANDROID
   SETTING_BOOL("input_stylus_enable", &settings->bools.input_stylus_enable, true, true, false);
   SETTING_BOOL("input_stylus_require_contact_for_click", &settings->bools.input_stylus_require_contact_for_click, true, true, false);
   SETTING_BOOL("input_stylus_hover_moves_pointer", &settings->bools.input_stylus_hover_moves_pointer, true, true, false);
   SETTING_BOOL("input_stylus_hide_overlay", &settings->bools.input_stylus_hide_overlay, true, true, false);
#endif

#ifdef _3DS
   SETTING_BOOL("new3ds_speedup_enable",         &settings->bools.new3ds_speedup_enable, true, DEFAULT_NEW_3DS_SPEEDUP_ENABLE,      false);
#endif


#if defined(HAVE_COCOATOUCH) && defined(TARGET_OS_TV)
   SETTING_BOOL("gcdwebserver_alert",            &settings->bools.gcdwebserver_alert, true, true, false);
#endif

   SETTING_OVERRIDE_FOR(bools.log_to_file, RARCH_OVERRIDE_SETTING_LOG_TO_FILE);

   *size = count;

   return tmp;
}

static struct config_bool_setting *populate_settings_bool(
      settings_t *settings, int *size)
{
   return populate_settings_bool_into(settings, size,
         (struct config_bool_setting*)calloc(SETTINGS_BOOL_COUNT_MAX,
               sizeof(struct config_bool_setting)));
}

static const struct config_float_row config_float_rows[] = {
/* GENERATED: single-source setting rows (float kind emits here) */
#define S_BOOL(f, T, n, d, sd, df, c, us, sub)
#define S_BOOL_NS(f, T, n, d, sd, df, c, us)
#define S_UINT(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, us, sub)
#define S_UINT_NS(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, us)
#define S_INT(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, us, sub)
#define S_INT_NS(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, us)
#define S_FLOAT(f, T, n, d, rnd, sd, df, c, mn, mx, st, ok, rp, us, sub) \
   CFG_ROW(floats.f, T, d),
#define S_FLOAT_NS(f, T, n, d, rnd, sd, df, c, mn, mx, st, ok, rp, us) \
   CFG_ROW(floats.f, T, d),
#define S_STRING(f, T, n, d, sd, c, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_STRING_NS(f, T, n, d, sd, c, ok, rp, sta, sel, lf, rt, ui, us)
#define S_DIR(f, T, n, d, el, sd, c, sta, us, sub)
#define S_DIR_NS(f, T, n, d, el, sd, c, sta, us)
#define S_STRING_P(f, T, n, d, sd, c, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_STRING_P_NS(f, T, n, d, sd, c, ok, rp, sta, sel, lf, rt, ui, us)
#define S_PATH(f, T, n, d, sd, c, vals, rp, ui, us, sub)
#define S_PATH_NS(f, T, n, d, sd, c, vals, rp, ui, us)
#define S_PATH_DS(f, T, n, df2, sd, c, vals, rp, ui, us, sub)
#define S_PATH_DS_NS(f, T, n, df2, sd, c, vals, rp, ui, us)
#define S_ACTION(T, n, us, sub)
#define S_ACTION_NS(T, n, us)
#define S_BOOL_EX(f, T, n, d, sd, df, c, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_BOOL_EX_NS(f, T, n, d, sd, df, c, ok, rp, sta, sel, lf, rt, ui, us)
#define S_UINT_EX(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_UINT_EX_NS(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, sta, sel, lf, rt, ui, us)
#define S_INT_EX(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_INT_EX_NS(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, sta, sel, lf, rt, ui, us)
#define S_FLOAT_EX(f, T, n, d, rnd, sd, df, c, mn, mx, st, ok, rp, sta, sel, lf, rt, ui, us, sub) \
   CFG_ROW(floats.f, T, d),
#define S_FLOAT_EX_NS(f, T, n, d, rnd, sd, df, c, mn, mx, st, ok, rp, sta, sel, lf, rt, ui, us) \
   CFG_ROW(floats.f, T, d),
#define S_ACTION_EX(T, n, sd, ok, rp, c, us, sub)
#define S_ACTION_EX_NS(T, n, sd, ok, rp, c, us)
#define S_BOOL_LV(f, T, TV, n, d, sd, df, c, us, sub)
#define S_BOOL_LV_NS(f, T, TV, n, d, sd, df, c, us)
#define S_FLOAT_LV(f, T, TV, n, d, rnd, sd, df, c, us, sub) \
   CFG_ROW(floats.f, T, d),
#define S_FLOAT_LV_NS(f, T, TV, n, d, rnd, sd, df, c, us) \
   CFG_ROW(floats.f, T, d),
#define S_STRING_LV(f, T, TV, n, d, sd, c, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_STRING_LV_NS(f, T, TV, n, d, sd, c, ok, rp, sta, sel, lf, rt, ui, us)
#define S_ACTION_LV(T, TV, n, sd, ok, rp, c, us, sub)
#define S_ACTION_LV_NS(T, TV, n, sd, ok, rp, c, us)
#define S_INT_AT(offs, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, us, sub)
#define S_INT_AT_NS(offs, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, us)
#define S_UINT_AT_EX(offs, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_UINT_AT_EX_NS(offs, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, sta, sel, lf, rt, ui, us)
#define SETTINGS_DEF_CONFIG_PASS
#include "settings/settings_def_video_fullscreen.h"
#include "settings/settings_def_video_sync.h"
#ifdef HAVE_GAME_AI
#include "settings/settings_def_game_ai.h"
#endif
#include "settings/settings_def_services_actions.h"
#include "settings/settings_def_video_driver_actions.h"
#include "settings/settings_def_gpu_index_metal.h"
#include "settings/settings_def_gpu_index_d3d12.h"
#include "settings/settings_def_gpu_index_d3d11.h"
#include "settings/settings_def_gpu_index_d3d10.h"
#include "settings/settings_def_gpu_index_egl_gl.h"
#include "settings/settings_def_aspect_ratio.h"
#include "settings/settings_def_viewport_size.h"
#include "settings/settings_def_quit_visibility.h"
#include "settings/settings_def_widget_scale_fullscreen.h"
#ifdef HAVE_MENU
#include "settings/settings_def_widget_scale.h"
#endif
#include "settings/settings_def_cheevos_account.h"
#include "settings/settings_def_menu_show_restart.h"
#include "settings/settings_def_quit_restart.h"
#include "settings/settings_def_menu_frame_rate.h"
#include "settings/settings_def_video_ctx_scaling.h"
#include "settings/settings_def_input_sensors_extra.h"
#ifdef HAVE_NETWORKING
#include "settings/settings_def_netplay_advanced.h"
#endif
#include "settings/settings_def_menu_main_state.h"
#include "settings/settings_def_playlist_management.h"
#ifdef HAVE_MENU
#include "settings/settings_def_menu_privacy.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_menu_landscape.h"
#endif
#endif
#include "settings/settings_def_cloud_sync_general.h"
#ifdef HAVE_OVERLAY
#include "settings/settings_def_overlay_appearance.h"
#endif
#include "settings/settings_def_notification_views.h"
#ifdef HAVE_MENU
#ifdef HAVE_OZONE
#include "settings/settings_def_ozone_typography.h"
#endif
#endif
#include "settings/settings_def_saving.h"
#include "settings/settings_def_notification_positions.h"
#include "settings/settings_def_menu_main_lists_4.h"
#include "settings/settings_def_menu_main_lists_3.h"
#ifdef HAVE_MENU
#ifdef HAVE_MATERIALUI
#include "settings/settings_def_ozone_extras.h"
#endif
#endif
#include "settings/settings_def_menu_main_lists_2.h"
#ifdef HAVE_OVERLAY
#include "settings/settings_def_overlay_mouse.h"
#endif
#ifdef HAVE_OVERLAY
#include "settings/settings_def_overlay_lightgun.h"
#endif
#include "settings/settings_def_input_turbo_fire.h"
#ifdef _3DS
#include "settings/settings_def_ui_appearance.h"
#endif
#include "settings/settings_def_menu_entry_display.h"
#include "settings/settings_def_crt_switchres.h"
#include "settings/settings_def_video_sdl_display_server.h"
#include "settings/settings_def_audio_state.h"
#include "settings/settings_def_analog_deadzone.h"
#include "settings/settings_def_desktop_menu.h"
#include "settings/settings_def_audio_device.h"
#include "settings/settings_def_ai_service_options.h"
#include "settings/settings_def_video_output_misc.h"
#ifdef HAVE_NETWORKING
#include "settings/settings_def_netplay_visibility.h"
#endif
#ifdef HAVE_MICROPHONE
#include "settings/settings_def_microphone_general.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_startup.h"
#endif
#include "settings/settings_def_accessibility.h"
#include "settings/settings_def_video_refresh_rate.h"
#ifdef HAVE_MENU
#if defined(HAVE_MATERIALUI) || defined(HAVE_XMB) || defined(HAVE_OZONE)
#include "settings/settings_def_menu_header_footer.h"
#endif
#endif
#include "settings/settings_def_logging.h"
#include "settings/settings_def_frame_throttle_general.h"
#include "settings/settings_def_refresh_autoswitch.h"
#include "settings/settings_def_audio_skew.h"
#include "settings/settings_def_wifi.h"
#ifdef HAVE_MIST
#include "settings/settings_def_steam_presence.h"
#endif
#include "settings/settings_def_playlist_sorting.h"
#ifdef HAVE_MENU
#if defined(HAVE_OZONE) || defined(HAVE_XMB)
#include "settings/settings_def_playlist_flags.h"
#endif
#endif
#include "settings/settings_def_notification_enable.h"
#ifdef HAVE_MENU
#include "settings/settings_def_rgui_particle_effect.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_savestate_resume.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_framebuffer_opacity.h"
#endif
#include "settings/settings_def_input_haptics.h"
#include "settings/settings_def_input_general.h"
#ifdef HAVE_MENU
#include "settings/settings_def_ozone_appearance.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_XMB
#include "settings/settings_def_rgui_appearance.h"
#endif
#endif
#include "settings/settings_def_playlist_display.h"
#ifdef HAVE_CHEEVOS
#include "settings/settings_def_cheevos_general.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_appearance.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_visibility.h"
#endif
#ifdef HAVE_NETWORKING
#include "settings/settings_def_netplay_sync.h"
#endif
#ifdef HAVE_MICROPHONE
#ifdef HAVE_WASAPI
#include "settings/settings_def_mic_wasapi.h"
#endif
#endif
#ifdef HAVE_MENU
#ifdef HAVE_OZONE
#include "settings/settings_def_ozone_sidebar.h"
#endif
#endif
#include "settings/settings_def_input_bind_timeouts.h"
#include "settings/settings_def_video_hdr_toggles.h"
#include "settings/settings_def_video_upscaler.h"
#include "settings/settings_def_vulkan_driver_path.h"
#include "settings/settings_def_video_stereo.h"
#include "settings/settings_def_video_headset.h"
#include "settings/settings_def_rewind.h"
#include "settings/settings_def_playlist_history.h"
#ifdef HAVE_MENU
#include "settings/settings_def_menu_scroll.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_XMB
#include "settings/settings_def_menu_thumbnails.h"
#endif
#endif
#include "settings/settings_def_input_turbo.h"
#include "settings/settings_def_frame_delay.h"
#ifdef HAVE_WASAPI
#include "settings/settings_def_audio_wasapi.h"
#endif
#include "settings/settings_def_audio_resampler_quality.h"
#ifdef HAVE_MENU
#include "settings/settings_def_wallpaper_opacity.h"
#endif
#ifdef HAVE_OVERLAY
#include "settings/settings_def_overlay_opacity.h"
#endif
#ifdef HAVE_MENU
#if !(defined(RARCH_CONSOLE) || defined(RARCH_MOBILE))
#include "settings/settings_def_widget_scale_windowed.h"
#endif
#endif
#include "settings/settings_def_video_hdr.h"
#ifdef HAVE_WINDOW_OFFSET
#include "settings/settings_def_video_window_offset.h"
#endif
#include "settings/settings_def_vulkan_gpu_index.h"
#ifdef HAVE_SMBCLIENT
#include "settings/settings_def_smb_client_auth.h"
#endif
#include "settings/settings_def_midi_volume.h"
#ifdef HAVE_NETWORKING
#include "settings/settings_def_netplay_ports.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_rgui_thumbnail_downscale.h"
#endif
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_thumbnail_upscale.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_XMB
#include "settings/settings_def_xmb_color_theme.h"
#endif
#endif
#include "settings/settings_def_xmb_shader_pipeline.h"
#include "settings/settings_def_xmb_animations.h"
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_rgui_color_theme.h"
#endif
#endif
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_rgui_aspect.h"
#endif
#endif
#ifdef HAVE_MENU
#ifdef HAVE_PIX16
#include "settings/settings_def_pix16.h"
#endif
#endif
#include "settings/settings_def_record_threads.h"
#include "settings/settings_def_stream_quality.h"
#include "settings/settings_def_record_quality.h"
#include "settings/settings_def_input_touch_scale.h"
#ifdef GEKKO
#include "settings/settings_def_input_mouse_scale.h"
#endif
#include "settings/settings_def_black_frame_insertion.h"
#include "settings/settings_def_shader_delay.h"
#include "settings/settings_def_shader_simulated_resolution.h"
#include "settings/settings_def_screen_brightness.h"
#include "settings/settings_def_video_rotation.h"
#include "settings/settings_def_video_monitor_index.h"
#include "settings/settings_def_rewind_step.h"
#ifdef ANDROID
#include "settings/settings_def_frame_throttle_slowmotion.h"
#endif
#include "settings/settings_def_frame_throttle_fastforward.h"
#if defined(DINGUX)
#if defined(RS90) || defined(MIYOO)
#include "settings/settings_def_dingux_rs90.h"
#endif
#endif
#if defined(DINGUX)
#if defined(DINGUX_BETA)
#include "settings/settings_def_dingux_refresh_rate.h"
#endif
#endif
#if defined(DINGUX)
#include "settings/settings_def_dingux_ipu.h"
#endif
#include "settings/settings_def_ai_service.h"
#include "settings/settings_def_video_window_custom_size.h"
#include "settings/settings_def_video_window_save_position.h"
#include "settings/settings_def_user_language_action.h"
#ifdef _3DS
#include "settings/settings_def_3ds_bottom_lcd.h"
#endif
#ifdef HAVE_OVERLAY
#include "settings/settings_def_overlay_auto_scale.h"
#endif
#include "settings/settings_def_notification_widgets.h"
#ifdef HAVE_SMBCLIENT
#include "settings/settings_def_smb_client.h"
#endif
#ifdef HAVE_NETWORKING
#ifdef HAVE_NETWORKGAMEPAD
#include "settings/settings_def_netplay_stateless.h"
#endif
#endif
#include "settings/settings_def_audio_format.h"
#include "settings/settings_def_menu_main_actions_12.h"
#include "settings/settings_def_menu_main_actions_11.h"
#include "settings/settings_def_menu_main_actions_10.h"
#include "settings/settings_def_audio_asio_action.h"
#ifdef HAVE_COMMAND
#include "settings/settings_def_netplay_nat.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_ex_pilot.h"
#endif
#include "settings/settings_def_accounts_streaming.h"
#include "settings/settings_def_accounts_cheevos.h"
#include "settings/settings_def_power_action.h"
#include "settings/settings_def_netplay_action.h"
#include "settings/settings_def_video_actions_5.h"
#include "settings/settings_def_video_actions_3.h"
#include "settings/settings_def_input_actions.h"
#include "settings/settings_def_video_actions_2.h"
#include "settings/settings_def_video_actions_1.h"
#include "settings/settings_def_saving_actions.h"
#include "settings/settings_def_menu_main_actions_9.h"
#include "settings/settings_def_menu_main_actions_8.h"
#include "settings/settings_def_menu_main_actions_7.h"
#include "settings/settings_def_menu_main_actions_6.h"
#include "settings/settings_def_menu_main_actions_5.h"
#include "settings/settings_def_menu_main_actions_4.h"
#include "settings/settings_def_menu_main_actions_2.h"
#include "settings/settings_def_menu_main_actions_3.h"
#include "settings/settings_def_menu_main_actions_1.h"
#include "settings/settings_def_user_identity.h"
#include "settings/settings_def_netplay_passwords.h"
#include "settings/settings_def_netplay_server.h"
#include "settings/settings_def_recording_paths.h"
#include "settings/settings_def_streaming_paths.h"
#include "settings/settings_def_settings_password.h"
#include "settings/settings_def_kiosk_password.h"
#include "settings/settings_def_ozone_font_path.h"
#include "settings/settings_def_xmb_font_path.h"
#include "settings/settings_def_rgui_theme_path.h"
#include "settings/settings_def_overlay_preset_path.h"
#include "settings/settings_def_notification_font_path.h"
#include "settings/settings_def_menu_wallpaper_path.h"
#include "settings/settings_def_audio_dsp_path.h"
#include "settings/settings_def_nfc_tag_path.h"
#include "settings/settings_def_video_filter_path.h"
#include "settings/settings_def_dir_user.h"
#include "settings/settings_def_dir_core.h"
#include "settings/settings_def_dir_cache_log.h"
#include "settings/settings_def_cloud_sync_s3.h"
#include "settings/settings_def_cloud_sync_webdav.h"
#ifdef HAVE_MICROPHONE
#include "settings/settings_def_microphone_block.h"
#endif
#include "settings/settings_def_updater_backup.h"
#include "settings/settings_def_updater_experimental.h"
#include "settings/settings_def_updater_extract.h"
#include "settings/settings_def_gamemode.h"
#include "settings/settings_def_sustained_performance.h"
#include "settings/settings_def_power_plan.h"
#ifdef HAVE_MENU
#include "settings/settings_def_quick_menu_shaders_view.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_online_updater_view.h"
#endif
#if defined(HAVE_MENU) && defined(HAVE_SMBCLIENT)
#include "settings/settings_def_settings_show_smb.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_MIST
#include "settings/settings_def_settings_show_steam.h"
#endif
#endif
#ifdef HAVE_NETWORKING
#include "settings/settings_def_network_ondemand_thumbnails.h"
#endif
#include "settings/settings_def_network_stdin_cmd.h"
#include "settings/settings_def_privacy_discord.h"
#include "settings/settings_def_privacy_location.h"
#include "settings/settings_def_privacy_camera.h"
#ifdef HAVE_MENU
#include "settings/settings_def_menu_core_updater_view.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_restart_view.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_thumbnail_background.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_menu_start_screen.h"
#endif
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_content_settings_view.h"
#endif
#ifdef HAVE_THREADS
#include "settings/settings_def_menu_threaded_data.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_wraparound.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_horizontal_animation.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_show_full_paths.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_menu_rgui_transparency.h"
#endif
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_wallpaper.h"
#endif
#include "settings/settings_def_runahead_warnings.h"
#include "settings/settings_def_input_auto_mouse_grab.h"
#if defined(HAVE_DINPUT) || defined(HAVE_WINRAWINPUT)
#include "settings/settings_def_input_nowinkey.h"
#endif
#include "settings/settings_def_overlay_enable.h"
#ifdef HAVE_MICROPHONE
#include "settings/settings_def_microphone.h"
#endif
#include "settings/settings_def_audio_sync.h"
#include "settings/settings_def_audio_enable.h"
#include "settings/settings_def_ui_menubar.h"
#include "settings/settings_def_video_window_decorations.h"
#include "settings/settings_def_video_srgb.h"
#ifdef WIIU
#include "settings/settings_def_video_wiiu_drc.h"
#endif
#include "settings/settings_def_shader_watch.h"
#if defined(DINGUX)
#include "settings/settings_def_video_dingux_ipu.h"
#endif
#include "settings/settings_def_video_notch.h"
#ifdef HAVE_MENU
#ifdef HAVE_MIST
#include "settings/settings_def_menu_steam.h"
#endif
#endif
#ifdef ANDROID
#include "settings/settings_def_input_android_workaround.h"
#endif
#include "settings/settings_def_video_frame_time_sample.h"
#include "settings/settings_def_video_adaptive_vsync.h"
#include "settings/settings_def_video_gl_direct_spirv.h"
#include "settings/settings_def_shader_compiler.h"
#include "settings/settings_def_video_smooth.h"
#include "settings/settings_def_frame_time_counter.h"
#include "settings/settings_def_menu_filebrowser.h"
#include "settings/settings_def_video_filter_rotation.h"
#ifdef HAVE_CHEEVOS
#include "settings/settings_def_cheevos.h"
#endif
#include "settings/settings_def_video_suspend_screensaver.h"
#ifdef HAVE_CHEEVOS
#include "settings/settings_def_cheevos_visibility.h"
#endif
#include "settings/settings_def_ui_focus.h"
#include "settings/settings_def_multimedia.h"
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_menu_rgui_thumbnails.h"
#endif
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_power_views.h"
#endif
#include "settings/settings_def_recording_video.h"
#include "settings/settings_def_input_backtouch.h"
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_menu_rgui_layout.h"
#endif
#endif
#include "settings/settings_def_cheats_apply.h"
#include "settings/settings_def_shader_preset.h"
#ifdef UDEV_TOUCH_SUPPORT
#include "settings/settings_def_input_vmouse.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_desktop.h"
#endif
#ifdef GEKKO
#include "settings/settings_def_video_gamecube.h"
#endif
#include "settings/settings_def_menu_sounds.h"
#ifdef HAVE_MENU
#include "settings/settings_def_menu_main_views.h"
#include "settings/settings_def_menu_quick_views.h"
#include "settings/settings_def_menu_settings_views.h"
#endif
#include "settings/settings_def_video_bias.h"
#include "settings/settings_def_video_window.h"
#undef SETTINGS_DEF_CONFIG_PASS
#undef S_BOOL
#undef S_BOOL_NS
#undef S_BOOL_H
#undef S_BOOL_NS_H
#undef S_UINT
#undef S_UINT_NS
#undef S_UINT_H
#undef S_UINT_NS_H
#undef S_INT
#undef S_INT_NS
#undef S_INT_H
#undef S_INT_NS_H
#undef S_FLOAT
#undef S_FLOAT_NS
#undef S_FLOAT_H
#undef S_FLOAT_NS_H
#undef S_STRING
#undef S_STRING_NS
#undef S_STRING_H
#undef S_STRING_NS_H
#undef S_DIR
#undef S_DIR_NS
#undef S_DIR_H
#undef S_DIR_NS_H
#undef S_STRING_P
#undef S_STRING_P_NS
#undef S_STRING_P_H
#undef S_STRING_P_NS_H
#undef S_PATH
#undef S_PATH_NS
#undef S_PATH_H
#undef S_PATH_NS_H
#undef S_PATH_DS
#undef S_PATH_DS_NS
#undef S_PATH_DS_H
#undef S_PATH_DS_NS_H
#undef S_ACTION
#undef S_ACTION_NS
#undef S_ACTION_H
#undef S_ACTION_NS_H
#undef S_BOOL_EX
#undef S_BOOL_EX_NS
#undef S_BOOL_EX_H
#undef S_BOOL_EX_NS_H
#undef S_UINT_EX
#undef S_UINT_EX_NS
#undef S_UINT_EX_H
#undef S_UINT_EX_NS_H
#undef S_INT_EX
#undef S_INT_EX_NS
#undef S_INT_EX_H
#undef S_INT_EX_NS_H
#undef S_FLOAT_EX
#undef S_FLOAT_EX_NS
#undef S_FLOAT_EX_H
#undef S_FLOAT_EX_NS_H
#undef S_ACTION_EX
#undef S_ACTION_EX_NS
#undef S_ACTION_EX_H
#undef S_ACTION_EX_NS_H
#undef S_BOOL_LV
#undef S_BOOL_LV_NS
#undef S_BOOL_LV_H
#undef S_BOOL_LV_NS_H
#undef S_FLOAT_LV
#undef S_FLOAT_LV_NS
#undef S_FLOAT_LV_H
#undef S_FLOAT_LV_NS_H
#undef S_STRING_LV
#undef S_STRING_LV_NS
#undef S_STRING_LV_H
#undef S_STRING_LV_NS_H
#undef S_ACTION_LV
#undef S_ACTION_LV_NS
#undef S_ACTION_LV_H
#undef S_ACTION_LV_NS_H
#undef S_INT_AT
#undef S_INT_AT_NS
#undef S_INT_AT_H
#undef S_INT_AT_NS_H
#undef S_UINT_AT_EX
#undef S_UINT_AT_EX_NS
#undef S_UINT_AT_EX_H
#undef S_UINT_AT_EX_NS_H
   { 0 }
};
CONFIG_ROWS_ADD(float, float)

static struct config_float_setting *populate_settings_float_into(
      settings_t *settings, int *size, struct config_float_setting *tmp)
{
   unsigned count = 0;
   unsigned cap                         = SETTINGS_FLOAT_COUNT_MAX;

   if (!tmp)
      return NULL;

   count = config_float_rows_add(tmp, count, cap, settings);
#ifdef HAVE_MENU
   SETTING_FLOAT("menu_footer_opacity",          &settings->floats.menu_footer_opacity,      true, DEFAULT_MENU_FOOTER_OPACITY, false);
   SETTING_FLOAT("menu_header_opacity",          &settings->floats.menu_header_opacity,      true, DEFAULT_MENU_HEADER_OPACITY, false);
#ifdef HAVE_XMB
   SETTING_FLOAT("xmb_downloader_zoom", &settings->floats.xmb_core_layout[0][0], true, 2.0f, false);
   SETTING_FLOAT("xmb_downloader_icon_size", &settings->floats.xmb_core_layout[0][1], true, 100.0f, false);
   SETTING_FLOAT("xmb_downloader_list_zoom", &settings->floats.xmb_core_layout[0][2], true, 2.0f, false);
   SETTING_FLOAT("xmb_load_core_zoom", &settings->floats.xmb_core_layout[1][0], true, 2.0f, false);
   SETTING_FLOAT("xmb_load_core_icon_size", &settings->floats.xmb_core_layout[1][1], true, 100.0f, false);
   SETTING_FLOAT("xmb_load_core_list_zoom", &settings->floats.xmb_core_layout[1][2], true, 2.0f, false);
#endif
#ifdef HAVE_OZONE
   SETTING_FLOAT("ozone_grid_zoom", &settings->floats.ozone_grid_layout[0][0], true, 2.0f, false);
   SETTING_FLOAT("ozone_grid_spacing", &settings->floats.ozone_grid_layout[0][1], true, 4.0f, false);
   SETTING_FLOAT("ozone_grid_sidebar", &settings->floats.ozone_grid_layout[0][2], true, 1.0f, false);
   SETTING_FLOAT("ozone_playlists_zoom", &settings->floats.ozone_grid_layout[1][0], true, 2.0f, false);
   SETTING_FLOAT("ozone_playlists_spacing", &settings->floats.ozone_grid_layout[1][1], true, 4.0f, false);
   SETTING_FLOAT("ozone_downloader_zoom", &settings->floats.ozone_grid_layout[2][0], true, 2.0f, false);
   SETTING_FLOAT("ozone_downloader_icon_size", &settings->floats.ozone_grid_layout[2][1], true, 100.0f, false);
   SETTING_FLOAT("ozone_downloader_list_zoom", &settings->floats.ozone_grid_layout[2][2], true, 2.0f, false);
   SETTING_FLOAT("ozone_load_core_zoom", &settings->floats.ozone_grid_layout[3][0], true, 2.0f, false);
   SETTING_FLOAT("ozone_load_core_icon_size", &settings->floats.ozone_grid_layout[3][1], true, 100.0f, false);
   SETTING_FLOAT("ozone_load_core_list_zoom", &settings->floats.ozone_grid_layout[3][2], true, 2.0f, false);
   SETTING_FLOAT("ozone_thumbnail_scale_factor", &settings->floats.ozone_thumbnail_scale_factor, true, DEFAULT_OZONE_THUMBNAIL_SCALE_FACTOR, false);
#endif
#endif /* HAVE_MENU */

#ifdef HAVE_CHEEVOS
   SETTING_FLOAT("cheevos_appearance_padding_h", &settings->floats.cheevos_appearance_padding_h, true, DEFAULT_CHEEVOS_APPEARANCE_PADDING_H, false);
   SETTING_FLOAT("cheevos_appearance_padding_v", &settings->floats.cheevos_appearance_padding_v, true, DEFAULT_CHEEVOS_APPEARANCE_PADDING_V, false);
#endif


   SETTING_FLOAT("audio_rate_control_delta",     &settings->floats.audio_rate_control_delta, true, DEFAULT_RATE_CONTROL_DELTA, false);

   SETTING_FLOAT("crt_video_refresh_rate",       &settings->floats.crt_video_refresh_rate, true, DEFAULT_CRT_REFRESH_RATE, false);

#ifdef HAVE_OVERLAY
   SETTING_FLOAT("input_osk_overlay_opacity",             &settings->floats.input_osk_overlay_opacity, true, DEFAULT_INPUT_OVERLAY_OPACITY, false);
#endif


   *size = count;

   return tmp;
}

static struct config_float_setting *populate_settings_float(
      settings_t *settings, int *size)
{
   return populate_settings_float_into(settings, size,
         (struct config_float_setting*)calloc(SETTINGS_FLOAT_COUNT_MAX,
               sizeof(struct config_float_setting)));
}

static const struct config_uint_row config_uint_rows[] = {
/* GENERATED: single-source setting rows (uint kind emits here) */
#define S_BOOL(f, T, n, d, sd, df, c, us, sub)
#define S_BOOL_NS(f, T, n, d, sd, df, c, us)
#define S_UINT(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, us, sub) \
   CFG_ROW(uints.f, T, d),
#define S_UINT_NS(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, us) \
   CFG_ROW(uints.f, T, d),
#define S_INT(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, us, sub)
#define S_INT_NS(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, us)
#define S_FLOAT(f, T, n, d, rnd, sd, df, c, mn, mx, st, ok, rp, us, sub)
#define S_FLOAT_NS(f, T, n, d, rnd, sd, df, c, mn, mx, st, ok, rp, us)
#define S_STRING(f, T, n, d, sd, c, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_STRING_NS(f, T, n, d, sd, c, ok, rp, sta, sel, lf, rt, ui, us)
#define S_DIR(f, T, n, d, el, sd, c, sta, us, sub)
#define S_DIR_NS(f, T, n, d, el, sd, c, sta, us)
#define S_STRING_P(f, T, n, d, sd, c, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_STRING_P_NS(f, T, n, d, sd, c, ok, rp, sta, sel, lf, rt, ui, us)
#define S_PATH(f, T, n, d, sd, c, vals, rp, ui, us, sub)
#define S_PATH_NS(f, T, n, d, sd, c, vals, rp, ui, us)
#define S_PATH_DS(f, T, n, df2, sd, c, vals, rp, ui, us, sub)
#define S_PATH_DS_NS(f, T, n, df2, sd, c, vals, rp, ui, us)
#define S_ACTION(T, n, us, sub)
#define S_ACTION_NS(T, n, us)
#define S_BOOL_EX(f, T, n, d, sd, df, c, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_BOOL_EX_NS(f, T, n, d, sd, df, c, ok, rp, sta, sel, lf, rt, ui, us)
#define S_UINT_EX(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, sta, sel, lf, rt, ui, us, sub) \
   CFG_ROW(uints.f, T, d),
#define S_UINT_EX_NS(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, sta, sel, lf, rt, ui, us) \
   CFG_ROW(uints.f, T, d),
#define S_INT_EX(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_INT_EX_NS(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, sta, sel, lf, rt, ui, us)
#define S_FLOAT_EX(f, T, n, d, rnd, sd, df, c, mn, mx, st, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_FLOAT_EX_NS(f, T, n, d, rnd, sd, df, c, mn, mx, st, ok, rp, sta, sel, lf, rt, ui, us)
#define S_ACTION_EX(T, n, sd, ok, rp, c, us, sub)
#define S_ACTION_EX_NS(T, n, sd, ok, rp, c, us)
#define S_BOOL_LV(f, T, TV, n, d, sd, df, c, us, sub)
#define S_BOOL_LV_NS(f, T, TV, n, d, sd, df, c, us)
#define S_FLOAT_LV(f, T, TV, n, d, rnd, sd, df, c, us, sub)
#define S_FLOAT_LV_NS(f, T, TV, n, d, rnd, sd, df, c, us)
#define S_STRING_LV(f, T, TV, n, d, sd, c, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_STRING_LV_NS(f, T, TV, n, d, sd, c, ok, rp, sta, sel, lf, rt, ui, us)
#define S_ACTION_LV(T, TV, n, sd, ok, rp, c, us, sub)
#define S_ACTION_LV_NS(T, TV, n, sd, ok, rp, c, us)
#define S_INT_AT(offs, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, us, sub)
#define S_INT_AT_NS(offs, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, us)
#define S_UINT_AT_EX(offs, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_UINT_AT_EX_NS(offs, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, sta, sel, lf, rt, ui, us)
#define SETTINGS_DEF_CONFIG_PASS
#include "settings/settings_def_video_fullscreen.h"
#include "settings/settings_def_video_sync.h"
#ifdef HAVE_GAME_AI
#include "settings/settings_def_game_ai.h"
#endif
#include "settings/settings_def_services_actions.h"
#include "settings/settings_def_video_driver_actions.h"
#include "settings/settings_def_gpu_index_metal.h"
#include "settings/settings_def_gpu_index_d3d12.h"
#include "settings/settings_def_gpu_index_d3d11.h"
#include "settings/settings_def_gpu_index_d3d10.h"
#include "settings/settings_def_gpu_index_egl_gl.h"
#include "settings/settings_def_aspect_ratio.h"
#include "settings/settings_def_viewport_size.h"
#include "settings/settings_def_quit_visibility.h"
#include "settings/settings_def_widget_scale_fullscreen.h"
#ifdef HAVE_MENU
#include "settings/settings_def_widget_scale.h"
#endif
#include "settings/settings_def_cheevos_account.h"
#include "settings/settings_def_menu_show_restart.h"
#include "settings/settings_def_quit_restart.h"
#include "settings/settings_def_menu_frame_rate.h"
#include "settings/settings_def_video_ctx_scaling.h"
#include "settings/settings_def_input_sensors_extra.h"
#ifdef HAVE_NETWORKING
#include "settings/settings_def_netplay_advanced.h"
#endif
#include "settings/settings_def_menu_main_state.h"
#include "settings/settings_def_playlist_management.h"
#ifdef HAVE_MENU
#include "settings/settings_def_menu_privacy.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_menu_landscape.h"
#endif
#endif
#include "settings/settings_def_cloud_sync_general.h"
#ifdef HAVE_OVERLAY
#include "settings/settings_def_overlay_appearance.h"
#endif
#include "settings/settings_def_notification_views.h"
#ifdef HAVE_MENU
#ifdef HAVE_OZONE
#include "settings/settings_def_ozone_typography.h"
#endif
#endif
#include "settings/settings_def_saving.h"
#include "settings/settings_def_notification_positions.h"
#include "settings/settings_def_menu_main_lists_4.h"
#include "settings/settings_def_menu_main_lists_3.h"
#ifdef HAVE_MENU
#ifdef HAVE_MATERIALUI
#include "settings/settings_def_ozone_extras.h"
#endif
#endif
#include "settings/settings_def_menu_main_lists_2.h"
#ifdef HAVE_OVERLAY
#include "settings/settings_def_overlay_mouse.h"
#endif
#ifdef HAVE_OVERLAY
#include "settings/settings_def_overlay_lightgun.h"
#endif
#include "settings/settings_def_input_turbo_fire.h"
#ifdef _3DS
#include "settings/settings_def_ui_appearance.h"
#endif
#include "settings/settings_def_menu_entry_display.h"
#include "settings/settings_def_crt_switchres.h"
#include "settings/settings_def_video_sdl_display_server.h"
#include "settings/settings_def_audio_state.h"
#include "settings/settings_def_analog_deadzone.h"
#include "settings/settings_def_desktop_menu.h"
#include "settings/settings_def_audio_device.h"
#include "settings/settings_def_ai_service_options.h"
#include "settings/settings_def_video_output_misc.h"
#ifdef HAVE_NETWORKING
#include "settings/settings_def_netplay_visibility.h"
#endif
#ifdef HAVE_MICROPHONE
#include "settings/settings_def_microphone_general.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_startup.h"
#endif
#include "settings/settings_def_accessibility.h"
#include "settings/settings_def_video_refresh_rate.h"
#ifdef HAVE_MENU
#if defined(HAVE_MATERIALUI) || defined(HAVE_XMB) || defined(HAVE_OZONE)
#include "settings/settings_def_menu_header_footer.h"
#endif
#endif
#include "settings/settings_def_logging.h"
#include "settings/settings_def_frame_throttle_general.h"
#include "settings/settings_def_refresh_autoswitch.h"
#include "settings/settings_def_audio_skew.h"
#include "settings/settings_def_wifi.h"
#ifdef HAVE_MIST
#include "settings/settings_def_steam_presence.h"
#endif
#include "settings/settings_def_playlist_sorting.h"
#ifdef HAVE_MENU
#if defined(HAVE_OZONE) || defined(HAVE_XMB)
#include "settings/settings_def_playlist_flags.h"
#endif
#endif
#include "settings/settings_def_notification_enable.h"
#ifdef HAVE_MENU
#include "settings/settings_def_rgui_particle_effect.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_savestate_resume.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_framebuffer_opacity.h"
#endif
#include "settings/settings_def_input_haptics.h"
#include "settings/settings_def_input_general.h"
#ifdef HAVE_MENU
#include "settings/settings_def_ozone_appearance.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_XMB
#include "settings/settings_def_rgui_appearance.h"
#endif
#endif
#include "settings/settings_def_playlist_display.h"
#ifdef HAVE_CHEEVOS
#include "settings/settings_def_cheevos_general.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_appearance.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_visibility.h"
#endif
#ifdef HAVE_NETWORKING
#include "settings/settings_def_netplay_sync.h"
#endif
#ifdef HAVE_MICROPHONE
#ifdef HAVE_WASAPI
#include "settings/settings_def_mic_wasapi.h"
#endif
#endif
#ifdef HAVE_MENU
#ifdef HAVE_OZONE
#include "settings/settings_def_ozone_sidebar.h"
#endif
#endif
#include "settings/settings_def_input_bind_timeouts.h"
#include "settings/settings_def_video_hdr_toggles.h"
#include "settings/settings_def_video_upscaler.h"
#include "settings/settings_def_vulkan_driver_path.h"
#include "settings/settings_def_video_stereo.h"
#include "settings/settings_def_video_headset.h"
#include "settings/settings_def_rewind.h"
#include "settings/settings_def_playlist_history.h"
#ifdef HAVE_MENU
#include "settings/settings_def_menu_scroll.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_XMB
#include "settings/settings_def_menu_thumbnails.h"
#endif
#endif
#include "settings/settings_def_input_turbo.h"
#include "settings/settings_def_frame_delay.h"
#ifdef HAVE_WASAPI
#include "settings/settings_def_audio_wasapi.h"
#endif
#include "settings/settings_def_audio_resampler_quality.h"
#ifdef HAVE_MENU
#include "settings/settings_def_wallpaper_opacity.h"
#endif
#ifdef HAVE_OVERLAY
#include "settings/settings_def_overlay_opacity.h"
#endif
#ifdef HAVE_MENU
#if !(defined(RARCH_CONSOLE) || defined(RARCH_MOBILE))
#include "settings/settings_def_widget_scale_windowed.h"
#endif
#endif
#include "settings/settings_def_video_hdr.h"
#ifdef HAVE_WINDOW_OFFSET
#include "settings/settings_def_video_window_offset.h"
#endif
#include "settings/settings_def_vulkan_gpu_index.h"
#ifdef HAVE_SMBCLIENT
#include "settings/settings_def_smb_client_auth.h"
#endif
#include "settings/settings_def_midi_volume.h"
#ifdef HAVE_NETWORKING
#include "settings/settings_def_netplay_ports.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_rgui_thumbnail_downscale.h"
#endif
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_thumbnail_upscale.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_XMB
#include "settings/settings_def_xmb_color_theme.h"
#endif
#endif
#include "settings/settings_def_xmb_shader_pipeline.h"
#include "settings/settings_def_xmb_animations.h"
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_rgui_color_theme.h"
#endif
#endif
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_rgui_aspect.h"
#endif
#endif
#ifdef HAVE_MENU
#ifdef HAVE_PIX16
#include "settings/settings_def_pix16.h"
#endif
#endif
#include "settings/settings_def_record_threads.h"
#include "settings/settings_def_stream_quality.h"
#include "settings/settings_def_record_quality.h"
#include "settings/settings_def_input_touch_scale.h"
#ifdef GEKKO
#include "settings/settings_def_input_mouse_scale.h"
#endif
#include "settings/settings_def_black_frame_insertion.h"
#include "settings/settings_def_shader_delay.h"
#include "settings/settings_def_shader_simulated_resolution.h"
#include "settings/settings_def_screen_brightness.h"
#include "settings/settings_def_video_rotation.h"
#include "settings/settings_def_video_monitor_index.h"
#include "settings/settings_def_rewind_step.h"
#ifdef ANDROID
#include "settings/settings_def_frame_throttle_slowmotion.h"
#endif
#include "settings/settings_def_frame_throttle_fastforward.h"
#if defined(DINGUX)
#if defined(RS90) || defined(MIYOO)
#include "settings/settings_def_dingux_rs90.h"
#endif
#endif
#if defined(DINGUX)
#if defined(DINGUX_BETA)
#include "settings/settings_def_dingux_refresh_rate.h"
#endif
#endif
#if defined(DINGUX)
#include "settings/settings_def_dingux_ipu.h"
#endif
#include "settings/settings_def_ai_service.h"
#include "settings/settings_def_video_window_custom_size.h"
#include "settings/settings_def_video_window_save_position.h"
#include "settings/settings_def_user_language_action.h"
#ifdef _3DS
#include "settings/settings_def_3ds_bottom_lcd.h"
#endif
#ifdef HAVE_OVERLAY
#include "settings/settings_def_overlay_auto_scale.h"
#endif
#include "settings/settings_def_notification_widgets.h"
#ifdef HAVE_SMBCLIENT
#include "settings/settings_def_smb_client.h"
#endif
#ifdef HAVE_NETWORKING
#ifdef HAVE_NETWORKGAMEPAD
#include "settings/settings_def_netplay_stateless.h"
#endif
#endif
#include "settings/settings_def_audio_format.h"
#include "settings/settings_def_menu_main_actions_12.h"
#include "settings/settings_def_menu_main_actions_11.h"
#include "settings/settings_def_menu_main_actions_10.h"
#include "settings/settings_def_audio_asio_action.h"
#ifdef HAVE_COMMAND
#include "settings/settings_def_netplay_nat.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_ex_pilot.h"
#endif
#include "settings/settings_def_accounts_streaming.h"
#include "settings/settings_def_accounts_cheevos.h"
#include "settings/settings_def_power_action.h"
#include "settings/settings_def_netplay_action.h"
#include "settings/settings_def_video_actions_5.h"
#include "settings/settings_def_video_actions_3.h"
#include "settings/settings_def_input_actions.h"
#include "settings/settings_def_video_actions_2.h"
#include "settings/settings_def_video_actions_1.h"
#include "settings/settings_def_saving_actions.h"
#include "settings/settings_def_menu_main_actions_9.h"
#include "settings/settings_def_menu_main_actions_8.h"
#include "settings/settings_def_menu_main_actions_7.h"
#include "settings/settings_def_menu_main_actions_6.h"
#include "settings/settings_def_menu_main_actions_5.h"
#include "settings/settings_def_menu_main_actions_4.h"
#include "settings/settings_def_menu_main_actions_2.h"
#include "settings/settings_def_menu_main_actions_3.h"
#include "settings/settings_def_menu_main_actions_1.h"
#include "settings/settings_def_user_identity.h"
#include "settings/settings_def_netplay_passwords.h"
#include "settings/settings_def_netplay_server.h"
#include "settings/settings_def_recording_paths.h"
#include "settings/settings_def_streaming_paths.h"
#include "settings/settings_def_settings_password.h"
#include "settings/settings_def_kiosk_password.h"
#include "settings/settings_def_ozone_font_path.h"
#include "settings/settings_def_xmb_font_path.h"
#include "settings/settings_def_rgui_theme_path.h"
#include "settings/settings_def_overlay_preset_path.h"
#include "settings/settings_def_notification_font_path.h"
#include "settings/settings_def_menu_wallpaper_path.h"
#include "settings/settings_def_audio_dsp_path.h"
#include "settings/settings_def_nfc_tag_path.h"
#include "settings/settings_def_video_filter_path.h"
#include "settings/settings_def_dir_user.h"
#include "settings/settings_def_dir_core.h"
#include "settings/settings_def_dir_cache_log.h"
#include "settings/settings_def_cloud_sync_s3.h"
#include "settings/settings_def_cloud_sync_webdav.h"
#ifdef HAVE_MICROPHONE
#include "settings/settings_def_microphone_block.h"
#endif
#include "settings/settings_def_updater_backup.h"
#include "settings/settings_def_updater_experimental.h"
#include "settings/settings_def_updater_extract.h"
#include "settings/settings_def_gamemode.h"
#include "settings/settings_def_sustained_performance.h"
#include "settings/settings_def_power_plan.h"
#ifdef HAVE_MENU
#include "settings/settings_def_quick_menu_shaders_view.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_online_updater_view.h"
#endif
#if defined(HAVE_MENU) && defined(HAVE_SMBCLIENT)
#include "settings/settings_def_settings_show_smb.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_MIST
#include "settings/settings_def_settings_show_steam.h"
#endif
#endif
#ifdef HAVE_NETWORKING
#include "settings/settings_def_network_ondemand_thumbnails.h"
#endif
#include "settings/settings_def_network_stdin_cmd.h"
#include "settings/settings_def_privacy_discord.h"
#include "settings/settings_def_privacy_location.h"
#include "settings/settings_def_privacy_camera.h"
#ifdef HAVE_MENU
#include "settings/settings_def_menu_core_updater_view.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_restart_view.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_thumbnail_background.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_menu_start_screen.h"
#endif
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_content_settings_view.h"
#endif
#ifdef HAVE_THREADS
#include "settings/settings_def_menu_threaded_data.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_wraparound.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_horizontal_animation.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_show_full_paths.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_menu_rgui_transparency.h"
#endif
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_wallpaper.h"
#endif
#include "settings/settings_def_runahead_warnings.h"
#include "settings/settings_def_input_auto_mouse_grab.h"
#if defined(HAVE_DINPUT) || defined(HAVE_WINRAWINPUT)
#include "settings/settings_def_input_nowinkey.h"
#endif
#include "settings/settings_def_overlay_enable.h"
#ifdef HAVE_MICROPHONE
#include "settings/settings_def_microphone.h"
#endif
#include "settings/settings_def_audio_sync.h"
#include "settings/settings_def_audio_enable.h"
#include "settings/settings_def_ui_menubar.h"
#include "settings/settings_def_video_window_decorations.h"
#include "settings/settings_def_video_srgb.h"
#ifdef WIIU
#include "settings/settings_def_video_wiiu_drc.h"
#endif
#include "settings/settings_def_shader_watch.h"
#if defined(DINGUX)
#include "settings/settings_def_video_dingux_ipu.h"
#endif
#include "settings/settings_def_video_notch.h"
#ifdef HAVE_MENU
#ifdef HAVE_MIST
#include "settings/settings_def_menu_steam.h"
#endif
#endif
#ifdef ANDROID
#include "settings/settings_def_input_android_workaround.h"
#endif
#include "settings/settings_def_video_frame_time_sample.h"
#include "settings/settings_def_video_adaptive_vsync.h"
#include "settings/settings_def_video_gl_direct_spirv.h"
#include "settings/settings_def_shader_compiler.h"
#include "settings/settings_def_video_smooth.h"
#include "settings/settings_def_frame_time_counter.h"
#include "settings/settings_def_menu_filebrowser.h"
#include "settings/settings_def_video_filter_rotation.h"
#ifdef HAVE_CHEEVOS
#include "settings/settings_def_cheevos.h"
#endif
#include "settings/settings_def_video_suspend_screensaver.h"
#ifdef HAVE_CHEEVOS
#include "settings/settings_def_cheevos_visibility.h"
#endif
#include "settings/settings_def_ui_focus.h"
#include "settings/settings_def_multimedia.h"
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_menu_rgui_thumbnails.h"
#endif
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_power_views.h"
#endif
#include "settings/settings_def_recording_video.h"
#include "settings/settings_def_input_backtouch.h"
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_menu_rgui_layout.h"
#endif
#endif
#include "settings/settings_def_cheats_apply.h"
#include "settings/settings_def_shader_preset.h"
#ifdef UDEV_TOUCH_SUPPORT
#include "settings/settings_def_input_vmouse.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_desktop.h"
#endif
#ifdef GEKKO
#include "settings/settings_def_video_gamecube.h"
#endif
#include "settings/settings_def_menu_sounds.h"
#ifdef HAVE_MENU
#include "settings/settings_def_menu_main_views.h"
#include "settings/settings_def_menu_quick_views.h"
#include "settings/settings_def_menu_settings_views.h"
#endif
#include "settings/settings_def_video_bias.h"
#include "settings/settings_def_video_window.h"
#undef SETTINGS_DEF_CONFIG_PASS
#undef S_BOOL
#undef S_BOOL_NS
#undef S_BOOL_H
#undef S_BOOL_NS_H
#undef S_UINT
#undef S_UINT_NS
#undef S_UINT_H
#undef S_UINT_NS_H
#undef S_INT
#undef S_INT_NS
#undef S_INT_H
#undef S_INT_NS_H
#undef S_FLOAT
#undef S_FLOAT_NS
#undef S_FLOAT_H
#undef S_FLOAT_NS_H
#undef S_STRING
#undef S_STRING_NS
#undef S_STRING_H
#undef S_STRING_NS_H
#undef S_DIR
#undef S_DIR_NS
#undef S_DIR_H
#undef S_DIR_NS_H
#undef S_STRING_P
#undef S_STRING_P_NS
#undef S_STRING_P_H
#undef S_STRING_P_NS_H
#undef S_PATH
#undef S_PATH_NS
#undef S_PATH_H
#undef S_PATH_NS_H
#undef S_PATH_DS
#undef S_PATH_DS_NS
#undef S_PATH_DS_H
#undef S_PATH_DS_NS_H
#undef S_ACTION
#undef S_ACTION_NS
#undef S_ACTION_H
#undef S_ACTION_NS_H
#undef S_BOOL_EX
#undef S_BOOL_EX_NS
#undef S_BOOL_EX_H
#undef S_BOOL_EX_NS_H
#undef S_UINT_EX
#undef S_UINT_EX_NS
#undef S_UINT_EX_H
#undef S_UINT_EX_NS_H
#undef S_INT_EX
#undef S_INT_EX_NS
#undef S_INT_EX_H
#undef S_INT_EX_NS_H
#undef S_FLOAT_EX
#undef S_FLOAT_EX_NS
#undef S_FLOAT_EX_H
#undef S_FLOAT_EX_NS_H
#undef S_ACTION_EX
#undef S_ACTION_EX_NS
#undef S_ACTION_EX_H
#undef S_ACTION_EX_NS_H
#undef S_BOOL_LV
#undef S_BOOL_LV_NS
#undef S_BOOL_LV_H
#undef S_BOOL_LV_NS_H
#undef S_FLOAT_LV
#undef S_FLOAT_LV_NS
#undef S_FLOAT_LV_H
#undef S_FLOAT_LV_NS_H
#undef S_STRING_LV
#undef S_STRING_LV_NS
#undef S_STRING_LV_H
#undef S_STRING_LV_NS_H
#undef S_ACTION_LV
#undef S_ACTION_LV_NS
#undef S_ACTION_LV_H
#undef S_ACTION_LV_NS_H
#undef S_INT_AT
#undef S_INT_AT_NS
#undef S_INT_AT_H
#undef S_INT_AT_NS_H
#undef S_UINT_AT_EX
#undef S_UINT_AT_EX_NS
#undef S_UINT_AT_EX_H
#undef S_UINT_AT_EX_NS_H
   CFG_ROW(uints.audio_latency_floor, AUDIO_LATENCY_FLOOR, DEFAULT_AUDIO_LATENCY_FLOOR),
   CFG_ROW(uints.core_updater_auto_backup_history_size, CORE_UPDATER_AUTO_BACKUP_HISTORY_SIZE, DEFAULT_CORE_UPDATER_AUTO_BACKUP_HISTORY_SIZE),
   CFG_ROW(uints.frontend_log_level, FRONTEND_LOG_LEVEL, DEFAULT_FRONTEND_LOG_LEVEL),
   CFG_ROW(uints.run_ahead_frames, RUN_AHEAD_FRAMES, DEFAULT_RUN_AHEAD_FRAMES),
#ifdef HAVE_MENU
#ifdef HAVE_XMB
   CFG_ROW(uints.menu_xmb_thumbnail_scale_factor, MENU_XMB_THUMBNAIL_SCALE_FACTOR, DEFAULT_XMB_THUMBNAIL_SCALE_FACTOR),
#endif
#endif
#ifdef HAVE_NETWORKING
   CFG_ROW(uints.netplay_input_latency_frames_min, NETPLAY_INPUT_LATENCY_FRAMES_MIN, 0),
   CFG_ROW(uints.netplay_input_latency_frames_range, NETPLAY_INPUT_LATENCY_FRAMES_RANGE, 0),
   CFG_ROW(uints.streaming_mode, STREAMING_MODE, STREAMING_MODE_TWITCH),
#endif
#if defined(HAVE_OVERLAY)
   CFG_ROW(uints.input_osk_overlay_theme, OSK_OVERLAY_THEME, OVERLAY_KEYBOARD_CLASSIC),
   CFG_ROW(uints.input_overlay_abxy_diagonal_sensitivity, INPUT_OVERLAY_ABXY_DIAGONAL_SENSITIVITY, DEFAULT_OVERLAY_ABXY_DIAGONAL_SENSITIVITY),
   CFG_ROW(uints.input_overlay_abxy_method, INPUT_OVERLAY_ABXY_METHOD, DEFAULT_OVERLAY_ABXY_METHOD),
   CFG_ROW(uints.input_overlay_editor_map_size, INPUT_OVERLAY_EDITOR_MAP_SIZE, 20),
   CFG_ROW(uints.input_overlay_editor_map_corner, INPUT_OVERLAY_EDITOR_MAP_CORNER, 0),
   CFG_ROW(uints.input_overlay_editor_grid_divisions, INPUT_OVERLAY_EDITOR_GRID_DIVISIONS, 20),
   CFG_ROW(uints.input_overlay_editor_snap_radius, INPUT_OVERLAY_EDITOR_SNAP_RADIUS, 6),
   CFG_ROW(uints.input_overlay_analog_recenter_zone, INPUT_OVERLAY_ANALOG_RECENTER_ZONE, DEFAULT_INPUT_OVERLAY_ANALOG_RECENTER_ZONE),
   CFG_ROW(uints.input_overlay_contact_scale, INPUT_OVERLAY_CONTACT_SCALE, DEFAULT_OVERLAY_CONTACT_SCALE),
   CFG_ROW(uints.input_overlay_dpad_diagonal_sensitivity, INPUT_OVERLAY_DPAD_DIAGONAL_SENSITIVITY, DEFAULT_OVERLAY_DPAD_DIAGONAL_SENSITIVITY),
   CFG_ROW(uints.input_overlay_dpad_method, INPUT_OVERLAY_DPAD_METHOD, DEFAULT_OVERLAY_DPAD_METHOD),
   CFG_ROW(uints.input_overlay_show_inputs, INPUT_OVERLAY_SHOW_INPUTS, DEFAULT_OVERLAY_SHOW_INPUTS),
   CFG_ROW(uints.input_overlay_show_inputs_port, INPUT_OVERLAY_SHOW_INPUTS_PORT, DEFAULT_OVERLAY_SHOW_INPUTS_PORT),
#endif
#ifdef HAVE_COMMAND
   CFG_ROW(uints.network_cmd_port, NETWORK_CMD_PORT, DEFAULT_NETWORK_CMD_PORT),
#endif
#ifdef HAVE_NETWORKGAMEPAD
   CFG_ROW(uints.network_remote_base_port, NETWORK_REMOTE_PORT, DEFAULT_NETWORK_REMOTE_BASE_PORT),
#endif
#ifdef HAVE_CHEEVOS
   CFG_ROW(uints.cheevos_appearance_anchor, CHEEVOS_APPEARANCE_ANCHOR, DEFAULT_CHEEVOS_APPEARANCE_ANCHOR),
#endif
   { 0 }
};
CONFIG_ROWS_ADD(uint, unsigned)

static struct config_uint_setting *populate_settings_uint_into(
      settings_t *settings, int *size, struct config_uint_setting *tmp)
{
   unsigned count                     = 0;
   unsigned cap                         = SETTINGS_UINT_COUNT_MAX;

   if (!tmp)
      return NULL;

#ifdef HAVE_XMB
   SETTING_UINT("xmb_core_slider_thumb", &settings->uints.xmb_core_slider_thumb, true, 2, false);
   SETTING_UINT("xmb_core_slider_track", &settings->uints.xmb_core_slider_track, true, 0, false);
   SETTING_UINT("xmb_main_hidden", &settings->uints.xmb_main_hidden, true, 0, false);
   SETTING_UINT("xmb_main_icon_size", &settings->uints.xmb_main_icon_size, true, 100, false);
   SETTING_UINT("xmb_main_row_height", &settings->uints.xmb_main_row_height, true, 100, false);
   SETTING_UINT("xmb_main_spacing", &settings->uints.xmb_main_spacing, true, 100, false);
   SETTING_UINT("xmb_playlist_layout", &settings->uints.xmb_playlist_layout, true, 0, false);
#endif
#ifdef HAVE_OZONE
   SETTING_UINT("ozone_home_thumbnail_size", &settings->uints.ozone_home_thumbnail_size, true, 100, false);
   SETTING_UINT("ozone_classic_hidden", &settings->uints.ozone_classic_hidden, true, 0, false);
   SETTING_UINT("ozone_classic_icon_size", &settings->uints.ozone_classic_icon_size, true, 100, false);
   SETTING_UINT("ozone_classic_row_height", &settings->uints.ozone_classic_row_height, true, 100, false);
   SETTING_UINT("ozone_classic_spacing", &settings->uints.ozone_classic_spacing, true, 100, false);
   SETTING_UINT("ozone_home_button_shapes", &settings->uints.ozone_home_button_shapes, true, 0, false);
#endif
   SETTING_UINT("ozone_image_zoom_out", &settings->uints.ozone_image_layout[0], true, 0, false);
   SETTING_UINT("ozone_image_zoom_in", &settings->uints.ozone_image_layout[1], true, 0, false);
   SETTING_UINT("ozone_image_previous_page", &settings->uints.ozone_image_layout[2], true, 0, false);
   SETTING_UINT("ozone_image_next_page", &settings->uints.ozone_image_layout[3], true, 0, false);
   SETTING_UINT("ozone_image_previous_chapter", &settings->uints.ozone_image_layout[4], true, 0, false);
   SETTING_UINT("ozone_image_next_chapter", &settings->uints.ozone_image_layout[5], true, 0, false);
   SETTING_UINT("ozone_image_spread", &settings->uints.ozone_image_layout[6], true, 0, false);
   SETTING_UINT("ozone_image_shaders", &settings->uints.ozone_image_layout[7], true, 0, false);
   SETTING_UINT("ozone_image_hidden_bars", &settings->uints.ozone_image_layout[8], true, 0, false);
   SETTING_UINT("ozone_core_slider_thumb", &settings->uints.ozone_core_slider_thumb, true, 2, false);
   SETTING_UINT("ozone_core_slider_track", &settings->uints.ozone_core_slider_track, true, 0, false);
   SETTING_UINT("ozone_grid_slider_track", &settings->uints.ozone_grid_slider_track, true, 0, false);
   SETTING_UINT("ozone_grid_slider", &settings->uints.ozone_grid_slider, true, 0, false);
   SETTING_UINT("ozone_image_button_shapes", &settings->uints.ozone_image_layout[9], true, 0, false);
   SETTING_UINT("media_control_play_layout", &settings->uints.media_control_layout[0], true, 0, false);
   SETTING_UINT("media_control_rewind_layout", &settings->uints.media_control_layout[1], true, 0, false);
   SETTING_UINT("media_control_forward_layout", &settings->uints.media_control_layout[2], true, 0, false);
   SETTING_UINT("media_control_stop_layout", &settings->uints.media_control_layout[3], true, 0, false);
   SETTING_UINT("media_control_previous_layout", &settings->uints.media_control_layout[4], true, 0, false);
   SETTING_UINT("media_control_next_layout", &settings->uints.media_control_layout[5], true, 0, false);
   SETTING_UINT("media_control_settings_layout", &settings->uints.media_control_layout[6], true, 0, false);
   SETTING_UINT("media_control_audio_layout", &settings->uints.media_control_layout[7], true, 0, false);
   SETTING_UINT("media_control_subtitles_layout", &settings->uints.media_control_layout[8], true, 0, false);
   SETTING_UINT("media_control_shaders_layout", &settings->uints.media_control_layout[9], true, 0, false);
   SETTING_UINT("media_control_timeline_layout", &settings->uints.media_control_layout[10], true, 0, false);
   SETTING_UINT("media_control_clock_layout", &settings->uints.media_control_layout[11], true, 0, false);
   SETTING_UINT("media_control_track_layout", &settings->uints.media_control_layout[12], true, 0, false);
#define MEDIA_APPEARANCE(key, i) \
   SETTING_UINT("media_control_" key "_appearance", &settings->uints.media_control_appearance[i], true, 0, false)
   MEDIA_APPEARANCE("play", 0);
   MEDIA_APPEARANCE("rewind", 1);
   MEDIA_APPEARANCE("forward", 2);
   MEDIA_APPEARANCE("stop", 3);
   MEDIA_APPEARANCE("previous", 4);
   MEDIA_APPEARANCE("next", 5);
   MEDIA_APPEARANCE("settings", 6);
   MEDIA_APPEARANCE("audio", 7);
   MEDIA_APPEARANCE("subtitles", 8);
   MEDIA_APPEARANCE("shaders", 9);
   MEDIA_APPEARANCE("timeline", 10);
#define MEDIA_SHORTCUT(n) \
   SETTING_UINT("media_control_shortcut_" #n "_layout", &settings->uints.media_control_layout[12+n], true, 0, false); \
   SETTING_UINT("media_control_shortcut_" #n, &settings->uints.media_control_shortcut[n-1], true, 0, false); \
   MEDIA_APPEARANCE("shortcut_" #n, 12+n)
   MEDIA_SHORTCUT(1);
   MEDIA_SHORTCUT(2);
   MEDIA_SHORTCUT(3);
   MEDIA_SHORTCUT(4);
   MEDIA_SHORTCUT(5);
   MEDIA_SHORTCUT(6);
   MEDIA_SHORTCUT(7);
   MEDIA_SHORTCUT(8);
   MEDIA_SHORTCUT(9);
   MEDIA_SHORTCUT(10);
   MEDIA_SHORTCUT(11);
   MEDIA_SHORTCUT(12);
   MEDIA_SHORTCUT(13);
   MEDIA_SHORTCUT(14);
   MEDIA_SHORTCUT(15);
   MEDIA_SHORTCUT(16);
   MEDIA_SHORTCUT(17);
   MEDIA_SHORTCUT(18);
   MEDIA_SHORTCUT(19);
   MEDIA_SHORTCUT(20);
   MEDIA_SHORTCUT(21);
   MEDIA_SHORTCUT(22);
   MEDIA_SHORTCUT(23);
   MEDIA_SHORTCUT(24);
   MEDIA_SHORTCUT(25);
   MEDIA_SHORTCUT(26);
   MEDIA_SHORTCUT(27);
   MEDIA_SHORTCUT(28);
   MEDIA_SHORTCUT(29);
   MEDIA_SHORTCUT(30);
   MEDIA_SHORTCUT(31);
   MEDIA_SHORTCUT(32);
#undef MEDIA_SHORTCUT
#undef MEDIA_APPEARANCE
   SETTING_UINT("media_control_style", &settings->uints.media_control_style, true, 0, false);
#ifdef HAVE_NFSCLIENT
   SETTING_UINT("nfs_timeout",                   &settings->uints.nfs_timeout, true, DEFAULT_NFS_TIMEOUT, false);
   SETTING_UINT("nfs_num_contexts",              &settings->uints.nfs_num_contexts, true, DEFAULT_NFS_NUM_CONTEXTS, false);
   SETTING_UINT("nfs_port",                      &settings->uints.nfs_port, true, DEFAULT_NFS_PORT, false);
   SETTING_UINT("nfs_mount_port",                &settings->uints.nfs_mount_port, true, DEFAULT_NFS_MOUNT_PORT, false);
   SETTING_UINT("nfs_version",                   &settings->uints.nfs_version, true, DEFAULT_NFS_VERSION, false);
   SETTING_UINT("nfs_readahead",                 &settings->uints.nfs_readahead, true, DEFAULT_NFS_READAHEAD, false);
#endif
#ifdef HAVE_MENU
   SETTING_UINT("menu_thumbnails",               &settings->uints.gfx_thumbnails, true, DEFAULT_GFX_THUMBNAILS_DEFAULT, false);
   SETTING_UINT("menu_left_thumbnails",          &settings->uints.menu_left_thumbnails, true, DEFAULT_MENU_LEFT_THUMBNAILS_DEFAULT, false);
#ifdef HAVE_OZONE
#endif
   SETTING_UINT("menu_icon_thumbnails",          &settings->uints.menu_icon_thumbnails, true, DEFAULT_MENU_ICON_THUMBNAILS_DEFAULT, false);
#ifdef HAVE_XMB
   SETTING_UINT("menu_xmb_animation_opening_main_menu",    &settings->uints.menu_xmb_animation_opening_main_menu, true, DEFAULT_XMB_ANIMATION, false);
   SETTING_UINT("menu_xmb_animation_horizontal_highlight", &settings->uints.menu_xmb_animation_horizontal_highlight, true, DEFAULT_XMB_ANIMATION, false);
   SETTING_UINT("menu_xmb_animation_move_up_down",         &settings->uints.menu_xmb_animation_move_up_down, true, DEFAULT_XMB_ANIMATION, false);
   SETTING_UINT("menu_shader_pipeline",          &settings->uints.menu_xmb_shader_pipeline, true, DEFAULT_MENU_SHADER_PIPELINE, false);
#endif
#endif /* HAVE_MENU */

#ifdef HAVE_GFX_WIDGETS
#ifdef HAVE_CHEEVOS
   SETTING_UINT("widget_tracker_position", &settings->uints.widget_tracker_position, true, DEFAULT_WIDGET_TRACKER_POSITION, false);
   SETTING_UINT("widget_tracker_score_color", &settings->uints.widget_tracker_score_color, true, DEFAULT_WIDGET_TRACKER_COLOR, false);
   SETTING_UINT("widget_tracker_progress_color", &settings->uints.widget_tracker_progress_color, true, DEFAULT_WIDGET_TRACKER_COLOR, false);
   SETTING_UINT("widget_unlock_title_color", &settings->uints.widget_unlock_title_color, true, DEFAULT_WIDGET_UNLOCK_TITLE_COLOR, false);
   SETTING_UINT("widget_unlock_name_color", &settings->uints.widget_unlock_name_color, true, DEFAULT_WIDGET_UNLOCK_NAME_COLOR, false);
#endif
   SETTING_UINT("widget_shot_position", &settings->uints.widget_shot_position, true, DEFAULT_WIDGET_SHOT_POSITION, false);
   SETTING_UINT("widget_shot_title_color", &settings->uints.widget_shot_title_color, true, DEFAULT_WIDGET_SHOT_TITLE_COLOR, false);
   SETTING_UINT("widget_shot_name_color", &settings->uints.widget_shot_name_color, true, DEFAULT_WIDGET_SHOT_NAME_COLOR, false);
   SETTING_UINT("widget_load_title_color",       &settings->uints.widget_load_title_color, true, DEFAULT_WIDGET_LOAD_TITLE_COLOR, false);
   SETTING_UINT("widget_load_system_color",      &settings->uints.widget_load_system_color, true, DEFAULT_WIDGET_LOAD_SYSTEM_COLOR, false);
   SETTING_UINT("widget_notification_color",     &settings->uints.widget_notification_color, true, DEFAULT_WIDGET_NOTIFICATION_COLOR, false);
   SETTING_UINT("widget_playback_position", &settings->uints.widget_playback_position, true, DEFAULT_WIDGET_PLAYBACK_POSITION, false);
   SETTING_UINT("widget_status_position", &settings->uints.widget_status_position, true, DEFAULT_WIDGET_STATUS_POSITION, false);
   SETTING_UINT("widget_playback_color", &settings->uints.widget_playback_color, true, DEFAULT_WIDGET_PLAYBACK_COLOR, false);
   SETTING_UINT("widget_status_color", &settings->uints.widget_status_color, true, DEFAULT_WIDGET_STATUS_COLOR, false);
   SETTING_UINT("widget_stats_position", &settings->uints.widget_stats_position, true, DEFAULT_WIDGET_STATS_POSITION, false);
   SETTING_UINT("widget_stats_color", &settings->uints.widget_stats_color, true, DEFAULT_WIDGET_STATS_COLOR, false);
   SETTING_UINT("widget_core_message_color",     &settings->uints.widget_core_message_color, true, DEFAULT_WIDGET_CORE_MESSAGE_COLOR, false);
#endif

   SETTING_UINT("audio_out_rate",                &settings->uints.audio_output_sample_rate, true, DEFAULT_OUTPUT_RATE, false);
   SETTING_UINT("audio_latency",                 &settings->uints.audio_latency, false, 0 /* TODO */, false);


#ifdef HAVE_MICROPHONE
   SETTING_UINT("microphone_latency",            &settings->uints.microphone_latency, false, 0 /* TODO */, false);
   SETTING_UINT("microphone_rate",               &settings->uints.microphone_sample_rate, true, DEFAULT_INPUT_RATE, false);
#endif

   SETTING_UINT_HALF("custom_viewport_width",    &settings->video_vp_custom.dims, CFG_HALF_HI, false, 0 /* TODO */, false);
   SETTING_UINT_HALF("custom_viewport_height",   &settings->video_vp_custom.dims, CFG_HALF_LO, false, 0 /* TODO */, false);
   SETTING_UINT_HALF("custom_viewport_vertical_width",    &settings->video_vp_custom_vertical.dims, CFG_HALF_HI, false, 0, false);
   SETTING_UINT_HALF("custom_viewport_vertical_height",   &settings->video_vp_custom_vertical.dims, CFG_HALF_LO, false, 0, false);
   SETTING_UINT_HALF("video_windowed_position_width",  &settings->uints.window_position_dims, CFG_HALF_HI, true, DEFAULT_WINDOW_WIDTH, false);
   SETTING_UINT_HALF("video_windowed_position_height", &settings->uints.window_position_dims, CFG_HALF_LO, true, DEFAULT_WINDOW_HEIGHT, false);
   /* The auto-resize ceiling was config-bound through the S_UINT pass,
    * which binds &settings->uints.<field> by name; its pair is one
    * word now, so these two rows are literal like the pair above. */
   SETTING_UINT_HALF("video_window_auto_width_max",  &settings->uints.window_auto_dims_max, CFG_HALF_HI, true, DEFAULT_WINDOW_AUTO_WIDTH_MAX, false);
   SETTING_UINT_HALF("video_window_auto_height_max", &settings->uints.window_auto_dims_max, CFG_HALF_LO, true, DEFAULT_WINDOW_AUTO_HEIGHT_MAX, false);
#if (defined(HAVE_QT) || defined(HAVE_COCOA) || (defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)))
   /* The desktop companion's saved geometry, bound through the
    * S_UINT_EX pass until its two pairs became two words. The four
    * keys are unchanged -- tools/companion_qt_persist_test.sh reads
    * them out of the written retroarch.cfg by name. */
   SETTING_UINT_HALF("desktop_menu_window_x",      &settings->uints.desktop_menu_window_pos,  CFG_HALF_HI, true, 0, false);
   SETTING_UINT_HALF("desktop_menu_window_y",      &settings->uints.desktop_menu_window_pos,  CFG_HALF_LO, true, 0, false);
   SETTING_UINT_HALF("desktop_menu_window_width",  &settings->uints.desktop_menu_window_dims, CFG_HALF_HI, true, 0, false);
   SETTING_UINT_HALF("desktop_menu_window_height", &settings->uints.desktop_menu_window_dims, CFG_HALF_LO, true, 0, false);
#endif
#ifdef GEKKO
   SETTING_UINT("video_viwidth",                    &settings->uints.video_viwidth, true, DEFAULT_VIDEO_VI_WIDTH, false);
#endif
#if defined(GEKKO) || defined(_XBOX360)
   SETTING_UINT("gamma_correction",                 &settings->uints.video_gamma, true, DEFAULT_GAMMA, false);
#endif
#ifdef PS2
   /* An entry of the PS2 driver's mode table: its modes are told apart
    * by more than their size. */
   SETTING_UINT("current_resolution_id",            &settings->uints.video_ps2_mode, true, 0, false);
#endif
#ifdef _XBOX1
   SETTING_UINT("flicker_filter_index",             &settings->uints.video_flicker_filter, true, DEFAULT_FLICKER_FILTER, false);
#endif
#if defined(HAVE_MICROPHONE) && !defined(RARCH_MOBILE)
   /* Its label exists on mobile only, so its def row does too. */
   SETTING_UINT("microphone_block_frames",      &settings->uints.microphone_block_frames, true, 0, false);
#endif
   count = config_uint_rows_add(tmp, count, cap, settings);

   SETTING_UINT("video_stream_port",             &settings->uints.video_stream_port, true, RARCH_STREAM_DEFAULT_PORT, false);
   SETTING_UINT("video_record_scale_factor",     &settings->uints.video_record_scale_factor, true, 1, false);
   SETTING_UINT("video_stream_scale_factor",     &settings->uints.video_stream_scale_factor, true, 1, false);

   SETTING_UINT("video_hdr_mode",                &settings->uints.video_hdr_mode, true, DEFAULT_VIDEO_HDR_MODE, false);
   SETTING_UINT("video_swapchain_bit_depth",     &settings->uints.video_swapchain_bit_depth, true, DEFAULT_VIDEO_SWAPCHAIN_BIT_DEPTH, false);

#ifdef ANDROID
   SETTING_UINT("input_stylus_pressure_sensitivity", &settings->uints.input_stylus_pressure_sensitivity, true, DEFAULT_INPUT_STYLUS_PRESSURE_SENSITIVITY, false);
   SETTING_UINT("input_sensor_orientation",          &settings->uints.input_sensor_orientation, true, 0, false);
#else
   SETTING_UINT("input_sensor_orientation",          &settings->uints.input_sensor_orientation, true, 1, false);
#endif


#ifdef HAVE_LIBNX
   SETTING_UINT("split_joycon_p1",               &settings->uints.input_split_joycon[0], true, 0, false);
   SETTING_UINT("split_joycon_p2",               &settings->uints.input_split_joycon[1], true, 0, false);
   SETTING_UINT("split_joycon_p3",               &settings->uints.input_split_joycon[2], true, 0, false);
   SETTING_UINT("split_joycon_p4",               &settings->uints.input_split_joycon[3], true, 0, false);
   SETTING_UINT("split_joycon_p5",               &settings->uints.input_split_joycon[4], true, 0, false);
   SETTING_UINT("split_joycon_p6",               &settings->uints.input_split_joycon[5], true, 0, false);
   SETTING_UINT("split_joycon_p7",               &settings->uints.input_split_joycon[6], true, 0, false);
   SETTING_UINT("split_joycon_p8",               &settings->uints.input_split_joycon[7], true, 0, false);
#endif


#ifdef HAVE_NETWORKING
   SETTING_UINT("netplay_ip_port",                    &settings->uints.netplay_port, true, RARCH_DEFAULT_PORT, false);
   SETTING_OVERRIDE(RARCH_OVERRIDE_SETTING_NETPLAY_IP_PORT);
#endif

#ifdef HAVE_LANGEXTRA
   SETTING_UINT("user_language",                 msg_hash_get_uint(MSG_HASH_USER_LANGUAGE), true, frontend_driver_get_user_language(), false);
#endif
#if !defined(__APPLE__) && !defined(ANDROID)
   SETTING_UINT("bundle_assets_extract_version_current", &settings->uints.bundle_assets_extract_version_current, true, 0, false);
#endif
   SETTING_UINT("bundle_assets_extract_last_version",    &settings->uints.bundle_assets_extract_last_version, true, 0, false);



#ifdef HAVE_LIBNX
   SETTING_UINT("libnx_overclock",               &settings->uints.libnx_overclock, true, SWITCH_DEFAULT_CPU_PROFILE, false);
#endif
#ifdef _3DS
   SETTING_UINT("video_3ds_display_mode",        &settings->uints.video_3ds_display_mode, true, DEFAULT_VIDEO_3DS_DISPLAY_MODE, false);
#endif

#ifdef HAVE_LAKKA
   SETTING_UINT("cpu_scaling_mode",              &settings->uints.cpu_scaling_mode,    true,   0, false);
   SETTING_UINT("cpu_min_freq",                  &settings->uints.cpu_min_freq,        true,   1, false);
   SETTING_UINT("cpu_max_freq",                  &settings->uints.cpu_max_freq,        true, ~0U, false);
#endif
#ifdef HAVE_LAKKA_SWITCH
   SETTING_UINT("reboot_payload_kind",           &settings->uints.reboot_payload_kind, true,   0, false);
#endif




   *size = count;

   return tmp;
}

static struct config_uint_setting *populate_settings_uint(
      settings_t *settings, int *size)
{
   return populate_settings_uint_into(settings, size,
         (struct config_uint_setting*)calloc(SETTINGS_UINT_COUNT_MAX,
               sizeof(struct config_uint_setting)));
}

static struct config_size_setting *populate_settings_size_into(
      settings_t *settings, int *size, struct config_size_setting *tmp)
{
   unsigned count                     = 0;
   unsigned cap                         = SETTINGS_SIZE_COUNT_MAX;

   if (!tmp)
      return NULL;

   SETTING_SIZE("rewind_buffer_size",            &settings->sizes.rewind_buffer_size, true, DEFAULT_REWIND_BUFFER_SIZE, false);

   *size = count;

   return tmp;
}

static struct config_size_setting *populate_settings_size(
      settings_t *settings, int *size)
{
   return populate_settings_size_into(settings, size,
         (struct config_size_setting*)calloc(SETTINGS_SIZE_COUNT_MAX,
               sizeof(struct config_size_setting)));
}

static const struct config_int_row config_int_rows[] = {
/* GENERATED: single-source setting rows (int kind emits here) */
#define S_BOOL(f, T, n, d, sd, df, c, us, sub)
#define S_BOOL_NS(f, T, n, d, sd, df, c, us)
#define S_UINT(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, us, sub)
#define S_UINT_NS(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, us)
#define S_INT(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, us, sub) \
   CFG_ROW(ints.f, T, d),
#define S_INT_NS(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, us) \
   CFG_ROW(ints.f, T, d),
#define S_FLOAT(f, T, n, d, rnd, sd, df, c, mn, mx, st, ok, rp, us, sub)
#define S_FLOAT_NS(f, T, n, d, rnd, sd, df, c, mn, mx, st, ok, rp, us)
#define S_STRING(f, T, n, d, sd, c, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_STRING_NS(f, T, n, d, sd, c, ok, rp, sta, sel, lf, rt, ui, us)
#define S_DIR(f, T, n, d, el, sd, c, sta, us, sub)
#define S_DIR_NS(f, T, n, d, el, sd, c, sta, us)
#define S_STRING_P(f, T, n, d, sd, c, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_STRING_P_NS(f, T, n, d, sd, c, ok, rp, sta, sel, lf, rt, ui, us)
#define S_PATH(f, T, n, d, sd, c, vals, rp, ui, us, sub)
#define S_PATH_NS(f, T, n, d, sd, c, vals, rp, ui, us)
#define S_PATH_DS(f, T, n, df2, sd, c, vals, rp, ui, us, sub)
#define S_PATH_DS_NS(f, T, n, df2, sd, c, vals, rp, ui, us)
#define S_ACTION(T, n, us, sub)
#define S_ACTION_NS(T, n, us)
#define S_BOOL_EX(f, T, n, d, sd, df, c, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_BOOL_EX_NS(f, T, n, d, sd, df, c, ok, rp, sta, sel, lf, rt, ui, us)
#define S_UINT_EX(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_UINT_EX_NS(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, sta, sel, lf, rt, ui, us)
#define S_INT_EX(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, sta, sel, lf, rt, ui, us, sub) \
   CFG_ROW(ints.f, T, d),
#define S_INT_EX_NS(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, sta, sel, lf, rt, ui, us) \
   CFG_ROW(ints.f, T, d),
#define S_FLOAT_EX(f, T, n, d, rnd, sd, df, c, mn, mx, st, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_FLOAT_EX_NS(f, T, n, d, rnd, sd, df, c, mn, mx, st, ok, rp, sta, sel, lf, rt, ui, us)
#define S_ACTION_EX(T, n, sd, ok, rp, c, us, sub)
#define S_ACTION_EX_NS(T, n, sd, ok, rp, c, us)
#define S_BOOL_LV(f, T, TV, n, d, sd, df, c, us, sub)
#define S_BOOL_LV_NS(f, T, TV, n, d, sd, df, c, us)
#define S_FLOAT_LV(f, T, TV, n, d, rnd, sd, df, c, us, sub)
#define S_FLOAT_LV_NS(f, T, TV, n, d, rnd, sd, df, c, us)
#define S_STRING_LV(f, T, TV, n, d, sd, c, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_STRING_LV_NS(f, T, TV, n, d, sd, c, ok, rp, sta, sel, lf, rt, ui, us)
#define S_ACTION_LV(T, TV, n, sd, ok, rp, c, us, sub)
#define S_ACTION_LV_NS(T, TV, n, sd, ok, rp, c, us)
#define S_INT_AT(offs, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, us, sub)
#define S_INT_AT_NS(offs, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, us)
#define S_UINT_AT_EX(offs, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_UINT_AT_EX_NS(offs, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, sta, sel, lf, rt, ui, us)
#define SETTINGS_DEF_CONFIG_PASS
#include "settings/settings_def_video_fullscreen.h"
#include "settings/settings_def_video_sync.h"
#ifdef HAVE_GAME_AI
#include "settings/settings_def_game_ai.h"
#endif
#include "settings/settings_def_services_actions.h"
#include "settings/settings_def_video_driver_actions.h"
#include "settings/settings_def_gpu_index_metal.h"
#include "settings/settings_def_gpu_index_d3d12.h"
#include "settings/settings_def_gpu_index_d3d11.h"
#include "settings/settings_def_gpu_index_d3d10.h"
#include "settings/settings_def_gpu_index_egl_gl.h"
#include "settings/settings_def_aspect_ratio.h"
#include "settings/settings_def_viewport_size.h"
#include "settings/settings_def_quit_visibility.h"
#include "settings/settings_def_widget_scale_fullscreen.h"
#ifdef HAVE_MENU
#include "settings/settings_def_widget_scale.h"
#endif
#include "settings/settings_def_cheevos_account.h"
#include "settings/settings_def_menu_show_restart.h"
#include "settings/settings_def_quit_restart.h"
#include "settings/settings_def_menu_frame_rate.h"
#include "settings/settings_def_video_ctx_scaling.h"
#include "settings/settings_def_input_sensors_extra.h"
#ifdef HAVE_NETWORKING
#include "settings/settings_def_netplay_advanced.h"
#endif
#include "settings/settings_def_menu_main_state.h"
#include "settings/settings_def_playlist_management.h"
#ifdef HAVE_MENU
#include "settings/settings_def_menu_privacy.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_menu_landscape.h"
#endif
#endif
#include "settings/settings_def_cloud_sync_general.h"
#ifdef HAVE_OVERLAY
#include "settings/settings_def_overlay_appearance.h"
#endif
#include "settings/settings_def_notification_views.h"
#ifdef HAVE_MENU
#ifdef HAVE_OZONE
#include "settings/settings_def_ozone_typography.h"
#endif
#endif
#include "settings/settings_def_saving.h"
#include "settings/settings_def_notification_positions.h"
#include "settings/settings_def_menu_main_lists_4.h"
#include "settings/settings_def_menu_main_lists_3.h"
#ifdef HAVE_MENU
#ifdef HAVE_MATERIALUI
#include "settings/settings_def_ozone_extras.h"
#endif
#endif
#include "settings/settings_def_menu_main_lists_2.h"
#ifdef HAVE_OVERLAY
#include "settings/settings_def_overlay_mouse.h"
#endif
#ifdef HAVE_OVERLAY
#include "settings/settings_def_overlay_lightgun.h"
#endif
#include "settings/settings_def_input_turbo_fire.h"
#ifdef _3DS
#include "settings/settings_def_ui_appearance.h"
#endif
#include "settings/settings_def_menu_entry_display.h"
#include "settings/settings_def_crt_switchres.h"
#include "settings/settings_def_video_sdl_display_server.h"
#include "settings/settings_def_audio_state.h"
#include "settings/settings_def_analog_deadzone.h"
#include "settings/settings_def_desktop_menu.h"
#include "settings/settings_def_audio_device.h"
#include "settings/settings_def_ai_service_options.h"
#include "settings/settings_def_video_output_misc.h"
#ifdef HAVE_NETWORKING
#include "settings/settings_def_netplay_visibility.h"
#endif
#ifdef HAVE_MICROPHONE
#include "settings/settings_def_microphone_general.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_startup.h"
#endif
#include "settings/settings_def_accessibility.h"
#include "settings/settings_def_video_refresh_rate.h"
#ifdef HAVE_MENU
#if defined(HAVE_MATERIALUI) || defined(HAVE_XMB) || defined(HAVE_OZONE)
#include "settings/settings_def_menu_header_footer.h"
#endif
#endif
#include "settings/settings_def_logging.h"
#include "settings/settings_def_frame_throttle_general.h"
#include "settings/settings_def_refresh_autoswitch.h"
#include "settings/settings_def_audio_skew.h"
#include "settings/settings_def_wifi.h"
#ifdef HAVE_MIST
#include "settings/settings_def_steam_presence.h"
#endif
#include "settings/settings_def_playlist_sorting.h"
#ifdef HAVE_MENU
#if defined(HAVE_OZONE) || defined(HAVE_XMB)
#include "settings/settings_def_playlist_flags.h"
#endif
#endif
#include "settings/settings_def_notification_enable.h"
#ifdef HAVE_MENU
#include "settings/settings_def_rgui_particle_effect.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_savestate_resume.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_framebuffer_opacity.h"
#endif
#include "settings/settings_def_input_haptics.h"
#include "settings/settings_def_input_general.h"
#ifdef HAVE_MENU
#include "settings/settings_def_ozone_appearance.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_XMB
#include "settings/settings_def_rgui_appearance.h"
#endif
#endif
#include "settings/settings_def_playlist_display.h"
#ifdef HAVE_CHEEVOS
#include "settings/settings_def_cheevos_general.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_appearance.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_visibility.h"
#endif
#ifdef HAVE_NETWORKING
#include "settings/settings_def_netplay_sync.h"
#endif
#ifdef HAVE_MICROPHONE
#ifdef HAVE_WASAPI
#include "settings/settings_def_mic_wasapi.h"
#endif
#endif
#ifdef HAVE_MENU
#ifdef HAVE_OZONE
#include "settings/settings_def_ozone_sidebar.h"
#endif
#endif
#include "settings/settings_def_input_bind_timeouts.h"
#include "settings/settings_def_video_hdr_toggles.h"
#include "settings/settings_def_video_upscaler.h"
#include "settings/settings_def_vulkan_driver_path.h"
#include "settings/settings_def_video_stereo.h"
#include "settings/settings_def_video_headset.h"
#include "settings/settings_def_rewind.h"
#include "settings/settings_def_playlist_history.h"
#ifdef HAVE_MENU
#include "settings/settings_def_menu_scroll.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_XMB
#include "settings/settings_def_menu_thumbnails.h"
#endif
#endif
#include "settings/settings_def_input_turbo.h"
#include "settings/settings_def_frame_delay.h"
#ifdef HAVE_WASAPI
#include "settings/settings_def_audio_wasapi.h"
#endif
#include "settings/settings_def_audio_resampler_quality.h"
#ifdef HAVE_MENU
#include "settings/settings_def_wallpaper_opacity.h"
#endif
#ifdef HAVE_OVERLAY
#include "settings/settings_def_overlay_opacity.h"
#endif
#ifdef HAVE_MENU
#if !(defined(RARCH_CONSOLE) || defined(RARCH_MOBILE))
#include "settings/settings_def_widget_scale_windowed.h"
#endif
#endif
#include "settings/settings_def_video_hdr.h"
#ifdef HAVE_WINDOW_OFFSET
#include "settings/settings_def_video_window_offset.h"
#endif
#include "settings/settings_def_vulkan_gpu_index.h"
#ifdef HAVE_SMBCLIENT
#include "settings/settings_def_smb_client_auth.h"
#endif
#include "settings/settings_def_midi_volume.h"
#ifdef HAVE_NETWORKING
#include "settings/settings_def_netplay_ports.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_rgui_thumbnail_downscale.h"
#endif
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_thumbnail_upscale.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_XMB
#include "settings/settings_def_xmb_color_theme.h"
#endif
#endif
#include "settings/settings_def_xmb_shader_pipeline.h"
#include "settings/settings_def_xmb_animations.h"
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_rgui_color_theme.h"
#endif
#endif
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_rgui_aspect.h"
#endif
#endif
#ifdef HAVE_MENU
#ifdef HAVE_PIX16
#include "settings/settings_def_pix16.h"
#endif
#endif
#include "settings/settings_def_record_threads.h"
#include "settings/settings_def_stream_quality.h"
#include "settings/settings_def_record_quality.h"
#include "settings/settings_def_input_touch_scale.h"
#ifdef GEKKO
#include "settings/settings_def_input_mouse_scale.h"
#endif
#include "settings/settings_def_black_frame_insertion.h"
#include "settings/settings_def_shader_delay.h"
#include "settings/settings_def_shader_simulated_resolution.h"
#include "settings/settings_def_screen_brightness.h"
#include "settings/settings_def_video_rotation.h"
#include "settings/settings_def_video_monitor_index.h"
#include "settings/settings_def_rewind_step.h"
#ifdef ANDROID
#include "settings/settings_def_frame_throttle_slowmotion.h"
#endif
#include "settings/settings_def_frame_throttle_fastforward.h"
#if defined(DINGUX)
#if defined(RS90) || defined(MIYOO)
#include "settings/settings_def_dingux_rs90.h"
#endif
#endif
#if defined(DINGUX)
#if defined(DINGUX_BETA)
#include "settings/settings_def_dingux_refresh_rate.h"
#endif
#endif
#if defined(DINGUX)
#include "settings/settings_def_dingux_ipu.h"
#endif
#include "settings/settings_def_ai_service.h"
#include "settings/settings_def_video_window_custom_size.h"
#include "settings/settings_def_video_window_save_position.h"
#include "settings/settings_def_user_language_action.h"
#ifdef _3DS
#include "settings/settings_def_3ds_bottom_lcd.h"
#endif
#ifdef HAVE_OVERLAY
#include "settings/settings_def_overlay_auto_scale.h"
#endif
#include "settings/settings_def_notification_widgets.h"
#ifdef HAVE_SMBCLIENT
#include "settings/settings_def_smb_client.h"
#endif
#ifdef HAVE_NETWORKING
#ifdef HAVE_NETWORKGAMEPAD
#include "settings/settings_def_netplay_stateless.h"
#endif
#endif
#include "settings/settings_def_audio_format.h"
#include "settings/settings_def_menu_main_actions_12.h"
#include "settings/settings_def_menu_main_actions_11.h"
#include "settings/settings_def_menu_main_actions_10.h"
#include "settings/settings_def_audio_asio_action.h"
#ifdef HAVE_COMMAND
#include "settings/settings_def_netplay_nat.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_ex_pilot.h"
#endif
#include "settings/settings_def_accounts_streaming.h"
#include "settings/settings_def_accounts_cheevos.h"
#include "settings/settings_def_power_action.h"
#include "settings/settings_def_netplay_action.h"
#include "settings/settings_def_video_actions_5.h"
#include "settings/settings_def_video_actions_3.h"
#include "settings/settings_def_input_actions.h"
#include "settings/settings_def_video_actions_2.h"
#include "settings/settings_def_video_actions_1.h"
#include "settings/settings_def_saving_actions.h"
#include "settings/settings_def_menu_main_actions_9.h"
#include "settings/settings_def_menu_main_actions_8.h"
#include "settings/settings_def_menu_main_actions_7.h"
#include "settings/settings_def_menu_main_actions_6.h"
#include "settings/settings_def_menu_main_actions_5.h"
#include "settings/settings_def_menu_main_actions_4.h"
#include "settings/settings_def_menu_main_actions_2.h"
#include "settings/settings_def_menu_main_actions_3.h"
#include "settings/settings_def_menu_main_actions_1.h"
#include "settings/settings_def_user_identity.h"
#include "settings/settings_def_netplay_passwords.h"
#include "settings/settings_def_netplay_server.h"
#include "settings/settings_def_recording_paths.h"
#include "settings/settings_def_streaming_paths.h"
#include "settings/settings_def_settings_password.h"
#include "settings/settings_def_kiosk_password.h"
#include "settings/settings_def_ozone_font_path.h"
#include "settings/settings_def_xmb_font_path.h"
#include "settings/settings_def_rgui_theme_path.h"
#include "settings/settings_def_overlay_preset_path.h"
#include "settings/settings_def_notification_font_path.h"
#include "settings/settings_def_menu_wallpaper_path.h"
#include "settings/settings_def_audio_dsp_path.h"
#include "settings/settings_def_nfc_tag_path.h"
#include "settings/settings_def_video_filter_path.h"
#include "settings/settings_def_dir_user.h"
#include "settings/settings_def_dir_core.h"
#include "settings/settings_def_dir_cache_log.h"
#include "settings/settings_def_cloud_sync_s3.h"
#include "settings/settings_def_cloud_sync_webdav.h"
#ifdef HAVE_MICROPHONE
#include "settings/settings_def_microphone_block.h"
#endif
#include "settings/settings_def_updater_backup.h"
#include "settings/settings_def_updater_experimental.h"
#include "settings/settings_def_updater_extract.h"
#include "settings/settings_def_gamemode.h"
#include "settings/settings_def_sustained_performance.h"
#include "settings/settings_def_power_plan.h"
#ifdef HAVE_MENU
#include "settings/settings_def_quick_menu_shaders_view.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_online_updater_view.h"
#endif
#if defined(HAVE_MENU) && defined(HAVE_SMBCLIENT)
#include "settings/settings_def_settings_show_smb.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_MIST
#include "settings/settings_def_settings_show_steam.h"
#endif
#endif
#ifdef HAVE_NETWORKING
#include "settings/settings_def_network_ondemand_thumbnails.h"
#endif
#include "settings/settings_def_network_stdin_cmd.h"
#include "settings/settings_def_privacy_discord.h"
#include "settings/settings_def_privacy_location.h"
#include "settings/settings_def_privacy_camera.h"
#ifdef HAVE_MENU
#include "settings/settings_def_menu_core_updater_view.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_restart_view.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_thumbnail_background.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_menu_start_screen.h"
#endif
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_content_settings_view.h"
#endif
#ifdef HAVE_THREADS
#include "settings/settings_def_menu_threaded_data.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_wraparound.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_horizontal_animation.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_show_full_paths.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_menu_rgui_transparency.h"
#endif
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_wallpaper.h"
#endif
#include "settings/settings_def_runahead_warnings.h"
#include "settings/settings_def_input_auto_mouse_grab.h"
#if defined(HAVE_DINPUT) || defined(HAVE_WINRAWINPUT)
#include "settings/settings_def_input_nowinkey.h"
#endif
#include "settings/settings_def_overlay_enable.h"
#ifdef HAVE_MICROPHONE
#include "settings/settings_def_microphone.h"
#endif
#include "settings/settings_def_audio_sync.h"
#include "settings/settings_def_audio_enable.h"
#include "settings/settings_def_ui_menubar.h"
#include "settings/settings_def_video_window_decorations.h"
#include "settings/settings_def_video_srgb.h"
#ifdef WIIU
#include "settings/settings_def_video_wiiu_drc.h"
#endif
#include "settings/settings_def_shader_watch.h"
#if defined(DINGUX)
#include "settings/settings_def_video_dingux_ipu.h"
#endif
#include "settings/settings_def_video_notch.h"
#ifdef HAVE_MENU
#ifdef HAVE_MIST
#include "settings/settings_def_menu_steam.h"
#endif
#endif
#ifdef ANDROID
#include "settings/settings_def_input_android_workaround.h"
#endif
#include "settings/settings_def_video_frame_time_sample.h"
#include "settings/settings_def_video_adaptive_vsync.h"
#include "settings/settings_def_video_gl_direct_spirv.h"
#include "settings/settings_def_shader_compiler.h"
#include "settings/settings_def_video_smooth.h"
#include "settings/settings_def_frame_time_counter.h"
#include "settings/settings_def_menu_filebrowser.h"
#include "settings/settings_def_video_filter_rotation.h"
#ifdef HAVE_CHEEVOS
#include "settings/settings_def_cheevos.h"
#endif
#include "settings/settings_def_video_suspend_screensaver.h"
#ifdef HAVE_CHEEVOS
#include "settings/settings_def_cheevos_visibility.h"
#endif
#include "settings/settings_def_ui_focus.h"
#include "settings/settings_def_multimedia.h"
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_menu_rgui_thumbnails.h"
#endif
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_power_views.h"
#endif
#include "settings/settings_def_recording_video.h"
#include "settings/settings_def_input_backtouch.h"
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_menu_rgui_layout.h"
#endif
#endif
#include "settings/settings_def_cheats_apply.h"
#include "settings/settings_def_shader_preset.h"
#ifdef UDEV_TOUCH_SUPPORT
#include "settings/settings_def_input_vmouse.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_desktop.h"
#endif
#ifdef GEKKO
#include "settings/settings_def_video_gamecube.h"
#endif
#include "settings/settings_def_menu_sounds.h"
#ifdef HAVE_MENU
#include "settings/settings_def_menu_main_views.h"
#include "settings/settings_def_menu_quick_views.h"
#include "settings/settings_def_menu_settings_views.h"
#endif
#include "settings/settings_def_video_bias.h"
#include "settings/settings_def_video_window.h"
#undef SETTINGS_DEF_CONFIG_PASS
#undef S_BOOL
#undef S_BOOL_NS
#undef S_BOOL_H
#undef S_BOOL_NS_H
#undef S_UINT
#undef S_UINT_NS
#undef S_UINT_H
#undef S_UINT_NS_H
#undef S_INT
#undef S_INT_NS
#undef S_INT_H
#undef S_INT_NS_H
#undef S_FLOAT
#undef S_FLOAT_NS
#undef S_FLOAT_H
#undef S_FLOAT_NS_H
#undef S_STRING
#undef S_STRING_NS
#undef S_STRING_H
#undef S_STRING_NS_H
#undef S_DIR
#undef S_DIR_NS
#undef S_DIR_H
#undef S_DIR_NS_H
#undef S_STRING_P
#undef S_STRING_P_NS
#undef S_STRING_P_H
#undef S_STRING_P_NS_H
#undef S_PATH
#undef S_PATH_NS
#undef S_PATH_H
#undef S_PATH_NS_H
#undef S_PATH_DS
#undef S_PATH_DS_NS
#undef S_PATH_DS_H
#undef S_PATH_DS_NS_H
#undef S_ACTION
#undef S_ACTION_NS
#undef S_ACTION_H
#undef S_ACTION_NS_H
#undef S_BOOL_EX
#undef S_BOOL_EX_NS
#undef S_BOOL_EX_H
#undef S_BOOL_EX_NS_H
#undef S_UINT_EX
#undef S_UINT_EX_NS
#undef S_UINT_EX_H
#undef S_UINT_EX_NS_H
#undef S_INT_EX
#undef S_INT_EX_NS
#undef S_INT_EX_H
#undef S_INT_EX_NS_H
#undef S_FLOAT_EX
#undef S_FLOAT_EX_NS
#undef S_FLOAT_EX_H
#undef S_FLOAT_EX_NS_H
#undef S_ACTION_EX
#undef S_ACTION_EX_NS
#undef S_ACTION_EX_H
#undef S_ACTION_EX_NS_H
#undef S_BOOL_LV
#undef S_BOOL_LV_NS
#undef S_BOOL_LV_H
#undef S_BOOL_LV_NS_H
#undef S_FLOAT_LV
#undef S_FLOAT_LV_NS
#undef S_FLOAT_LV_H
#undef S_FLOAT_LV_NS_H
#undef S_STRING_LV
#undef S_STRING_LV_NS
#undef S_STRING_LV_H
#undef S_STRING_LV_NS_H
#undef S_ACTION_LV
#undef S_ACTION_LV_NS
#undef S_ACTION_LV_H
#undef S_ACTION_LV_NS_H
#undef S_INT_AT
#undef S_INT_AT_NS
#undef S_INT_AT_H
#undef S_INT_AT_NS_H
#undef S_UINT_AT_EX
#undef S_UINT_AT_EX_NS
#undef S_UINT_AT_EX_H
#undef S_UINT_AT_EX_NS_H
   { 0 }
};
CONFIG_ROWS_ADD(int, int)

static struct config_int_setting *populate_settings_int_into(
      settings_t *settings, int *size, struct config_int_setting *tmp)
{
   unsigned count                     = 0;
   unsigned cap                         = SETTINGS_INT_COUNT_MAX;

   if (!tmp)
      return NULL;



   /* The custom viewport's origin. Signed, so it rides
    * VIDEO_POS_PACK's layout in one word with its partner axis and
    * the half accessors sign-extend it back out; a uint row would
    * clamp a negative x to zero. */
   SETTING_INT_HALF("custom_viewport_x", (int*)&settings->video_vp_custom.pos,
         CFG_HALF_HI, false, 0, false);
   SETTING_INT_HALF("custom_viewport_y", (int*)&settings->video_vp_custom.pos,
         CFG_HALF_LO, false, 0, false);
   SETTING_INT_HALF("custom_viewport_vertical_x", (int*)&settings->video_vp_custom_vertical.pos,
         CFG_HALF_HI, false, 0, false);
   SETTING_INT_HALF("custom_viewport_vertical_y", (int*)&settings->video_vp_custom_vertical.pos,
         CFG_HALF_LO, false, 0, false);
   /* The window's origin, signed for the same reason: a display
    * left of or above the primary one puts an axis negative. */
   SETTING_INT_HALF("video_windowed_position_x",
         (int*)&settings->uints.window_position_pos,
         CFG_HALF_HI, true, 0, false);
   SETTING_INT_HALF("video_windowed_position_y",
         (int*)&settings->uints.window_position_pos,
         CFG_HALF_LO, true, 0, false);
   SETTING_INT("crt_switch_center_adjust",       &settings->ints.crt_switch_center_adjust, true, DEFAULT_CRT_SWITCH_CENTER_ADJUST, false);
   SETTING_INT("crt_switch_porch_adjust",        &settings->ints.crt_switch_porch_adjust, true, DEFAULT_CRT_SWITCH_PORCH_ADJUST, false);
   SETTING_INT("crt_switch_vertical_adjust",     &settings->ints.crt_switch_vertical_adjust, true, DEFAULT_CRT_SWITCH_VERTICAL_ADJUST, false);
   /* Rows with no default in the configuration table; see the note in
    * populate_settings_bool(). */
   SETTING_INT("state_slot",                     &settings->ints.state_slot, false, 0, false);
#ifdef HAVE_BSV_MOVIE
   SETTING_INT("replay_slot",                    &settings->ints.replay_slot, true, 0, false);
#endif
   count = config_int_rows_add(tmp, count, cap, settings);

   /* GENERATED: single-source setting rows (string kind emits here) */
#define S_BOOL(f, T, n, d, sd, df, c, us, sub)
#define S_BOOL_NS(f, T, n, d, sd, df, c, us)
#define S_UINT(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, us, sub)
#define S_UINT_NS(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, us)
#define S_INT(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, us, sub)
#define S_INT_NS(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, us)
#define S_FLOAT(f, T, n, d, rnd, sd, df, c, mn, mx, st, ok, rp, us, sub)
#define S_FLOAT_NS(f, T, n, d, rnd, sd, df, c, mn, mx, st, ok, rp, us)
#define S_STRING(f, T, n, d, sd, c, ok, rp, sta, sel, lf, rt, ui, us, sub) \
   SETTING_ARRAY(MENU_ENUM_LABEL_##T##_STR, settings->arrays.f, false, NULL, true);
#define S_STRING_NS(f, T, n, d, sd, c, ok, rp, sta, sel, lf, rt, ui, us) \
   SETTING_ARRAY(MENU_ENUM_LABEL_##T##_STR, settings->arrays.f, false, NULL, true);
#define S_DIR(f, T, n, d, el, sd, c, sta, us, sub)
#define S_DIR_NS(f, T, n, d, el, sd, c, sta, us)
#define S_STRING_P(f, T, n, d, sd, c, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_STRING_P_NS(f, T, n, d, sd, c, ok, rp, sta, sel, lf, rt, ui, us)
#define S_PATH(f, T, n, d, sd, c, vals, rp, ui, us, sub)
#define S_PATH_NS(f, T, n, d, sd, c, vals, rp, ui, us)
#define S_PATH_DS(f, T, n, df2, sd, c, vals, rp, ui, us, sub)
#define S_PATH_DS_NS(f, T, n, df2, sd, c, vals, rp, ui, us)
#define S_ACTION(T, n, us, sub)
#define S_ACTION_NS(T, n, us)
#define S_BOOL_EX(f, T, n, d, sd, df, c, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_BOOL_EX_NS(f, T, n, d, sd, df, c, ok, rp, sta, sel, lf, rt, ui, us)
#define S_UINT_EX(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_UINT_EX_NS(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, sta, sel, lf, rt, ui, us)
#define S_INT_EX(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_INT_EX_NS(f, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, sta, sel, lf, rt, ui, us)
#define S_FLOAT_EX(f, T, n, d, rnd, sd, df, c, mn, mx, st, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_FLOAT_EX_NS(f, T, n, d, rnd, sd, df, c, mn, mx, st, ok, rp, sta, sel, lf, rt, ui, us)
#define S_ACTION_EX(T, n, sd, ok, rp, c, us, sub)
#define S_ACTION_EX_NS(T, n, sd, ok, rp, c, us)
#define S_BOOL_LV(f, T, TV, n, d, sd, df, c, us, sub)
#define S_BOOL_LV_NS(f, T, TV, n, d, sd, df, c, us)
#define S_FLOAT_LV(f, T, TV, n, d, rnd, sd, df, c, us, sub)
#define S_FLOAT_LV_NS(f, T, TV, n, d, rnd, sd, df, c, us)
#define S_STRING_LV(f, T, TV, n, d, sd, c, ok, rp, sta, sel, lf, rt, ui, us, sub) \
   SETTING_ARRAY(MENU_ENUM_LABEL_##T##_STR, settings->arrays.f, false, NULL, true);
#define S_STRING_LV_NS(f, T, TV, n, d, sd, c, ok, rp, sta, sel, lf, rt, ui, us) \
   SETTING_ARRAY(MENU_ENUM_LABEL_##T##_STR, settings->arrays.f, false, NULL, true);
#define S_ACTION_LV(T, TV, n, sd, ok, rp, c, us, sub)
#define S_ACTION_LV_NS(T, TV, n, sd, ok, rp, c, us)
#define S_INT_AT(offs, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, us, sub)
#define S_INT_AT_NS(offs, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, us)
#define S_UINT_AT_EX(offs, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, sta, sel, lf, rt, ui, us, sub)
#define S_UINT_AT_EX_NS(offs, T, n, d, sd, df, c, mn, mx, st, ob, ok, rp, sta, sel, lf, rt, ui, us)
#define SETTINGS_DEF_CONFIG_PASS
#include "settings/settings_def_video_fullscreen.h"
#include "settings/settings_def_video_sync.h"
#ifdef HAVE_GAME_AI
#include "settings/settings_def_game_ai.h"
#endif
#include "settings/settings_def_services_actions.h"
#include "settings/settings_def_video_driver_actions.h"
#include "settings/settings_def_gpu_index_metal.h"
#include "settings/settings_def_gpu_index_d3d12.h"
#include "settings/settings_def_gpu_index_d3d11.h"
#include "settings/settings_def_gpu_index_d3d10.h"
#include "settings/settings_def_gpu_index_egl_gl.h"
#include "settings/settings_def_aspect_ratio.h"
#include "settings/settings_def_viewport_size.h"
#include "settings/settings_def_quit_visibility.h"
#include "settings/settings_def_widget_scale_fullscreen.h"
#ifdef HAVE_MENU
#include "settings/settings_def_widget_scale.h"
#endif
#include "settings/settings_def_cheevos_account.h"
#include "settings/settings_def_menu_show_restart.h"
#include "settings/settings_def_quit_restart.h"
#include "settings/settings_def_menu_frame_rate.h"
#include "settings/settings_def_video_ctx_scaling.h"
#include "settings/settings_def_input_sensors_extra.h"
#ifdef HAVE_NETWORKING
#include "settings/settings_def_netplay_advanced.h"
#endif
#include "settings/settings_def_menu_main_state.h"
#include "settings/settings_def_playlist_management.h"
#ifdef HAVE_MENU
#include "settings/settings_def_menu_privacy.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_menu_landscape.h"
#endif
#endif
#include "settings/settings_def_cloud_sync_general.h"
#ifdef HAVE_OVERLAY
#include "settings/settings_def_overlay_appearance.h"
#endif
#include "settings/settings_def_notification_views.h"
#ifdef HAVE_MENU
#ifdef HAVE_OZONE
#include "settings/settings_def_ozone_typography.h"
#endif
#endif
#include "settings/settings_def_saving.h"
#include "settings/settings_def_notification_positions.h"
#include "settings/settings_def_menu_main_lists_4.h"
#include "settings/settings_def_menu_main_lists_3.h"
#ifdef HAVE_MENU
#ifdef HAVE_MATERIALUI
#include "settings/settings_def_ozone_extras.h"
#endif
#endif
#include "settings/settings_def_menu_main_lists_2.h"
#ifdef HAVE_OVERLAY
#include "settings/settings_def_overlay_mouse.h"
#endif
#ifdef HAVE_OVERLAY
#include "settings/settings_def_overlay_lightgun.h"
#endif
#include "settings/settings_def_input_turbo_fire.h"
#ifdef _3DS
#include "settings/settings_def_ui_appearance.h"
#endif
#include "settings/settings_def_menu_entry_display.h"
#include "settings/settings_def_crt_switchres.h"
#include "settings/settings_def_video_sdl_display_server.h"
#include "settings/settings_def_audio_state.h"
#include "settings/settings_def_analog_deadzone.h"
#include "settings/settings_def_desktop_menu.h"
#include "settings/settings_def_audio_device.h"
#include "settings/settings_def_ai_service_options.h"
#include "settings/settings_def_video_output_misc.h"
#ifdef HAVE_NETWORKING
#include "settings/settings_def_netplay_visibility.h"
#endif
#ifdef HAVE_MICROPHONE
#include "settings/settings_def_microphone_general.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_startup.h"
#endif
#include "settings/settings_def_accessibility.h"
#include "settings/settings_def_video_refresh_rate.h"
#ifdef HAVE_MENU
#if defined(HAVE_MATERIALUI) || defined(HAVE_XMB) || defined(HAVE_OZONE)
#include "settings/settings_def_menu_header_footer.h"
#endif
#endif
#include "settings/settings_def_logging.h"
#include "settings/settings_def_frame_throttle_general.h"
#include "settings/settings_def_refresh_autoswitch.h"
#include "settings/settings_def_audio_skew.h"
#include "settings/settings_def_wifi.h"
#ifdef HAVE_MIST
#include "settings/settings_def_steam_presence.h"
#endif
#include "settings/settings_def_playlist_sorting.h"
#ifdef HAVE_MENU
#if defined(HAVE_OZONE) || defined(HAVE_XMB)
#include "settings/settings_def_playlist_flags.h"
#endif
#endif
#include "settings/settings_def_notification_enable.h"
#ifdef HAVE_MENU
#include "settings/settings_def_rgui_particle_effect.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_savestate_resume.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_framebuffer_opacity.h"
#endif
#include "settings/settings_def_input_haptics.h"
#include "settings/settings_def_input_general.h"
#ifdef HAVE_MENU
#include "settings/settings_def_ozone_appearance.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_XMB
#include "settings/settings_def_rgui_appearance.h"
#endif
#endif
#include "settings/settings_def_playlist_display.h"
#ifdef HAVE_CHEEVOS
#include "settings/settings_def_cheevos_general.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_appearance.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_visibility.h"
#endif
#ifdef HAVE_NETWORKING
#include "settings/settings_def_netplay_sync.h"
#endif
#ifdef HAVE_MICROPHONE
#ifdef HAVE_WASAPI
#include "settings/settings_def_mic_wasapi.h"
#endif
#endif
#ifdef HAVE_MENU
#ifdef HAVE_OZONE
#include "settings/settings_def_ozone_sidebar.h"
#endif
#endif
#include "settings/settings_def_input_bind_timeouts.h"
#include "settings/settings_def_video_hdr_toggles.h"
#include "settings/settings_def_video_upscaler.h"
#include "settings/settings_def_vulkan_driver_path.h"
#include "settings/settings_def_video_stereo.h"
#include "settings/settings_def_video_headset.h"
#include "settings/settings_def_rewind.h"
#include "settings/settings_def_playlist_history.h"
#ifdef HAVE_MENU
#include "settings/settings_def_menu_scroll.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_XMB
#include "settings/settings_def_menu_thumbnails.h"
#endif
#endif
#include "settings/settings_def_input_turbo.h"
#include "settings/settings_def_frame_delay.h"
#ifdef HAVE_WASAPI
#include "settings/settings_def_audio_wasapi.h"
#endif
#include "settings/settings_def_audio_resampler_quality.h"
#ifdef HAVE_MENU
#include "settings/settings_def_wallpaper_opacity.h"
#endif
#ifdef HAVE_OVERLAY
#include "settings/settings_def_overlay_opacity.h"
#endif
#ifdef HAVE_MENU
#if !(defined(RARCH_CONSOLE) || defined(RARCH_MOBILE))
#include "settings/settings_def_widget_scale_windowed.h"
#endif
#endif
#include "settings/settings_def_video_hdr.h"
#ifdef HAVE_WINDOW_OFFSET
#include "settings/settings_def_video_window_offset.h"
#endif
#include "settings/settings_def_vulkan_gpu_index.h"
#ifdef HAVE_SMBCLIENT
#include "settings/settings_def_smb_client_auth.h"
#endif
#include "settings/settings_def_midi_volume.h"
#ifdef HAVE_NETWORKING
#include "settings/settings_def_netplay_ports.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_rgui_thumbnail_downscale.h"
#endif
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_thumbnail_upscale.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_XMB
#include "settings/settings_def_xmb_color_theme.h"
#endif
#endif
#include "settings/settings_def_xmb_shader_pipeline.h"
#include "settings/settings_def_xmb_animations.h"
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_rgui_color_theme.h"
#endif
#endif
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_rgui_aspect.h"
#endif
#endif
#ifdef HAVE_MENU
#ifdef HAVE_PIX16
#include "settings/settings_def_pix16.h"
#endif
#endif
#include "settings/settings_def_record_threads.h"
#include "settings/settings_def_stream_quality.h"
#include "settings/settings_def_record_quality.h"
#include "settings/settings_def_input_touch_scale.h"
#ifdef GEKKO
#include "settings/settings_def_input_mouse_scale.h"
#endif
#include "settings/settings_def_black_frame_insertion.h"
#include "settings/settings_def_shader_delay.h"
#include "settings/settings_def_shader_simulated_resolution.h"
#include "settings/settings_def_screen_brightness.h"
#include "settings/settings_def_video_rotation.h"
#include "settings/settings_def_video_monitor_index.h"
#include "settings/settings_def_rewind_step.h"
#ifdef ANDROID
#include "settings/settings_def_frame_throttle_slowmotion.h"
#endif
#include "settings/settings_def_frame_throttle_fastforward.h"
#if defined(DINGUX)
#if defined(RS90) || defined(MIYOO)
#include "settings/settings_def_dingux_rs90.h"
#endif
#endif
#if defined(DINGUX)
#if defined(DINGUX_BETA)
#include "settings/settings_def_dingux_refresh_rate.h"
#endif
#endif
#if defined(DINGUX)
#include "settings/settings_def_dingux_ipu.h"
#endif
#include "settings/settings_def_ai_service.h"
#include "settings/settings_def_video_window_custom_size.h"
#include "settings/settings_def_video_window_save_position.h"
#include "settings/settings_def_user_language_action.h"
#ifdef _3DS
#include "settings/settings_def_3ds_bottom_lcd.h"
#endif
#ifdef HAVE_OVERLAY
#include "settings/settings_def_overlay_auto_scale.h"
#endif
#include "settings/settings_def_notification_widgets.h"
#ifdef HAVE_SMBCLIENT
#include "settings/settings_def_smb_client.h"
#endif
#ifdef HAVE_NETWORKING
#ifdef HAVE_NETWORKGAMEPAD
#include "settings/settings_def_netplay_stateless.h"
#endif
#endif
#include "settings/settings_def_audio_format.h"
#include "settings/settings_def_menu_main_actions_12.h"
#include "settings/settings_def_menu_main_actions_11.h"
#include "settings/settings_def_menu_main_actions_10.h"
#include "settings/settings_def_audio_asio_action.h"
#ifdef HAVE_COMMAND
#include "settings/settings_def_netplay_nat.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_ex_pilot.h"
#endif
#include "settings/settings_def_accounts_streaming.h"
#include "settings/settings_def_accounts_cheevos.h"
#include "settings/settings_def_power_action.h"
#include "settings/settings_def_netplay_action.h"
#include "settings/settings_def_video_actions_5.h"
#include "settings/settings_def_video_actions_3.h"
#include "settings/settings_def_input_actions.h"
#include "settings/settings_def_video_actions_2.h"
#include "settings/settings_def_video_actions_1.h"
#include "settings/settings_def_saving_actions.h"
#include "settings/settings_def_menu_main_actions_9.h"
#include "settings/settings_def_menu_main_actions_8.h"
#include "settings/settings_def_menu_main_actions_7.h"
#include "settings/settings_def_menu_main_actions_6.h"
#include "settings/settings_def_menu_main_actions_5.h"
#include "settings/settings_def_menu_main_actions_4.h"
#include "settings/settings_def_menu_main_actions_2.h"
#include "settings/settings_def_menu_main_actions_3.h"
#include "settings/settings_def_menu_main_actions_1.h"
#include "settings/settings_def_user_identity.h"
#include "settings/settings_def_netplay_passwords.h"
#include "settings/settings_def_netplay_server.h"
#include "settings/settings_def_recording_paths.h"
#include "settings/settings_def_streaming_paths.h"
#include "settings/settings_def_settings_password.h"
#include "settings/settings_def_kiosk_password.h"
#include "settings/settings_def_ozone_font_path.h"
#include "settings/settings_def_xmb_font_path.h"
#include "settings/settings_def_rgui_theme_path.h"
#include "settings/settings_def_overlay_preset_path.h"
#include "settings/settings_def_notification_font_path.h"
#include "settings/settings_def_menu_wallpaper_path.h"
#include "settings/settings_def_audio_dsp_path.h"
#include "settings/settings_def_nfc_tag_path.h"
#include "settings/settings_def_video_filter_path.h"
#include "settings/settings_def_dir_user.h"
#include "settings/settings_def_dir_core.h"
#include "settings/settings_def_dir_cache_log.h"
#include "settings/settings_def_cloud_sync_s3.h"
#include "settings/settings_def_cloud_sync_webdav.h"
#ifdef HAVE_MICROPHONE
#include "settings/settings_def_microphone_block.h"
#endif
#include "settings/settings_def_updater_backup.h"
#include "settings/settings_def_updater_experimental.h"
#include "settings/settings_def_updater_extract.h"
#include "settings/settings_def_gamemode.h"
#include "settings/settings_def_sustained_performance.h"
#include "settings/settings_def_power_plan.h"
#ifdef HAVE_MENU
#include "settings/settings_def_quick_menu_shaders_view.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_online_updater_view.h"
#endif
#if defined(HAVE_MENU) && defined(HAVE_SMBCLIENT)
#include "settings/settings_def_settings_show_smb.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_MIST
#include "settings/settings_def_settings_show_steam.h"
#endif
#endif
#ifdef HAVE_NETWORKING
#include "settings/settings_def_network_ondemand_thumbnails.h"
#endif
#include "settings/settings_def_network_stdin_cmd.h"
#include "settings/settings_def_privacy_discord.h"
#include "settings/settings_def_privacy_location.h"
#include "settings/settings_def_privacy_camera.h"
#ifdef HAVE_MENU
#include "settings/settings_def_menu_core_updater_view.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_restart_view.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_thumbnail_background.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_menu_start_screen.h"
#endif
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_content_settings_view.h"
#endif
#ifdef HAVE_THREADS
#include "settings/settings_def_menu_threaded_data.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_wraparound.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_horizontal_animation.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_show_full_paths.h"
#endif
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_menu_rgui_transparency.h"
#endif
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_wallpaper.h"
#endif
#include "settings/settings_def_runahead_warnings.h"
#include "settings/settings_def_input_auto_mouse_grab.h"
#if defined(HAVE_DINPUT) || defined(HAVE_WINRAWINPUT)
#include "settings/settings_def_input_nowinkey.h"
#endif
#include "settings/settings_def_overlay_enable.h"
#ifdef HAVE_MICROPHONE
#include "settings/settings_def_microphone.h"
#endif
#include "settings/settings_def_audio_sync.h"
#include "settings/settings_def_audio_enable.h"
#include "settings/settings_def_ui_menubar.h"
#include "settings/settings_def_video_window_decorations.h"
#include "settings/settings_def_video_srgb.h"
#ifdef WIIU
#include "settings/settings_def_video_wiiu_drc.h"
#endif
#include "settings/settings_def_shader_watch.h"
#if defined(DINGUX)
#include "settings/settings_def_video_dingux_ipu.h"
#endif
#include "settings/settings_def_video_notch.h"
#ifdef HAVE_MENU
#ifdef HAVE_MIST
#include "settings/settings_def_menu_steam.h"
#endif
#endif
#ifdef ANDROID
#include "settings/settings_def_input_android_workaround.h"
#endif
#include "settings/settings_def_video_frame_time_sample.h"
#include "settings/settings_def_video_adaptive_vsync.h"
#include "settings/settings_def_video_gl_direct_spirv.h"
#include "settings/settings_def_shader_compiler.h"
#include "settings/settings_def_video_smooth.h"
#include "settings/settings_def_frame_time_counter.h"
#include "settings/settings_def_menu_filebrowser.h"
#include "settings/settings_def_video_filter_rotation.h"
#ifdef HAVE_CHEEVOS
#include "settings/settings_def_cheevos.h"
#endif
#include "settings/settings_def_video_suspend_screensaver.h"
#ifdef HAVE_CHEEVOS
#include "settings/settings_def_cheevos_visibility.h"
#endif
#include "settings/settings_def_ui_focus.h"
#include "settings/settings_def_multimedia.h"
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_menu_rgui_thumbnails.h"
#endif
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_power_views.h"
#endif
#include "settings/settings_def_recording_video.h"
#include "settings/settings_def_input_backtouch.h"
#ifdef HAVE_MENU
#ifdef HAVE_RGUI
#include "settings/settings_def_menu_rgui_layout.h"
#endif
#endif
#include "settings/settings_def_cheats_apply.h"
#include "settings/settings_def_shader_preset.h"
#ifdef UDEV_TOUCH_SUPPORT
#include "settings/settings_def_input_vmouse.h"
#endif
#ifdef HAVE_MENU
#include "settings/settings_def_menu_desktop.h"
#endif
#ifdef GEKKO
#include "settings/settings_def_video_gamecube.h"
#endif
#include "settings/settings_def_menu_sounds.h"
#ifdef HAVE_MENU
#include "settings/settings_def_menu_main_views.h"
#include "settings/settings_def_menu_quick_views.h"
#include "settings/settings_def_menu_settings_views.h"
#endif
#include "settings/settings_def_video_bias.h"
#include "settings/settings_def_video_window.h"
#undef SETTINGS_DEF_CONFIG_PASS
#undef S_BOOL
#undef S_BOOL_NS
#undef S_BOOL_H
#undef S_BOOL_NS_H
#undef S_UINT
#undef S_UINT_NS
#undef S_UINT_H
#undef S_UINT_NS_H
#undef S_INT
#undef S_INT_NS
#undef S_INT_H
#undef S_INT_NS_H
#undef S_FLOAT
#undef S_FLOAT_NS
#undef S_FLOAT_H
#undef S_FLOAT_NS_H
#undef S_STRING
#undef S_STRING_NS
#undef S_STRING_H
#undef S_STRING_NS_H
#undef S_DIR
#undef S_DIR_NS
#undef S_DIR_H
#undef S_DIR_NS_H
#undef S_STRING_P
#undef S_STRING_P_NS
#undef S_STRING_P_H
#undef S_STRING_P_NS_H
#undef S_PATH
#undef S_PATH_NS
#undef S_PATH_H
#undef S_PATH_NS_H
#undef S_PATH_DS
#undef S_PATH_DS_NS
#undef S_PATH_DS_H
#undef S_PATH_DS_NS_H
#undef S_ACTION
#undef S_ACTION_NS
#undef S_ACTION_H
#undef S_ACTION_NS_H
#undef S_BOOL_EX
#undef S_BOOL_EX_NS
#undef S_BOOL_EX_H
#undef S_BOOL_EX_NS_H
#undef S_UINT_EX
#undef S_UINT_EX_NS
#undef S_UINT_EX_H
#undef S_UINT_EX_NS_H
#undef S_INT_EX
#undef S_INT_EX_NS
#undef S_INT_EX_H
#undef S_INT_EX_NS_H
#undef S_FLOAT_EX
#undef S_FLOAT_EX_NS
#undef S_FLOAT_EX_H
#undef S_FLOAT_EX_NS_H
#undef S_ACTION_EX
#undef S_ACTION_EX_NS
#undef S_ACTION_EX_H
#undef S_ACTION_EX_NS_H
#undef S_BOOL_LV
#undef S_BOOL_LV_NS
#undef S_BOOL_LV_H
#undef S_BOOL_LV_NS_H
#undef S_FLOAT_LV
#undef S_FLOAT_LV_NS
#undef S_FLOAT_LV_H
#undef S_FLOAT_LV_NS_H
#undef S_STRING_LV
#undef S_STRING_LV_NS
#undef S_STRING_LV_H
#undef S_STRING_LV_NS_H
#undef S_ACTION_LV
#undef S_ACTION_LV_NS
#undef S_ACTION_LV_H
#undef S_ACTION_LV_NS_H
#undef S_INT_AT
#undef S_INT_AT_NS
#undef S_INT_AT_H
#undef S_INT_AT_NS_H
#undef S_UINT_AT_EX
#undef S_UINT_AT_EX_NS
#undef S_UINT_AT_EX_H
#undef S_UINT_AT_EX_NS_H

#ifdef HAVE_D3D10
   SETTING_INT("d3d10_gpu_index",                &settings->ints.d3d10_gpu_index, true, DEFAULT_D3D10_GPU_INDEX, false);
#endif
#ifdef HAVE_D3D11
   SETTING_INT("d3d11_gpu_index",                &settings->ints.d3d11_gpu_index, true, DEFAULT_D3D11_GPU_INDEX, false);
#endif
#ifdef HAVE_D3D12
   SETTING_INT("d3d12_gpu_index",                &settings->ints.d3d12_gpu_index, true, DEFAULT_D3D12_GPU_INDEX, false);
#endif
#ifdef HAVE_VULKAN
   SETTING_INT("vulkan_gpu_index",               &settings->ints.vulkan_gpu_index, true, DEFAULT_VULKAN_GPU_INDEX, false);
#endif
#ifdef HAVE_EGL
   SETTING_INT("gl_gpu_index",                   &settings->ints.gl_gpu_index, true, DEFAULT_GL_GPU_INDEX, false);
#endif
#ifdef HAVE_METAL
   SETTING_INT("metal_gpu_index",                &settings->ints.metal_gpu_index, true, DEFAULT_METAL_GPU_INDEX, false);
#endif

#ifdef HAVE_NETWORKING
   SETTING_OVERRIDE_FOR(ints.netplay_check_frames,
         RARCH_OVERRIDE_SETTING_NETPLAY_CHECK_FRAMES);
#endif



   *size = count;

   return tmp;
}

static struct config_int_setting *populate_settings_int(
      settings_t *settings, int *size)
{
   return populate_settings_int_into(settings, size,
         (struct config_int_setting*)calloc(SETTINGS_INT_COUNT_MAX,
               sizeof(struct config_int_setting)));
}

/* Only for fixed-size settings buffers. Include the terminator so
 * paths beginning with "default" still count as custom paths. */
static INLINE bool config_path_is_default(const char *path)
{
   return memcmp(path, "default", sizeof("default")) == 0;
}

/* Creating a config keeps the default marker and never migrates files. */
static void config_init_builtin_playlist(char path[PATH_MAX_LENGTH],
      char directory[DIR_MAX_LENGTH], const char *builtin_dir,
      const char *filename)
{
   if (!*path)
      strlcpy_lit(directory, "default", DIR_MAX_LENGTH);
   else if (*directory && !config_path_is_default(directory))
      builtin_dir = directory;

   fill_pathname_join_special(path, builtin_dir, filename, PATH_MAX_LENGTH);
}

/* Custom directories bypass migration from the legacy config directory.
 * With no path to the playlist, one is not kept. */
static void config_set_builtin_playlist(char playlist_path[PATH_MAX_LENGTH],
      char directory[DIR_MAX_LENGTH], const char *path_config,
      const char *new_path, const char *playlist_tag,
      char legacy_path[PATH_MAX_LENGTH])
{
   const size_t size = PATH_MAX_LENGTH;
   if (*playlist_path && *directory && !config_path_is_default(directory))
   {
      fill_pathname_join_special(playlist_path, directory, playlist_tag, size);
      return;
   }

   /* Store the normalized default directly instead of clearing it later. */
   *directory = '\0';
   fill_pathname_resolve_relative(legacy_path, path_config, playlist_tag, size);
   fill_pathname_join_special(playlist_path, new_path, playlist_tag, size);

   if (path_is_valid(legacy_path) && !path_is_valid(playlist_path))
   {
      if (!filestream_copy(legacy_path, playlist_path))
         RARCH_LOG("[Config] Copied file \"%s\" to \"%s\".\n", legacy_path, playlist_path);
      if (path_is_valid(playlist_path) && !filestream_cmp(legacy_path, playlist_path))
      {
         if (!filestream_delete(legacy_path))
            RARCH_LOG("[Config] Deleted file \"%s\".\n", legacy_path);
      }
      else
         strlcpy(playlist_path, legacy_path, size);
   }
}

void config_reset_video_screen_xr(settings_t *settings,
      unsigned first, unsigned count)
{
   video_screen_xr_t screen;
   unsigned i;

   if (!settings || first >= RETRO_VIDEO_VIEWS_MAX)
      return;
   if (count > RETRO_VIDEO_VIEWS_MAX - first)
      count = RETRO_VIDEO_VIEWS_MAX - first;

   video_views_xr_reset(&screen, 1);
   for (i = first; i < first + count; i++)
   {
      settings->floats.video_screen_xr_x[i] = screen.x;
      settings->floats.video_screen_xr_y[i] = screen.y;
      settings->floats.video_screen_xr_z[i] = screen.z;
      settings->floats.video_screen_xr_yaw[i] = screen.yaw;
      settings->floats.video_screen_xr_pitch[i] = screen.pitch;
      settings->floats.video_screen_xr_roll[i] = screen.roll;
      settings->floats.video_screen_xr_scale[i] = screen.scale;
      settings->bools.video_screen_xr_visible[i] = screen.visible;
   }
}

void config_reset_video_menu_xr(settings_t *settings)
{
   video_screen_xr_t menu;
   if (!settings)
      return;
   video_views_xr_reset(&menu, 1);
   settings->floats.video_openxr_menu_xr_x     = menu.x;
   settings->floats.video_openxr_menu_xr_y     = menu.y;
   settings->floats.video_openxr_menu_xr_z     = menu.z;
   settings->floats.video_openxr_menu_xr_yaw   = menu.yaw;
   settings->floats.video_openxr_menu_xr_pitch = menu.pitch;
   settings->floats.video_openxr_menu_xr_roll  = menu.roll;
   settings->floats.video_openxr_menu_xr_scale = menu.scale;
   settings->bools.video_openxr_menu_placed    = false;
}

void config_get_video_screen_xr(unsigned screen, video_screen_xr_t *out)
{
   video_screen_values_t values;
   video_driver_screen_get(screen, &values);
   *out = values.xr;
}

bool config_get_video_menu_xr(video_screen_xr_t *out)
{
   settings_t *settings = config_get_ptr();
   video_views_xr_reset(out, 1);
   if (!settings)
      return false;
   out->x     = settings->floats.video_openxr_menu_xr_x;
   out->y     = settings->floats.video_openxr_menu_xr_y;
   out->z     = settings->floats.video_openxr_menu_xr_z;
   out->yaw   = settings->floats.video_openxr_menu_xr_yaw;
   out->pitch = settings->floats.video_openxr_menu_xr_pitch;
   out->roll  = settings->floats.video_openxr_menu_xr_roll;
   out->scale = settings->floats.video_openxr_menu_xr_scale;
   return settings->bools.video_openxr_menu_placed;
}

void config_set_video_screen_xr(unsigned screen,
      const video_screen_xr_t *values)
{
   video_screen_values_t s;
   unsigned bits = VIDEO_SCREEN_PREF_XR_PLACE;
   memset(&s, 0, sizeof(s));
   if (values)
   {
      s.xr = *values;
      video_views_xr_normalize(&s.xr);
   }
   else
   {
      /* Written, not cleared: a views core's entry beats the global one */
      video_views_xr_reset(&s.xr, 1);
      bits = VIDEO_SCREEN_PREF_XR_ALL;
   }
   video_driver_screen_set(screen, bits, &s);
}

void config_set_video_menu_xr(const video_screen_xr_t *values)
{
   video_screen_xr_t s;
   settings_t *settings = config_get_ptr();
   if (!settings)
      return;
   if (!values)
      config_reset_video_menu_xr(settings);
   else
   {
      s = *values;
      video_views_xr_normalize(&s);
      settings->floats.video_openxr_menu_xr_x     = s.x;
      settings->floats.video_openxr_menu_xr_y     = s.y;
      settings->floats.video_openxr_menu_xr_z     = s.z;
      settings->floats.video_openxr_menu_xr_yaw   = s.yaw;
      settings->floats.video_openxr_menu_xr_pitch = s.pitch;
      settings->floats.video_openxr_menu_xr_roll  = s.roll;
      settings->floats.video_openxr_menu_xr_scale = s.scale;
      settings->bools.video_openxr_menu_placed    = true;
   }
   settings->flags |= SETTINGS_FLG_MODIFIED;
}

/* Defaults, loading and baseline capture consume one table at a time. */
union config_setting_rows
{
   struct config_bool_setting bools[SETTINGS_BOOL_COUNT_MAX];
   struct config_int_setting ints[SETTINGS_INT_COUNT_MAX];
   struct config_uint_setting uints[SETTINGS_UINT_COUNT_MAX];
   struct config_size_setting sizes[SETTINGS_SIZE_COUNT_MAX];
   struct config_float_setting floats[SETTINGS_FLOAT_COUNT_MAX];
   struct config_array_setting arrays[SETTINGS_ARRAY_COUNT_MAX];
   struct config_path_setting paths[SETTINGS_PATH_COUNT_MAX];
};

/**
 * config_set_defaults_with_rows:
 *
 * Set 'default' configuration values. Frontend state (the save,
 * recording and config paths, the audio gains, the threaded flag and
 * the like) is reset only when @target is the live settings.
 **/
static void config_set_defaults_with_rows(settings_t *target,
      union config_setting_rows *scratch)
{
   size_t i;
#ifdef HAVE_MENU
   static bool first_initialized   = true;
#endif
   settings_t *settings             = target;
   bool live                        = (target == config_st);
   recording_state_t *recording_st  = recording_state_get_ptr();
   int bool_settings_size           = SETTINGS_BOOL_COUNT_MAX;
   int float_settings_size          = SETTINGS_FLOAT_COUNT_MAX;
   int int_settings_size            = SETTINGS_INT_COUNT_MAX;
   int uint_settings_size           = SETTINGS_UINT_COUNT_MAX;
   int size_settings_size           = SETTINGS_SIZE_COUNT_MAX;
   const char *def_video            = config_get_default_video();
   const char *def_audio            = config_get_default_audio();
#ifdef HAVE_MICROPHONE
   const char *def_microphone       = config_get_default_microphone();
#endif
   const char *def_audio_resampler  = config_get_default_audio_resampler();
   const char *def_input            = config_get_default_input();
   const char *def_joypad           = config_get_default_joypad();
#ifdef HAVE_MENU
   const char *def_menu             = config_get_default_menu();
#endif
   const char *def_camera           = config_get_default_camera();
   const char *def_ui_companion     = config_get_default_ui_companion();
   const char *def_bluetooth        = config_get_default_bluetooth();
   const char *def_wifi             = config_get_default_wifi();
   const char *def_led              = config_get_default_led();
   const char *def_cloudsync        = config_get_default_cloudsync();
   const char *def_location         = config_get_default_location();
   const char *def_record           = config_get_default_record();
   const char *def_midi             = config_get_default_midi();
#ifdef HAVE_TRANSLATE
   const char *def_ai_service_backend = config_get_default_ai_service_backend();
#endif
   const char *def_mitm             = DEFAULT_NETPLAY_MITM_SERVER;
   video_viewport_settings_t *custom_vp = &settings->video_vp_custom;
   /* If the shared allocation fails, still try each smaller table. */
   union config_setting_rows *rows = scratch ? scratch :
         (union config_setting_rows*)malloc(sizeof(*rows));

   memset(settings->uints.input_hotkey_direct, 0,
         sizeof(settings->uints.input_hotkey_direct));

   {
      struct config_bool_setting *bool_settings;
      if (rows)
      {
         memset(rows->bools, 0, sizeof(rows->bools));
         bool_settings = populate_settings_bool_into(settings,
               &bool_settings_size, rows->bools);
      }
      else
         bool_settings = populate_settings_bool(settings, &bool_settings_size);
      if (!bool_settings)
         bool_settings_size = 0;
      for (i = 0; i < (unsigned)bool_settings_size; i++)
      {
         if (     (bool_settings[i].flags & CFG_BOOL_FLG_DEF_ENABLE)
               && (live || config_row_in(settings, bool_settings[i].ptr)))
            *bool_settings[i].ptr = bool_settings[i].def;
      }

      if (!rows)
         free(bool_settings);
   }

   {
      struct config_int_setting *int_settings;
      if (rows)
      {
         memset(rows->ints, 0, sizeof(rows->ints));
         int_settings = populate_settings_int_into(settings,
               &int_settings_size, rows->ints);
      }
      else
         int_settings = populate_settings_int(settings, &int_settings_size);
      if (!int_settings)
         int_settings_size = 0;
      for (i = 0; i < (unsigned)int_settings_size; i++)
      {
         if (     (int_settings[i].flags & CFG_BOOL_FLG_DEF_ENABLE)
               && (live || config_row_in(settings, int_settings[i].ptr)))
            cfg_int_set(&int_settings[i], int_settings[i].def);
      }

      if (!rows)
         free(int_settings);
   }

   {
      struct config_uint_setting *uint_settings;
      if (rows)
      {
         memset(rows->uints, 0, sizeof(rows->uints));
         uint_settings = populate_settings_uint_into(settings,
               &uint_settings_size, rows->uints);
      }
      else
         uint_settings = populate_settings_uint(settings, &uint_settings_size);
      if (!uint_settings)
         uint_settings_size = 0;
      for (i = 0; i < (unsigned)uint_settings_size; i++)
      {
         if (     (uint_settings[i].flags & CFG_BOOL_FLG_DEF_ENABLE)
               && (live || config_row_in(settings, uint_settings[i].ptr)))
            cfg_uint_set(&uint_settings[i], uint_settings[i].def);
      }

      if (!rows)
         free(uint_settings);
   }

   {
      struct config_size_setting *size_settings;
      if (rows)
      {
         memset(rows->sizes, 0, sizeof(rows->sizes));
         size_settings = populate_settings_size_into(settings,
               &size_settings_size, rows->sizes);
      }
      else
         size_settings = populate_settings_size(settings, &size_settings_size);
      if (!size_settings)
         size_settings_size = 0;
      for (i = 0; i < (unsigned)size_settings_size; i++)
      {
         if (     (size_settings[i].flags & CFG_BOOL_FLG_DEF_ENABLE)
               && (live || config_row_in(settings, size_settings[i].ptr)))
            *size_settings[i].ptr = size_settings[i].def;
      }

      if (!rows)
         free(size_settings);
   }

   {
      struct config_float_setting *float_settings;
      if (rows)
      {
         memset(rows->floats, 0, sizeof(rows->floats));
         float_settings = populate_settings_float_into(settings,
               &float_settings_size, rows->floats);
      }
      else
         float_settings = populate_settings_float(settings, &float_settings_size);
      if (!float_settings)
         float_settings_size = 0;
      for (i = 0; i < (unsigned)float_settings_size; i++)
      {
         if (     (float_settings[i].flags & CFG_BOOL_FLG_DEF_ENABLE)
               && (live || config_row_in(settings, float_settings[i].ptr)))
            *float_settings[i].ptr = float_settings[i].def;
      }

      if (!rows)
         free(float_settings);
   }

   if (!scratch)
      free(rows);

   if (def_camera)
      configuration_set_string(settings,
            settings->arrays.camera_driver,
            def_camera);
   if (def_ui_companion)
      configuration_set_string(settings,
            settings->arrays.ui_companion_driver,
            def_ui_companion);
   if (def_bluetooth)
      configuration_set_string(settings,
            settings->arrays.bluetooth_driver,
            def_bluetooth);
   if (def_wifi)
      configuration_set_string(settings,
            settings->arrays.wifi_driver,
            def_wifi);
   if (def_led)
      configuration_set_string(settings,
            settings->arrays.led_driver,
            def_led);
   if (def_cloudsync)
      configuration_set_string(settings,
            settings->arrays.cloud_sync_driver,
            def_cloudsync);
#ifdef HAVE_TRANSLATE
   if (def_ai_service_backend)
      configuration_set_string(settings,
            settings->arrays.ai_service_backend,
            def_ai_service_backend);
#endif
   if (def_location)
      configuration_set_string(settings,
            settings->arrays.location_driver,
            def_location);
   if (def_video)
      configuration_set_string(settings,
            settings->arrays.video_driver,
            def_video);
   if (def_audio)
      configuration_set_string(settings,
            settings->arrays.audio_driver,
            def_audio);
#ifdef HAVE_MICROPHONE
   if (def_microphone)
      configuration_set_string(settings,
            settings->arrays.microphone_driver,
            def_microphone);
   if (def_audio_resampler)  /* not a typo, microphone's default sampler is the same as audio's */
      configuration_set_string(settings,
            settings->arrays.microphone_resampler,
            def_audio_resampler);
#endif
   if (def_audio_resampler)
      configuration_set_string(settings,
            settings->arrays.audio_resampler,
            def_audio_resampler);
   if (def_input)
      configuration_set_string(settings,
            settings->arrays.input_driver,
            def_input);
   if (def_joypad)
      configuration_set_string(settings,
            settings->arrays.input_joypad_driver,
            def_joypad);
   if (def_record)
      configuration_set_string(settings,
            settings->arrays.record_driver,
            def_record);
   if (def_midi)
      configuration_set_string(settings,
            settings->arrays.midi_driver,
            def_midi);
   if (def_mitm)
      configuration_set_string(settings,
            settings->arrays.netplay_mitm_server,
            def_mitm);
   /* Empty: bind on every interface, as before the setting existed. */
   *settings->arrays.network_cmd_bind_address = '\0';
   strlcpy(settings->arrays.mcp_server_bind_address, "127.0.0.1",
         sizeof(settings->arrays.mcp_server_bind_address));
   *settings->arrays.mcp_server_token = '\0';
#ifdef HAVE_MENU
   if (def_menu)
      configuration_set_string(settings,
            settings->arrays.menu_driver,
            def_menu);
#ifdef HAVE_XMB
   *settings->paths.path_menu_xmb_font            = '\0';
#endif
#ifdef HAVE_OZONE
   *settings->paths.path_menu_ozone_font          = '\0';
   configuration_set_string(settings,
         settings->arrays.menu_ozone_color_theme,
         DEFAULT_OZONE_COLOR_THEME);
#endif

   configuration_set_string(settings,
         settings->arrays.discord_app_id,
         DEFAULT_DISCORD_APP_ID);

   configuration_set_string(settings,
         settings->arrays.ai_service_url,
         DEFAULT_AI_SERVICE_URL);

#ifdef HAVE_MATERIALUI
   if (g_defaults.menu_materialui_menu_color_theme_enable)
      settings->uints.menu_materialui_color_theme = g_defaults.menu_materialui_menu_color_theme;
#endif
#endif

   settings->uints.video_scale                 = DEFAULT_SCALE;

   if (live)
      video_driver_set_threaded(DEFAULT_VIDEO_THREADED);

   settings->floats.video_msg_color_r          = ((DEFAULT_MESSAGE_COLOR >> 16) & 0xff) / 255.0f;
   settings->floats.video_msg_color_g          = ((DEFAULT_MESSAGE_COLOR >>  8) & 0xff) / 255.0f;
   settings->floats.video_msg_color_b          = ((DEFAULT_MESSAGE_COLOR >>  0) & 0xff) / 255.0f;

   if (g_defaults.settings_video_refresh_rate > 0.0 &&
         g_defaults.settings_video_refresh_rate != DEFAULT_REFRESH_RATE)
      settings->floats.video_refresh_rate      = g_defaults.settings_video_refresh_rate;

   if (DEFAULT_AUDIO_DEVICE)
      configuration_set_string(settings,
            settings->arrays.audio_device,
            DEFAULT_AUDIO_DEVICE);

   if (!g_defaults.settings_out_latency)
      g_defaults.settings_out_latency          = DEFAULT_OUT_LATENCY;

   settings->uints.audio_latency               = g_defaults.settings_out_latency;
   settings->uints.audio_latency_floor         = DEFAULT_AUDIO_LATENCY_FLOOR;

   if (!g_defaults.settings_in_latency)
      g_defaults.settings_in_latency          = DEFAULT_IN_LATENCY;

   /* Device-optimal audio parameters supplied by the frontend.
    * Values saved in the config file still override these on
    * load. */
   if (g_defaults.settings_out_sample_rate > 0)
      settings->uints.audio_output_sample_rate =
            (unsigned)g_defaults.settings_out_sample_rate;


   if (live)
   {
      audio_set_float(AUDIO_ACTION_VOLUME_GAIN, settings->floats.audio_volume);
#ifdef HAVE_AUDIOMIXER
      audio_set_float(AUDIO_ACTION_MIXER_VOLUME_GAIN, settings->floats.audio_mixer_volume);
#endif
      audio_set_float(AUDIO_ACTION_RATE_CONTROL_DELTA, settings->floats.audio_rate_control_delta);
   }

#ifdef HAVE_MICROPHONE
   if (DEFAULT_MICROPHONE_DEVICE)
      configuration_set_string(settings,
            settings->arrays.microphone_device,
            DEFAULT_MICROPHONE_DEVICE);

   settings->uints.microphone_latency         = g_defaults.settings_in_latency;
#endif

   configuration_set_string(settings,
         settings->arrays.sort_savefiles_precedence,
         DEFAULT_SORT_SAVEFILES_PRECEDENCE);
   configuration_set_string(settings,
         settings->arrays.sort_savestates_precedence,
         DEFAULT_SORT_SAVESTATES_PRECEDENCE);
   configuration_set_string(settings,
         settings->arrays.midi_input,
         DEFAULT_MIDI_INPUT);
   configuration_set_string(settings,
         settings->arrays.midi_output,
         DEFAULT_MIDI_OUTPUT);

#ifdef HAVE_LAKKA
   configuration_set_bool(settings,
         settings->bools.ssh_enable, filestream_exists(LAKKA_SSH_PATH));
   configuration_set_bool(settings,
         settings->bools.samba_enable, !filestream_exists(LAKKA_SAMBA_DISABLED_FILE_PATH));
   configuration_set_bool(settings,
         settings->bools.bluetooth_enable, filestream_exists(LAKKA_BLUETOOTH_PATH));
   configuration_set_bool(settings, settings->bools.localap_enable, false);
   load_timezone(settings->arrays.timezone, TIMEZONE_LENGTH);
#ifdef HAVE_RETROFLAG
   configuration_set_bool(settings,
         settings->bools.safeshutdown_enable, filestream_exists(LAKKA_SAFESHUTDOWN_PATH));
#endif
#endif

#if __APPLE__
   configuration_set_bool(settings,
         settings->bools.accessibility_enable, RAIsVoiceOverRunning());
#endif

#ifdef ANDROID
   configuration_set_bool(settings,
         settings->bools.accessibility_enable, is_screen_reader_enabled());
#endif

#ifdef HAVE_MENU
   if (first_initialized)
      configuration_set_bool(settings,
            settings->bools.menu_show_start_screen,
            DEFAULT_MENU_SHOW_START_SCREEN);
#endif

#ifdef HAVE_CHEEVOS
   *settings->arrays.cheevos_username                 = '\0';
   *settings->arrays.cheevos_password                 = '\0';
   *settings->arrays.cheevos_token                    = '\0';
#endif

   /* The input's own state - the binds, the active remap, what a
    * controller's profile gave - is reset with the settings in use,
    * and only with them. Filling a copy with the defaults, which the
    * save does to write only what differs, reset all of it for a user
    * in the middle of a game: the remap gone, each port's kind of
    * device and analog-to-digital setting put back, and every bind and
    * profile copied aside and copied back to survive it. A copy gets
    * its remap defaults written into it, and nothing in use is
    * touched. */
   if (settings == config_st)
   {
      /* The binds; not the controllers that are connected, which are
       * no setting - forgetting them as well is for whoever is about
       * to start the joypad driver again (config_load(), and the
       * menu's reset to defaults). */
      input_config_reset_binds();
      input_remapping_deinit(false);
      input_remapping_set_defaults(false);
   }
   else
      input_remapping_defaults_into(settings);

   configuration_set_string(settings,
         settings->paths.network_buildbot_url, DEFAULT_BUILDBOT_SERVER_URL);
   configuration_set_string(settings,
         settings->paths.network_buildbot_assets_url,
         DEFAULT_BUILDBOT_ASSETS_SERVER_URL);

   *settings->arrays.input_keyboard_layout                = '\0';

   for (i = 0; i < MAX_USERS; i++)
   {
      settings->uints.input_joypad_index[i] = (unsigned)i;
      settings->uints.input_analog_dpad_mode[i] = ANALOG_DPAD_LSTICK;
#define PLAYER_DEFAULT(key, tag, label, def, fmt, low, high, step) \
      settings->floats.input_player_##key[i] = def;
      PLAYER_ANALOG_FLOATS(PLAYER_DEFAULT)
#undef PLAYER_DEFAULT
      settings->bools.input_player_trigger_full_range[i] = true;
      if (settings == config_st)
         input_config_set_device((unsigned)i, RETRO_DEVICE_JOYPAD);
      else
         settings->uints.input_libretro_device[i] = RETRO_DEVICE_JOYPAD;
      settings->uints.input_mouse_index[i] = (unsigned)i;
      settings->uints.input_keyboard_index[i] = 0;
      settings->uints.input_aim_stick[i]      = INPUT_AIM_STICK_NONE;
      settings->uints.input_touchpad[i]       = INPUT_TOUCHPAD_POINTER;
      settings->uints.input_touchpad_left[i]  = RETRO_DEVICE_ID_JOYPAD_SELECT;
      settings->uints.input_touchpad_right[i] = RETRO_DEVICE_ID_JOYPAD_START;
   }

   config_reset_video_screen_xr(settings, 0, RETRO_VIDEO_VIEWS_MAX);
   config_reset_video_menu_xr(settings);

   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
#ifdef HAVE_VIDEO_WINDOWS
      settings->uints.video_screen_window_pos[i] = 0;
      settings->uints.video_screen_window_dims[i] = 0;
      settings->bools.video_screen_window_fullscreen[i] = false;
      settings->bools.video_screen_window_pos_set[i] = false;
#endif
      settings->arrays.video_screen_display[i][0] = '\0';
      settings->uints.video_screen_corner[i]      = 0;
      settings->uints.video_screen_size[i]        = 0;
      settings->uints.video_screen_opacity[i]     = 0;
   }
   for (i = 0; i < MAX_USERS; i++)
      settings->bools.network_remote_enable_user[i] = false;
#ifdef HAVE_VIDEO_WINDOWS
   settings->arrays.video_menu_display[0] = '\0';
   if (!config_hdr_displays_held)
   {
      for (i = 0; i < VIDEO_HDR_DISPLAYS_MAX; i++)
      {
         settings->uints.video_hdr_display_mode[i] = VIDEO_HDR_DISPLAY_MODE_DEFAULT;
         settings->floats.video_hdr_display_paper_white_nits[i] = 0.0f;
         settings->floats.video_hdr_display_menu_nits[i] = 0.0f;
         settings->arrays.video_hdr_display_name[i][0] = '\0';
      }
      settings->arrays.video_hdr_main_display[0] = '\0';
   }
#endif

   custom_vp->dims   = 0;
   custom_vp->pos    = 0;
   settings->video_vp_custom_vertical = *custom_vp;

   /* Make sure settings from other configs carry over into defaults
    * for another config. */
   if (live)
   {
      if (!retroarch_override_setting_is_set(RARCH_OVERRIDE_SETTING_SAVE_PATH, NULL))
         dir_clear(RARCH_DIR_SAVEFILE);
      if (!retroarch_override_setting_is_set(RARCH_OVERRIDE_SETTING_STATE_PATH, NULL))
         dir_clear(RARCH_DIR_SAVESTATE);
   }

   *settings->paths.path_libretro_info = '\0';
   *settings->paths.directory_libretro = '\0';
   *settings->paths.directory_screenshot = '\0';
   *settings->paths.directory_system = '\0';
   *settings->paths.directory_nfc_tag = '\0';
   *settings->paths.path_nfc_tag = '\0';
   *settings->paths.directory_cache = '\0';
   *settings->paths.directory_input_remapping = '\0';
   *settings->paths.directory_core_assets = '\0';
   *settings->paths.directory_assets = '\0';
   *settings->paths.directory_dynamic_wallpapers = '\0';
   *settings->paths.directory_thumbnails = '\0';
   *settings->paths.directory_playlist = '\0';
   *settings->paths.directory_content_favorites = '\0';
   *settings->paths.directory_content_history = '\0';
   *settings->paths.directory_content_image_history = '\0';
   *settings->paths.directory_content_music_history = '\0';
   *settings->paths.directory_content_video_history = '\0';
   *settings->paths.directory_runtime_log = '\0';
   *settings->paths.directory_autoconfig = '\0';
#ifdef HAVE_MENU
   *settings->paths.directory_menu_content = '\0';
   *settings->paths.directory_menu_config = '\0';
#endif
   *settings->paths.directory_video_shader = '\0';
   *settings->paths.directory_video_filter = '\0';
   *settings->paths.directory_audio_filter = '\0';
   *settings->paths.directory_dlss = '\0';
   *settings->paths.directory_fsr = '\0';
   *settings->paths.directory_xess = '\0';

   if (live)
   {
      retroarch_ctl(RARCH_CTL_UNSET_UPS_PREF, NULL);
      retroarch_ctl(RARCH_CTL_UNSET_BPS_PREF, NULL);
      retroarch_ctl(RARCH_CTL_UNSET_IPS_PREF, NULL);
      retroarch_ctl(RARCH_CTL_UNSET_XDELTA_PREF, NULL);

      *recording_st->output_dir                  = '\0';
      *recording_st->config_dir                  = '\0';
   }

   *settings->paths.path_core_options            = '\0';
   *settings->paths.path_content_favorites       = '\0';
   *settings->paths.path_content_history         = '\0';
   *settings->paths.path_content_image_history   = '\0';
   *settings->paths.path_content_music_history   = '\0';
   *settings->paths.path_content_video_history   = '\0';
   *settings->paths.path_cheat_settings          = '\0';
#if !defined(__APPLE__) && !defined(ANDROID)
   *settings->paths.bundle_assets_src            = '\0';
   *settings->paths.bundle_assets_dst            = '\0';
   *settings->paths.bundle_assets_dst_subdir     = '\0';
#endif
   *settings->paths.path_cheat_database    = '\0';
   *settings->paths.path_cheat_user        = '\0';
   *settings->paths.path_menu_wallpaper    = '\0';
   *settings->paths.path_rgui_theme_preset = '\0';
   *settings->paths.path_content_database  = '\0';
   *settings->paths.path_overlay           = '\0';
   *settings->paths.path_osk_overlay       = '\0';
   *settings->paths.path_record_config     = '\0';
   *settings->paths.path_stream_config     = '\0';
   *settings->paths.path_stream_url        = '\0';
   *settings->paths.path_softfilter_plugin = '\0';

   *settings->paths.path_audio_dsp_plugin = '\0';
#ifdef HAVE_VULKAN_CUSTOM_DRIVER
   *settings->paths.path_vulkan_driver    = '\0';
#endif

   *settings->paths.log_dir = '\0';

   if (*g_defaults.dirs[DEFAULT_DIR_WALLPAPERS])
      configuration_set_string(settings,
            settings->paths.directory_dynamic_wallpapers,
            g_defaults.dirs[DEFAULT_DIR_WALLPAPERS]);
   if (*g_defaults.dirs[DEFAULT_DIR_THUMBNAILS])
      configuration_set_string(settings,
            settings->paths.directory_thumbnails,
            g_defaults.dirs[DEFAULT_DIR_THUMBNAILS]);
   if (*g_defaults.dirs[DEFAULT_DIR_REMAP])
      configuration_set_string(settings,
            settings->paths.directory_input_remapping,
            g_defaults.dirs[DEFAULT_DIR_REMAP]);
   if (*g_defaults.dirs[DEFAULT_DIR_CACHE])
      configuration_set_string(settings,
            settings->paths.directory_cache,
            g_defaults.dirs[DEFAULT_DIR_CACHE]);
   if (*g_defaults.dirs[DEFAULT_DIR_ASSETS])
      configuration_set_string(settings,
            settings->paths.directory_assets,
            g_defaults.dirs[DEFAULT_DIR_ASSETS]);
   if (*g_defaults.dirs[DEFAULT_DIR_CORE_ASSETS])
      configuration_set_string(settings,
            settings->paths.directory_core_assets,
            g_defaults.dirs[DEFAULT_DIR_CORE_ASSETS]);
   if (*g_defaults.dirs[DEFAULT_DIR_PLAYLIST])
      configuration_set_string(settings,
            settings->paths.directory_playlist,
            g_defaults.dirs[DEFAULT_DIR_PLAYLIST]);
   if (*g_defaults.dirs[DEFAULT_DIR_CONTENT_FAVORITES])
      configuration_set_string(settings,
            settings->paths.directory_content_favorites,
            g_defaults.dirs[DEFAULT_DIR_CONTENT_FAVORITES]);
   if (*g_defaults.dirs[DEFAULT_DIR_CONTENT_HISTORY])
      configuration_set_string(settings,
            settings->paths.directory_content_history,
            g_defaults.dirs[DEFAULT_DIR_CONTENT_HISTORY]);
   if (*g_defaults.dirs[DEFAULT_DIR_CONTENT_IMAGE_HISTORY])
      configuration_set_string(settings,
            settings->paths.directory_content_image_history,
            g_defaults.dirs[DEFAULT_DIR_CONTENT_IMAGE_HISTORY]);
   if (*g_defaults.dirs[DEFAULT_DIR_CONTENT_MUSIC_HISTORY])
      configuration_set_string(settings,
            settings->paths.directory_content_music_history,
            g_defaults.dirs[DEFAULT_DIR_CONTENT_MUSIC_HISTORY]);
   if (*g_defaults.dirs[DEFAULT_DIR_CONTENT_VIDEO_HISTORY])
      configuration_set_string(settings,
            settings->paths.directory_content_video_history,
            g_defaults.dirs[DEFAULT_DIR_CONTENT_VIDEO_HISTORY]);
   if (*g_defaults.dirs[DEFAULT_DIR_CORE])
      fill_pathname_expand_special(settings->paths.directory_libretro,
            g_defaults.dirs[DEFAULT_DIR_CORE],
            sizeof(settings->paths.directory_libretro));
   if (*g_defaults.dirs[DEFAULT_DIR_AUDIO_FILTER])
      configuration_set_string(settings,
            settings->paths.directory_audio_filter,
            g_defaults.dirs[DEFAULT_DIR_AUDIO_FILTER]);
   if (*g_defaults.dirs[DEFAULT_DIR_VIDEO_FILTER])
      configuration_set_string(settings,
            settings->paths.directory_video_filter,
            g_defaults.dirs[DEFAULT_DIR_VIDEO_FILTER]);
   if (*g_defaults.dirs[DEFAULT_DIR_SHADER])
      fill_pathname_expand_special(settings->paths.directory_video_shader,
            g_defaults.dirs[DEFAULT_DIR_SHADER],
            sizeof(settings->paths.directory_video_shader));

   if (*g_defaults.path_buildbot_server_url)
      configuration_set_string(settings,
            settings->paths.network_buildbot_url,
            g_defaults.path_buildbot_server_url);
   if (*g_defaults.dirs[DEFAULT_DIR_DATABASE])
      configuration_set_string(settings,
            settings->paths.path_content_database,
            g_defaults.dirs[DEFAULT_DIR_DATABASE]);
   if (*g_defaults.dirs[DEFAULT_DIR_CHEATS])
      configuration_set_string(settings,
            settings->paths.path_cheat_database,
            g_defaults.dirs[DEFAULT_DIR_CHEATS]);
   if (*g_defaults.dirs[DEFAULT_DIR_CHEATS_USER])
      configuration_set_string(settings,
            settings->paths.path_cheat_user,
            g_defaults.dirs[DEFAULT_DIR_CHEATS_USER]);
   if (*g_defaults.dirs[DEFAULT_DIR_CORE_INFO])
      fill_pathname_expand_special(settings->paths.path_libretro_info,
            g_defaults.dirs[DEFAULT_DIR_CORE_INFO],
            sizeof(settings->paths.path_libretro_info));
#ifdef HAVE_OVERLAY
   if (!*settings->paths.path_overlay)
      strlcpy(settings->paths.path_overlay, OVERLAY_V2_BUILTIN_PATH,
            sizeof(settings->paths.path_overlay));
   if (*g_defaults.dirs[DEFAULT_DIR_OVERLAY])
   {
      fill_pathname_expand_special(settings->paths.directory_overlay,
            g_defaults.dirs[DEFAULT_DIR_OVERLAY],
            sizeof(settings->paths.directory_overlay));
   }
#ifdef RARCH_MOBILE
   strlcpy(settings->paths.path_osk_overlay, OVERLAY_V2_OSK_PATH,
         sizeof(settings->paths.path_osk_overlay));
#endif
   if (*g_defaults.dirs[DEFAULT_DIR_OSK_OVERLAY])
      fill_pathname_expand_special(settings->paths.directory_osk_overlay,
            g_defaults.dirs[DEFAULT_DIR_OSK_OVERLAY],
            sizeof(settings->paths.directory_osk_overlay));
#endif

   if (*g_defaults.dirs[DEFAULT_DIR_MENU_CONFIG])
   {
      configuration_set_string(settings,
            settings->paths.directory_menu_config,
            g_defaults.dirs[DEFAULT_DIR_MENU_CONFIG]);
#if TARGET_OS_IPHONE
      {
         char config_file_path[PATH_MAX_LENGTH];
         fill_pathname_join_special(config_file_path,
               settings->paths.directory_menu_config,
               FILE_PATH_MAIN_CONFIG,
               sizeof(config_file_path));
         if (live)
            path_set(RARCH_PATH_CONFIG,
                  config_file_path);
      }
#endif
   }

   if (*g_defaults.dirs[DEFAULT_DIR_MENU_CONTENT])
      configuration_set_string(settings,
            settings->paths.directory_menu_content,
            g_defaults.dirs[DEFAULT_DIR_MENU_CONTENT]);

   if (*g_defaults.dirs[DEFAULT_DIR_AUTOCONFIG])
      configuration_set_string(settings,
            settings->paths.directory_autoconfig,
            g_defaults.dirs[DEFAULT_DIR_AUTOCONFIG]);

   if (live && *g_defaults.dirs[DEFAULT_DIR_SAVESTATE])
      dir_set(RARCH_DIR_SAVESTATE, g_defaults.dirs[DEFAULT_DIR_SAVESTATE]);

   if (live && *g_defaults.dirs[DEFAULT_DIR_SRAM])
      dir_set(RARCH_DIR_SAVEFILE, g_defaults.dirs[DEFAULT_DIR_SRAM]);

   if (*g_defaults.dirs[DEFAULT_DIR_SYSTEM])
      configuration_set_string(settings,
            settings->paths.directory_system,
            g_defaults.dirs[DEFAULT_DIR_SYSTEM]);
   if (*g_defaults.dirs[DEFAULT_DIR_SCREENSHOT])
      configuration_set_string(settings,
            settings->paths.directory_screenshot,
            g_defaults.dirs[DEFAULT_DIR_SCREENSHOT]);
   if (*g_defaults.dirs[DEFAULT_DIR_LOGS])
      configuration_set_string(settings,
            settings->paths.log_dir,
            g_defaults.dirs[DEFAULT_DIR_LOGS]);

   if (live && *g_defaults.dirs[DEFAULT_DIR_RECORD_OUTPUT])
      fill_pathname_expand_special(recording_st->output_dir,
            g_defaults.dirs[DEFAULT_DIR_RECORD_OUTPUT],
            sizeof(recording_st->output_dir));
   if (live && *g_defaults.dirs[DEFAULT_DIR_RECORD_CONFIG])
      fill_pathname_expand_special(recording_st->config_dir,
            g_defaults.dirs[DEFAULT_DIR_RECORD_CONFIG],
            sizeof(recording_st->config_dir));

   if (live && *g_defaults.path_config)
   {
      char temp_str[PATH_MAX_LENGTH];

      temp_str[0] = '\0';

      fill_pathname_expand_special(temp_str,
            g_defaults.path_config,
            sizeof(temp_str));
      path_set(RARCH_PATH_CONFIG, temp_str);
   }

   /* Built-in playlist default paths,
    * needed when creating a new cfg from scratch */
   {
      char new_path[PATH_MAX_LENGTH];

      fill_pathname_join_special(
            new_path,
            settings->paths.directory_playlist,
            FILE_PATH_BUILTIN,
            sizeof(new_path));

      if (     !(retroarch_get_flags() & RARCH_FLAGS_USER_DIRS_HELD)
            && !path_is_directory(new_path)
            && !path_dir_is_away(settings->paths.directory_playlist))
         path_mkdir(new_path);

      config_init_builtin_playlist(settings->paths.path_content_favorites,
            settings->paths.directory_content_favorites,
            new_path, FILE_PATH_CONTENT_FAVORITES);
      config_init_builtin_playlist(settings->paths.path_content_history,
            settings->paths.directory_content_history,
            new_path, FILE_PATH_CONTENT_HISTORY);
      config_init_builtin_playlist(settings->paths.path_content_image_history,
            settings->paths.directory_content_image_history,
            new_path, FILE_PATH_CONTENT_IMAGE_HISTORY);
      config_init_builtin_playlist(settings->paths.path_content_music_history,
            settings->paths.directory_content_music_history,
            new_path, FILE_PATH_CONTENT_MUSIC_HISTORY);
      config_init_builtin_playlist(settings->paths.path_content_video_history,
            settings->paths.directory_content_video_history,
            new_path, FILE_PATH_CONTENT_VIDEO_HISTORY);
   }

#ifdef HAVE_CONFIGFILE
   /* Avoid reloading config on every content load */
   if (live)
   {
      if (DEFAULT_BLOCK_CONFIG_READ)
         retroarch_ctl(RARCH_CTL_SET_BLOCK_CONFIG_READ, NULL);
      else
         retroarch_ctl(RARCH_CTL_UNSET_BLOCK_CONFIG_READ, NULL);
   }
#endif

#ifdef HAVE_MENU
   first_initialized = false;
#endif
}

void config_set_defaults(settings_t *target)
{
   if (target && target == config_st)
   {
      free(target->media_extra);
      target->media_extra = NULL;
      target->media_extra_count = 0;
   }
   config_set_defaults_with_rows(target, NULL);
}

/**
 * config_load:
 *
 * Loads a config file and reads all the values into memory.
 *
 */
void config_load(void)
{
   config_set_defaults(config_st);
#if defined(HAVE_CONFIGFILE) && defined(HAVE_MENU)
   config_baseline_capture_defaults();
#endif
   /* a load is followed by the drivers starting: the controllers are
    * found again then, and start from nothing here, as they did when
    * the defaults forgot them */
   input_config_forget_controllers();
#ifdef HAVE_CONFIGFILE
   config_parse_file();
#endif
#ifdef HAVE_ASSET_MOUNTS
   file_archive_mount(0, config_st->bools.keep_assets_in_zip ?
         config_st->paths.directory_assets : NULL, FILE_PATH_ASSETS_ZIP);
   file_archive_mount(1, config_st->bools.keep_assets_in_zip ?
         config_st->paths.directory_autoconfig : NULL, FILE_PATH_AUTOCONFIG_ZIP);
#endif
}

#ifdef HAVE_CONFIGFILE
static void config_normalize_video_scalars(settings_t *settings)
{
   if (settings->uints.video_hard_sync_frames > MAXIMUM_HARD_SYNC_FRAMES)
      settings->uints.video_hard_sync_frames = MAXIMUM_HARD_SYNC_FRAMES;
   if (settings->uints.video_max_swapchain_images < MINIMUM_MAX_SWAPCHAIN_IMAGES)
      settings->uints.video_max_swapchain_images = MINIMUM_MAX_SWAPCHAIN_IMAGES;
   if (settings->uints.video_max_swapchain_images > MAXIMUM_MAX_SWAPCHAIN_IMAGES)
      settings->uints.video_max_swapchain_images = MAXIMUM_MAX_SWAPCHAIN_IMAGES;
   if (settings->uints.video_frame_delay > MAXIMUM_FRAME_DELAY)
      settings->uints.video_frame_delay = MAXIMUM_FRAME_DELAY;
   settings->uints.video_swap_interval = MAX(settings->uints.video_swap_interval, 0);
   settings->uints.video_swap_interval = MIN(settings->uints.video_swap_interval, 4);
}

static void config_normalize_speed_scalars(settings_t *settings)
{
   if (settings->floats.slowmotion_ratio < 1.0f)
      configuration_set_float(settings, settings->floats.slowmotion_ratio, 1.0f);
   if (settings->floats.fastforward_ratio < 0.0f)
      configuration_set_float(settings, settings->floats.fastforward_ratio, 0.0f);
}

static void config_set_message_color(settings_t *settings, unsigned color)
{
   settings->floats.video_msg_color_r = ((color >> 16) & 0xff) / 255.0f;
   settings->floats.video_msg_color_g = ((color >>  8) & 0xff) / 255.0f;
   settings->floats.video_msg_color_b = ((color >>  0) & 0xff) / 255.0f;
}

#ifdef HAVE_CLOUDSYNC
static void config_migrate_cloud_sync_saves(config_file_t *conf, settings_t *settings)
{
   bool enabled;
   if (!config_get_bool(conf, "cloud_sync_sync_saves", &enabled))
      return;
   if (!config_get_entry(conf, "cloud_sync_sync_save_files"))
      settings->bools.cloud_sync_sync_save_files = enabled;
   if (!config_get_entry(conf, "cloud_sync_sync_save_states"))
      settings->bools.cloud_sync_sync_save_states = enabled;
}
#endif

static void config_migrate_favorites_size(config_file_t *conf, settings_t *settings)
{
   if (config_get_entry(conf, "content_history_size")
         && !config_get_entry(conf, "content_favorites_size"))
   {
      if (settings->uints.content_history_size > 999)
         settings->ints.content_favorites_size = -1;
      else
         settings->ints.content_favorites_size =
               (int)settings->uints.content_history_size;
   }
}

static struct config_entry_list *config_migrate_confirm_quit(
      config_file_t *conf, settings_t *settings)
{
   struct config_entry_list *entry = config_get_entry(conf, "quit_press_twice");
   if (entry)
      configuration_set_bool(settings, settings->bools.confirm_quit,
            string_is_equal(entry->value, "true") ? true : false);
   return entry;
}

#ifdef HAVE_CHEEVOS
static void config_migrate_leaderboards(settings_t *settings, const char *value)
{
   if (!*value)
      return;
   settings->bools.cheevos_visibility_lboard_start =
         string_is_equal(value, "true") || string_is_equal(value, "notifications");
   settings->bools.cheevos_visibility_lboard_submit =
         string_is_equal(value, "true") || string_is_equal(value, "trackers")
         || string_is_equal(value, "notifications");
   settings->bools.cheevos_visibility_lboard_cancel =
         string_is_equal(value, "true") || string_is_equal(value, "notifications");
   settings->bools.cheevos_visibility_lboard_trackers =
         string_is_equal(value, "true") || string_is_equal(value, "trackers");
}
#endif


static void config_read_player_analog(config_file_t *conf,
      settings_t *settings, unsigned user)
{
   char key[64];
   float value;
   bool enabled;
#define PLAYER_READ(field, tag, label, def, fmt, low, high, step) \
   snprintf(key, sizeof(key), "input_player%u_" #field, user + 1); \
   if (!conf || !config_get_float(conf, key, &value) \
         || !(value >= low && value <= high)) \
      value = settings->floats.input_##field; \
   settings->floats.input_player_##field[user] = value;
   PLAYER_ANALOG_FLOATS(PLAYER_READ)
#undef PLAYER_READ
   snprintf(key, sizeof(key), "input_player%u_trigger_full_range", user + 1);
   if (!conf || !config_get_bool(conf, key, &enabled))
      enabled = settings->bools.input_trigger_full_range;
   settings->bools.input_player_trigger_full_range[user] = enabled;
}

#ifdef HAVE_MENU
/* Menu comparison baseline: the global configuration as the loader
 * would leave it, or the defaults it is loaded over, so the menu can
 * tint a value that differs from the one picked.
 *
 * Built on the main thread only - on menu open when the file changed
 * on disk, and when the global configuration is saved or reloaded
 * while the menu is up - and read by whichever thread draws the menu,
 * which under threaded video is the video thread.  The slots are
 * allocated on the first build and live until retroarch_config_deinit(),
 * which runs after the video thread is gone.  A build fills the slot
 * that is not live and publishes it with a release store, so a reader
 * never touches freed memory, and never a slot being filled unless two
 * builds land inside one menu_entry_get() - at worst one frame of
 * wrong tint, never a fault.  The defaults have one slot, refilled in
 * place by config_load(), under the same bound.
 *
 * Everything a comparison needs is resolved at build time: numeric
 * values sit in a sorted table of packed keys, strings are normalised
 * once into a pool, and the configuration file is not kept open.  A
 * comparison is a binary search and a word or string compare. */

enum config_baseline_type
{
   CONFIG_BASELINE_BOOL = 0,
   CONFIG_BASELINE_INT,
   CONFIG_BASELINE_INT_HI,
   CONFIG_BASELINE_INT_LO,
   CONFIG_BASELINE_UINT,
   CONFIG_BASELINE_UINT_HI,
   CONFIG_BASELINE_UINT_LO,
   CONFIG_BASELINE_SIZE,
   CONFIG_BASELINE_FLOAT
};

/* A numeric key is the value's offset into settings_t above its type
 * in the low four bits, so the table is searched as plain integers */
#define CONFIG_BASELINE_KEY(offset, type) \
   (((uint32_t)(offset) << 4) | (uint32_t)(type))
#define CONFIG_BASELINE_NUMERIC_MAX (SETTINGS_BOOL_COUNT_MAX \
      + SETTINGS_INT_COUNT_MAX + SETTINGS_UINT_COUNT_MAX \
      + SETTINGS_SIZE_COUNT_MAX + SETTINGS_FLOAT_COUNT_MAX \
      + 11 * MAX_USERS + MAX_LEDS + 3)
#define CONFIG_BASELINE_STRING_MAX (SETTINGS_ARRAY_COUNT_MAX \
      + SETTINGS_PATH_COUNT_MAX)
/* A typical configuration fills about a kilobyte of this */
#define CONFIG_BASELINE_POOL_SIZE    0x4000
#if CONFIG_BASELINE_POOL_SIZE > 0x10000
#error "Baseline string offsets and lengths require a pool of at most 64 KiB"
#endif
#define CONFIG_BASELINE_EXTERNAL_MAX 5
/* The live pair, then the defaults */
#define CONFIG_BASELINE_SLOT_DEFAULTS 2

/* One word: a size_t value sits in size_values, and baseline_uint
 * holds its index there */
union config_baseline_value
{
   bool baseline_bool;
   int baseline_int;
   unsigned baseline_uint;
   float baseline_float;
};

/* A registered setting that lives outside settings_t */
struct config_baseline_external
{
   const void *ext_ptr;
   union config_baseline_value ext_value;
   enum config_baseline_type ext_type;
};

struct config_baseline_string
{
   uint32_t str_field_offset; /* into settings_t, sorted */
   /* Both values are bounded by the 16 KiB string pool. */
   uint16_t str_pool_offset;
   uint16_t str_length; /* excludes the terminator */
};

typedef struct config_baseline
{
   uint32_t num_keys[CONFIG_BASELINE_NUMERIC_MAX];
   union config_baseline_value num_values[CONFIG_BASELINE_NUMERIC_MAX];
   size_t size_values[SETTINGS_SIZE_COUNT_MAX];
   struct config_baseline_string strs[CONFIG_BASELINE_STRING_MAX];
   struct config_baseline_external exts[CONFIG_BASELINE_EXTERNAL_MAX];
   retro_keybind_set binds[MAX_USERS];
   uint32_t num_count;
   uint32_t size_count;
   uint32_t str_count;
   uint32_t ext_count;
   uint32_t pool_used;
   char pool[CONFIG_BASELINE_POOL_SIZE];
} config_baseline_t;

/* Main thread only, but for config_baseline_live. Three slots: the
 * two live ones, then the defaults, taken in the same compact form
 * before the configuration file is loaded over them. */
static config_baseline_t *config_baseline_slots;
static int64_t config_baseline_mtime;
static bool config_baseline_stale = true;
/* By enum menu_changed_setting_source. 0: no baseline; otherwise the
 * slot to compare with plus one */
static retro_atomic_int_t
      config_baseline_live[MENU_CHANGED_SETTING_SOURCE_LAST];

static bool config_baseline_add(config_baseline_t *baseline,
      const settings_t *scratch, const void *ptr, size_t size,
      enum config_baseline_type type)
{
   uintptr_t start = (uintptr_t)scratch;
   uintptr_t at    = (uintptr_t)ptr;
   if (     !ptr
         || at < start
         || at - start > sizeof(*scratch) - size
         || baseline->num_count >= CONFIG_BASELINE_NUMERIC_MAX)
      return false;
   baseline->num_keys[baseline->num_count++] =
         CONFIG_BASELINE_KEY(at - start, type);
   return true;
}

static struct config_baseline_external *config_baseline_add_external(
      config_baseline_t *baseline, const void *ptr,
      enum config_baseline_type type)
{
   struct config_baseline_external *ext;
   if (!ptr || baseline->ext_count >= CONFIG_BASELINE_EXTERNAL_MAX)
      return NULL;
   ext           = &baseline->exts[baseline->ext_count++];
   ext->ext_ptr  = ptr;
   ext->ext_type = type;
   return ext;
}

static int config_baseline_key_cmp(const void *a, const void *b)
{
   uint32_t l = *(const uint32_t*)a;
   uint32_t r = *(const uint32_t*)b;
   return (l > r) - (l < r);
}

static int config_baseline_string_cmp(const void *a, const void *b)
{
   uint32_t l = ((const struct config_baseline_string*)a)->str_field_offset;
   uint32_t r = ((const struct config_baseline_string*)b)->str_field_offset;
   return (l > r) - (l < r);
}

/* The loader's own reads, for the numeric types that have no row
 * helper of theirs to call. No @conf: the defaults are being taken. */
static void config_baseline_read_bool(config_file_t *conf,
      const char *key, bool *value)
{
   bool tmp = false;
   if (conf && config_get_bool(conf, key, &tmp))
      *value = tmp;
}

static void config_baseline_read_uint(config_file_t *conf,
      const char *key, unsigned *value)
{
   int tmp = 0;
   if (conf && config_get_int(conf, key, &tmp))
      *value = (tmp < 0 && string_is_equal(key,
               "audio_wasapi_sh_buffer_length")) ? 0 : (unsigned)tmp;
}

static void config_baseline_read_float(config_file_t *conf,
      const char *key, float *value)
{
   float tmp = 0.0f;
   if (conf && config_get_float(conf, key, &tmp))
      *value = tmp;
}

/* Rewrites @s as the loader would leave it; false for a value whose
 * loaded form depends on context this cannot see */
static bool config_baseline_string_normalize(const char *key,
      char *s, size_t capacity, size_t *length)
{
   if (!key)
      return true;
   if (*key == 'c' && (
            string_starts_with(key, "content_favorites_")
         || string_starts_with(key, "content_history_")
         || string_starts_with(key, "content_image_history_")
         || string_starts_with(key, "content_music_history_")
         || string_starts_with(key, "content_video_")))
      return false;
   if (!strcmp(key, "screenshot_directory"))
   {
      if (*s && (!strcmp(s, "default") || !path_is_directory(s)))
         *s = '\0';
   }
   else if (!strcmp(s, "Off"))
   {
      if (!strcmp(key, "midi_input"))
         *length = strlcpy(s, DEFAULT_MIDI_INPUT, capacity);
      else if (!strcmp(key, "midi_output"))
         *length = strlcpy(s, DEFAULT_MIDI_OUTPUT, capacity);
   }
   else if (strcmp(s, "default"))
      return true;
   else if (!strcmp(key, "log_dir"))
      *length = strlcpy(s, g_defaults.dirs[DEFAULT_DIR_LOGS], capacity);
#ifdef _3DS
   else if (!strcmp(key, "bottom_assets_directory"))
      *length = strlcpy(s, g_defaults.dirs[DEFAULT_DIR_BOTTOM_ASSETS], capacity);
#endif
   else if (   !strcmp(key, "menu_wallpaper")
            || !strcmp(key, "rgui_menu_theme_preset")
            || !strcmp(key, "video_shader_dir")
            || !strcmp(key, "video_filter_dir")
            || !strcmp(key, "audio_filter_dir")
            || !strcmp(key, "core_assets_directory")
            || !strcmp(key, "assets_directory")
            || !strcmp(key, "dynamic_wallpapers_directory")
            || !strcmp(key, "thumbnails_directory")
            || !strcmp(key, "playlist_directory")
            || !strcmp(key, "runtime_log_directory")
            || !strcmp(key, "rgui_browser_directory")
            || !strcmp(key, "rgui_config_directory")
            || !strcmp(key, "overlay_directory")
            || !strcmp(key, "osk_overlay_directory")
            || !strcmp(key, "system_directory"))
      *s = '\0';
   return true;
}

static int config_baseline_search(const uint32_t *keys, size_t stride,
      uint32_t count, uint32_t key);

/* What the file leaves alone is read from @defaults' own pool, or from
 * @field when the defaults themselves are being taken */
static void config_baseline_add_string(config_baseline_t *baseline,
      const config_baseline_t *defaults,
      const settings_t *scratch, const char *field, const char *key,
      config_file_t *conf, bool is_path)
{
   size_t len;
   const struct config_entry_list *entry;
   struct config_baseline_string *str;
   /* Read, normalised and kept in place at the end of the pool, which
    * only counts it once it is known to fit */
   char *value = baseline->pool + baseline->pool_used;
   size_t room = CONFIG_BASELINE_POOL_SIZE - baseline->pool_used;

   /* A path kept outside settings_t is never compared */
   if (     (uintptr_t)field <  (uintptr_t)scratch
         || (uintptr_t)field >= (uintptr_t)(scratch + 1))
      return;
   if (room > PATH_MAX_LENGTH)
      room = PATH_MAX_LENGTH;
   if (!room || baseline->str_count >= CONFIG_BASELINE_STRING_MAX)
      return;
   entry = conf ? config_get_entry(conf, key) : NULL;
   if (entry)
      len = is_path
            ? fill_pathname_expand_special(value, entry->value, room)
            : strlcpy(value, entry->value, room);
   else if (defaults)
   {
      int idx = config_baseline_search(
            &defaults->strs[0].str_field_offset,
            sizeof(defaults->strs[0]), defaults->str_count,
            (uint32_t)((uintptr_t)field - (uintptr_t)scratch));
      if (idx < 0)
      {
         *value = '\0';
         len    = 0;
      }
      else
      {
         const struct config_baseline_string *saved = &defaults->strs[idx];
         len = saved->str_length;
         if (len >= room)
            len = room - 1;
         memcpy(value, defaults->pool + saved->str_pool_offset, len);
         value[len] = '\0';
      }
   }
   else
      len = strlcpy(value, field, room);

   if (!config_baseline_string_normalize(key, value, room, &len))
      return;
   /* Normalization can clear the field. Copy functions may report the
    * untruncated length, but the pool counts only stored bytes. */
   if (!*value)
      len = 0;
   len = len < room ? len + 1 : room;
   /* Filling what is left of the pool may have cut it short: a value
    * then goes untinted rather than compared against that */
   if (len == room && room < PATH_MAX_LENGTH)
      return;
   str                   = &baseline->strs[baseline->str_count++];
   str->str_field_offset = (uint32_t)((uintptr_t)field - (uintptr_t)scratch);
   str->str_pool_offset  = (uint16_t)baseline->pool_used;
   str->str_length       = (uint16_t)(len - 1);
   baseline->pool_used  += (uint32_t)len;
}

/* Reads each bind of @conf over the defaults @baseline->binds starts
 * from. The names are never compared, and a user no key of the file
 * names keeps the defaults. */
static void config_baseline_read_binds(config_baseline_t *baseline,
      config_file_t *conf)
{
   unsigned user;
   uint32_t named = input_config_users_named(conf, NULL);

   for (user = 0; user < MAX_USERS; user++)
   {
      unsigned i;
      char key[64];

      if (!(named & ((uint32_t)1 << user)))
         continue;

      for (i = 0; i < RARCH_BIND_LIST_END; i++)
      {
         size_t _len;
         struct retro_keybind *bind = &baseline->binds[user][i];

         if (     RETRO_KEYBIND_VALID(bind)
               && (_len = input_config_bind_key(key, sizeof(key), user, i)))
            input_config_read_bind(conf, key, _len, sizeof(key), bind, NULL);
      }
   }
}

/* Writes every number @defaults registered back into @scratch.  Its
 * strings are read where they are. */
static void config_baseline_apply_defaults(
      const config_baseline_t *defaults, settings_t *scratch)
{
   uint32_t j;
   for (j = 0; j < defaults->num_count; j++)
   {
      char *field = (char*)scratch + (defaults->num_keys[j] >> 4);
      const union config_baseline_value *in = &defaults->num_values[j];
      switch ((enum config_baseline_type)(defaults->num_keys[j] & 0xf))
      {
         case CONFIG_BASELINE_BOOL:
            *(bool*)field     = in->baseline_bool;
            break;
         case CONFIG_BASELINE_INT:
         case CONFIG_BASELINE_INT_HI:
         case CONFIG_BASELINE_INT_LO:
            *(int*)field      = in->baseline_int;
            break;
         case CONFIG_BASELINE_UINT:
         case CONFIG_BASELINE_UINT_HI:
         case CONFIG_BASELINE_UINT_LO:
            *(unsigned*)field = in->baseline_uint;
            break;
         case CONFIG_BASELINE_SIZE:
            *(size_t*)field   = defaults->size_values[in->baseline_uint];
            break;
         case CONFIG_BASELINE_FLOAT:
            *(float*)field    = in->baseline_float;
            break;
      }
   }
}

struct config_baseline_scratch
{
   settings_t settings;
   union config_setting_rows rows;
};

/* Fills @baseline from @conf over @defaults. With neither, takes the
 * live settings as they are: the defaults, before any file is loaded */
static bool config_baseline_build(config_baseline_t *baseline,
      config_file_t *conf, const config_baseline_t *defaults)
{
   unsigned i;
   int bool_count               = SETTINGS_BOOL_COUNT_MAX;
   int int_count                = SETTINGS_INT_COUNT_MAX;
   int uint_count               = SETTINGS_UINT_COUNT_MAX;
   int size_count               = SETTINGS_SIZE_COUNT_MAX;
   int float_count              = SETTINGS_FLOAT_COUNT_MAX;
   int array_count              = SETTINGS_ARRAY_COUNT_MAX;
   int path_count               = SETTINGS_PATH_COUNT_MAX;
   struct config_bool_setting *bools;
   struct config_int_setting *ints;
   struct config_uint_setting *uints;
   struct config_size_setting *sizes;
   struct config_float_setting *floats;
   struct config_array_setting *arrays;
   struct config_path_setting *paths;
   /* Only the numeric fields preceding arrays need a writable copy.
    * During default capture, borrow live strings until they are copied
    * into the pool. Later builds read missing strings from that pool. */
   struct config_baseline_scratch *work =
         (struct config_baseline_scratch*)malloc(sizeof(*work));
   settings_t *scratch;
   settings_t *strings;

   baseline->num_count  = 0;
   baseline->size_count = 0;
   baseline->str_count  = 0;
   baseline->ext_count = 0;
   baseline->pool_used = 0;

   if (!work)
      return false;
   scratch = &work->settings;
   strings = defaults ? scratch : config_st;
   if (!defaults)
      memcpy(scratch, config_st, offsetof(settings_t, arrays));
   else
   {
      memset(scratch, 0, offsetof(settings_t, arrays));
      config_baseline_apply_defaults(defaults, scratch);
   }

   /* Only one row table is needed at a time. */
   memset(work->rows.bools, 0, sizeof(work->rows.bools));
   bools = populate_settings_bool_into(scratch, &bool_count, work->rows.bools);
   for (i = 0; i < (unsigned)bool_count; i++)
   {
      if (config_baseline_add(baseline, scratch, bools[i].ptr,
               sizeof(*bools[i].ptr), CONFIG_BASELINE_BOOL))
         config_baseline_read_bool(conf, bools[i].ident, bools[i].ptr);
      else if (bools[i].flags & CFG_BOOL_FLG_DEF_ENABLE)
      {
         struct config_baseline_external *ext = config_baseline_add_external(
               baseline, bools[i].ptr, CONFIG_BASELINE_BOOL);
         if (ext)
         {
            ext->ext_value.baseline_bool = bools[i].def;
            config_baseline_read_bool(conf, bools[i].ident,
                  &ext->ext_value.baseline_bool);
         }
      }
   }

   memset(work->rows.ints, 0, sizeof(work->rows.ints));
   ints = populate_settings_int_into(scratch, &int_count, work->rows.ints);
   for (i = 0; i < (unsigned)int_count; i++)
   {
      enum config_baseline_type type = CONFIG_BASELINE_INT;
      int value                      = cfg_int_get(&ints[i]);
      if (ints[i].half == CFG_HALF_HI)
         type = CONFIG_BASELINE_INT_HI;
      else if (ints[i].half == CFG_HALF_LO)
         type = CONFIG_BASELINE_INT_LO;
      if (     config_baseline_add(baseline, scratch, ints[i].ptr,
                  sizeof(*ints[i].ptr), type)
            && conf
            && config_get_int(conf, ints[i].ident, &value))
         cfg_int_set(&ints[i], value);
   }

   memset(work->rows.uints, 0, sizeof(work->rows.uints));
   uints = populate_settings_uint_into(scratch, &uint_count, work->rows.uints);
   for (i = 0; i < (unsigned)uint_count; i++)
   {
      enum config_baseline_type type = CONFIG_BASELINE_UINT;
      if (uints[i].half == CFG_HALF_HI)
         type = CONFIG_BASELINE_UINT_HI;
      else if (uints[i].half == CFG_HALF_LO)
         type = CONFIG_BASELINE_UINT_LO;
      if (config_baseline_add(baseline, scratch, uints[i].ptr,
               sizeof(*uints[i].ptr), type))
      {
         int value = 0;
         if (conf && config_get_int(conf, uints[i].ident, &value))
            cfg_uint_set(&uints[i], (value < 0 && string_is_equal(
                        uints[i].ident, "audio_wasapi_sh_buffer_length"))
                  ? 0 : (unsigned)value);
      }
      else if (uints[i].flags & CFG_BOOL_FLG_DEF_ENABLE)
      {
         struct config_baseline_external *ext = config_baseline_add_external(
               baseline, uints[i].ptr, CONFIG_BASELINE_UINT);
         if (ext)
         {
            ext->ext_value.baseline_uint = uints[i].def;
            config_baseline_read_uint(conf, uints[i].ident,
                  &ext->ext_value.baseline_uint);
         }
      }
   }

   memset(work->rows.sizes, 0, sizeof(work->rows.sizes));
   sizes = populate_settings_size_into(scratch, &size_count, work->rows.sizes);
   for (i = 0; i < (unsigned)size_count; i++)
   {
      if (config_baseline_add(baseline, scratch, sizes[i].ptr,
               sizeof(*sizes[i].ptr), CONFIG_BASELINE_SIZE))
      {
         size_t tmp = 0;
         if (conf && config_get_size_t(conf, sizes[i].ident, &tmp))
            *sizes[i].ptr = tmp;
         /* As the loader: a small rewind_buffer_size is in megabytes */
         if (     string_is_equal(sizes[i].ident, "rewind_buffer_size")
               && *sizes[i].ptr < 10000)
            *sizes[i].ptr = *sizes[i].ptr * 1024 * 1024;
      }
   }

   memset(work->rows.floats, 0, sizeof(work->rows.floats));
   floats = populate_settings_float_into(scratch, &float_count, work->rows.floats);
   for (i = 0; i < (unsigned)float_count; i++)
   {
      if (config_baseline_add(baseline, scratch, floats[i].ptr,
               sizeof(*floats[i].ptr), CONFIG_BASELINE_FLOAT))
         config_baseline_read_float(conf, floats[i].ident, floats[i].ptr);
      else if (floats[i].flags & CFG_BOOL_FLG_DEF_ENABLE)
      {
         struct config_baseline_external *ext = config_baseline_add_external(
               baseline, floats[i].ptr, CONFIG_BASELINE_FLOAT);
         if (ext)
         {
            ext->ext_value.baseline_float = floats[i].def;
            config_baseline_read_float(conf, floats[i].ident,
                  &ext->ext_value.baseline_float);
         }
      }
   }

   for (i = 0; i < MAX_USERS; i++)
   {
      unsigned j;
      char key[64];
      unsigned *values[4];
      static const char *const suffixes[4] = {
         "mouse_index", "joypad_index", "analog_dpad_mode",
         "device_reservation_type"
      };
#define PLAYER_BASELINE(field, tag, label, def, fmt, low, high, step) \
      config_baseline_add(baseline, scratch, &scratch->floats.input_player_##field[i], \
            sizeof(float), CONFIG_BASELINE_FLOAT);
      PLAYER_ANALOG_FLOATS(PLAYER_BASELINE)
#undef PLAYER_BASELINE
      config_baseline_add(baseline, scratch, &scratch->bools.input_player_trigger_full_range[i],
            sizeof(bool), CONFIG_BASELINE_BOOL);
      config_read_player_analog(conf, scratch, i);
      values[0] = &scratch->uints.input_mouse_index[i];
      values[1] = &scratch->uints.input_joypad_index[i];
      values[2] = &scratch->uints.input_analog_dpad_mode[i];
      values[3] = &scratch->uints.input_device_reservation_type[i];
      for (j = 0; j < ARRAY_SIZE(values); j++)
      {
         if (     config_baseline_add(baseline, scratch, values[j],
                  sizeof(*values[j]), CONFIG_BASELINE_UINT)
               && conf)
         {
            snprintf(key, sizeof(key), "input_player%u_%s", i + 1,
                  suffixes[j]);
            config_baseline_read_uint(conf, key, values[j]);
         }
      }
   }
#ifdef HAVE_NETWORKGAMEPAD
   for (i = 0; i < MAX_USERS; i++)
   {
      char key[64];
      bool *value = &scratch->bools.network_remote_enable_user[i];
      if (     config_baseline_add(baseline, scratch, value, sizeof(*value),
               CONFIG_BASELINE_BOOL)
            && conf)
      {
         snprintf(key, sizeof(key), "network_remote_enable_user_p%u", i + 1);
         config_baseline_read_bool(conf, key, value);
      }
   }
#endif
   for (i = 0; i < MAX_LEDS; i++)
   {
      char key[64];
      unsigned *value = &scratch->uints.led_map[i];
      snprintf(key, sizeof(key), "led%u_map", i + 1);
      *value = (unsigned)-1;
      if (config_baseline_add(baseline, scratch, value, sizeof(*value),
               CONFIG_BASELINE_UINT))
         config_baseline_read_uint(conf, key, value);
   }
   {
      unsigned msg_color;
      config_baseline_add(baseline, scratch, &scratch->floats.video_msg_color_r,
            sizeof(float), CONFIG_BASELINE_FLOAT);
      config_baseline_add(baseline, scratch, &scratch->floats.video_msg_color_g,
            sizeof(float), CONFIG_BASELINE_FLOAT);
      config_baseline_add(baseline, scratch, &scratch->floats.video_msg_color_b,
            sizeof(float), CONFIG_BASELINE_FLOAT);
      if (conf && config_get_hex(conf, "video_message_color", &msg_color))
         config_set_message_color(scratch, msg_color);
   }

   config_normalize_video_scalars(scratch);
   config_normalize_speed_scalars(scratch);
   if (conf)
   {
      config_migrate_favorites_size(conf, scratch);
#ifdef HAVE_CLOUDSYNC
      config_migrate_cloud_sync_saves(conf, scratch);
#endif
      config_migrate_confirm_quit(conf, scratch);
   }
#ifdef HAVE_CHEEVOS
   {
      const struct config_entry_list *entry = conf
            ? config_get_entry(conf, "cheevos_leaderboards_enable") : NULL;
      if (entry)
         config_migrate_leaderboards(scratch, entry->value);
      else if (!defaults)
         config_migrate_leaderboards(scratch,
               strings->arrays.cheevos_leaderboards_enable);
   }
#endif

   /* Numeric values are taken once every migration has run. Every
    * build registers the same rows: the defaults have the sorted keys */
   if (defaults && defaults->num_count == baseline->num_count)
      memcpy(baseline->num_keys, defaults->num_keys,
            baseline->num_count * sizeof(baseline->num_keys[0]));
   else
      qsort(baseline->num_keys, baseline->num_count,
            sizeof(baseline->num_keys[0]), config_baseline_key_cmp);
   for (i = 0; i < baseline->num_count; i++)
   {
      const char *field = (const char*)scratch + (baseline->num_keys[i] >> 4);
      union config_baseline_value *out = &baseline->num_values[i];
      switch ((enum config_baseline_type)(baseline->num_keys[i] & 0xf))
      {
         case CONFIG_BASELINE_BOOL:
            out->baseline_bool  = *(const bool*)field;
            break;
         case CONFIG_BASELINE_INT:
         case CONFIG_BASELINE_INT_HI:
         case CONFIG_BASELINE_INT_LO:
            out->baseline_int   = *(const int*)field;
            break;
         case CONFIG_BASELINE_UINT:
         case CONFIG_BASELINE_UINT_HI:
         case CONFIG_BASELINE_UINT_LO:
            out->baseline_uint  = *(const unsigned*)field;
            break;
         case CONFIG_BASELINE_SIZE:
            if (baseline->size_count < SETTINGS_SIZE_COUNT_MAX)
            {
               out->baseline_uint = baseline->size_count;
               baseline->size_values[baseline->size_count++] =
                     *(const size_t*)field;
            }
            else /* never matched: compares as unsupported */
               out->baseline_uint = (unsigned)-1;
            break;
         case CONFIG_BASELINE_FLOAT:
            out->baseline_float = *(const float*)field;
            break;
      }
   }

   memset(work->rows.arrays, 0, sizeof(work->rows.arrays));
   arrays = populate_settings_array_into(strings, &array_count, work->rows.arrays);
   for (i = 0; i < (unsigned)array_count; i++)
      if (arrays[i].flags & CFG_BOOL_FLG_HANDLE)
         config_baseline_add_string(baseline, defaults, strings, arrays[i].ptr,
               arrays[i].ident, conf, false);

   memset(work->rows.paths, 0, sizeof(work->rows.paths));
   paths = populate_settings_path_into(strings, &path_count, work->rows.paths);
   for (i = 0; i < (unsigned)path_count; i++)
      if (   (paths[i].flags & CFG_BOOL_FLG_HANDLE)
#if !IOS
          || string_is_equal(paths[i].ident, "libretro_directory")
#endif
         )
         config_baseline_add_string(baseline, defaults, strings, paths[i].ptr,
               paths[i].ident, conf, true);

   qsort(baseline->strs, baseline->str_count, sizeof(baseline->strs[0]),
         config_baseline_string_cmp);

   if (defaults)
      memcpy(baseline->binds, defaults->binds, sizeof(baseline->binds));
   else
      for (i = 0; i < MAX_USERS; i++)
         memcpy(baseline->binds[i], input_config_bind(i, 0),
               sizeof(baseline->binds[i]));
   if (conf)
      config_baseline_read_binds(baseline, conf);
   free(work);
   return true;
}

/* Builds from @conf, or from the file when NULL, and publishes */
static void config_baseline_update(config_file_t *conf)
{
   config_baseline_t *slot;
   config_file_t *own = NULL;
   const char *path   = path_get(RARCH_PATH_CONFIG);
   int live;

   config_baseline_stale = false;
   if (!path_get_mtime(path, &config_baseline_mtime))
      config_baseline_mtime = -1;
   /* No defaults taken: config_load() has not run, or had no memory */
   if (!retro_atomic_load_acquire_int(
            &config_baseline_live[MENU_CHANGED_SETTING_SOURCE_DEFAULT]))
      return;
   if (!conf)
   {
      if (!string_is_empty(path))
         own = config_file_new_from_path_to_string(path);
      if (!own)
      {
         retro_atomic_store_release_int(
               &config_baseline_live[MENU_CHANGED_SETTING_SOURCE_CONFIG], 0);
         return;
      }
      conf = own;
   }
   live = retro_atomic_load_acquire_int(
         &config_baseline_live[MENU_CHANGED_SETTING_SOURCE_CONFIG]);
   slot = &config_baseline_slots[(live == 1) ? 1 : 0];
   retro_atomic_store_release_int(
         &config_baseline_live[MENU_CHANGED_SETTING_SOURCE_CONFIG],
         config_baseline_build(slot, conf,
               &config_baseline_slots[CONFIG_BASELINE_SLOT_DEFAULTS])
         ? (int)(slot - config_baseline_slots) + 1 : 0);
   if (own)
      config_file_free(own);
}

/* The global configuration changed: rebuild now if the menu shows,
 * otherwise on its next open */
static void config_baseline_global_changed(config_file_t *conf)
{
   if (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE)
      config_baseline_update(conf);
   else
      config_baseline_stale = true;
}

void config_baseline_menu_open(void)
{
   if (!config_baseline_stale && config_baseline_slots)
   {
      /* One stat in place of a read, to pick up an edit from outside */
      int64_t mtime = -1;
      if (!path_get_mtime(path_get(RARCH_PATH_CONFIG), &mtime))
         mtime = -1;
      if (mtime == config_baseline_mtime)
         return;
   }
   config_baseline_update(NULL);
}

/* Main thread, from config_load() with the defaults in place */
static void config_baseline_capture_defaults(void)
{
   config_baseline_stale = true;
   /* Retired first: on a reload the menu may be up. The slots stay
    * allocated whatever happens here, as the video thread may be in
    * the middle of a comparison. */
   retro_atomic_store_release_int(
         &config_baseline_live[MENU_CHANGED_SETTING_SOURCE_CONFIG], 0);
   retro_atomic_store_release_int(
         &config_baseline_live[MENU_CHANGED_SETTING_SOURCE_DEFAULT], 0);
   if (!config_baseline_slots)
   {
      config_baseline_slots = (config_baseline_t*)
            calloc(CONFIG_BASELINE_SLOT_DEFAULTS + 1,
               sizeof(*config_baseline_slots));
      if (!config_baseline_slots)
         return;
   }
   if (config_baseline_build(
            &config_baseline_slots[CONFIG_BASELINE_SLOT_DEFAULTS],
            NULL, NULL))
      retro_atomic_store_release_int(
            &config_baseline_live[MENU_CHANGED_SETTING_SOURCE_DEFAULT],
            CONFIG_BASELINE_SLOT_DEFAULTS + 1);
}

/* After the drivers, so no thread can still be drawing the menu */
static void config_baseline_deinit(void)
{
   retro_atomic_store_release_int(
         &config_baseline_live[MENU_CHANGED_SETTING_SOURCE_CONFIG], 0);
   retro_atomic_store_release_int(
         &config_baseline_live[MENU_CHANGED_SETTING_SOURCE_DEFAULT], 0);
   free(config_baseline_slots);
   config_baseline_slots = NULL;
   config_baseline_stale = true;
}

static int config_baseline_search(const uint32_t *keys, size_t stride,
      uint32_t count, uint32_t key)
{
   uint32_t lo = 0;
   uint32_t hi = count;
   while (lo < hi)
   {
      uint32_t mid = lo + ((hi - lo) >> 1);
      if (*(const uint32_t*)((const char*)keys + mid * stride) < key)
         lo = mid + 1;
      else
         hi = mid;
   }
   return (lo < count
         && *(const uint32_t*)((const char*)keys + lo * stride) == key)
         ? (int)lo : -1;
}

/* Two path values that differ as text: a save leaves out a trailing
 * separator and writes an empty path as "default", and neither of
 * those is a change. */
static bool config_baseline_path_differs(const char *a, const char *b,
      const struct config_baseline_string *saved)
{
   size_t a_len, b_len;
   /* Only an empty path can match a different first character. */
   if (!*a || !*b)
      return *a != *b && !string_is_equal(*a ? a : b, "default");
   if (*a != *b)
      return true;

   a_len = strlen(a);
   b_len = saved->str_length;
   if (a_len > 1 && PATH_CHAR_IS_SLASH(a[a_len - 1]) && a[a_len - 2] != ':')
      a_len--;
   if (b_len > 1 && PATH_CHAR_IS_SLASH(b[b_len - 1]) && b[b_len - 2] != ':')
      b_len--;
   return a_len != b_len || memcmp(a, b, a_len) != 0;
}

/* Where in @current the baseline keeps what @setting is compared with. A
 * screen layout row's @value is a copy: the running core's own, where it
 * has one. */
static const void *config_baseline_field(const struct settings *current,
      const struct rarch_setting *setting, const void *value)
{
   switch (setting->enum_idx)
   {
      case MENU_ENUM_LABEL_VIDEO_SCREEN_LAYOUT:
         return &current->uints.video_screen_layout;
      case MENU_ENUM_LABEL_VIDEO_SCREEN_SWAP:
         return &current->bools.video_screen_swap;
      case MENU_ENUM_LABEL_VIDEO_SCREEN_RATIO:
         return &current->floats.video_screen_ratio;
      case MENU_ENUM_LABEL_VIDEO_SCREEN_SMALL_POSITION:
         return &current->uints.video_screen_small_position;
      case MENU_ENUM_LABEL_VIDEO_SCREEN_SMALL_SIZE:
         return &current->uints.video_screen_small_size;
      case MENU_ENUM_LABEL_VIDEO_SCREEN_GAP:
         return &current->uints.video_screen_gap;
      case MENU_ENUM_LABEL_VIDEO_SCREEN_ROTATION:
         return &current->uints.video_screen_rotation;
      default:
         break;
   }
   return value;
}

/* Any thread drawing the menu */
bool config_baseline_compare_setting(const struct settings *current,
      const struct rarch_setting *setting, int source, bool *differs)
{
   enum config_baseline_type type;
   const config_baseline_t *baseline;
   const union config_baseline_value *saved;
   const void *value;
   uintptr_t start, at;
   int live, idx;

   if (     !current || !setting || !differs
         || (unsigned)source >= MENU_CHANGED_SETTING_SOURCE_LAST)
      return false;
   live = retro_atomic_load_acquire_int(&config_baseline_live[source]);
   if (!live)
      return false;
   baseline = &config_baseline_slots[live - 1];
   start    = (uintptr_t)current;

   switch (setting->type)
   {
      case ST_BOOL:
         type  = CONFIG_BASELINE_BOOL;
         value = setting->value.target.boolean;
         break;
      case ST_INT:
         if (setting->free_flags & SD_FREE_FLAG_PACKED_HI)
            type = CONFIG_BASELINE_INT_HI;
         else if (setting->free_flags & SD_FREE_FLAG_PACKED_LO)
            type = CONFIG_BASELINE_INT_LO;
         else
            type = CONFIG_BASELINE_INT;
         value = setting->value.target.integer;
         break;
      case ST_UINT:
         if (setting->free_flags & SD_FREE_FLAG_PACKED_HI)
            type = CONFIG_BASELINE_UINT_HI;
         else if (setting->free_flags & SD_FREE_FLAG_PACKED_LO)
            type = CONFIG_BASELINE_UINT_LO;
         else
            type = CONFIG_BASELINE_UINT;
         value = setting->value.target.unsigned_integer;
         break;
      case ST_SIZE:
         type  = CONFIG_BASELINE_SIZE;
         value = setting->value.target.sizet;
         break;
      case ST_FLOAT:
         type  = CONFIG_BASELINE_FLOAT;
         value = setting->value.target.fraction;
         break;
      case ST_PATH:
      case ST_DIR:
      case ST_STRING:
      case ST_STRING_OPTIONS:
         {
            const char *base;
            const char *str = setting->value.target.string;
            at              = (uintptr_t)str;
            if (     !str
                  || !setting->size
                  || at < start
                  || at - start >= sizeof(*current))
               return false;
            idx = config_baseline_search(
                  &baseline->strs[0].str_field_offset,
                  sizeof(baseline->strs[0]), baseline->str_count,
                  (uint32_t)(at - start));
            if (idx < 0)
               return false;
            /* As the loader cuts it to the field */
            base     = baseline->pool + baseline->strs[idx].str_pool_offset;
            *differs = setting->size > 1 && (*str != *base
                  || strncmp(str, base, setting->size - 1) != 0);
            if (     *differs
                  && at - (uintptr_t)&current->paths < sizeof(current->paths))
               *differs = config_baseline_path_differs(str, base,
                     &baseline->strs[idx]);
            return true;
         }
      case ST_BIND:
         {
            unsigned user = setting->index_offset;
            unsigned bind;
            if (     user >= MAX_USERS
                  || setting->detail.bind_type < MENU_SETTINGS_BIND_BEGIN)
               return false;
            bind = setting->detail.bind_type - MENU_SETTINGS_BIND_BEGIN;
            if (     bind >= RARCH_BIND_LIST_END
                  || !RETRO_KEYBIND_VALID(&baseline->binds[user][bind])
                  || !input_config_bind_map_get_valid(bind)
                  || (user && input_config_bind_map_get_meta(bind)))
               return false;
            {
               const struct retro_keybind *a = input_config_bind(user, bind);
               const struct retro_keybind *b = &baseline->binds[user][bind];
               *differs = a->joyaxis != b->joyaxis
                     || a->joykey != b->joykey
                     || RETRO_KEYBIND_KEY(a) != RETRO_KEYBIND_KEY(b)
                     || RETRO_KEYBIND_MBUTTON(a) != RETRO_KEYBIND_MBUTTON(b);
            }
            return true;
         }
      default:
         return false;
   }

   if (!value)
      return false;
   at = (uintptr_t)config_baseline_field(current, setting, value);
   if (at < start || at - start >= sizeof(*current))
   {
      uint32_t i;
      for (i = 0; i < baseline->ext_count; i++)
      {
         const struct config_baseline_external *ext = &baseline->exts[i];
         if (ext->ext_ptr != value || ext->ext_type != type)
            continue;
         switch (type)
         {
            case CONFIG_BASELINE_BOOL:
               *differs = *(const bool*)value != ext->ext_value.baseline_bool;
               return true;
            case CONFIG_BASELINE_UINT:
               *differs = *(const unsigned*)value != ext->ext_value.baseline_uint;
               return true;
            case CONFIG_BASELINE_FLOAT:
               *differs = *(const float*)value != ext->ext_value.baseline_float;
               return true;
            default:
               return false;
         }
      }
      return false;
   }

   idx = config_baseline_search(baseline->num_keys,
         sizeof(baseline->num_keys[0]), baseline->num_count,
         CONFIG_BASELINE_KEY(at - start, type));
   if (idx < 0)
      return false;
   saved = &baseline->num_values[idx];
   switch (type)
   {
      case CONFIG_BASELINE_BOOL:
         *differs = *(const bool*)value != saved->baseline_bool;
         break;
      case CONFIG_BASELINE_INT:
         *differs = *(const int*)value != saved->baseline_int;
         break;
      case CONFIG_BASELINE_INT_HI:
         *differs = VIDEO_POS_X(*(const int*)value)
               != VIDEO_POS_X(saved->baseline_int);
         break;
      case CONFIG_BASELINE_INT_LO:
         *differs = VIDEO_POS_Y(*(const int*)value)
               != VIDEO_POS_Y(saved->baseline_int);
         break;
      case CONFIG_BASELINE_UINT:
         *differs = *(const unsigned*)value != saved->baseline_uint;
         break;
      case CONFIG_BASELINE_UINT_HI:
         *differs = VIDEO_SCALE_W(*(const unsigned*)value)
               != VIDEO_SCALE_W(saved->baseline_uint);
         break;
      case CONFIG_BASELINE_UINT_LO:
         *differs = VIDEO_SCALE_H(*(const unsigned*)value)
               != VIDEO_SCALE_H(saved->baseline_uint);
         break;
      case CONFIG_BASELINE_SIZE:
         if (saved->baseline_uint >= baseline->size_count)
            return false;
         *differs = *(const size_t*)value
               != baseline->size_values[saved->baseline_uint];
         break;
      case CONFIG_BASELINE_FLOAT:
         *differs = *(const float*)value != saved->baseline_float;
         break;
   }
   return true;
}
#endif
#if defined(HAVE_MENU) && defined(HAVE_RGUI)
static bool check_menu_driver_compatibility(settings_t *settings)
{
   char *video_driver   = settings->arrays.video_driver;
   char *menu_driver    = settings->arrays.menu_driver;

   if (  (memcmp(menu_driver,  "rgui", 4) == 0 && menu_driver[4]  == '\0')
      || (memcmp(menu_driver,  "pix16", 5) == 0 && menu_driver[5] == '\0')
      || (memcmp(menu_driver,  "null", 4) == 0 && menu_driver[4]  == '\0')
      || (memcmp(video_driver, "null", 4) == 0 && video_driver[4] == '\0'))
      return true;

   switch (video_driver[0])
   {
      case 'd':
         return (memcmp(video_driver, "d3d8",     4) == 0 && video_driver[4]  == '\0')
             || (memcmp(video_driver, "d3d9_hlsl", 9) == 0 && video_driver[9] == '\0')
             || (memcmp(video_driver, "d3d9_cg",  7) == 0 && video_driver[7]  == '\0')
             || (memcmp(video_driver, "d3d10",    5) == 0 && video_driver[5]  == '\0')
             || (memcmp(video_driver, "d3d11",    5) == 0 && video_driver[5]  == '\0')
             || (memcmp(video_driver, "d3d12",    5) == 0 && video_driver[5]  == '\0')
             || (memcmp(video_driver, "deko3d",   6) == 0 && video_driver[6]  == '\0');
      case 'g':
         if (video_driver[1] == 'l')
            return (memcmp(video_driver, "gl",     2) == 0 && video_driver[2] == '\0')
                || (memcmp(video_driver, "gl1",    3) == 0 && video_driver[3] == '\0')
                || (memcmp(video_driver, "glcore", 6) == 0 && video_driver[6] == '\0');
         if (video_driver[1] == 'x')
            return (memcmp(video_driver, "gx2",    3) == 0 && video_driver[3] == '\0');
         if (video_driver[1] == 'd')
            return (memcmp(video_driver, "gdi",    3) == 0 && video_driver[3] == '\0');
         return false;
      case 'v':
         return (memcmp(video_driver, "vulkan", 6) == 0 && video_driver[6] == '\0')
             || (memcmp(video_driver, "vita2d", 6) == 0 && video_driver[6] == '\0');
      case 'm':
         return (memcmp(video_driver, "metal",  5) == 0 && video_driver[5] == '\0');
      case 'r':
         return (memcmp(video_driver, "rsx",    3) == 0 && video_driver[3] == '\0');
      case 's':
         /* sdl2/sdl3 support the full menu set (XMB/Ozone/MaterialUI/
          * RGUI) via their gfx_display + raster-font backends, built
          * on SDL_RenderGeometry. For sdl2 that entry point needs
          * SDL >= 2.0.18; on older SDL builds the driver self-disables
          * the gfx_display backend and only RGUI's bitmap path is
          * functional - which already returned true via the rgui
          * early-out above, so allowing sdl2 here is safe regardless
          * of the runtime SDL version. sdl3 always has
          * SDL_RenderGeometry. */
         return (memcmp(video_driver, "sdl2",   4) == 0 && video_driver[4] == '\0')
             || (memcmp(video_driver, "sdl3",   4) == 0 && video_driver[4] == '\0')
             || (memcmp(video_driver, "switch", 6) == 0 && video_driver[6] == '\0');
      case 'c':
         return (memcmp(video_driver, "ctr",    3) == 0 && video_driver[3] == '\0');
      default:
         break;
   }
   return false;
}
#endif

/**
 * open_default_config_file
 *
 * Open a default config file. Platform-specific.
 *
 * Returns: handle to config file if found, otherwise NULL.
 **/
static config_file_t *open_default_config_file(bool *unread)
{
   char conf_path[PATH_MAX_LENGTH];
   config_file_t *conf                    = NULL;
#ifndef RARCH_CONSOLE
   char application_data[PATH_MAX_LENGTH] = {0};
#endif
#if defined(_WIN32) && !defined(RARCH_CONSOLE)
   char app_path[PATH_MAX_LENGTH]         = {0};
#if defined(__WINRT__) || defined(WINAPI_FAMILY) && WINAPI_FAMILY == WINAPI_FAMILY_PHONE_APP
   /* On UWP, the app install directory is not writable so use the writable LocalState dir instead */
   fill_pathname_home_dir(app_path, sizeof(app_path));
#else
   fill_pathname_application_dir(app_path, sizeof(app_path));
#endif
   fill_pathname_resolve_relative(conf_path, app_path,
         FILE_PATH_MAIN_CONFIG, sizeof(conf_path));

   conf = config_file_new_present(conf_path, unread);

   if (!conf && !*unread)
   {
      if (fill_pathname_application_data(application_data,
            sizeof(application_data)))
      {
         fill_pathname_join_special(conf_path, application_data,
               FILE_PATH_MAIN_CONFIG, sizeof(conf_path));
         conf = config_file_new_present(conf_path, unread);
      }
   }

   if (!conf && !*unread)
   {
      bool saved = false;

      /* Try to create a new config file. */
      conf = config_file_new_alloc();

      if (conf)
      {
         /* Since this is a clean config file, we can
          * safely use config_save_on_exit. */
         fill_pathname_resolve_relative(conf_path, app_path,
               FILE_PATH_MAIN_CONFIG, sizeof(conf_path));
         config_set_string(conf, "config_save_on_exit", "true");
         saved = config_file_write(conf, conf_path, true);
      }

      if (!saved)
      {
         /* WARN here to make sure user has a good chance of seeing it. */
         RARCH_ERR("[Config] Failed to create new config file in: \"%s\".\n",
               conf_path);
         if (conf)
            config_file_free(conf);
         return NULL;
      }

      RARCH_LOG("[Config] Created new config file in: \"%s\".\n", conf_path);
   }
#elif TARGET_OS_OSX
   if (!fill_pathname_application_data(application_data,
            sizeof(application_data)))
   {
      if (conf)
         config_file_free(conf);
      return NULL;
   }

   /* Group config file with menu configs, remaps, etc: */
   strlcat(application_data, "/config", sizeof(application_data));

   path_mkdir(application_data);

   fill_pathname_join_special(conf_path, application_data,
         FILE_PATH_MAIN_CONFIG, sizeof(conf_path));

   if (     !(conf = config_file_new_present(conf_path, unread))
         && !*unread)
   {
      bool saved = false;

      if ((conf = config_file_new_alloc()))
      {
         config_set_string(conf, "config_save_on_exit", "true");
         saved = config_file_write(conf, conf_path, true);
      }

      if (!saved)
      {
         /* WARN here to make sure user has a good chance of seeing it. */
         RARCH_ERR("[Config] Failed to create new config file in: \"%s\".\n",
               conf_path);
         if (conf)
            config_file_free(conf);
         return NULL;
      }

      RARCH_LOG("[Config] Created new config file in: \"%s\".\n", conf_path);
   }
#elif !defined(RARCH_CONSOLE)
   bool has_application_data =
      fill_pathname_application_data(application_data,
            sizeof(application_data));

   if (has_application_data)
   {
      fill_pathname_join_special(conf_path, application_data,
            FILE_PATH_MAIN_CONFIG, sizeof(conf_path));
      RARCH_LOG("[Config] Looking for config in: \"%s\".\n", conf_path);
      conf = config_file_new_present(conf_path, unread);
   }

   /* Fallback to $HOME/.retroarch.cfg. */
   if (!conf && !*unread && getenv("HOME"))
   {
      fill_pathname_join_special(conf_path, getenv("HOME"),
            "." FILE_PATH_MAIN_CONFIG, sizeof(conf_path));
      RARCH_LOG("[Config] Looking for config in: \"%s\".\n", conf_path);
      conf = config_file_new_present(conf_path, unread);
   }

   if (!conf && !*unread && has_application_data)
   {
      char basedir[DIR_MAX_LENGTH];
      /* Try to create a new config file. */
      fill_pathname_basedir(basedir, application_data, sizeof(basedir));
      fill_pathname_join_special(conf_path, application_data,
            FILE_PATH_MAIN_CONFIG, sizeof(conf_path));

      if ((path_mkdir(basedir)))
      {
         char skeleton_conf[PATH_MAX_LENGTH];
         bool saved          = false;
         /* Build a retroarch.cfg path from the
          * global config directory (/etc). */
         fill_pathname_join_special(skeleton_conf, GLOBAL_CONFIG_DIR,
            FILE_PATH_MAIN_CONFIG, sizeof(skeleton_conf));
         if ((conf = config_file_new_from_path_to_string(skeleton_conf)))
            RARCH_LOG("[Config] Using skeleton config \"%s\" as base for a new config file.\n", skeleton_conf);
         else
            conf = config_file_new_alloc();

         if (conf)
         {
            /* Since this is a clean config file, we can
             * safely use config_save_on_exit. */
            config_set_string(conf, "config_save_on_exit", "true");
            saved = config_file_write(conf, conf_path, true);
         }

         if (!saved)
         {
            /* WARN here to make sure user has a good chance of seeing it. */
            RARCH_ERR("[Config] Failed to create new config file in: \"%s\".\n",
                  conf_path);
            if (conf)
               config_file_free(conf);
            return NULL;
         }

         RARCH_LOG("[Config] Created new config file in: \"%s\".\n",
               conf_path);
      }
   }
#endif

   if (!conf && !*unread)
      return NULL;
   path_set(RARCH_PATH_CONFIG, conf_path);
   return conf;
}

static void check_verbosity_settings(config_file_t *conf,
      settings_t *settings)
{
   unsigned tmp_uint                               = 0;
   bool tmp_bool                                   = false;

   /* Make sure log_to_file is true if 'log-file' command line argument was used. */
   if (retroarch_override_setting_is_set(RARCH_OVERRIDE_SETTING_LOG_TO_FILE, NULL))
   {
      configuration_set_bool(settings, settings->bools.log_to_file, true);
   }
   else
   {
      /* Make sure current 'log_to_file' is effective */
      if (config_get_bool(conf, "log_to_file", &tmp_bool))
         configuration_set_bool(settings, settings->bools.log_to_file, tmp_bool);
   }

   if (settings != config_st)
      return;

   /* Set frontend log level */
   if (config_get_uint(conf, "frontend_log_level", &tmp_uint))
      verbosity_set_log_level(tmp_uint);

   /* Set verbosity according to config only if command line argument was not used. */
   if (retroarch_override_setting_is_set(RARCH_OVERRIDE_SETTING_VERBOSITY, NULL))
   {
      verbosity_enable();
   }
   else
   {
      if (config_get_bool(conf, "log_verbosity", &tmp_bool))
      {
         if (tmp_bool)
            verbosity_enable();
         else
            verbosity_disable();
      }
   }
}

/* Turbo Bind and Turbo Button index the remap and bind tables
 * directly, so a value read from a config or remap file has to stay
 * inside their menu ranges: Turbo Bind is -1 (empty) or a RetroPad
 * ID up to the analog binds, Turbo Button a digital RetroPad ID. */
static void config_sanitize_turbo_binds(settings_t *settings)
{
   if (     settings->ints.input_turbo_bind < -1
         || settings->ints.input_turbo_bind >= RARCH_ANALOG_BIND_LIST_END)
      settings->ints.input_turbo_bind     = DEFAULT_TURBO_BIND;
   if (settings->uints.input_turbo_button >= RARCH_FIRST_CUSTOM_BIND)
      settings->uints.input_turbo_button  = DEFAULT_TURBO_BUTTON;
}

/* A config without cheat_user_path whose Cheat Files is neither default
 * starts with User Cheat Files off */
/* Equal folders, trailing separators aside */
static bool config_dir_is_equal(const char *a, const char *b)
{
   size_t a_len = strlen(a);
   size_t b_len = strlen(b);
   while (a_len > 1 && PATH_CHAR_IS_SLASH(a[a_len - 1]))
      a_len--;
   while (b_len > 1 && PATH_CHAR_IS_SLASH(b[b_len - 1]))
      b_len--;
   return a_len == b_len && !strncmp(a, b, a_len);
}

static void config_load_cheat_user_path(config_file_t *conf,
      settings_t *settings)
{
   const char *path_cheat_database = settings->paths.path_cheat_database;
   if (     !*g_defaults.dirs[DEFAULT_DIR_CHEATS_USER]
         || config_get_entry(conf, "cheat_user_path"))
      return;
   if (     !config_dir_is_equal(path_cheat_database,
               g_defaults.dirs[DEFAULT_DIR_CHEATS])
         && !config_dir_is_equal(path_cheat_database,
               g_defaults.dirs[DEFAULT_DIR_CHEATS_USER]))
      *settings->paths.path_cheat_user = '\0';
}

/* All callers use a 64-byte buffer and a bounded screen index. */
#if RETRO_VIDEO_VIEWS_MAX <= 9
static size_t config_screen_key(char *buf, unsigned index,
      const char *key, size_t len)
{
   memcpy(buf, key, len + 1);
   buf[sizeof("video_screen") - 1] = (char)('1' + index);
   return len;
}

#define CONFIG_SCREEN_KEY(buf, index, suffix) \
   config_screen_key(buf, index, "video_screen1_" suffix, \
         sizeof("video_screen1_" suffix) - 1)
#else
#define CONFIG_SCREEN_KEY(buf, index, suffix) \
   snprintf(buf, sizeof(buf), "video_screen%u_" suffix, (index) + 1)
#endif

#ifdef HAVE_VIDEO_WINDOWS
/* Keep indexed-load scratch out of config_load_file's frame. */
#if defined(__OPTIMIZE_SIZE__)
#define CONFIG_NOINLINE
#elif defined(__GNUC__) && (__GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 3))
#define CONFIG_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define CONFIG_NOINLINE __declspec(noinline)
#else
#define CONFIG_NOINLINE
#endif

CONFIG_NOINLINE static void config_load_video_windows(settings_t *settings, config_file_t *conf)
{
   unsigned i;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      char cfg[64];
      int x = 0, y = 0;
      unsigned width = 0, height = 0;
      unsigned old_mode = VIDEO_WINDOW_ATTACHED;
      bool had_mode;
      size_t len = CONFIG_SCREEN_KEY(cfg, i, "window_");

      settings->bools.video_screen_window_fullscreen[i] = false;
      settings->bools.video_screen_window_pos_set[i] = false;
      strlcpy_lit(cfg + len, "mode", sizeof(cfg) - len);
      had_mode = config_get_uint(conf, cfg, &old_mode);
      strlcpy_lit(cfg + len, "x", sizeof(cfg) - len);
      config_get_int(conf, cfg, &x);
      strlcpy_lit(cfg + len, "y", sizeof(cfg) - len);
      config_get_int(conf, cfg, &y);
      strlcpy_lit(cfg + len, "width", sizeof(cfg) - len);
      config_get_uint(conf, cfg, &width);
      strlcpy_lit(cfg + len, "height", sizeof(cfg) - len);
      config_get_uint(conf, cfg, &height);
      strlcpy_lit(cfg + len, "pos_set", sizeof(cfg) - len);
      config_get_bool(conf, cfg, &settings->bools.video_screen_window_pos_set[i]);
      strlcpy_lit(cfg + len, "fullscreen", sizeof(cfg) - len);
      config_get_bool(conf, cfg, &settings->bools.video_screen_window_fullscreen[i]);
      settings->uints.video_screen_window_pos[i] =
         x >= VIDEO_POS_MIN && x <= VIDEO_POS_MAX
         && y >= VIDEO_POS_MIN && y <= VIDEO_POS_MAX ? VIDEO_POS_PACK(x, y) : 0;
      settings->uints.video_screen_window_dims[i] =
         width && height && VIDEO_SCALE_FITS(width, height)
         ? VIDEO_SCALE_PACK(width, height) : 0;
      /* Saved before the display rows. Auto does not stop it: a full
       * save writes every display, "" included */
      if (had_mode && !settings->arrays.video_screen_display[i][0])
      {
         if (old_mode == VIDEO_WINDOW_HIDDEN)
            strlcpy(settings->arrays.video_screen_display[i],
                  VIDEO_WINDOW_DISPLAY_OFF,
                  sizeof(settings->arrays.video_screen_display[i]));
#ifndef VIDEO_WINDOWS_PLACED
         /* Attached was the main window's */
         else if (i && old_mode == VIDEO_WINDOW_ATTACHED)
            strlcpy(settings->arrays.video_screen_display[i],
                  VIDEO_WINDOW_DISPLAY_MAIN,
                  sizeof(settings->arrays.video_screen_display[i]));
#endif
      }
   }
   settings->arrays.video_menu_display[0] = '\0';
   config_get_array(conf, "video_menu_display",
         settings->arrays.video_menu_display,
         sizeof(settings->arrays.video_menu_display));
   if (settings->uints.video_menu_follows > VIDEO_MENU_FOLLOWS_SEPARATE)
      settings->uints.video_menu_follows = 0;
   if (settings->uints.video_notifications_window
         > VIDEO_NOTIFICATIONS_WITH_MENU)
      settings->uints.video_notifications_window =
         VIDEO_NOTIFICATIONS_WITH_GAME;
   if (settings->uints.video_blank_unused_screens
         > VIDEO_BLANK_UNUSED_ALWAYS)
      settings->uints.video_blank_unused_screens =
         VIDEO_BLANK_UNUSED_OFF;
}

/* A slot left all Default, nameless or naming an earlier slot's display
 * is dropped */
CONFIG_NOINLINE static void config_load_hdr_displays(settings_t *settings, config_file_t *conf)
{
   unsigned i, j;
   if (config_hdr_displays_held)
      return;
   for (i = 0; i < VIDEO_HDR_DISPLAYS_MAX; i++)
   {
      char cfg[64];
      unsigned value = 0;
      unsigned mode  = VIDEO_HDR_DISPLAY_MODE_DEFAULT;
      float paper    = 0.0f;
      float menu     = 0.0f;
      float nits     = 0.0f;
      char *name     = settings->arrays.video_hdr_display_name[i];
      size_t len     = snprintf(cfg, sizeof(cfg), "video_hdr_display%u_", i + 1);

      /* video_hdr_mode's values */
      strlcpy_lit(cfg + len, "mode", sizeof(cfg) - len);
      if (config_get_uint(conf, cfg, &value) && value <= 2)
         mode = value ? value : VIDEO_HDR_DISPLAY_MODE_OFF;
      strlcpy_lit(cfg + len, "paper_white_nits", sizeof(cfg) - len);
      if (config_get_float(conf, cfg, &nits))
      {
         nits = roundf(nits);
         if (nits >= 1.0f && nits <= 10000.0f)
            paper = nits;
      }
      strlcpy_lit(cfg + len, "menu_nits", sizeof(cfg) - len);
      if (config_get_float(conf, cfg, &nits))
      {
         nits = roundf(nits);
         if (nits >= 40.0f && nits <= 1000.0f)
            menu = nits;
      }
      name[0] = '\0';
      if (mode != VIDEO_HDR_DISPLAY_MODE_DEFAULT || paper != 0.0f || menu != 0.0f)
      {
         strlcpy_lit(cfg + len, "name", sizeof(cfg) - len);
         config_get_array(conf, cfg, name,
               sizeof(settings->arrays.video_hdr_display_name[i]));
      }
      for (j = 0; j < i && name[0]; j++)
         if (string_is_equal(name, settings->arrays.video_hdr_display_name[j]))
            name[0] = '\0';
      if (!name[0])
      {
         mode  = VIDEO_HDR_DISPLAY_MODE_DEFAULT;
         paper = 0.0f;
         menu  = 0.0f;
      }
      settings->uints.video_hdr_display_mode[i]              = mode;
      settings->floats.video_hdr_display_paper_white_nits[i] = paper;
      settings->floats.video_hdr_display_menu_nits[i]        = menu;
   }
   settings->arrays.video_hdr_main_display[0] = '\0';
   config_get_array(conf, "video_hdr_main_display",
         settings->arrays.video_hdr_main_display,
         sizeof(settings->arrays.video_hdr_main_display));
}

#undef CONFIG_NOINLINE
#endif

/* The Corner, Size or Opacity (@pref) at @key; 0, Default, when absent
 * or out of range */
static unsigned config_get_video_screen_inset(config_file_t *conf,
      const char *key, unsigned pref)
{
   unsigned value = 0;
   if (   !config_get_uint(conf, key, &value)
       || (pref == VIDEO_SCREEN_PREF_CORNER
             ? value > RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT
             : value < 10 || value > 100))
      return 0;
   return value;
}

/* Default is not written */
static void config_set_video_screen_inset(config_file_t *conf,
      unsigned screen, unsigned pref, unsigned value)
{
   char key[64];
   video_screen_prefs_key(screen, pref, key, sizeof(key));
   if (value)
      config_set_uint(conf, key, value);
   else
      config_unset(conf, key);
}

/* A file a power loss has emptied, or left its size and only zeros of:
 * a config has neither */
static bool config_file_is_ruined(const char *path)
{
   char ends[2][64];
   int64_t size;
   bool ruined = false;
   RFILE *file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   if (!file)
      return false;
   size = filestream_get_size(file);
   if (size == 0)
      ruined = true;
   else if (size >= (int64_t)sizeof(ends))
      ruined =    filestream_read(file, ends[0], sizeof(ends[0]))
                  == (int64_t)sizeof(ends[0])
               && filestream_seek(file, size - (int64_t)sizeof(ends[1]),
                     RETRO_VFS_SEEK_POSITION_START) == 0
               && filestream_read(file, ends[1], sizeof(ends[1]))
                  == (int64_t)sizeof(ends[1])
               && (  memchr(ends[0], 0, sizeof(ends[0]))
                  || memchr(ends[1], 0, sizeof(ends[1])));
   filestream_close(file);
   return ruined;
}

/* @src in the place of @dst, which stays should that fail */
static bool config_file_put_copy(const char *src, const char *dst)
{
   char tmp[PATH_MAX_LENGTH];
   return   filestream_atomic_temp_name(tmp, sizeof(tmp), dst)
         && filestream_finish_atomic_temp(dst, tmp,
               filestream_copy(src, tmp) == 0 && path_sync(tmp)) == 0;
}

/* The main config is kept as <config>.bak as a run found it, once, ahead
 * of the first save. What a run starts from is long on the disk, and was
 * good enough to start from. */
static void config_main_keep(const char *path)
{
   static bool kept;
   char bak[PATH_MAX_LENGTH];
   size_t _len;
   if (     kept || path_is_share(path) || !path_is_valid(path)
         || config_file_is_ruined(path))
      return;
   kept = true;
   _len = strlcpy(bak, path, sizeof(bak));
   if (     _len + sizeof(".bak") <= sizeof(bak)
         && strlcpy_lit(bak + _len, ".bak", sizeof(bak) - _len)
         && !config_file_put_copy(path, bak))
      RARCH_WARN("[Config] Could not write \"%s\".\n", bak);
}

/* and put back when the config is ruined. Not when there is none: that is
 * how a player resets the settings. */
static bool config_main_put_back(const char *path)
{
   char bak[PATH_MAX_LENGTH];
   const char *msg;
   size_t _len;
   if (     path_is_share(path) || !path_is_valid(path)
         || !config_file_is_ruined(path))
      return false;
   _len = strlcpy(bak, path, sizeof(bak));
   if (_len + sizeof(".bak") > sizeof(bak))
      return false;
   strlcpy_lit(bak + _len, ".bak", sizeof(bak) - _len);
   if (     !path_is_valid(bak) || config_file_is_ruined(bak)
         || !config_file_put_copy(bak, path))
   {
      RARCH_ERR("[Config] \"%s\" is damaged, this session starts with the default settings.\n",
            path);
      return false;
   }
   RARCH_WARN("[Config] \"%s\" was damaged, \"%s\" is put in its place.\n",
         path, bak);
   msg = msg_hash_to_str(MSG_CONFIG_PUT_BACK);
   runloop_msg_queue_push(msg, strlen(msg), 2, 360, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
   return true;
}

/* The configuration file at @path, or the default one */
static config_file_t *config_open_file(const char *path, bool *unread)
{
   config_file_t *conf;
   *unread = false;
   conf    = path
         ? config_file_new_present(path, unread)
         : open_default_config_file(unread);
   {
      const char *main_path = path_get(RARCH_PATH_CONFIG);
      if (     conf && main_path && *main_path
            && (!path || string_is_equal(path, main_path))
            && config_main_put_back(main_path))
      {
         config_file_free(conf);
         conf = config_file_new_present(main_path, unread);
      }
   }

#if TARGET_OS_TV
   if (!conf && path && string_is_equal(path, path_get(RARCH_PATH_CONFIG)))
   {
      /* Sometimes the OS decides it needs to reclaim disk space
       * by emptying the cache, which is the only disk space we
       * have access to, other than NSUserDefaults. */
      if ((conf = open_userdefaults_config_file()))
         *unread = false;
   }
#endif
   return conf;
}

static void config_media_shortcuts_load(config_file_t *conf, settings_t *settings)
{
   unsigned i, count = 0;
   char key[64];
   gfx_media_shortcut_t *items = NULL;
   if (settings != config_st)
      return;
   config_get_uint(conf, "media_control_extra_count", &count);
   if (count > MEDIA_SLOT_LIMIT - MEDIA_SLOT_COUNT)
      count = 0;
   if (count)
   {
      items = (gfx_media_shortcut_t*)calloc(count, sizeof(*items));
      if (!items)
         return;
   }
   for (i = 0; i < count; i++)
   {
      unsigned n = MEDIA_SHORTCUTS + i + 1;
      snprintf(key, sizeof(key), "media_control_shortcut_%u_layout", n);
      if (!config_get_uint(conf, key, &items[i].placement))
         break;
      items[i].placement &= 0x7fffffff;
      snprintf(key, sizeof(key), "media_control_shortcut_%u", n);
      config_get_uint(conf, key, &items[i].binding);
      if ((items[i].binding & 15) >= MEDIA_SLOT_TIMELINE || (items[i].binding >> 4) > 600)
         items[i].binding = 0;
      snprintf(key, sizeof(key), "media_control_shortcut_%u_appearance", n);
      config_get_uint(conf, key, &items[i].appearance);
      items[i].appearance &= MEDIA_APPEARANCE_MASK;
   }
   free(settings->media_extra);
   settings->media_extra = items;
   settings->media_extra_count = i;
}

static void config_media_shortcuts_save(config_file_t *conf, const settings_t *settings)
{
   unsigned i, old = 0;
   char key[64];
   config_get_uint(conf, "media_control_extra_count", &old);
   if (!old && !settings->media_extra_count)
      return;
   if (settings->media_extra_count)
      config_set_uint(conf, "media_control_extra_count", settings->media_extra_count);
   else
      config_unset(conf, "media_control_extra_count");
   for (i = settings->media_extra_count; i < old && i < MEDIA_SLOT_LIMIT - MEDIA_SLOT_COUNT; i++)
   {
      unsigned n = MEDIA_SHORTCUTS + i + 1;
      snprintf(key, sizeof(key), "media_control_shortcut_%u_layout", n);
      config_unset(conf, key);
      snprintf(key, sizeof(key), "media_control_shortcut_%u", n);
      config_unset(conf, key);
      snprintf(key, sizeof(key), "media_control_shortcut_%u_appearance", n);
      config_unset(conf, key);
   }
   for (i = 0; i < settings->media_extra_count; i++)
   {
      const gfx_media_shortcut_t *item = &settings->media_extra[i];
      unsigned n = MEDIA_SHORTCUTS + i + 1;
      snprintf(key, sizeof(key), "media_control_shortcut_%u_layout", n);
      config_set_uint(conf, key, item->placement);
      snprintf(key, sizeof(key), "media_control_shortcut_%u", n);
      config_set_uint(conf, key, item->binding);
      snprintf(key, sizeof(key), "media_control_shortcut_%u_appearance", n);
      config_set_uint(conf, key, item->appearance);
   }
}

/* What a config sets of the device and of the frontend, @settings being
 * the live ones */
static void config_apply_frontend(config_file_t *conf, settings_t *settings)
{
   frontend_driver_set_sustained_performance_mode(settings->bools.sustained_performance_mode);
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
   /* Also undoes a plan left active by a run that did not exit cleanly. */
   if (     !frontend_driver_set_power_plan(settings->bools.win32_power_plan,
               settings->bools.win32_power_plan_idle_disable)
         && settings->bools.win32_power_plan_idle_disable)
      frontend_driver_set_power_plan(settings->bools.win32_power_plan, false);
#endif
#ifdef HAVE_COMPRESSION
   rzipstream_set_write_codec(settings->uints.save_compression_codec == 1
         ? RZIP_CODEC_ZSTD : RZIP_CODEC_DEFLATE);
#endif
#ifdef ANDROID
   android_app_set_window_settings(
         settings->bools.video_notch_write_over_enable,
         settings->bools.input_auto_mouse_grab);
#endif
   recording_driver_update_streaming_url();

   /* Set, not only written: English does not stand in for another then */
   msg_hash_set_uint(MSG_HASH_USER_LANGUAGE, config_get_entry(conf, "user_language")
         ? *msg_hash_get_uint(MSG_HASH_USER_LANGUAGE)
         : frontend_driver_get_user_language());

   /* Enter Game Mode when the config asks for it. Do NOT clear the
    * setting when part of it is unavailable (no power profile
    * service, say): that would silently overwrite the user's
    * preference in retroarch.cfg. Entering again on a later config
    * load is a no-op in the frontend driver. */
   if (     settings->bools.gamemode_enable
         && frontend_driver_has_gamemode())
      frontend_driver_set_gamemode(true);
}

/* Reads @conf, which config_open_file() opened from @path, into
 * @settings and frees it. @without_overrides leaves the active
 * overrides out, for a comparison with them. Only a load of the live
 * settings has an effect on anything else. */
static bool config_load_conf(config_file_t *conf, const char *path,
      settings_t *settings, bool without_overrides)
{
   unsigned i;
   char tmp_str[PATH_MAX_LENGTH];
   char* libretro_directory                        = NULL;
   char* libretro_assets_directory                 = NULL;
   char* libretro_autoconfig_directory             = NULL;
   char* libretro_cheats_directory                 = NULL;
   char* libretro_database_directory               = NULL;
   char* libretro_system_directory                 = NULL;
   char* libretro_video_filter_directory           = NULL;
   char* libretro_video_shader_directory           = NULL;
   static bool first_load                          = true;
   unsigned msg_color                              = 0;
   char override_username[sizeof(settings->paths.username)];
   bool override_username_set                      = false;
   runloop_state_t *runloop_st                     = runloop_state_get_ptr();
   int bool_settings_size                          = SETTINGS_BOOL_COUNT_MAX;
   int float_settings_size                         = SETTINGS_FLOAT_COUNT_MAX;
   int int_settings_size                           = SETTINGS_INT_COUNT_MAX;
   int uint_settings_size                          = SETTINGS_UINT_COUNT_MAX;
   int size_settings_size                          = SETTINGS_SIZE_COUNT_MAX;
   int array_settings_size                         = SETTINGS_ARRAY_COUNT_MAX;
   int path_settings_size                          = SETTINGS_PATH_COUNT_MAX;
   union config_setting_rows *rows;
   struct config_bool_setting *bool_settings;
   struct config_float_setting *float_settings;
   struct config_int_setting *int_settings;
   struct config_uint_setting *uint_settings;
   struct config_size_setting *size_settings;
   struct config_array_setting *array_settings;
   struct config_path_setting *path_settings;
   uint32_t rarch_flags                            = retroarch_get_flags();
   bool live                                       = settings == config_st;

   tmp_str[0]                                      = '\0';

   if (!conf)
   {
      first_load = false;
      if (!path)
         return true;
      return false;
   }

#ifdef HAVE_MENU
   /* Lent while it is still the file as it is on disk: the credentials
    * and any appended files are merged into it below */
   if (     config_baseline_stale
         && (!path || string_is_equal(path, path_get(RARCH_PATH_CONFIG))))
      config_baseline_update(conf);
#endif

   rows = (union config_setting_rows*)malloc(sizeof(*rows));
   if (!rows)
   {
      config_file_free(conf);
      return false;
   }

   /* Initialize verbosity settings */
   check_verbosity_settings(conf, settings);

   if (!first_load)
   {
      if (!path)
         RARCH_LOG("[Config] Loading default config.\n");
      else
         RARCH_LOG("[Config] Loading config: \"%s\".\n", path);
   }

   /* Merge credentials from separate file.
    * Credentials are stored in retroarch-keychain.cfg alongside
    * the main config to keep sensitive data (passwords,
    * tokens, keys) out of retroarch.cfg.
    * Merged before any --appendconfig files so that an
    * explicit override on the command line still wins. */
   {
      char credentials_path[PATH_MAX_LENGTH];
      credentials_path[0] = '\0';
      config_get_credentials_path(credentials_path,
            sizeof(credentials_path));
      if (!string_is_empty(credentials_path)
            && path_is_valid(credentials_path))
      {
         bool unread;
         config_file_t *credentials = config_file_new_present(
               credentials_path, &unread);
         bool result = credentials && config_file_append_conf(conf, credentials);
#ifdef HAVE_KEYCHAIN
         bool     keychain_ok = result && config_keychain_init();
         /* Run whether or not the keychain is ready: with no key to
          * open them, sealed values are still taken out of what the
          * loader sees, or a setting would take the blob itself as its
          * value (a locked keychain would log in with it). */
         unsigned unopened    = result
            ? config_keychain_open_entries(conf) : 0;
#endif
         if (live)
            config_credentials_unread = unread;
         /* The first load runs before file logging is up; logging
          * here would go to the console. Same gate as the append
          * blocks below. */
         if (!first_load)
         {
            RARCH_LOG("[Config] Merging credentials from \"%s\".\n",
                  credentials_path);
            if (!result)
               RARCH_ERR("[Config] Failed to merge credentials from \"%s\".\n",
                     credentials_path);
#ifdef HAVE_KEYCHAIN
            else if (!keychain_ok && keychain_is_locked())
               RARCH_WARN("[Config] Keychain was moved from another machine "
                     "and is locked; enter its passphrase under "
                     "Settings > User.\n");
            else if (!keychain_ok)
               RARCH_WARN("[Config] Keychain key file unavailable, "
                     "credentials stay in the clear.\n");
            else if (unopened)
               RARCH_WARN("[Config] %u credential(s) were sealed on another "
                     "machine or install and could not be opened.\n",
                     unopened);
#endif
         }
      }
   }

   if (!path_is_empty(RARCH_PATH_CONFIG_APPEND))
   {
      char *config_path = tmp_str;
      /* Split the snapshot in place, leaving the global list intact. */
      strlcpy(tmp_str, path_get(RARCH_PATH_CONFIG_APPEND), sizeof(tmp_str));
      while (config_path && *config_path)
      {
         char *next = strchr(config_path, '|');
         if (next)
            *next++ = '\0';

         if (*config_path)
         {
            bool result = config_append_file(conf, config_path);
            if (!first_load)
            {
               RARCH_LOG("[Config] Appending config: \"%s\".\n", config_path);
               if (!result)
                  RARCH_ERR("[Config] Failed to append config: \"%s\".\n", config_path);
            }
         }
         config_path = next;
      }

      /* Re-check verbosity settings */
      check_verbosity_settings(conf, settings);
   }

   /* the controllers' own players, the main config's; each override's
    * go over them by controller as it is appended */
   input_plays_as_read(conf);

   if (!path_is_empty(RARCH_PATH_CONFIG_OVERRIDE) && !without_overrides)
   {
      char *extra_path = tmp_str;
#ifdef HAVE_OVERLAY
      char old_overlay_path[PATH_MAX_LENGTH];
      old_overlay_path[0] = '\0';
      config_get_path(conf, "input_overlay", old_overlay_path, sizeof(old_overlay_path));
#endif
      strlcpy(tmp_str, path_get(RARCH_PATH_CONFIG_OVERRIDE), sizeof(tmp_str));
      while (extra_path && *extra_path)
      {
         char *next = strchr(extra_path, '|');
         if (next)
            *next++ = '\0';

         {
            bool result          = false;
            config_file_t *extra = config_missed_open(
                  CONFIG_MISSED_OVERRIDES, extra_path);
            if (extra)
            {
               input_plays_as_merge(extra);
               result = config_file_append_conf(conf, extra);
            }
            if (!first_load)
            {
               RARCH_LOG("[Config] Appending override config: \"%s\".\n", extra_path);
               if (!result)
                  RARCH_ERR("[Config] Failed to append override config: \"%s\".\n", extra_path);
            }
         }
         extra_path = next;
      }

      /* Re-check verbosity settings */
      check_verbosity_settings(conf, settings);
#ifdef HAVE_OVERLAY
      /* The override list has been consumed. A missing key leaves
       * the destination untouched, so start with an empty path. */
      tmp_str[0] = '\0';
      config_get_path(conf, "input_overlay", tmp_str, sizeof(tmp_str));
      if (!string_is_equal(old_overlay_path, tmp_str))
         retroarch_override_setting_set(RARCH_OVERRIDE_SETTING_OVERLAY_PRESET, NULL);
#endif
   }

   /* once every override is in, against the entries before the read */
   input_plays_as_hand_out();

   /* Special case for perfcnt_enable */
   if (live)
   {
      bool tmp = false;
      config_get_bool(conf, "perfcnt_enable", &tmp);
      if (tmp)
         retroarch_ctl(RARCH_CTL_SET_PERFCNT_ENABLE, NULL);
   }

   /* Overrides */

   if (rarch_flags & RARCH_FLAGS_HAS_SET_USERNAME)
   {
      strlcpy(override_username, settings->paths.username, sizeof(override_username));
      override_username_set = true;
   }

   /* Boolean settings */

   memset(rows->bools, 0, sizeof(rows->bools));
   bool_settings = populate_settings_bool_into(settings,
         &bool_settings_size, rows->bools);
   for (i = 0; i < (unsigned)bool_settings_size; i++)
   {
      bool tmp = false;
      if (     (live || config_row_in(settings, bool_settings[i].ptr))
            && config_get_bool(conf, bool_settings[i].ident, &tmp))
         *bool_settings[i].ptr = tmp;
   }

   /* audio_threaded_pipeline briefly held off/automatic/on rather than
    * a plain bool, and wrote that as a number. A bool is always saved
    * as "true" or "false", so a numeric value here is that older
    * three-way one: automatic (1) means the pipeline was never asked
    * for and reads as the default, on (2) means it was. The value is
    * rewritten in the settings, so the next save records it as a
    * bool and this stops applying. */
   {
      const struct config_entry_list *entry =
            (const struct config_entry_list*)config_get_entry(conf,
                  "audio_threaded_pipeline");

      if (entry && entry->value[0] >= '0' && entry->value[0] <= '9'
            && entry->value[1] == '\0')
         configuration_set_bool(settings,
               settings->bools.audio_threaded_pipeline,
               (entry->value[0] == '2'));
   }

#ifdef HAVE_NETWORKGAMEPAD
   {
      char tmp[64];
      size_t _len = strlcpy_lit(tmp, "network_remote_enable_user_p", sizeof(tmp));
      for (i = 0; i < MAX_USERS; i++)
      {
         bool tmp_bool = false;
         snprintf(tmp + _len, sizeof(tmp) - _len, "%u", i + 1);
         if (config_get_bool(conf, tmp, &tmp_bool))
            configuration_set_bool(settings,
                  settings->bools.network_remote_enable_user[i], tmp_bool);
      }
   }
#endif

   /* Integer settings */

   memset(rows->ints, 0, sizeof(rows->ints));
   int_settings = populate_settings_int_into(settings,
         &int_settings_size, rows->ints);
   for (i = 0; i < (unsigned)int_settings_size; i++)
   {
      int tmp = 0;
      if (config_get_int(conf, int_settings[i].ident, &tmp))
         cfg_int_set(&int_settings[i], tmp);
   }

   memset(rows->uints, 0, sizeof(rows->uints));
   uint_settings = populate_settings_uint_into(settings,
         &uint_settings_size, rows->uints);
   for (i = 0; i < (unsigned)uint_settings_size; i++)
   {
      int tmp = 0;
      if (     (live || config_row_in(settings, uint_settings[i].ptr))
            && config_get_int(conf, uint_settings[i].ident, &tmp))
      {
         if (tmp < 0 && string_is_equal(uint_settings[i].ident,
                  "audio_wasapi_sh_buffer_length"))
            cfg_uint_set(&uint_settings[i], 0);
         else
            cfg_uint_set(&uint_settings[i], (unsigned)tmp);
      }
   }

   memset(rows->sizes, 0, sizeof(rows->sizes));
   size_settings = populate_settings_size_into(settings,
         &size_settings_size, rows->sizes);
   for (i = 0; i < (unsigned)size_settings_size; i++)
   {
      size_t tmp = 0;
      if (config_get_size_t(conf, size_settings[i].ident, &tmp))
         *size_settings[i].ptr = tmp;
      /* Special case for rewind_buffer_size - need to convert
       * low values to what they were
       * intended to be based on the default value in config.def.h
       * If the value is less than 10000 then multiple by 1MB because if
       * the retroarch.cfg
       * file contains rewind_buffer_size = "100",
       * then that ultimately gets interpreted as
       * 100MB, so ensure the internal values represent that.*/
      if (string_is_equal(size_settings[i].ident, "rewind_buffer_size"))
         if (*size_settings[i].ptr < 10000)
            *size_settings[i].ptr  = *size_settings[i].ptr * 1024 * 1024;
   }

   config_media_shortcuts_load(conf, settings);

   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      char cfg[64];
      CONFIG_SCREEN_KEY(cfg, i, "display");
      settings->arrays.video_screen_display[i][0] = '\0';
      config_get_array(conf, cfg, settings->arrays.video_screen_display[i],
            sizeof(settings->arrays.video_screen_display[i]));
      video_screen_prefs_key(i, VIDEO_SCREEN_PREF_CORNER, cfg, sizeof(cfg));
      settings->uints.video_screen_corner[i]  =
         config_get_video_screen_inset(conf, cfg, VIDEO_SCREEN_PREF_CORNER);
      video_screen_prefs_key(i, VIDEO_SCREEN_PREF_SIZE, cfg, sizeof(cfg));
      settings->uints.video_screen_size[i]    =
         config_get_video_screen_inset(conf, cfg, VIDEO_SCREEN_PREF_SIZE);
      video_screen_prefs_key(i, VIDEO_SCREEN_PREF_OPACITY, cfg, sizeof(cfg));
      settings->uints.video_screen_opacity[i] =
         config_get_video_screen_inset(conf, cfg, VIDEO_SCREEN_PREF_OPACITY);
   }
#ifdef HAVE_VIDEO_WINDOWS
   /* After the displays: a retired window mode migrates into one */
   config_load_video_windows(settings, conf);
   config_load_hdr_displays(settings, conf);
#endif

   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      video_screen_xr_t screen;
      char prefix[64];
      size_t len = CONFIG_SCREEN_KEY(prefix, i, "xr_");

      video_views_xr_reset(&screen, 1);
      strlcpy_lit(prefix + len, "x", sizeof(prefix) - len);
      config_get_float(conf, prefix, &screen.x);
      strlcpy_lit(prefix + len, "y", sizeof(prefix) - len);
      config_get_float(conf, prefix, &screen.y);
      strlcpy_lit(prefix + len, "z", sizeof(prefix) - len);
      config_get_float(conf, prefix, &screen.z);
      strlcpy_lit(prefix + len, "yaw", sizeof(prefix) - len);
      config_get_float(conf, prefix, &screen.yaw);
      strlcpy_lit(prefix + len, "pitch", sizeof(prefix) - len);
      config_get_float(conf, prefix, &screen.pitch);
      strlcpy_lit(prefix + len, "roll", sizeof(prefix) - len);
      config_get_float(conf, prefix, &screen.roll);
      strlcpy_lit(prefix + len, "scale", sizeof(prefix) - len);
      config_get_float(conf, prefix, &screen.scale);
      strlcpy_lit(prefix + len, "visible", sizeof(prefix) - len);
      config_get_bool(conf, prefix, &screen.visible);
      video_views_xr_normalize(&screen);
      settings->floats.video_screen_xr_x[i] = screen.x;
      settings->floats.video_screen_xr_y[i] = screen.y;
      settings->floats.video_screen_xr_z[i] = screen.z;
      settings->floats.video_screen_xr_yaw[i] = screen.yaw;
      settings->floats.video_screen_xr_pitch[i] = screen.pitch;
      settings->floats.video_screen_xr_roll[i] = screen.roll;
      settings->floats.video_screen_xr_scale[i] = screen.scale;
      settings->bools.video_screen_xr_visible[i] = screen.visible;
   }

   {
      video_screen_xr_t menu;
      bool placed = false;
      video_views_xr_reset(&menu, 1);
      config_get_float(conf, "video_openxr_menu_xr_x", &menu.x);
      config_get_float(conf, "video_openxr_menu_xr_y", &menu.y);
      config_get_float(conf, "video_openxr_menu_xr_z", &menu.z);
      config_get_float(conf, "video_openxr_menu_xr_yaw", &menu.yaw);
      config_get_float(conf, "video_openxr_menu_xr_pitch", &menu.pitch);
      config_get_float(conf, "video_openxr_menu_xr_roll", &menu.roll);
      config_get_float(conf, "video_openxr_menu_xr_scale", &menu.scale);
      config_get_bool(conf, "video_openxr_menu_placed", &placed);
      video_views_xr_normalize(&menu);
      settings->floats.video_openxr_menu_xr_x     = menu.x;
      settings->floats.video_openxr_menu_xr_y     = menu.y;
      settings->floats.video_openxr_menu_xr_z     = menu.z;
      settings->floats.video_openxr_menu_xr_yaw   = menu.yaw;
      settings->floats.video_openxr_menu_xr_pitch = menu.pitch;
      settings->floats.video_openxr_menu_xr_roll  = menu.roll;
      settings->floats.video_openxr_menu_xr_scale = menu.scale;
      settings->bools.video_openxr_menu_placed    = placed;
   }

   {
      char prefix[64];
      size_t _len    = strlcpy_lit(prefix, "input_player", sizeof(prefix));
      size_t old_len = _len;
      for (i = 0; i < MAX_USERS; i++)
      {
         _len  = old_len;
         _len += snprintf(prefix + _len, sizeof(prefix) - _len, "%u", i + 1);

         strlcpy_lit(prefix + _len, "_mouse_index", sizeof(prefix) - _len);
         CONFIG_GET_INT_BASE(conf, settings, uints.input_mouse_index[i], prefix);

         strlcpy_lit(prefix + _len, "_keyboard_index", sizeof(prefix) - _len);
         CONFIG_GET_INT_BASE(conf, settings, uints.input_keyboard_index[i], prefix);

         strlcpy_lit(prefix + _len, "_aim_stick", sizeof(prefix) - _len);
         CONFIG_GET_INT_BASE(conf, settings, uints.input_aim_stick[i], prefix);
         if (settings->uints.input_aim_stick[i] >= INPUT_AIM_STICK_LAST)
            settings->uints.input_aim_stick[i] = INPUT_AIM_STICK_NONE;

         strlcpy_lit(prefix + _len, "_touchpad", sizeof(prefix) - _len);
         CONFIG_GET_INT_BASE(conf, settings, uints.input_touchpad[i], prefix);
         if (settings->uints.input_touchpad[i] >= INPUT_TOUCHPAD_LAST)
            settings->uints.input_touchpad[i] = INPUT_TOUCHPAD_POINTER;

         strlcpy_lit(prefix + _len, "_touchpad_left", sizeof(prefix) - _len);
         CONFIG_GET_INT_BASE(conf, settings, uints.input_touchpad_left[i], prefix);
         if (settings->uints.input_touchpad_left[i] >= RARCH_FIRST_CUSTOM_BIND)
            settings->uints.input_touchpad_left[i] = RETRO_DEVICE_ID_JOYPAD_SELECT;

         strlcpy_lit(prefix + _len, "_touchpad_right", sizeof(prefix) - _len);
         CONFIG_GET_INT_BASE(conf, settings, uints.input_touchpad_right[i], prefix);
         if (settings->uints.input_touchpad_right[i] >= RARCH_FIRST_CUSTOM_BIND)
            settings->uints.input_touchpad_right[i] = RETRO_DEVICE_ID_JOYPAD_START;

         strlcpy_lit(prefix + _len, "_joypad_index", sizeof(prefix) - _len);
         CONFIG_GET_INT_BASE(conf, settings, uints.input_joypad_index[i], prefix);

         strlcpy_lit(prefix + _len, "_analog_dpad_mode", sizeof(prefix) - _len);
         CONFIG_GET_INT_BASE(conf, settings, uints.input_analog_dpad_mode[i], prefix);

         strlcpy_lit(prefix + _len, "_device_reservation_type", sizeof(prefix) - _len);
         CONFIG_GET_INT_BASE(conf, settings, uints.input_device_reservation_type[i], prefix);
      }

      /* Nothing keeps 'input_playerN_joypad_index' in range in the
       * file. Two players on one pad is allowed. */
      input_config_sanitize_joypad_indices();
   }

   /* LED map for use by the led driver */
   for (i = 0; i < MAX_LEDS; i++)
   {
      char buf[64];

      buf[0] = '\0';

      snprintf(buf, sizeof(buf), "led%u_map", i + 1);

      /* TODO/FIXME - change of sign - led_map is unsigned */
      settings->uints.led_map[i] = -1;

      CONFIG_GET_INT_BASE(conf, settings, uints.led_map[i], buf);
   }

   /* Hexadecimal settings  */

   if (config_get_hex(conf, "video_message_color", &msg_color))
      config_set_message_color(settings, msg_color);

   /* Float settings */
   memset(rows->floats, 0, sizeof(rows->floats));
   float_settings = populate_settings_float_into(settings,
         &float_settings_size, rows->floats);
   for (i = 0; i < (unsigned)float_settings_size; i++)
   {
      float tmp = 0.0f;
      if (config_get_float(conf, float_settings[i].ident, &tmp))
         *float_settings[i].ptr = tmp;
   }
   /* Load the shared values before applying per-player overrides. */
   for (i = 0; i < MAX_USERS; i++)
      config_read_player_analog(conf, settings, i);

   /* Array settings  */
   memset(rows->arrays, 0, sizeof(rows->arrays));
   array_settings = populate_settings_array_into(settings,
         &array_settings_size, rows->arrays);
   for (i = 0; i < (unsigned)array_settings_size; i++)
   {
      if (array_settings[i].flags & CFG_BOOL_FLG_HANDLE)
         config_get_array(conf, array_settings[i].ident,
               array_settings[i].ptr, array_settings[i].array_len);
   }

   /* Path settings  */
   memset(rows->paths, 0, sizeof(rows->paths));
   path_settings = populate_settings_path_into(settings,
         &path_settings_size, rows->paths);
   for (i = 0; i < (unsigned)path_settings_size; i++)
   {
      if (     !(path_settings[i].flags & CFG_BOOL_FLG_HANDLE)
            || !(live || config_row_in(settings, path_settings[i].ptr)))
         continue;
      /* Expansion only ever cuts the result short, so straight into
       * the field is what a full-size copy cut to it would be */
      config_get_path(conf, path_settings[i].ident,
            path_settings[i].ptr, path_settings[i].path_len);
   }
   free(rows);

   if (path_is_empty(RARCH_PATH_CONFIG_OVERRIDE) || without_overrides)
      config_load_cheat_user_path(conf, settings);

#if !TARGET_OS_IPHONE
   if (config_get_path(conf, "libretro_directory",
            settings->paths.directory_libretro,
            sizeof(settings->paths.directory_libretro)))
      settings->flags |= SETTINGS_FLG_MODIFIED;
#endif

   /* Post-settings load */

   libretro_directory = getenv("LIBRETRO_DIRECTORY");
   if (libretro_directory)
   {
      configuration_set_string(settings,
            settings->paths.directory_libretro, libretro_directory);
      configuration_set_string(settings,
            settings->paths.path_libretro_info, libretro_directory);
   }

   libretro_autoconfig_directory = getenv("LIBRETRO_AUTOCONFIG_DIRECTORY");
   if (libretro_autoconfig_directory) /* override configuration value */
       configuration_set_string(settings,
				settings->paths.directory_autoconfig,
				libretro_autoconfig_directory);

   libretro_cheats_directory = getenv("LIBRETRO_CHEATS_DIRECTORY");
   if (libretro_cheats_directory) /* override configuration value */
       configuration_set_string(settings,
				settings->paths.path_cheat_database,
				libretro_cheats_directory);

   libretro_database_directory = getenv("LIBRETRO_DATABASE_DIRECTORY");
   if (libretro_database_directory) /* override configuration value */
       configuration_set_string(settings,
				settings->paths.path_content_database,
				libretro_database_directory);

   libretro_system_directory = getenv("LIBRETRO_SYSTEM_DIRECTORY");
   if (libretro_system_directory) /* override configuration value */
       configuration_set_string(settings,
				settings->paths.directory_system,
				libretro_system_directory);

   if (     (rarch_flags & RARCH_FLAGS_HAS_SET_USERNAME)
         && override_username_set)
   {
      configuration_set_string(settings,
            settings->paths.username,
            override_username);
   }

   config_normalize_video_scalars(settings);

   if (live)
   {
      audio_set_float(AUDIO_ACTION_VOLUME_GAIN, settings->floats.audio_volume);
#ifdef HAVE_AUDIOMIXER
      audio_set_float(AUDIO_ACTION_MIXER_VOLUME_GAIN, settings->floats.audio_mixer_volume);
#endif
      audio_set_float(AUDIO_ACTION_RATE_CONTROL_DELTA, settings->floats.audio_rate_control_delta);
   }


#if defined(HAVE_BLUETOOTH) && defined(_WIN32)
   /* "null" was the only Bluetooth driver a Windows build had, so a
    * saved one was never chosen: Windows' own is the default now */
   if (string_is_equal(settings->arrays.bluetooth_driver, "null"))
      configuration_set_string(settings,
            settings->arrays.bluetooth_driver,
            config_get_default_bluetooth());
#endif

   /* MIDI fallback for old OFF-string */
   if (string_is_equal(settings->arrays.midi_input, "Off"))
      configuration_set_string(settings,
            settings->arrays.midi_input,
            DEFAULT_MIDI_INPUT);
   if (string_is_equal(settings->arrays.midi_output, "Off"))
      configuration_set_string(settings,
            settings->arrays.midi_output,
            DEFAULT_MIDI_OUTPUT);

   /* Built-in playlist default legacy path migration */
   {
      const char *path_config = path_get(RARCH_PATH_CONFIG);
      char new_path[PATH_MAX_LENGTH];

      fill_pathname_join_special(
            new_path,
            settings->paths.directory_playlist,
            FILE_PATH_BUILTIN,
            sizeof(new_path));

      if (     !(retroarch_get_flags() & RARCH_FLAGS_USER_DIRS_HELD)
            && !path_is_directory(new_path)
            && !path_dir_is_away(settings->paths.directory_playlist))
         path_mkdir(new_path);

      config_set_builtin_playlist(settings->paths.path_content_favorites,
            settings->paths.directory_content_favorites,
            path_config, new_path, FILE_PATH_CONTENT_FAVORITES, tmp_str);
      config_set_builtin_playlist(settings->paths.path_content_history,
            settings->paths.directory_content_history,
            path_config, new_path, FILE_PATH_CONTENT_HISTORY, tmp_str);
      config_set_builtin_playlist(settings->paths.path_content_image_history,
            settings->paths.directory_content_image_history,
            path_config, new_path, FILE_PATH_CONTENT_IMAGE_HISTORY, tmp_str);
      config_set_builtin_playlist(settings->paths.path_content_music_history,
            settings->paths.directory_content_music_history,
            path_config, new_path, FILE_PATH_CONTENT_MUSIC_HISTORY, tmp_str);
      config_set_builtin_playlist(settings->paths.path_content_video_history,
            settings->paths.directory_content_video_history,
            path_config, new_path, FILE_PATH_CONTENT_VIDEO_HISTORY, tmp_str);
   }

   if (live && !without_overrides)
      for (i = 0; i < CONFIG_DIRS_AWAY; i++)
         config_dir_away_set((enum config_dir_away_type)i, NULL, NULL);

   if (*settings->paths.directory_screenshot)
   {
      if (config_path_is_default(settings->paths.directory_screenshot))
         *settings->paths.directory_screenshot = '\0';
      else if (!path_is_directory(settings->paths.directory_screenshot))
      {
         RARCH_WARN("[Config] \"screenshot_directory\" is not an existing directory, ignoring...\n");
         if (live && !without_overrides)
            config_dir_away_set(CONFIG_DIR_AWAY_SCREENSHOT,
                  settings->paths.directory_screenshot, "");
         *settings->paths.directory_screenshot = '\0';
      }
   }

#if defined(__APPLE__) && TARGET_OS_OSX
   if (     ((frontend_driver_get_cpu_architecture() == FRONTEND_ARCH_X86_64) &&
            string_ends_with(settings->paths.network_buildbot_url, "/arm64/latest/"))
         || ((frontend_driver_get_cpu_architecture() == FRONTEND_ARCH_ARMV8) &&
            string_ends_with(settings->paths.network_buildbot_url, "/x86_64/latest/")))
      /* Wrong architecture, set it back */
      configuration_set_string(settings,
            settings->paths.network_buildbot_url, DEFAULT_BUILDBOT_SERVER_URL);
#endif

   if (config_path_is_default(settings->paths.path_menu_wallpaper))
      *settings->paths.path_menu_wallpaper = '\0';
   if (config_path_is_default(settings->paths.path_rgui_theme_preset))
      *settings->paths.path_rgui_theme_preset = '\0';

   libretro_video_shader_directory = getenv("LIBRETRO_VIDEO_SHADER_DIRECTORY");

   if (libretro_video_shader_directory)
   {
      /* override configuration value */
      configuration_set_string(settings, settings->paths.directory_video_shader,
            libretro_video_shader_directory);
   }
   else if (config_path_is_default(settings->paths.directory_video_shader))
      *settings->paths.directory_video_shader = '\0';

   libretro_video_filter_directory = getenv("LIBRETRO_VIDEO_FILTER_DIRECTORY");

   if (libretro_video_filter_directory)
   {
      /* override configuration value */
       configuration_set_string(settings,
		       settings->paths.directory_video_filter,
		       libretro_video_filter_directory);
   }
   else if (config_path_is_default(settings->paths.directory_video_filter))
      *settings->paths.directory_video_filter = '\0';

   if (config_path_is_default(settings->paths.directory_audio_filter))
      *settings->paths.directory_audio_filter = '\0';
   if (config_path_is_default(settings->paths.directory_dlss))
      *settings->paths.directory_dlss = '\0';
   if (config_path_is_default(settings->paths.directory_fsr))
      *settings->paths.directory_fsr = '\0';
   if (config_path_is_default(settings->paths.directory_xess))
      *settings->paths.directory_xess = '\0';
   if (config_path_is_default(settings->paths.directory_core_assets))
      *settings->paths.directory_core_assets = '\0';

   libretro_assets_directory = getenv("LIBRETRO_ASSETS_DIRECTORY");

   if (libretro_assets_directory)
   {
      /* override configuration value */
      configuration_set_string(settings,
           settings->paths.directory_assets, libretro_assets_directory);
   }
   else if (config_path_is_default(settings->paths.directory_assets))
      *settings->paths.directory_assets = '\0';

#ifdef _3DS
   if (config_path_is_default(settings->paths.directory_bottom_assets))
      configuration_set_string(settings,
            settings->paths.directory_bottom_assets,
            g_defaults.dirs[DEFAULT_DIR_BOTTOM_ASSETS]);
#endif
   if (config_path_is_default(settings->paths.directory_input_remapping))
      configuration_set_string(settings,
            settings->paths.directory_input_remapping,
            g_defaults.dirs[DEFAULT_DIR_REMAP]);
   if (config_path_is_default(settings->paths.directory_dynamic_wallpapers))
      *settings->paths.directory_dynamic_wallpapers = '\0';
   if (config_path_is_default(settings->paths.directory_thumbnails))
      *settings->paths.directory_thumbnails = '\0';
   if (config_path_is_default(settings->paths.directory_playlist))
      *settings->paths.directory_playlist = '\0';
   if (config_path_is_default(settings->paths.directory_runtime_log))
      *settings->paths.directory_runtime_log = '\0';
#ifdef HAVE_MENU
   if (config_path_is_default(settings->paths.directory_menu_content))
      *settings->paths.directory_menu_content = '\0';
   if (config_path_is_default(settings->paths.directory_menu_config))
      *settings->paths.directory_menu_config = '\0';
#endif
#ifdef HAVE_OVERLAY
   if (config_path_is_default(settings->paths.directory_overlay))
      *settings->paths.directory_overlay = '\0';
   if (config_path_is_default(settings->paths.directory_osk_overlay))
      *settings->paths.directory_osk_overlay = '\0';
#endif
   if (config_path_is_default(settings->paths.directory_system))
      *settings->paths.directory_system = '\0';
   if (config_path_is_default(settings->paths.directory_nfc_tag))
      *settings->paths.directory_nfc_tag = '\0';

   /* Log directory is a special case, since it must contain
    * a valid path as soon as possible - if config file
    * value is 'default' must copy g_defaults.dirs[DEFAULT_DIR_LOGS]
    * directly... */
   if (config_path_is_default(settings->paths.log_dir))
   {
      if (*g_defaults.dirs[DEFAULT_DIR_LOGS])
      {
         configuration_set_string(settings,
               settings->paths.log_dir,
               g_defaults.dirs[DEFAULT_DIR_LOGS]);
      }
      else
         *settings->paths.log_dir = '\0';
   }

   /* fastforward_ratio previously ranged from -1 up, skipping 0 */
   config_normalize_speed_scalars(settings);

#ifdef HAVE_OZONE
   /* Existing full and minimal configurations predate the launcher. */
   if (!config_get_entry(conf, "ozone_main_menu_layout")
         && (config_get_entry(conf, "rgui_show_start_screen")
            || config_get_entry(conf, "menu_driver")))
      settings->uints.menu_ozone_main_menu_layout = 1;

   /* Convert legacy numeric values of Ozone color themes to string identifiers.
    * Necessary to avoid breaking existing configs. */
   {
      static const char *legacy_ozone_color_themes[] = {
         "basic_white",
         "basic_black",
         "nord",
         "gruvbox_dark",
         "boysenberry",
         "hacking_the_kernel",
         "twilight_zone",
         "dracula",
         "solarized_dark",
         "solarized_light",
         "gray_dark",
         "gray_light",
         "purple_rain",
         "selenium",
         "evergarden"
      };
      unsigned color_theme;

      config_get_array(conf, MENU_ENUM_LABEL_OZONE_MENU_COLOR_THEME_STR,
            settings->arrays.menu_ozone_color_theme,
            sizeof(settings->arrays.menu_ozone_color_theme));

      if (   config_get_uint(conf, MENU_ENUM_LABEL_OZONE_MENU_COLOR_THEME_STR, &color_theme)
          && color_theme < ARRAY_SIZE(legacy_ozone_color_themes))
         configuration_set_string(settings,
               settings->arrays.menu_ozone_color_theme,
               legacy_ozone_color_themes[color_theme]);
   }
#endif

   config_sanitize_turbo_binds(settings);

#if defined(HAVE_MENU) && defined(HAVE_PIX16)
   /* Older configs also saved false before the prompt was answered. */
   if (!config_get_entry(conf, MENU_ENUM_LABEL_MENU_PIX16_LAYOUT_STR))
   {
      bool wide = false;
      bool answered = false;
      config_get_bool(conf, "menu_pix16_widescreen", &wide);
      config_get_bool(conf, "menu_pix16_screen_asked", &answered);
      if (wide || answered)
         configuration_set_uint(settings, settings->uints.menu_pix16_layout,
               wide ? PIX16_LAYOUT_WIDE : PIX16_LAYOUT_STANDARD);
   }
#endif

   /* Menu Frame Rate took over from Throttle Menu Framerate, which
    * only acted with Sync to Exact Content Framerate on, where its
    * default held the menu to the content's rate. A configuration
    * written before carries that choice; keep it. */
   if (     settings->bools.vrr_runloop_enable
         && !config_get_entry(conf, MENU_ENUM_LABEL_MENU_FRAME_RATE_STR))
   {
      bool menu_throttle = true;
      config_get_bool(conf, "menu_throttle_framerate", &menu_throttle);
      if (menu_throttle)
         configuration_set_uint(settings,
               settings->uints.menu_frame_rate, MENU_FRAME_RATE_CONTENT);
   }

#ifdef HAVE_CHEEVOS
   if (*settings->arrays.cheevos_leaderboards_enable)
   {
      config_migrate_leaderboards(settings,
            settings->arrays.cheevos_leaderboards_enable);
      settings->arrays.cheevos_leaderboards_enable[0]       = '\0';
   }
#endif

#ifdef HAVE_LAKKA
   configuration_set_bool(settings,
         settings->bools.ssh_enable, filestream_exists(LAKKA_SSH_PATH));
   configuration_set_bool(settings,
         settings->bools.samba_enable, !filestream_exists(LAKKA_SAMBA_DISABLED_FILE_PATH));
   configuration_set_bool(settings,
         settings->bools.bluetooth_enable, filestream_exists(LAKKA_BLUETOOTH_PATH));
#ifdef HAVE_RETROFLAG
   configuration_set_bool(settings,
         settings->bools.safeshutdown_enable, filestream_exists(LAKKA_SAFESHUTDOWN_PATH));
#endif
#endif

   /* The @without_overrides load (config_save_overrides) is a
    * comparison-only pass to obtain the pre-override baseline; it must
    * not mutate runtime directory state. Without this guard, saving an
    * override would reset the live save directory to the base config
    * value (issue #18809). */
   if (    !without_overrides
         && !retroarch_override_setting_is_set(RARCH_OVERRIDE_SETTING_SAVE_PATH, NULL)
         && config_get_path(conf, "savefile_directory", tmp_str, sizeof(tmp_str)))
   {
      if (string_is_equal(tmp_str, "default"))
         dir_set(RARCH_DIR_SAVEFILE, g_defaults.dirs[DEFAULT_DIR_SRAM]);
      /* A share is not reached yet, and may be away just now */
      else if (path_is_share(tmp_str) || path_is_directory(tmp_str))
      {
         dir_set(RARCH_DIR_SAVEFILE, tmp_str);

         strlcpy(runloop_st->name.savefile, tmp_str,
               sizeof(runloop_st->name.savefile));
         fill_pathname_dir(runloop_st->name.savefile,
               path_get(RARCH_PATH_BASENAME),
               FILE_PATH_SRM_EXTENSION,
               sizeof(runloop_st->name.savefile));
      }
      else
      {
         RARCH_WARN("[Config] \"savefile_directory\" is not a directory, ignoring...\n");
         if (live)
            config_dir_away_set(CONFIG_DIR_AWAY_SAVEFILE, tmp_str,
                  dir_get_ptr(RARCH_DIR_SAVEFILE));
      }
   }

   if (    !without_overrides
         && !retroarch_override_setting_is_set(RARCH_OVERRIDE_SETTING_STATE_PATH, NULL)
         && config_get_path(conf, "savestate_directory", tmp_str, sizeof(tmp_str)))
   {
      if (string_is_equal(tmp_str, "default"))
         dir_set(RARCH_DIR_SAVESTATE, g_defaults.dirs[DEFAULT_DIR_SAVESTATE]);
      else if (path_is_share(tmp_str) || path_is_directory(tmp_str))
      {
         dir_set(RARCH_DIR_SAVESTATE, tmp_str);

         strlcpy(runloop_st->name.savestate, tmp_str,
               sizeof(runloop_st->name.savestate));
         fill_pathname_dir(runloop_st->name.savestate,
               path_get(RARCH_PATH_BASENAME),
               ".state",
               sizeof(runloop_st->name.savestate));
         strlcpy(runloop_st->name.replay, tmp_str,
               sizeof(runloop_st->name.replay));
         fill_pathname_dir(runloop_st->name.replay,
               path_get(RARCH_PATH_BASENAME),
               ".replay",
               sizeof(runloop_st->name.replay));
         core_session_names();
      }
      else
      {
         RARCH_WARN("[Config] \"savestate_directory\" is not a directory, ignoring...\n");
         if (live)
            config_dir_away_set(CONFIG_DIR_AWAY_SAVESTATE, tmp_str,
                  dir_get_ptr(RARCH_DIR_SAVESTATE));
      }
   }

   config_read_keybinds_conf(conf);
   /* and the entries, input_combo_1 and up, which are nobody's but the
    * live settings' */
   if (live)
      input_entries_read(conf);
   for (i = RARCH_FIRST_META_KEY; i < RARCH_BIND_LIST_END; i++)
   {
      char name[128];
      bool direct;
      size_t used;
      if (i == RARCH_ENABLE_HOTKEY || i == RARCH_GAME_FOCUS_TOGGLE
            || !(used = input_config_bind_key(name, sizeof(name), 0, i)))
         continue;
      memcpy(name + used, "_direct", sizeof("_direct"));
      if (config_get_bool(conf, name, &direct))
      {
         if (direct)
            BIT_SET(settings->uints.input_hotkey_direct, i);
         else
            BIT_CLEAR(settings->uints.input_hotkey_direct, i);
      }
   }
   /* the binds, and the device settings read above */
   input_config_binds_changed();

#if defined(HAVE_MENU) && defined(HAVE_RGUI)
   if (!check_menu_driver_compatibility(settings))
      configuration_set_string(settings,
            settings->arrays.menu_driver, "rgui");
#endif

#ifdef HAVE_LIBNX
   /* Apply initial clocks */
   libnx_apply_overclock();
#endif

#ifdef HAVE_LAKKA_SWITCH
   {
   FILE* f = fopen(SWITCH_OC_TOGGLE_PATH, "w");
   if (settings->bools.switch_oc)
      fprintf(f, "1\n");
   else
      fprintf(f, "0\n");
   fclose(f);

   if (settings->bools.switch_cec)
   {
      FILE* f = fopen(SWITCH_CEC_TOGGLE_PATH, "w");
      fprintf(f, "\n");
      fclose(f);
   }
   else
      filestream_delete(SWITCH_CEC_TOGGLE_PATH);

   if (settings->bools.bluetooth_ertm_disable)
   {
      FILE* f = fopen(BLUETOOTH_ERTM_TOGGLE_PATH, "w");
      fprintf(f, "1\n");
      fclose(f);
   }
   else
   {
      FILE* f = fopen(BLUETOOTH_ERTM_TOGGLE_PATH, "w");
      fprintf(f, "0\n");
      fclose(f);
   }
   }
#endif

   /* What is set from here on is the device's and the frontend's, and is to
    * go by the live settings only */
   if (live)
      config_apply_frontend(conf, settings);

   /* If this is the first run of an existing installation
    * after the independent favourites playlist size limit was
    * added, set the favourites limit according to the current
    * history playlist size limit. (Have to do this, otherwise
    * users with large custom history size limits may lose
    * favourites entries when updating RetroArch...) */
   config_migrate_favorites_size(conf, settings);
#ifdef HAVE_CLOUDSYNC
   config_migrate_cloud_sync_saves(conf, settings);
#endif

   /* Migrate "quit_press_twice" to "confirm_quit" */
   {
      struct config_entry_list *tmp = config_migrate_confirm_quit(conf, settings);
      if (tmp)
      {
         RARCH_LOG("[Config] Migrated \"%s\" to \"confirm_quit\" = \"%s\".\n",
               tmp->key, tmp->value);
      }
   }

#ifdef HAVE_SSL
   /* Every load of the live settings comes through here: startup, a
    * per-core or per-game override, and its unload. Hand the TLS
    * verification mode to the SSL backend each time, so an override
    * that changes it applies now, not after a restart. Only for the
    * live settings: config_save_overrides() loads the base config into
    * a scratch copy to diff against, and its mode must not reach the
    * backend while the override's stays on screen. */
   if (settings == config_st)
      ssl_socket_set_verify_mode(settings->uints.tls_verify_mode);
#endif

   if (conf)
      config_file_free(conf);
   first_load = false;
   /* each port's deadzones, from the settings now loaded */
   input_driver_deadzones_refresh();
   return true;
}

/**
 * config_load_file:
 * @path                : path to be read from.
 *
 * Loads a config file and reads all the values into memory.
 *
 */
static bool config_load_file(const char *path, settings_t *settings)
{
   bool unread;
   config_file_t *conf = config_open_file(path, &unread);
   if (settings == config_st)
   {
      if (!path)
         path = unread ? path_get(RARCH_PATH_CONFIG) : NULL;
      free(config_unread);
      config_unread = unread ? strdup(path) : NULL;
   }
   return config_load_conf(conf, path, settings, false);
}

/* @name's file with @ext in the core's directory, where
 * validate_per_core_options has its options files; @make_dir makes the
 * directory. False without a core or a name, or when it does not fit. */
static bool config_video_screen_prefs_path(char *s, size_t len,
      const char *library_name, const char *name, const char *ext,
      bool make_dir)
{
   size_t used;
   bool away;
   if (     !library_name || !*library_name
         || !name || !*name || !len)
      return false;

   /* Build the core directory once, then append the file in place. */
   *s = '\0';
   fill_pathname_application_special(s,
         len < DIR_MAX_LENGTH ? len : DIR_MAX_LENGTH,
         APPLICATION_SPECIAL_DIRECTORY_CONFIG);
   away = make_dir && path_dir_is_away(s);
   fill_pathname_join(s, s, library_name, len);
   if (make_dir && !away && !path_is_directory(s))
      path_mkdir(s);
   used = fill_pathname_join(s, s, name, len);
   return used < len && strlcpy(s + used, ext, len - used) < len - used;
}

static bool config_video_game_layouts_component(const char *name)
{
   if (     string_is_empty(name)
         || path_basename_nocompression(name) != name)
      return false;
#ifdef _WIN32
   if (strpbrk(name, ":*?\"<>|"))
      return false;
#endif
   return true;
}

static bool config_video_game_layouts_path(char *s, size_t len,
      const char *library_name, const char *game, bool make_dir)
{
   size_t used, dir_len;
   char slash;
   bool ok;
   if (     !config_video_game_layouts_component(library_name)
         || string_is_equal(library_name, ".")
         || string_is_equal(library_name, "..")
         || !config_video_game_layouts_component(game))
      return false;
#ifdef _WIN32
   {
      char last = library_name[strlen(library_name) - 1];
      if (last == '.' || last == ' ')
         return false;
   }
#endif

   *s = '\0';
   used = fill_pathname_application_special(s, len,
         APPLICATION_SPECIAL_DIRECTORY_CONFIG);
   if (     !used
         || used >= len
         || (make_dir && path_dir_is_away(s))
         || fill_pathname_join(s, s, library_name, len) >= len)
      return false;
   dir_len = fill_pathname_join(s, s, "layouts", len);
   if (dir_len >= len)
      return false;
   used = fill_pathname_join(s, s, game, len);
   if (     used >= len
         || strlcpy(s + used, ".layouts.cfg", len - used) >= len - used)
      return false;
   /* The directories may be linked, as for the core's other files. The
    * file may not: a save would put a file of its own in the link's
    * place. */
   if (retro_vfs_path_link_status_impl(s) != 0)
   {
      RARCH_WARN("[Config] Screen layouts \"%s\" not used:"
            " a link, or it could not be looked up.\n", s);
      return false;
   }
   if (!make_dir)
      return true;

   used += STRLEN_CONST(".layouts.cfg");
   if (     strlcpy(s + used, ".tmp", len - used) >= len - used
         || retro_vfs_path_link_status_impl(s) != 0)
      return false;

   slash      = s[dir_len];
   s[dir_len] = '\0';
   ok         = path_mkdir(s);
   s[dir_len] = slash;
   /* Do not truncate a stale staging file that is a hard link. */
   ok         = ok && retro_vfs_file_remove_if_exists_impl(s);
   s[used]    = '\0';
   return ok;
}

/* @xr's placement float for @pref, NULL for any other pref */
static float *config_video_screen_prefs_xr(video_screen_xr_t *xr,
      unsigned pref)
{
   switch (pref)
   {
      case VIDEO_SCREEN_PREF_XR_X:
         return &xr->x;
      case VIDEO_SCREEN_PREF_XR_Y:
         return &xr->y;
      case VIDEO_SCREEN_PREF_XR_Z:
         return &xr->z;
      case VIDEO_SCREEN_PREF_XR_YAW:
         return &xr->yaw;
      case VIDEO_SCREEN_PREF_XR_PITCH:
         return &xr->pitch;
      case VIDEO_SCREEN_PREF_XR_ROLL:
         return &xr->roll;
      case VIDEO_SCREEN_PREF_XR_SCALE:
         return &xr->scale;
      default:
         break;
   }
   return NULL;
}

/* @pref's key in @slot's layout, the global setting's for -1, the
 * default; VIDEO_LAYOUT_PREF_COUNT: the key of the slot's name */
static void config_video_layout_key(int slot, unsigned pref,
      char *s, size_t len)
{
   static const char *const names[VIDEO_LAYOUT_PREF_COUNT + 1] = {
      "layout",
      "swap",
      "ratio",
      "gap",
      "small_position",
      "small_size",
      "rotation",
      "name"
   };
   if (slot < 0)
      snprintf(s, len, "video_screen_%s", names[pref]);
   else
      snprintf(s, len, "video_layout_display%d_%s", slot + 1, names[pref]);
}

/* @conf's layouts into @set, which the caller has cleared. A value out of
 * its range is left unset; a slot with no value, no name or an earlier
 * one's name is left free. True when that leaves any. */
static bool config_load_video_layouts(config_file_t *conf,
      video_layout_set_t *set)
{
   int slot, i;
   bool any = false;
   for (slot = -1; slot < VIDEO_LAYOUT_DISPLAYS_MAX; slot++)
   {
      char key[64];
      video_layout_values_t values;
      unsigned p;
      unsigned bits = 0;
      memset(&values, 0, sizeof(values));
      for (p = 0; p < VIDEO_LAYOUT_PREF_COUNT; p++)
      {
         bool found = false;
         config_video_layout_key(slot, p, key, sizeof(key));
         switch (p)
         {
            case VIDEO_LAYOUT_PREF_LAYOUT:
               found = config_get_uint(conf, key, &values.layout);
               break;
            case VIDEO_LAYOUT_PREF_SWAP:
               found = config_get_bool(conf, key, &values.swap);
               break;
            case VIDEO_LAYOUT_PREF_RATIO:
               found = config_get_float(conf, key, &values.ratio);
               break;
            case VIDEO_LAYOUT_PREF_GAP:
               found = config_get_uint(conf, key, &values.gap);
               break;
            case VIDEO_LAYOUT_PREF_SMALL_POSITION:
               found = config_get_uint(conf, key, &values.small_position);
               break;
            case VIDEO_LAYOUT_PREF_SMALL_SIZE:
               found = config_get_uint(conf, key, &values.small_size);
               break;
            case VIDEO_LAYOUT_PREF_ROTATION:
               found = config_get_uint(conf, key, &values.rotation);
               break;
            default:
               break;
         }
         if (found && video_layout_pref_valid(&values, p))
            bits |= VIDEO_LAYOUT_PREF_BIT(p);
      }
      if (slot >= 0)
      {
         char *name = set->display[slot].name;
         if (!(bits & VIDEO_LAYOUT_DISPLAY_PREFS))
            continue;
         config_video_layout_key(slot, VIDEO_LAYOUT_PREF_COUNT,
               key, sizeof(key));
         /* One cut to fit is no display's */
         if (!config_get_array(conf, key, name,
                  sizeof(set->display[slot].name)))
            *name = '\0';
         for (i = 0; i < slot && *name; i++)
            if (string_is_equal(name, set->display[i].name))
               *name = '\0';
         if (!*name)
            continue;
      }
      video_layout_set_put(set, slot, bits, &values);
      if (bits)
         any = true;
   }
   set->dirty = false;
   return any;
}

bool config_load_video_game_layouts(const char *library_name,
      const char *game, video_layout_set_t *set)
{
   config_file_t *conf = NULL;
   bool any            = false;
   char *path          = (char*)malloc(PATH_MAX_LENGTH);
   if (path && config_video_game_layouts_path(path, PATH_MAX_LENGTH,
            library_name, game, false))
   {
#ifdef HAVE_ASSET_MOUNTS
      void *data;
      int64_t len;
      if (path_is_share(path))
         conf = config_missed_open(CONFIG_MISSED_SCREENS, path);
      /* Only loose game layouts can be removed. */
      else if (filestream_read_file_or_map(path, &data, &len,
               RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK
                  | RETRO_VFS_FILE_ACCESS_HINT_IMPL_NO_ARCHIVE, NULL))
         conf = config_file_new_take_string_with_io((char*)data, (size_t)len,
               path, config_file_io_filestream());
#else
      conf = config_missed_open(CONFIG_MISSED_SCREENS, path);
#endif
   }
   free(path);
   if (conf)
   {
      any = config_load_video_layouts(conf, set);
      config_file_free(conf);
   }
   return any;
}

bool config_load_video_screen_prefs(const char *library_name,
      video_screen_prefs_t *prefs, video_screen_shaders_t *shaders)
{
   unsigned i, p;
   config_file_t *conf;
   char *path;
   bool per_screen = false;
   config_missed_clear(CONFIG_MISSED_SCREENS);
   if (!(path = (char*)malloc(PATH_MAX_LENGTH)))
      return false;
   if (   !config_video_screen_prefs_path(path, PATH_MAX_LENGTH,
            library_name, library_name, ".screens.cfg", false)
       || !(conf = config_missed_open(CONFIG_MISSED_SCREENS, path)))
   {
      free(path);
      return false;
   }
   free(path);
   if (config_load_video_layouts(conf, &prefs->layouts))
      prefs->layouts_in_use = true;
   video_screen_prefs_layouts_moved(prefs);
   /* Each entry checked as the global load checks its key, if it has one */
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      video_screen_values_t values;
      unsigned bits = 0;
      memset(&values, 0, sizeof(values));
      video_views_xr_reset(&values.xr, 1);
      for (p = 0; p < VIDEO_SCREEN_PREF_COUNT; p++)
      {
         char key[64];
         const struct config_entry_list *entry;
         float *xr;
         /* Each key contributes one half of a zeroed packed word. */
         int x           = 0;
         int y           = 0;
         unsigned width  = 0;
         unsigned height = 0;
         bool valid      = false;
         video_screen_prefs_key(i, p, key, sizeof(key));
         if (config_get_entry(conf, key))
            per_screen = true;
         switch (p)
         {
            case VIDEO_SCREEN_PREF_DISPLAY:
               valid = config_get_array(conf, key, values.display,
                     sizeof(values.display));
               break;
            case VIDEO_SCREEN_PREF_WINDOW_FULLSCREEN:
               valid = config_get_bool(conf, key, &values.window_fullscreen);
               break;
            case VIDEO_SCREEN_PREF_WINDOW_X:
            case VIDEO_SCREEN_PREF_WINDOW_Y:
               valid =  config_get_int(conf, key,
                        p == VIDEO_SCREEN_PREF_WINDOW_X ? &x : &y)
                     && x >= VIDEO_POS_MIN && x <= VIDEO_POS_MAX
                     && y >= VIDEO_POS_MIN && y <= VIDEO_POS_MAX;
               if (valid)
                  values.window_pos |= VIDEO_POS_PACK(x, y);
               break;
            case VIDEO_SCREEN_PREF_WINDOW_WIDTH:
            case VIDEO_SCREEN_PREF_WINDOW_HEIGHT:
               valid =  config_get_uint(conf, key,
                        p == VIDEO_SCREEN_PREF_WINDOW_WIDTH ? &width : &height)
                     && (width || height)
                     && VIDEO_SCALE_FITS(width, height);
               if (valid)
                  values.window_dims |= VIDEO_SCALE_PACK(width, height);
               break;
            case VIDEO_SCREEN_PREF_WINDOW_POS_SET:
               valid = config_get_bool(conf, key, &values.window_pos_set);
               break;
            case VIDEO_SCREEN_PREF_XR_VISIBLE:
               valid = config_get_bool(conf, key, &values.xr.visible);
               break;
            /* Default is no entry */
            case VIDEO_SCREEN_PREF_CORNER:
               values.corner  = config_get_video_screen_inset(conf, key, p);
               valid          = values.corner != 0;
               break;
            case VIDEO_SCREEN_PREF_SIZE:
               values.size    = config_get_video_screen_inset(conf, key, p);
               valid          = values.size != 0;
               break;
            case VIDEO_SCREEN_PREF_OPACITY:
               values.opacity = config_get_video_screen_inset(conf, key, p);
               valid          = values.opacity != 0;
               break;
            case VIDEO_SCREEN_PREF_SHADER:
               entry = config_get_entry(conf, key);
               if (!entry || string_is_empty(entry->value))
                  break;
               if (string_is_equal(entry->value, "game"))
                  valid = true;
               else if (string_is_equal(entry->value, "none"))
               {
                  values.shader = VIDEO_SCREEN_SHADER_NONE;
                  valid         = true;
               }
               /* A preset path, kept as written */
               else if (shaders)
               {
                  size_t len = entry->value_len
                        ? entry->value_len : strlen(entry->value);
                  if (len >= sizeof(shaders->path[i]))
                     break;
                  memcpy(shaders->path[i], entry->value, len + 1);
                  values.shader = VIDEO_SCREEN_SHADER_FILE;
                  valid         = true;
               }
               break;
            case VIDEO_SCREEN_PREF_FILTER:
               entry = config_get_entry(conf, key);
               if (entry && string_is_equal(entry->value, "smooth"))
                  values.filter = VIDEO_SCREEN_FILTER_SMOOTH;
               else if (entry && string_is_equal(entry->value, "sharp"))
                  values.filter = VIDEO_SCREEN_FILTER_SHARP;
               valid = values.filter != VIDEO_SCREEN_FILTER_AUTO;
               break;
            case VIDEO_SCREEN_PREF_INTEGER:
               entry = config_get_entry(conf, key);
               if (entry && string_is_equal(entry->value, "true"))
                  values.integer = VIDEO_SCREEN_INTEGER_ON;
               else if (entry && string_is_equal(entry->value, "false"))
                  values.integer = VIDEO_SCREEN_INTEGER_OFF;
               valid = values.integer != VIDEO_SCREEN_INTEGER_AUTO;
               break;
            default:
               xr    = config_video_screen_prefs_xr(&values.xr, p);
               valid =  xr
                     && config_get_float(conf, key, xr)
                     && *xr >= -FLT_MAX && *xr <= FLT_MAX;
               break;
         }
         if (valid)
            bits |= VIDEO_SCREEN_PREF_BIT(p);
      }
      if (bits)
      {
         video_views_xr_normalize(&values.xr);
         video_screen_prefs_set(prefs, i, bits, &values);
      }
   }
   config_file_free(conf);
   /* A split core has layouts too, and no views */
   prefs->in_use = per_screen;
   prefs->dirty  = false;
   return true;
}

/* path_clear() starts a fresh list. Once the first path has been
 * stored, append subsequent overrides directly to that storage. */
static bool config_add_override(const char *path, const char *kind)
{
   char *list;
   if (config_missed_presence(CONFIG_MISSED_OVERRIDES, path) <= 0)
      return false;

   RARCH_LOG("[Override] %s-specific overrides found at \"%s\".\n", kind, path);
   list = path_get_ptr(RARCH_PATH_CONFIG_OVERRIDE);
   if (list && *list)
   {
      size_t size = path_get_realsize(RARCH_PATH_CONFIG_OVERRIDE);
      size_t used = strlen(list);
      /* Preserve the previous prefix limit for an oversized list. */
      if (used >= size - 2)
         list[size - 3] = '\0';
      else
      {
         list[used++] = '|';
         strlcpy(list + used, path, size - used);
      }
      RARCH_LOG("[Override] %s-specific overrides stacking on top of previous overrides.\n", kind);
   }
   else
      path_set(RARCH_PATH_CONFIG_OVERRIDE, path);
   return true;
}

/**
 * config_load_override:
 *
 * Tries to append game-specific and core-specific configuration.
 * These settings will always have precedence, thus this feature
 * can be used to enforce overrides.
 *
 * This function only has an effect if a game-specific or core-specific
 * configuration file exists at respective locations.
 *
 * core-specific: $CONFIG_DIR/$CORE_NAME/$CORE_NAME.cfg
 * fallback:      $CURRENT_CFG_LOCATION/$CORE_NAME/$CORE_NAME.cfg
 *
 * game-specific: $CONFIG_DIR/$CORE_NAME/$ROM_NAME.cfg
 * fallback:      $CURRENT_CFG_LOCATION/$CORE_NAME/$GAME_NAME.cfg
 *
 * Returns: false if there was an error or no action was performed.
 *
 */
bool config_load_override(void *data)
{
   bool loaded;
   const char *a = NULL;
   char file_path[PATH_MAX_LENGTH];
   char config_directory[DIR_MAX_LENGTH];
   bool should_append;
   rarch_system_info_t *sys_info          = (rarch_system_info_t*)data;
   const char *core_name                  = sys_info
      ? sys_info->info.library_name : NULL;
   const char *rarch_path_basename        = path_get(RARCH_PATH_BASENAME);
   settings_t *settings                   = config_st;
   bool has_content                       = (rarch_path_basename && *rarch_path_basename);

   config_directory[0] = '\0';

   path_clear(RARCH_PATH_CONFIG_OVERRIDE);
   config_missed_clear(CONFIG_MISSED_OVERRIDES);

   /* Cannot load an override if we have no core */
   if (!core_name || !*core_name)
      return false;

   /* Get base config directory */
   fill_pathname_application_special(config_directory,
         sizeof(config_directory),
         APPLICATION_SPECIAL_DIRECTORY_CONFIG);

   should_append = !path_is_empty(RARCH_PATH_CONFIG_APPEND);

   /* Each successful probe copies its path before the next join. */
   fill_pathname_join_special_ext(file_path, config_directory, core_name,
         core_name, ".cfg", sizeof(file_path));
   if (config_add_override(file_path, "Core"))
      should_append = true;

   if (has_content)
   {
      char content_dir_name[DIR_MAX_LENGTH];
      fill_pathname_parent_dir_name(content_dir_name,
            rarch_path_basename, sizeof(content_dir_name));
      fill_pathname_join_special_ext(file_path, config_directory, core_name,
            content_dir_name, ".cfg", sizeof(file_path));
      if (config_add_override(file_path, "Content dir"))
         should_append = true;

      fill_pathname_join_special_ext(file_path, config_directory, core_name,
            path_basename_nocompression(rarch_path_basename),
            ".cfg", sizeof(file_path));
      if (config_add_override(file_path, "Game"))
         should_append = true;
   }

   if (!should_append)
   {
      config_missed_notify(CONFIG_MISSED_OVERRIDES, MSG_OVERRIDES_UNREAD);
      return false;
   }

   /* Re-load the configuration with any overrides
    * that might have been found */

   /* Toggle has_save_path to false so it resets */
   retroarch_override_setting_unset(RARCH_OVERRIDE_SETTING_STATE_PATH, NULL);
   retroarch_override_setting_unset(RARCH_OVERRIDE_SETTING_SAVE_PATH, NULL);

#ifdef HAVE_VIDEO_WINDOWS
   config_hdr_displays_held = true;
   loaded                   = config_load_file(path_get(RARCH_PATH_CONFIG),
         settings);
   config_hdr_displays_held = false;
#else
   loaded                   = config_load_file(path_get(RARCH_PATH_CONFIG),
         settings);
#endif
   config_missed_notify(CONFIG_MISSED_OVERRIDES, MSG_OVERRIDES_UNREAD);
   if (!loaded)
      return false;

   a = path_get(RARCH_PATH_CONFIG_OVERRIDE);
   if (     settings->bools.notification_show_config_override_load
         && a && *a)
   {
      char msg[128];
      size_t _len = strlcpy(msg, msg_hash_to_str(MSG_CONFIG_OVERRIDE_LOADED), sizeof(msg));
      runloop_msg_queue_push(msg, _len, 2, 100, false, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   }

   /* Reset save paths. */
   retroarch_override_setting_set(RARCH_OVERRIDE_SETTING_STATE_PATH, NULL);
   retroarch_override_setting_set(RARCH_OVERRIDE_SETTING_SAVE_PATH, NULL);

   a = path_get(RARCH_PATH_CONFIG_OVERRIDE);
   if (a && *a)
      runloop_state_get_ptr()->flags |=  RUNLOOP_FLAG_OVERRIDES_ACTIVE;
   else
      runloop_state_get_ptr()->flags &= ~RUNLOOP_FLAG_OVERRIDES_ACTIVE;

   /* each port's deadzones, from the override's settings */
   input_driver_deadzones_refresh();
   return true;
}

bool config_load_override_file(const char *config_path)
{
   bool loaded;
   const char *a        = NULL;
   settings_t *settings = config_st;

   path_clear(RARCH_PATH_CONFIG_OVERRIDE);

   if (!path_is_valid(config_path))
      return false;

   path_set(RARCH_PATH_CONFIG_OVERRIDE, config_path);

   /* Re-load the configuration with any overrides
    * that might have been found */

   /* Toggle has_save_path to false so it resets */
   retroarch_override_setting_unset(RARCH_OVERRIDE_SETTING_STATE_PATH, NULL);
   retroarch_override_setting_unset(RARCH_OVERRIDE_SETTING_SAVE_PATH, NULL);

#ifdef HAVE_VIDEO_WINDOWS
   config_hdr_displays_held = true;
   loaded                   = config_load_file(path_get(RARCH_PATH_CONFIG),
         settings);
   config_hdr_displays_held = false;
#else
   loaded                   = config_load_file(path_get(RARCH_PATH_CONFIG),
         settings);
#endif
   if (!loaded)
      return false;

   if (settings->bools.notification_show_config_override_load)
   {
      char msg[128];
      size_t _len = strlcpy(msg, msg_hash_to_str(MSG_CONFIG_OVERRIDE_LOADED), sizeof(msg));
      runloop_msg_queue_push(msg, _len, 2, 100, false, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   }

   /* Reset save paths. */
   retroarch_override_setting_set(RARCH_OVERRIDE_SETTING_STATE_PATH, NULL);
   retroarch_override_setting_set(RARCH_OVERRIDE_SETTING_SAVE_PATH, NULL);

   a = path_get(RARCH_PATH_CONFIG_OVERRIDE);
   if (a && *a)
      runloop_state_get_ptr()->flags |=  RUNLOOP_FLAG_OVERRIDES_ACTIVE;
   else
      runloop_state_get_ptr()->flags &= ~RUNLOOP_FLAG_OVERRIDES_ACTIVE;

   /* each port's deadzones, from the override's settings */
   input_driver_deadzones_refresh();
   return true;
}

/**
 * config_unload_override:
 *
 * Unloads configuration overrides if overrides are active.
 *
 *
 * Returns: false if there was an error.
 */
bool config_unload_override(void)
{
   bool loaded;
   settings_t *settings        = config_st;
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   bool fullscreen_prev        = settings->bools.video_fullscreen;

   runloop_st->flags &= ~RUNLOOP_FLAG_OVERRIDES_ACTIVE;
   path_clear(RARCH_PATH_CONFIG_OVERRIDE);

   /* Toggle has_save_path to false so it resets */
   retroarch_override_setting_unset(RARCH_OVERRIDE_SETTING_STATE_PATH, NULL);
   retroarch_override_setting_unset(RARCH_OVERRIDE_SETTING_SAVE_PATH, NULL);

#ifdef HAVE_VIDEO_WINDOWS
   config_hdr_displays_held = true;
#endif
   /* When using minimal config, reset to defaults first.
    * This ensures settings not present in the config file
    * get their default values restored after override unload. */
   /* The connected controllers stay as they are: putting the settings
    * back to their defaults does not forget them, so there is nothing
    * of theirs to copy aside and put back around it. */
   if (settings->bools.config_save_minimal)
      config_set_defaults(config_st);

   loaded = config_load_file(path_get(RARCH_PATH_CONFIG), config_st);
#ifdef HAVE_VIDEO_WINDOWS
   config_hdr_displays_held = false;
#endif
   if (!loaded)
      return false;

   if (settings->bools.video_fullscreen != fullscreen_prev)
   {
      /* This is for 'win32_common.c', so we don't save
       * fullscreen size and position if we're switching
       * back to windowed mode.
       * Might be useful for other devices as well? */
      if (      settings->bools.video_window_save_positions
            && !settings->bools.video_fullscreen)
         settings->flags |= SETTINGS_FLG_SKIP_WINDOW_POSITIONS;

      if (runloop_st->flags & RUNLOOP_FLAG_CORE_RUNNING)
         command_event(CMD_EVENT_REINIT, NULL);
   }

   /* Turbo fire settings must be reloaded from remap */
   if (settings->bools.auto_remaps_enable)
      config_load_remap(settings->paths.directory_input_remapping, &runloop_st->system);

   RARCH_LOG("[Override] Configuration overrides unloaded, original configuration restored.\n");

   /* Reset save paths */
   retroarch_override_setting_set(RARCH_OVERRIDE_SETTING_STATE_PATH, NULL);
   retroarch_override_setting_set(RARCH_OVERRIDE_SETTING_SAVE_PATH, NULL);

   /* each port's deadzones, from the settings put back */
   input_driver_deadzones_refresh();
   return true;
}

/**
 * config_load_remap:
 *
 * Tries to append game-specific and core-specific remap files.
 *
 * This function only has an effect if a game-specific or core-specific
 * configuration file exists at respective locations.
 *
 * core-specific: $REMAP_DIR/$CORE_NAME/$CORE_NAME.cfg
 * game-specific: $REMAP_DIR/$CORE_NAME/$GAME_NAME.cfg
 *
 * Returns: false if there was an error or no action was performed.
 */
bool config_load_remap(const char *directory_input_remapping,
      void *data)
{
   /* Try one candidate at a time. The loader copies the selected path. */
   char file_path[PATH_MAX_LENGTH];
   char remap_path[PATH_MAX_LENGTH];

   config_file_t *new_conf;
   rarch_system_info_t *sys_info          = (rarch_system_info_t*)data;
   const char *core_name                  = sys_info ? sys_info->info.library_name : NULL;
   const char *rarch_path_basename        = path_get(RARCH_PATH_BASENAME);
   enum msg_hash_enums msg_remap_loaded   = MSG_GAME_REMAP_FILE_LOADED;
   settings_t *settings                   = config_st;
   unsigned joypad_port                   = settings->uints.input_joypad_index[0];
   bool notification_show_remap_load      = settings->bools.notification_show_remap_load;
   bool sort_remaps_by_controller         = settings->bools.input_remap_sort_by_controller_enable;

   /* > Cannot load remaps if we have no core
    * > Cannot load remaps if remap directory is unset */
   if (   (!core_name || !*core_name)
       || (!directory_input_remapping || !*directory_input_remapping))
      return false;

   config_missed_clear(CONFIG_MISSED_REMAPS);
   fill_pathname_join_sanitized(remap_path, core_name,
         sort_remaps_by_controller
            ? input_config_get_device_display_name(joypad_port) : NULL,
         sizeof(remap_path));

   if (rarch_path_basename && *rarch_path_basename)
   {
      char content_dir_name[DIR_MAX_LENGTH];

      fill_pathname_join_special_ext(file_path,
            directory_input_remapping, remap_path,
            path_basename_nocompression(rarch_path_basename),
            FILE_PATH_REMAP_EXTENSION,
            sizeof(file_path));

      /* If a game remap file exists, load it. */
      if ((new_conf = config_missed_open(
               CONFIG_MISSED_REMAPS, file_path)))
      {
         bool ret = input_remapping_load_file(new_conf, file_path);
         config_file_free(new_conf);
         RARCH_LOG("[Remap] Game-specific remap found at \"%s\".\n", file_path);
         if (ret)
         {
            retroarch_ctl(RARCH_CTL_SET_REMAPS_GAME_ACTIVE, NULL);
            /* msg_remap_loaded is set to MSG_GAME_REMAP_FILE_LOADED
             * by default - no need to change it here */
            goto success;
         }
      }

      fill_pathname_parent_dir_name(content_dir_name,
            rarch_path_basename, sizeof(content_dir_name));

      fill_pathname_join_special_ext(file_path,
            directory_input_remapping, remap_path,
            content_dir_name,
            FILE_PATH_REMAP_EXTENSION,
            sizeof(file_path));

      /* If a content-dir remap file exists, load it. */
      if ((new_conf = config_missed_open(
               CONFIG_MISSED_REMAPS, file_path)))
      {
         bool ret = input_remapping_load_file(new_conf, file_path);
         config_file_free(new_conf);
         RARCH_LOG("[Remap] Content-dir-specific remap found at \"%s\".\n", file_path);
         if (ret)
         {
            retroarch_ctl(RARCH_CTL_SET_REMAPS_CONTENT_DIR_ACTIVE, NULL);
            msg_remap_loaded = MSG_DIRECTORY_REMAP_FILE_LOADED;
            goto success;
         }
      }
   }

   fill_pathname_join_special_ext(file_path,
         directory_input_remapping, remap_path,
         core_name,
         FILE_PATH_REMAP_EXTENSION,
         sizeof(file_path));

   /* If a core remap file exists, load it. */
   if ((new_conf = config_missed_open(
               CONFIG_MISSED_REMAPS, file_path)))
   {
      bool ret = input_remapping_load_file(new_conf, file_path);
      config_file_free(new_conf);
      RARCH_LOG("[Remap] Core-specific remap found at \"%s\".\n", file_path);
      if (ret)
      {
         retroarch_ctl(RARCH_CTL_SET_REMAPS_CORE_ACTIVE, NULL);
         msg_remap_loaded = MSG_CORE_REMAP_FILE_LOADED;
         goto success;
      }
   }

   config_missed_notify(CONFIG_MISSED_REMAPS, MSG_REMAPS_UNREAD);
   return false;

success:
   /* One that goes before it */
   config_missed_notify(CONFIG_MISSED_REMAPS, MSG_REMAPS_UNREAD);
   if (notification_show_remap_load)
   {
      char msg[128];
      size_t _len = strlcpy(msg, msg_hash_to_str(msg_remap_loaded), sizeof(msg));
      runloop_msg_queue_push(msg, _len, 2, 100, false, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   }
   return true;
}

/**
 * config_parse_file:
 *
 * Loads a config file and reads all the values into memory.
 *
 */
static void config_parse_file(void)
{
   const char *config_path = path_get(RARCH_PATH_CONFIG);
#ifdef __PS3__
   char imported_path[PATH_MAX_LENGTH];

   if (   config_path && *config_path
       && !string_is_equal(config_path, g_defaults.path_config))
   {
      if (!ps3_config_import(config_path, imported_path, sizeof(imported_path)))
      {
         RARCH_ERR("[Config] Failed to import configuration: %s\n", config_path);
         path_set(RARCH_PATH_CONFIG, g_defaults.path_config);
      }
      else
         path_set(RARCH_PATH_CONFIG, imported_path);
      config_path = path_get(RARCH_PATH_CONFIG);
   }
#endif

   if (!config_load_file(config_path, config_st))
   {
      if (config_unread)
         RARCH_ERR("[Config] \"%s\" is there but could not be read: this session has the default settings, and does not save them over it.\n",
               config_unread);
      if (path_is_share(config_unread))
         RARCH_ERR("[Config] The settings of a share are read from the config: the main one has to be a local file. One on a share can be added to it with --appendconfig.\n");
      if (!config_unread)
         RARCH_ERR("[Config] Config not found at: \"%s\".\n",
               config_path);
#ifdef ANDROID
      /* No config at all: a fresh install's first start.  A config
       * that exists but would not open is not one, and keeps the
       * built-in defaults. */
      if (config_path && *config_path && !path_is_valid(config_path))
         android_apply_device_defaults(config_st);
#endif
   }
}

/* Keep the stem intact while writing each binding's suffixes. The
 * config setters copy their keys before the next suffix is written. */
struct config_bind_key
{
   char name[64];
   size_t len;
};

static void config_bind_key_init(struct config_bind_key *key,
      const char *prefix, size_t prefix_len, const struct input_bind_map *map)
{
   size_t size = map->base_size;
   if (map->meta)
   {
      prefix = "input";
      prefix_len = sizeof("input") - 1;
   }
   if (!size || prefix_len + size + 1 > sizeof(key->name))
   {
      key->len = fill_pathname_join_delim(key->name,
            prefix, map->base, '_', sizeof(key->name));
      return;
   }
   memcpy(key->name, prefix, prefix_len);
   key->name[prefix_len] = '_';
   memcpy(key->name + prefix_len + 1, map->base, size);
   key->len = prefix_len + size;
}

#define BIND_KEY_SUFFIX(key, suffix) \
   strlcpy_lit((key)->name + (key)->len, suffix, sizeof((key)->name) - (key)->len)

static void save_keybind_joykey(config_file_t *conf,
      struct config_bind_key *key, const struct retro_keybind *bind,
      bool save_empty)
{
   char val[16];
   if (bind->joykey == NO_BTN && !save_empty)
      return;
   BIND_KEY_SUFFIX(key, "_btn");
   input_config_format_joykey(val, sizeof(val), bind->joykey);
   config_set_string(conf, key->name, val);
}

static void save_keybind_axis(config_file_t *conf,
      struct config_bind_key *key, const struct retro_keybind *bind,
      bool save_empty)
{
   char val[16];
   if (bind->joyaxis == AXIS_NONE && !save_empty)
      return;
   BIND_KEY_SUFFIX(key, "_axis");
   input_config_format_joyaxis(val, sizeof(val), bind->joyaxis);
   config_set_string(conf, key->name, val);
}

static void save_keybind_labels(config_file_t *conf,
      struct config_bind_key *key, const struct input_bind_label *label)
{
   if (label->joykey && *label->joykey)
   {
      BIND_KEY_SUFFIX(key, "_btn_label");
      config_set_string(conf, key->name, label->joykey);
   }
   if (label->joyaxis && *label->joyaxis)
   {
      BIND_KEY_SUFFIX(key, "_axis_label");
      config_set_string(conf, key->name, label->joyaxis);
   }
}

/* What the button and the axis of @bind, as saved in the profile of the
 * controller on @dev, are called: the user's name for one, or that of the
 * profile for the same one. What there is goes if it is another's. */
static void save_keybind_profile_labels(config_file_t *conf,
      struct config_bind_key *key, const struct retro_keybind *bind,
      unsigned dev,
      const struct retro_keybind *own, const struct input_bind_label *own_label,
      const struct retro_keybind *as,  const struct input_bind_label *as_label)
{
   unsigned i;
   for (i = 0; i < 2; i++)
   {
      struct retro_keybind one = *bind;
      const char *name         = NULL;
      bool same;
      if (i)
      {
         if (bind->joyaxis == AXIS_NONE)
            continue;
         one.joykey = NO_BTN;
         same       = bind->joyaxis == as->joyaxis;
         if (own->joyaxis != AXIS_NONE)
            name    = own_label->joyaxis;
         if (same && string_is_empty(name))
            name    = as_label->joyaxis;
         BIND_KEY_SUFFIX(key, "_axis_label");
      }
      else
      {
         if (bind->joykey == NO_BTN)
            continue;
         one.joyaxis = AXIS_NONE;
         same        = bind->joykey == as->joykey;
         if (own->joykey != NO_BTN)
            name     = own_label->joykey;
         if (same && string_is_empty(name))
            name     = as_label->joykey;
         BIND_KEY_SUFFIX(key, "_btn_label");
      }
      if (string_is_empty(name))
         name = input_autoconf_physical_label(dev, &one);
      if (!string_is_empty(name))
         config_set_string(conf, key->name, name);
      else if (!same)
         config_unset(conf, key->name);
   }
}

static void save_keybind_mbutton(config_file_t *conf,
      struct config_bind_key *stem, const struct retro_keybind *bind,
      bool save_empty)
{
   char *key = stem->name;
   BIND_KEY_SUFFIX(stem, "_mbtn");

   switch (RETRO_KEYBIND_MBUTTON(bind))
   {
      case RETRO_DEVICE_ID_MOUSE_LEFT:
         config_set_uint64(conf, key, 1);
         break;
      case RETRO_DEVICE_ID_MOUSE_RIGHT:
         config_set_uint64(conf, key, 2);
         break;
      case RETRO_DEVICE_ID_MOUSE_MIDDLE:
         config_set_uint64(conf, key, 3);
         break;
      case RETRO_DEVICE_ID_MOUSE_BUTTON_4:
         config_set_uint64(conf, key, 4);
         break;
      case RETRO_DEVICE_ID_MOUSE_BUTTON_5:
         config_set_uint64(conf, key, 5);
         break;
      case RETRO_DEVICE_ID_MOUSE_WHEELUP:
         config_set_string(conf, key, "wu");
         break;
      case RETRO_DEVICE_ID_MOUSE_WHEELDOWN:
         config_set_string(conf, key, "wd");
         break;
      case RETRO_DEVICE_ID_MOUSE_HORIZ_WHEELUP:
         config_set_string(conf, key, "whu");
         break;
      case RETRO_DEVICE_ID_MOUSE_HORIZ_WHEELDOWN:
         config_set_string(conf, key, "whd");
         break;
      default:
         if (save_empty)
            config_set_string(conf, key, "nul");
         break;
   }
}

static size_t input_config_player_prefix(char *s, size_t len, unsigned user)
{
   return snprintf(s, len, "input_player%u", user + 1);
}

void input_config_get_prefix(char *s, char len, char user, bool meta)
{
   if (meta)
   {
      /* Meta binds are only for the first user. */
      if (user == 0)
         strlcpy_lit(s, "input", len);
   }
   else
      input_config_player_prefix(s, len, user);
}

static void input_config_save_keybinds_user(config_file_t *conf,
      unsigned user, bool minimal, bool has_keys)
{
   unsigned i;
   char prefix[16];
   size_t prefix_len;
   prefix_len = input_config_player_prefix(prefix, sizeof(prefix), user);

   for (i = 0; i < (unsigned)(user ? RARCH_FIRST_META_KEY : RARCH_BIND_LIST_END); i++)
   {
      struct config_bind_key key;
      const struct input_bind_map *map = INPUT_CONFIG_BIND_MAP_GET(i);
      const struct retro_keybind *bind;
      if (!map->valid)
         break;
      if (user && map->meta)
         continue;
      bind = input_config_bind(user, i);
      if (!RETRO_KEYBIND_VALID(bind))
         continue;

      if (minimal)
      {
         struct retro_keybind def;
         input_config_bind_from_def(&def, input_config_bind_def(user, i));
         if (   RETRO_KEYBIND_KEY(bind) == RETRO_KEYBIND_KEY(&def)
             && bind->joykey == def.joykey
             && bind->joyaxis == def.joyaxis
             && RETRO_KEYBIND_MBUTTON(bind) == RETRO_KEYBIND_MBUTTON(&def))
         {
            if (!has_keys)
               continue;
            config_bind_key_init(&key, prefix, prefix_len, map);
            config_unset(conf, key.name);
            if (key.len + sizeof("_axis") <= sizeof(key.name))
            {
               BIND_KEY_SUFFIX(&key, "_btn");
               config_unset(conf, key.name);
               BIND_KEY_SUFFIX(&key, "_axis");
               config_unset(conf, key.name);
               BIND_KEY_SUFFIX(&key, "_mbtn");
               config_unset(conf, key.name);
            }
            continue;
         }
      }

      config_bind_key_init(&key, prefix, prefix_len, map);
      config_set_string(conf, key.name,
            input_keymaps_get_key_name(RETRO_KEYBIND_KEY(bind)));
      save_keybind_joykey(conf, &key, bind, !minimal);
      save_keybind_axis(conf, &key, bind, !minimal);
      save_keybind_mbutton(conf, &key, bind, !minimal);
   }
}

static void input_config_save_keybinds_user_override(config_file_t *conf,
      unsigned user, unsigned bind_id,
      const struct retro_keybind *override_bind)
{
   struct config_bind_key key;
   const char *btn;
   char prefix[16];
   const struct input_bind_map *map = INPUT_CONFIG_BIND_MAP_GET(bind_id);
   const struct retro_keybind *bind;
   if (!map->valid || (user && map->meta))
      return;
   bind = input_config_bind(user, bind_id);
   if (!RETRO_KEYBIND_VALID(bind))
      return;

   config_bind_key_init(&key, prefix,
         input_config_player_prefix(prefix, sizeof(prefix), user), map);
   btn = input_keymaps_get_key_name(RETRO_KEYBIND_KEY(override_bind));
   config_set_string(conf, key.name, btn);
   RARCH_DBG("[Override] %s = \"%s\"\n", key.name, btn);

   if (bind->joykey != override_bind->joykey)
      save_keybind_joykey(conf, &key, override_bind, true);
   if (bind->joyaxis != override_bind->joyaxis)
      save_keybind_axis(conf, &key, override_bind, true);
   if (RETRO_KEYBIND_MBUTTON(bind) != RETRO_KEYBIND_MBUTTON(override_bind))
      save_keybind_mbutton(conf, &key, override_bind, true);
}

#undef BIND_KEY_SUFFIX

void config_get_autoconf_profile_filename(
      const char *device_name, unsigned user,
      char *s, size_t len)
{
   static const char invalid_filename_chars[] =
      "~#%&*{}\\:[]?/|'\"";
   size_t used = 0;
   if (!device_name || !*device_name || !len)
      return;
   while (used < len - 1 && device_name[used])
   {
      char c = device_name[used];
      s[used++] = strchr(invalid_filename_chars, c) ? '_' : c;
   }
   strlcpy_lit(s + used, ".cfg", len - used);
}

/**
 * config_save_autoconf_profile:
 * @device_name       : Input device name
 * @user              : Port whose binds are saved
 * Writes a controller autoconf file to disk for the
 * device assigned to @user.
 **/
bool config_save_autoconf_profile(const char *device_name, unsigned user)
{
   unsigned i;
   unsigned dev;
   size_t dir_len;
   char autoconf_file[PATH_MAX_LENGTH];
   const char *a = NULL;
   config_file_t *conf                  = NULL;
   int32_t pid_user                     = 0;
   int32_t vid_user                     = 0;
   bool ret                             = false;
   bool valid                           = true;
   bool unread                          = false;
   struct retro_keybind binds[RARCH_ANALOG_BIND_LIST_END];
   settings_t *settings                 = config_st;
   const char *autoconf_dir             = settings->paths.directory_autoconfig;
   const char *joypad_driver_fallback   = settings->arrays.input_joypad_driver;
   const char *joypad_driver            = NULL;

   if (!device_name || !*device_name || user >= MAX_USERS)
      return false;

   /* Binds and their labels are per port; the device's
    * driver, identity and autoconf binds are per device */
   dev = settings->uints.input_joypad_index[user];
   if (dev >= MAX_USERS)
      return false;

   /* Get currently set joypad driver */
   joypad_driver = input_config_get_device_joypad_driver(dev);
   if (!joypad_driver || !*joypad_driver)
   {
      /* This cannot happen, but if we reach this
       * point without a driver being set for the
       * current input device then use the value
       * from the settings struct as a fallback */
      joypad_driver = joypad_driver_fallback;
      if (!joypad_driver || !*joypad_driver)
         return false;
   }

   /* Generate autoconfig file path */
   dir_len = fill_pathname_join(autoconf_file, autoconf_dir, "",
         sizeof(autoconf_file));
   config_get_autoconf_profile_filename(device_name, dev,
         autoconf_file + dir_len, sizeof(autoconf_file) - dir_len);

   /* The directory only exists once profiles have been
    * downloaded or bundled */
   if (     *autoconf_dir
         && !path_is_directory(autoconf_dir)
         && !path_mkdir(autoconf_dir))
   {
      RARCH_ERR("[Autoconf] Failed creating directory \"%s\".\n", autoconf_dir);
      return false;
   }

   /* Open config file */
   if (     !(conf = config_file_new_present(autoconf_file, &unread))
         && (unread || !(conf = config_file_new_alloc())))
      return false;

   conf->flags |= CONF_FILE_FLG_POOL_STRINGS;

   /* The user's binds, and the profile's where there is none. They are
    * only put in the file: as the user's own they would go before the
    * profile of any other controller too. */
   for (i = 0; i < RARCH_ANALOG_BIND_LIST_END; i++)
   {
      const struct retro_keybind *auto_bind = input_autoconf_bind(dev, i);
      binds[i] = *input_config_bind(user, i);
      if (binds[i].joykey == NO_BTN)
         binds[i].joykey  = auto_bind->joykey;
      if (binds[i].joyaxis == AXIS_NONE)
         binds[i].joyaxis = auto_bind->joyaxis;
   }

   /* Require at least directions (D-Pad or Left Analog) and South button,
    * otherwise the profile is completely useless */
   if (binds[RETRO_DEVICE_ID_JOYPAD_B].joykey == NO_BTN)
      valid = false;

   if (     binds[RETRO_DEVICE_ID_JOYPAD_UP].joykey  == NO_BTN
         && binds[RETRO_DEVICE_ID_JOYPAD_UP].joyaxis == AXIS_NONE
         && binds[RARCH_ANALOG_LEFT_Y_MINUS].joykey  == NO_BTN
         && binds[RARCH_ANALOG_LEFT_Y_MINUS].joyaxis == AXIS_NONE)
      valid = false;

   if (     binds[RETRO_DEVICE_ID_JOYPAD_DOWN].joykey  == NO_BTN
         && binds[RETRO_DEVICE_ID_JOYPAD_DOWN].joyaxis == AXIS_NONE
         && binds[RARCH_ANALOG_LEFT_Y_PLUS].joykey  == NO_BTN
         && binds[RARCH_ANALOG_LEFT_Y_PLUS].joyaxis == AXIS_NONE)
      valid = false;

   if (     binds[RETRO_DEVICE_ID_JOYPAD_LEFT].joykey  == NO_BTN
         && binds[RETRO_DEVICE_ID_JOYPAD_LEFT].joyaxis == AXIS_NONE
         && binds[RARCH_ANALOG_LEFT_X_MINUS].joykey  == NO_BTN
         && binds[RARCH_ANALOG_LEFT_X_MINUS].joyaxis == AXIS_NONE)
      valid = false;

   if (     binds[RETRO_DEVICE_ID_JOYPAD_RIGHT].joykey  == NO_BTN
         && binds[RETRO_DEVICE_ID_JOYPAD_RIGHT].joyaxis == AXIS_NONE
         && binds[RARCH_ANALOG_LEFT_X_PLUS].joykey  == NO_BTN
         && binds[RARCH_ANALOG_LEFT_X_PLUS].joyaxis == AXIS_NONE)
      valid = false;

   /* Update config file */
   config_set_string(conf, "input_driver",
         joypad_driver);
   config_set_string(conf, "input_device",
         input_config_get_device_name(dev));
   a = input_config_get_device_display_name(dev);
   config_set_string(conf, "input_device_display_name",
         (a && *a) ? a : input_config_get_device_name(dev));

   pid_user = input_config_get_device_pid(dev);
   vid_user = input_config_get_device_vid(dev);

   if (pid_user && vid_user)
   {
      config_set_int(conf, "input_vendor_id", vid_user);
      config_set_int(conf, "input_product_id", pid_user);
   }

   /* the controller's own deadzones, where it has them */
   {
      float v;
      if ((v = input_config_get_device_deadzone(dev, 0)) >= 0.0f)
         config_set_float(conf, "input_analog_deadzone", v);
      if ((v = input_config_get_device_deadzone(dev, 1)) >= 0.0f)
         config_set_float(conf, "input_analog_trigger_deadzone", v);
   }

   for (i = 0; i < RARCH_ANALOG_BIND_LIST_END && valid; i++)
   {
      struct config_bind_key key;
      unsigned id = input_config_bind_order[i];

      if (!RETRO_KEYBIND_VALID(&binds[id]))
         continue;
      config_bind_key_init(&key, "input", sizeof("input") - 1,
            INPUT_CONFIG_BIND_MAP_GET(id));
      save_keybind_joykey(conf, &key, &binds[id], false);
      save_keybind_axis(conf, &key, &binds[id], false);
   }

   for (i = 0; i < RARCH_ANALOG_BIND_LIST_END && valid; i++)
   {
      struct config_bind_key key;
      unsigned id = input_config_bind_order[i];

      if (!RETRO_KEYBIND_VALID(&binds[id]))
         continue;
      config_bind_key_init(&key, "input", sizeof("input") - 1,
            INPUT_CONFIG_BIND_MAP_GET(id));
      save_keybind_profile_labels(conf, &key, &binds[id], dev,
            input_config_bind(user, id), input_config_bind_names(user, id),
            input_autoconf_bind(dev, id), input_autoconf_bind_names(dev, id));
   }

   /* The profile's own hotkeys: the port's binds never hold them, and a
    * profile saved under a new name would lose them. */
   for (i = RARCH_FIRST_META_KEY; i < RARCH_BIND_LIST_END && valid; i++)
   {
      const struct retro_keybind *bind   = input_autoconf_bind(dev, i);
      const struct input_bind_label *lbl = input_autoconf_bind_names(dev, i);
      const struct input_bind_map *map = INPUT_CONFIG_BIND_MAP_GET(i);
      struct config_bind_key key;

      if (!map->base)
         continue;
      config_bind_key_init(&key, "input", sizeof("input") - 1, map);
      save_keybind_joykey(conf, &key, bind, false);
      save_keybind_axis(conf, &key, bind, false);
      save_keybind_labels(conf, &key, lbl);
   }

   if (valid)
   {
      ret = config_file_write_synced(conf, autoconf_file, false);

      if (ret)
         RARCH_LOG("[Autoconf] Saved profile to \"%s\".\n", autoconf_file);
      else
         RARCH_LOG("[Autoconf] Failed saving profile to \"%s\".\n", autoconf_file);
   }
   else
      RARCH_ERR("[Autoconf] Not saving invalid profile for device \"%s\".\n", device_name);

   if (conf)
      config_file_free(conf);

   return ret;
}

/* config_path_strip_trailing_slash:
 *
 * Removes a single trailing path separator from a directory value, so
 * that directory paths are serialised consistently in the config file
 * (e.g. ".../assets/" is written as ".../assets").
 *
 * Intentionally left untouched:
 *   - root paths ("/")                    -> length < 2
 *   - drive roots and the content marker  -> preceding char is ':'
 *                                            ("C:\", "C:/", ":/")
 *   - empty strings, "default" and file
 *     paths                               -> never end in a separator
 *
 * This only affects serialisation: fill_pathname_join() and friends
 * ignore a trailing separator on their directory operand, so runtime
 * path construction is unaffected either way. */
static size_t config_path_trimmed_len(const char *s)
{
   size_t len;
   if (!s || !*s)
      return 0;
   len = strlen(s);
   if (     len >= 2
         && PATH_CHAR_IS_SLASH(s[len - 1])
         && s[len - 2] != ':')
      return len - 1;
   return len;
}

static void config_path_strip_trailing_slash(char *s)
{
   size_t len = config_path_trimmed_len(s);
   if (s && s[len])
      s[len] = '\0';
}

static void config_save_cheat_user_path(config_file_t *conf,
      const settings_t *settings)
{
   /* config_load_cheat_user_path() reads a missing key as never saved */
   if (     *g_defaults.dirs[DEFAULT_DIR_CHEATS_USER]
         && !config_get_entry(conf, "cheat_user_path"))
      config_set_path(conf, "cheat_user_path",
            settings->paths.path_cheat_user);
}

/**
 * config_get_credentials_path:
 *
 * Builds the path to the credentials config file.
 * Uses the same directory as the main config file.
 *
 * Returns: length of the string written to @s.
 **/
static size_t config_get_credentials_path(char *s, size_t len)
{
   char config_directory[DIR_MAX_LENGTH];
   const char *config_path =
#ifdef __PS3__
      g_defaults.path_config;
#else
      path_get(RARCH_PATH_CONFIG);
#endif
   config_directory[0] = '\0';

   if (!config_path || !*config_path)
   {
      s[0] = '\0';
      return 0;
   }

   fill_pathname_basedir(config_directory,
         config_path,
         sizeof(config_directory));

   return fill_pathname_join_special(s, config_directory,
         "retroarch-keychain.cfg", len);
}

/**
 * config_save_credentials:
 * @main_conf           : loaded retroarch.cfg, source for secrets the
 *                        current build has no setting for
 * @array_settings      : string settings table (from populate_settings_array)
 * @array_settings_size : number of entries in @array_settings
 * @path_settings       : path settings table (from populate_settings_path)
 * @path_settings_size  : number of entries in @path_settings
 *
 * Writes only sensitive settings (passwords, tokens, keys)
 * to a separate retroarch-keychain.cfg file. The tables are the ones
 * config_save_file() has already built, so nothing is
 * re-populated here.
 *
 * Returns: true (1) on success, otherwise returns false (0).
 **/
static bool config_save_credentials(
      config_file_t *main_conf,
      const struct config_array_setting *array_settings,
      int array_settings_size,
      const struct config_path_setting *path_settings,
      int path_settings_size)
{
   unsigned i;
   bool ret                                          = false;
   bool unread                                       = false;
   char credentials_path[PATH_MAX_LENGTH];
   config_file_t                   *conf             = NULL;

   credentials_path[0] = '\0';
   config_get_credentials_path(credentials_path, sizeof(credentials_path));

   if (string_is_empty(credentials_path))
      return false;

   conf = config_file_new_present(credentials_path, &unread);
   if (!conf && !unread)
      conf = config_file_new_alloc();
   if (!conf)
      return false;

#ifdef HAVE_KEYCHAIN
   config_keychain_carried  = 0;
   config_keychain_withheld = 0;
   if (config_keychain_init())
      config_set_int(conf, "keychain_version", 1);
   else if (keychain_is_locked())
      RARCH_WARN("[Config] Keychain is locked: enter its passphrase under "
            "Settings > User to open the saved credentials.\n");
   else
      RARCH_WARN("[Config] Keychain key file unavailable, "
            "credentials are written in the clear.\n");
#endif

   if (array_settings && (array_settings_size > 0))
   {
      for (i = 0; i < (unsigned)array_settings_size; i++)
      {
         if (!(array_settings[i].flags & CFG_BOOL_FLG_SENSITIVE))
            continue;
         config_keychain_set(conf,
               array_settings[i].ident,
               array_settings[i].ptr, true);
      }
   }

   if (path_settings && (path_settings_size > 0))
   {
      for (i = 0; i < (unsigned)path_settings_size; i++)
      {
         if (!(path_settings[i].flags & CFG_BOOL_FLG_SENSITIVE))
            continue;
         config_keychain_set(conf,
               path_settings[i].ident,
               path_settings[i].ptr, true);
      }
   }

   /* Secrets for features compiled out of this build have no
    * settings entry above; carry them over from retroarch.cfg
    * as-is so they are not lost when it is stripped. Anything
    * already sealed in the keychain file (opened or not) is kept
    * sealed; only plaintext still in retroarch.cfg gets sealed on
    * its way over. */
   if (main_conf)
   {
      for (i = 0; i < ARRAY_SIZE(config_sensitive_keys); i++)
      {
         const struct config_entry_list *entry;
         const char *key = config_sensitive_keys[i];
         if (config_get_entry(conf, key))
            continue;
         entry = config_get_entry(main_conf, key);
         if (entry && entry->value)
            config_keychain_set(conf, key, entry->value, false);
      }
   }

   ret = config_file_write_synced(conf, credentials_path, true);
   config_file_free(conf);

#ifdef HAVE_KEYCHAIN
   /* Load-time logging is not up yet for the first config, so this
    * is where the user hears about it. */
   if (ret && config_keychain_carried)
      RARCH_WARN("[Config] %u credential(s) in \"%s\" were sealed on "
            "another machine or install, could not be opened here and "
            "were kept as they are.\n",
            config_keychain_carried, credentials_path);
   if (ret && config_keychain_withheld)
      RARCH_WARN("[Config] %u credential(s) set while the keychain was "
            "locked were not saved; unlock it and set them again.\n",
            config_keychain_withheld);
#endif

   if (ret)
   {
      /* Sealed or not, make the file owner-only. Not fatal on
       * failure (e.g. FAT/exFAT media), the write itself succeeded. */
      if (!path_set_private(credentials_path))
         RARCH_WARN("[Config] Could not restrict permissions on \"%s\".\n",
               credentials_path);
      RARCH_LOG("[Config] Saved credentials to \"%s\".\n", credentials_path);
   }
   else
      RARCH_ERR("[Config] Failed to save credentials to \"%s\".\n", credentials_path);

   return ret;
}

/**
 * config_save_file:
 * @path            : Path that shall be written to.
 *
 * Writes a config file to disk.
 *
 * Returns: true (1) on success, otherwise returns false (0).
 **/
#ifdef HAVE_KEYCHAIN
/**
 * config_keychain_reapply:
 *
 * After the keychain is unlocked, opens the credentials that were
 * sealed on another machine and puts them into the running settings,
 * so accounts work without a restart. Settings the credentials file
 * does not hold are left as they are.
 *
 * Returns: number of credentials put back.
 **/
unsigned config_keychain_reapply(void)
{
   char credentials_path[PATH_MAX_LENGTH];
   settings_t                  *settings = config_st;
   config_file_t               *conf;
   struct config_array_setting *arrays;
   struct config_path_setting  *paths;
   int      arrays_size = 0;
   int      paths_size  = 0;
   int      i;
   unsigned applied     = 0;

   if (!keychain_is_ready())
      return 0;
   credentials_path[0] = '\0';
   config_get_credentials_path(credentials_path, sizeof(credentials_path));
   if (string_is_empty(credentials_path)
         || !(conf = config_file_new_from_path_to_string(credentials_path)))
      return 0;
   config_keychain_open_entries(conf);

   if ((arrays = populate_settings_array(settings, &arrays_size)))
   {
      for (i = 0; i < arrays_size; i++)
         if ((arrays[i].flags & CFG_BOOL_FLG_SENSITIVE)
               && config_get_array(conf, arrays[i].ident,
                     arrays[i].ptr, arrays[i].array_len))
            applied++;
      free(arrays);
   }
   if ((paths = populate_settings_path(settings, &paths_size)))
   {
      for (i = 0; i < paths_size; i++)
      {
         if ((paths[i].flags & CFG_BOOL_FLG_SENSITIVE)
               && config_get_path(conf, paths[i].ident,
                     paths[i].ptr, paths[i].path_len))
            applied++;
      }
      free(paths);
   }
   config_file_free(conf);
   return applied;
}
#endif

bool config_save_file(const char *path)
{
   /* Credential saving needs both string tables at once. The later
    * numeric passes each reuse the same storage. */
   union config_save_rows
   {
      struct
      {
         struct config_array_setting arrays[SETTINGS_ARRAY_COUNT_MAX];
         struct config_path_setting paths[SETTINGS_PATH_COUNT_MAX];
      } strings;
      union config_setting_rows numbers;
   } *rows;
   float msg_color;
   unsigned i                                        = 0;
   bool ret                                          = false;
   bool minimal                                      = false;
   bool credentials_saved                            = false;
   settings_t                     *defaults          = NULL;
   struct config_bool_setting     *bool_settings     = NULL;
   struct config_int_setting     *int_settings       = NULL;
   struct config_uint_setting     *uint_settings     = NULL;
   struct config_size_setting     *size_settings     = NULL;
   struct config_float_setting     *float_settings   = NULL;
   struct config_array_setting     *array_settings   = NULL;
   struct config_path_setting     *path_settings     = NULL;
   uint32_t flags                                    = runloop_get_flags();
   config_file_t                              *conf  = NULL;
   settings_t                              *settings = config_st;
   int bool_settings_size                            = SETTINGS_BOOL_COUNT_MAX;
   int float_settings_size                           = SETTINGS_FLOAT_COUNT_MAX;
   int int_settings_size                             = SETTINGS_INT_COUNT_MAX;
   int uint_settings_size                            = SETTINGS_UINT_COUNT_MAX;
   int size_settings_size                            = SETTINGS_SIZE_COUNT_MAX;
   int array_settings_size                           = SETTINGS_ARRAY_COUNT_MAX;
   int path_settings_size                            = SETTINGS_PATH_COUNT_MAX;

   if (config_unread && path && string_is_equal(path, config_unread))
   {
      RARCH_ERR("[Config] \"%s\" could not be read when it was loaded, and is left as it is.\n",
            path);
      return false;
   }

   if (!(conf = config_file_new_from_path_to_string(path)))
      conf = config_file_new_alloc();

   if (!conf || (flags & RUNLOOP_FLAG_OVERRIDES_ACTIVE))
   {
      if (conf)
         config_file_free(conf);
      return false;
   }

   conf->flags |= CONF_FILE_FLG_POOL_STRINGS;

   /* Check if we should save minimal config (only changed values) */
   minimal         = settings->bools.config_save_minimal;

   rows = (union config_save_rows*)malloc(sizeof(*rows));
   if (!rows)
   {
      config_file_free(conf);
      return false;
   }

   config_media_shortcuts_save(conf, settings);

   /* Each full bind writes a key, button, axis and mouse button.
    * Use the potential binding count to estimate the map size before
    * inserting the other settings. Only the first player has hotkeys. */
   if (!minimal)
      config_file_reserve(conf, 4 * (MAX_USERS * RARCH_FIRST_META_KEY
            + RARCH_BIND_LIST_END - RARCH_FIRST_META_KEY));

   /* If minimal mode, create a defaults struct and populate it */
   if (minimal)
   {
      /* Allocate fresh settings struct for defaults */
      defaults = (settings_t*)calloc(1, sizeof(settings_t));
      if (!defaults)
      {
         /* Failed to allocate, fall back to non-minimal mode */
         minimal = false;
      }
      else
      {
         /* Populate the local defaults struct directly: config_st
          * stays what every other thread's config_get_ptr() returns,
          * and no frontend state is reset for it (see
          * config_set_defaults()). Nothing of the binds, their labels
          * or the controllers' profiles is copied aside and put back:
          * a bind's default is asked for where it is compared. A row's
          * default is read in place, at the row's offset in defaults;
          * a row whose storage is frontend state is compared with its
          * own default. */
         config_set_defaults_with_rows(defaults, &rows->numbers);
      }
   }

   /* The string tables overwrite the numeric defaults workspace. */
   memset(&rows->strings, 0, sizeof(rows->strings));
   array_settings = populate_settings_array_into(settings,
         &array_settings_size, rows->strings.arrays);
   path_settings = populate_settings_path_into(settings,
         &path_settings_size, rows->strings.paths);

   /* Save credentials to a separate file, unless those in it were not
    * read: then it keeps them, and they are not in this one either.
    * Only strip sensitive fields from retroarch.cfg
    * when retroarch-keychain.cfg was written successfully. */
   credentials_saved = config_credentials_unread || config_save_credentials(conf,
         array_settings, array_settings_size,
         path_settings,  path_settings_size);
   if (credentials_saved)
   {
      /* Strip by key name, not by settings table, so entries
       * belonging to features this build lacks go too. */
      for (i = 0; i < ARRAY_SIZE(config_sensitive_keys); i++)
         config_unset(conf, config_sensitive_keys[i]);
   }
   else
      RARCH_WARN("[Config] Credentials save failed, "
            "keeping sensitive fields in main config.\n");

   /* Path settings */
   if (path_settings && (path_settings_size > 0))
   {
      for (i = 0; i < (unsigned)path_settings_size; i++)
      {
         char value_buf[PATH_MAX_LENGTH];
         size_t value_len;
         size_t default_len        = 0;
         const char *value         = config_dir_away_value(
               path_settings[i].ident, path_settings[i].ptr);
         const char *default_value = (const char*)config_row_twin(
               settings, defaults, path_settings[i].ptr);

         if (minimal && !default_value)
            default_value = "";

         /* Sensitive settings live in retroarch-keychain.cfg and
          * were already stripped from conf by key name. */
         if (   credentials_saved
             && (path_settings[i].flags & CFG_BOOL_FLG_SENSITIVE))
            continue;

         if (path_settings[i].flags & CFG_BOOL_FLG_DEF_ENABLE)
         {
            if (!value || !*value)
               value = "default";
            if (minimal && (!default_value || !*default_value))
               default_value = "default";
         }

         /* Normalise a trailing separator out of directory values so
          * saved paths are consistent. File paths and the "" / "default"
          * sentinels never end in a separator, so they pass through
          * unchanged; both the written value and the default used for
          * the minimal-mode comparison are normalised so the dedup
          * stays correct. Both are compared in place, and the value
          * is copied only when it has a separator to lose. */
         value_len = config_path_trimmed_len(value);
         if (minimal)
            default_len = config_path_trimmed_len(default_value);

         /* In minimal mode, only save if value differs from default */
         if (   !minimal
             || value_len != default_len
             || memcmp(value, default_value, value_len))
         {
            if (value[value_len])
            {
               strlcpy(value_buf, value, value_len < sizeof(value_buf)
                     ? value_len + 1 : sizeof(value_buf));
               value = value_buf;
            }
            config_set_path(conf, path_settings[i].ident, value);
         }
         else
            /* Remove key if it matches default */
            config_unset(conf, path_settings[i].ident);
      }
   }
   config_save_cheat_user_path(conf, settings);

#ifdef HAVE_MENU
   /* xmb_font */
   {
      const char *xmb_font_value = *settings->paths.path_menu_xmb_font
         ? settings->paths.path_menu_xmb_font : "";
      const char *xmb_font_default = (minimal && defaults)
         ? ( *defaults->paths.path_menu_xmb_font
            ? defaults->paths.path_menu_xmb_font : "")
         : "";

      if (   !minimal
          || !string_is_equal(xmb_font_value, xmb_font_default))
      {
         config_set_path(conf, "xmb_font", xmb_font_value);
      }
      else
      {
         config_unset(conf, "xmb_font");
      }
   }

   /* ozone_font */
   {
      const char *ozone_font_value =
          *settings->paths.path_menu_ozone_font
         ? settings->paths.path_menu_ozone_font : "";
      const char *ozone_font_default = (minimal && defaults)
         ? ( *defaults->paths.path_menu_ozone_font
            ? defaults->paths.path_menu_ozone_font : "")
         : "";

      if (   !minimal
          || !string_is_equal(ozone_font_value, ozone_font_default))
      {
         config_set_path(conf, "ozone_font", ozone_font_value);
      }
      else
      {
         config_unset(conf, "ozone_font");
      }
   }
#endif

   /* String settings  */
   if (array_settings && (array_settings_size > 0))
   {
      for (i = 0; i < (unsigned)array_settings_size; i++)
      {
         /* Sensitive settings live in retroarch-keychain.cfg and
          * were already stripped from conf by key name. */
         if (   credentials_saved
             && (array_settings[i].flags & CFG_BOOL_FLG_SENSITIVE))
            continue;
         if (   !array_settings[i].override
             || !retroarch_override_setting_is_set(array_settings[i].override, NULL))
         {
            const char *def = (const char*)config_row_twin(
                  settings, defaults, array_settings[i].ptr);
            /* In minimal mode, only save if value differs from default */
            if (   !minimal
                || !def
                || !string_is_equal(array_settings[i].ptr, def))
            {
               config_set_string(conf,
                     array_settings[i].ident,
                     array_settings[i].ptr);
            }
            else
            {
               /* Remove key if it matches default */
               config_unset(conf, array_settings[i].ident);
            }
         }
      }
   }

   /* Float settings  */
   memset(rows->numbers.floats, 0, sizeof(rows->numbers.floats));
   float_settings = populate_settings_float_into(settings,
         &float_settings_size, rows->numbers.floats);
   if (float_settings && (float_settings_size > 0))
   {
      for (i = 0; i < (unsigned)float_settings_size; i++)
      {
         if (   !float_settings[i].override
             || !retroarch_override_setting_is_set(float_settings[i].override, NULL))
         {
            const float *def = (const float*)config_row_twin(
                  settings, defaults, float_settings[i].ptr);
            /* In minimal mode, only save if value differs from default */
            if (   !minimal
                || !def
                || *float_settings[i].ptr != *def)
            {
               config_set_float(conf,
                     float_settings[i].ident,
                     *float_settings[i].ptr);
            }
            else
            {
               /* Remove key if it matches default */
               config_unset(conf, float_settings[i].ident);
            }
         }
      }
   }

   /* Integer settings */
   memset(rows->numbers.ints, 0, sizeof(rows->numbers.ints));
   int_settings = populate_settings_int_into(settings,
         &int_settings_size, rows->numbers.ints);
   if (int_settings && (int_settings_size > 0))
   {
      for (i = 0; i < (unsigned)int_settings_size; i++)
      {
         if (   !int_settings[i].override
             || !retroarch_override_setting_is_set(int_settings[i].override, NULL))
         {
            const int *def = (const int*)config_row_twin(
                  settings, defaults, int_settings[i].ptr);
            /* In minimal mode, only save if value differs from default */
            if (   !minimal
                || !def
                || cfg_int_get(&int_settings[i])
                      != cfg_int_at(&int_settings[i], def))
            {
               config_set_int(conf,
                     int_settings[i].ident,
                     cfg_int_get(&int_settings[i]));
            }
            else
            {
               /* Remove key if it matches default */
               config_unset(conf, int_settings[i].ident);
            }
         }
      }
   }

   memset(rows->numbers.uints, 0, sizeof(rows->numbers.uints));
   uint_settings = populate_settings_uint_into(settings,
         &uint_settings_size, rows->numbers.uints);
   if (uint_settings && (uint_settings_size > 0))
   {
      for (i = 0; i < (unsigned)uint_settings_size; i++)
      {
         if (   !uint_settings[i].override
             || !retroarch_override_setting_is_set(uint_settings[i].override, NULL))
         {
            unsigned default_val = 0;
            bool has_default     = false;
            unsigned val         = cfg_uint_get(&uint_settings[i]);

            if (uint_settings[i].ptr == msg_hash_get_uint(MSG_HASH_USER_LANGUAGE))
               val = *msg_hash_get_uint(MSG_HASH_USER_LANGUAGE_CHOSEN);

            if (minimal)
            {
               const unsigned *def = (const unsigned*)config_row_twin(
                     settings, defaults, uint_settings[i].ptr);
               if (def)
               {
                  default_val = cfg_uint_at(&uint_settings[i], def);
                  has_default = true;
               }
               else if (uint_settings[i].flags & CFG_BOOL_FLG_DEF_ENABLE)
               {
                  default_val = uint_settings[i].def;
                  has_default = true;
               }
            }

            /* In minimal mode, only save if value differs from default */
            if (   !minimal
                || !has_default
                || val != default_val)
            {
               config_set_int(conf,
                     uint_settings[i].ident,
                     val);
            }
            else
            {
               /* Remove key if it matches default */
               config_unset(conf, uint_settings[i].ident);
            }
         }
      }
   }

   memset(rows->numbers.sizes, 0, sizeof(rows->numbers.sizes));
   size_settings = populate_settings_size_into(settings,
         &size_settings_size, rows->numbers.sizes);
   if (size_settings && (size_settings_size > 0))
   {
      for (i = 0; i < (unsigned)size_settings_size; i++)
      {
         if (   !size_settings[i].override
             || !retroarch_override_setting_is_set(size_settings[i].override, NULL))
         {
            const size_t *def = (const size_t*)config_row_twin(
                  settings, defaults, size_settings[i].ptr);
            /* In minimal mode, only save if value differs from default */
            if (   !minimal
                || !def
                || *size_settings[i].ptr != *def)
            {
               config_set_int(conf,
                     size_settings[i].ident,
                     (int)*size_settings[i].ptr);
            }
            else
            {
               /* Remove key if it matches default */
               config_unset(conf, size_settings[i].ident);
            }
         }
      }
   }

   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      char cfg[64];
#ifdef HAVE_VIDEO_WINDOWS
      size_t len = CONFIG_SCREEN_KEY(cfg, i, "window_");

      /* Migrated or retired on load; a mode left in the file would
       * hide the screen again */
      strlcpy_lit(cfg + len, "mode", sizeof(cfg) - len);
      config_unset(conf, cfg);
      strlcpy_lit(cfg + len, "monitor", sizeof(cfg) - len);
      config_unset(conf, cfg);

      strlcpy_lit(cfg + len, "x", sizeof(cfg) - len);
      if (   !minimal
          || VIDEO_POS_X(settings->uints.video_screen_window_pos[i]) != VIDEO_POS_X(defaults->uints.video_screen_window_pos[i]))
         config_set_int(conf, cfg, VIDEO_POS_X(settings->uints.video_screen_window_pos[i]));
      else
         config_unset(conf, cfg);

      strlcpy_lit(cfg + len, "y", sizeof(cfg) - len);
      if (   !minimal
          || VIDEO_POS_Y(settings->uints.video_screen_window_pos[i]) != VIDEO_POS_Y(defaults->uints.video_screen_window_pos[i]))
         config_set_int(conf, cfg, VIDEO_POS_Y(settings->uints.video_screen_window_pos[i]));
      else
         config_unset(conf, cfg);

      strlcpy_lit(cfg + len, "width", sizeof(cfg) - len);
      if (   !minimal
          || VIDEO_SCALE_W(settings->uints.video_screen_window_dims[i]) != VIDEO_SCALE_W(defaults->uints.video_screen_window_dims[i]))
         config_set_int(conf, cfg, VIDEO_SCALE_W(settings->uints.video_screen_window_dims[i]));
      else
         config_unset(conf, cfg);

      strlcpy_lit(cfg + len, "height", sizeof(cfg) - len);
      if (   !minimal
          || VIDEO_SCALE_H(settings->uints.video_screen_window_dims[i]) != VIDEO_SCALE_H(defaults->uints.video_screen_window_dims[i]))
         config_set_int(conf, cfg, VIDEO_SCALE_H(settings->uints.video_screen_window_dims[i]));
      else
         config_unset(conf, cfg);

      strlcpy_lit(cfg + len, "pos_set", sizeof(cfg) - len);
      if (   !minimal
          || settings->bools.video_screen_window_pos_set[i] != defaults->bools.video_screen_window_pos_set[i])
         config_set_string(conf, cfg, settings->bools.video_screen_window_pos_set[i] ? "true" : "false");
      else
         config_unset(conf, cfg);

      strlcpy_lit(cfg + len, "fullscreen", sizeof(cfg) - len);
      if (   !minimal
          || settings->bools.video_screen_window_fullscreen[i] != defaults->bools.video_screen_window_fullscreen[i])
         config_set_string(conf, cfg, settings->bools.video_screen_window_fullscreen[i] ? "true" : "false");
      else
         config_unset(conf, cfg);
#endif

      CONFIG_SCREEN_KEY(cfg, i, "display");
      if (   !minimal
          || !string_is_equal(settings->arrays.video_screen_display[i],
                defaults->arrays.video_screen_display[i]))
         config_set_string(conf, cfg, settings->arrays.video_screen_display[i]);
      else
         config_unset(conf, cfg);
      config_set_video_screen_inset(conf, i, VIDEO_SCREEN_PREF_CORNER,
            settings->uints.video_screen_corner[i]);
      config_set_video_screen_inset(conf, i, VIDEO_SCREEN_PREF_SIZE,
            settings->uints.video_screen_size[i]);
      config_set_video_screen_inset(conf, i, VIDEO_SCREEN_PREF_OPACITY,
            settings->uints.video_screen_opacity[i]);
   }
#ifdef HAVE_VIDEO_WINDOWS
   if (   !minimal
       || !string_is_equal(settings->arrays.video_menu_display,
             defaults->arrays.video_menu_display))
      config_set_string(conf, "video_menu_display",
            settings->arrays.video_menu_display);
   else
      config_unset(conf, "video_menu_display");

   /* Each slot at its own index, minimal or not; one left all Default
    * is free */
   for (i = 0; i < VIDEO_HDR_DISPLAYS_MAX; i++)
   {
      char cfg[64];
      unsigned mode = settings->uints.video_hdr_display_mode[i];
      float paper   = settings->floats.video_hdr_display_paper_white_nits[i];
      float menu    = settings->floats.video_hdr_display_menu_nits[i];
      bool used     = settings->arrays.video_hdr_display_name[i][0]
            && (   mode  != VIDEO_HDR_DISPLAY_MODE_DEFAULT
                || paper != 0.0f
                || menu  != 0.0f);
      size_t len    = snprintf(cfg, sizeof(cfg), "video_hdr_display%u_", i + 1);

      strlcpy_lit(cfg + len, "name", sizeof(cfg) - len);
      if (used)
         config_set_string(conf, cfg, settings->arrays.video_hdr_display_name[i]);
      else
         config_unset(conf, cfg);

      strlcpy_lit(cfg + len, "mode", sizeof(cfg) - len);
      if (used && mode != VIDEO_HDR_DISPLAY_MODE_DEFAULT)
         config_set_uint(conf, cfg,
               mode == VIDEO_HDR_DISPLAY_MODE_OFF ? 0 : mode);
      else
         config_unset(conf, cfg);

      strlcpy_lit(cfg + len, "paper_white_nits", sizeof(cfg) - len);
      if (used && paper != 0.0f)
         config_set_float(conf, cfg, paper);
      else
         config_unset(conf, cfg);

      strlcpy_lit(cfg + len, "menu_nits", sizeof(cfg) - len);
      if (used && menu != 0.0f)
         config_set_float(conf, cfg, menu);
      else
         config_unset(conf, cfg);
   }
   if (   !minimal
       || !string_is_equal(settings->arrays.video_hdr_main_display,
             defaults->arrays.video_hdr_main_display))
      config_set_string(conf, "video_hdr_main_display",
            settings->arrays.video_hdr_main_display);
   else
      config_unset(conf, "video_hdr_main_display");
#endif

   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      char cfg[64];
      size_t len = CONFIG_SCREEN_KEY(cfg, i, "xr_");

      strlcpy_lit(cfg + len, "x", sizeof(cfg) - len);
      if (   !minimal
          || settings->floats.video_screen_xr_x[i] != defaults->floats.video_screen_xr_x[i])
         config_set_float(conf, cfg, settings->floats.video_screen_xr_x[i]);
      else
         config_unset(conf, cfg);

      strlcpy_lit(cfg + len, "y", sizeof(cfg) - len);
      if (   !minimal
          || settings->floats.video_screen_xr_y[i] != defaults->floats.video_screen_xr_y[i])
         config_set_float(conf, cfg, settings->floats.video_screen_xr_y[i]);
      else
         config_unset(conf, cfg);

      strlcpy_lit(cfg + len, "z", sizeof(cfg) - len);
      if (   !minimal
          || settings->floats.video_screen_xr_z[i] != defaults->floats.video_screen_xr_z[i])
         config_set_float(conf, cfg, settings->floats.video_screen_xr_z[i]);
      else
         config_unset(conf, cfg);

      strlcpy_lit(cfg + len, "yaw", sizeof(cfg) - len);
      if (   !minimal
          || settings->floats.video_screen_xr_yaw[i] != defaults->floats.video_screen_xr_yaw[i])
         config_set_float(conf, cfg, settings->floats.video_screen_xr_yaw[i]);
      else
         config_unset(conf, cfg);

      strlcpy_lit(cfg + len, "pitch", sizeof(cfg) - len);
      if (   !minimal
          || settings->floats.video_screen_xr_pitch[i] != defaults->floats.video_screen_xr_pitch[i])
         config_set_float(conf, cfg, settings->floats.video_screen_xr_pitch[i]);
      else
         config_unset(conf, cfg);

      strlcpy_lit(cfg + len, "roll", sizeof(cfg) - len);
      if (   !minimal
          || settings->floats.video_screen_xr_roll[i] != defaults->floats.video_screen_xr_roll[i])
         config_set_float(conf, cfg, settings->floats.video_screen_xr_roll[i]);
      else
         config_unset(conf, cfg);

      strlcpy_lit(cfg + len, "scale", sizeof(cfg) - len);
      if (   !minimal
          || settings->floats.video_screen_xr_scale[i] != defaults->floats.video_screen_xr_scale[i])
         config_set_float(conf, cfg, settings->floats.video_screen_xr_scale[i]);
      else
         config_unset(conf, cfg);

      strlcpy_lit(cfg + len, "visible", sizeof(cfg) - len);
      if (   !minimal
          || settings->bools.video_screen_xr_visible[i] != defaults->bools.video_screen_xr_visible[i])
         config_set_string(conf, cfg,
               settings->bools.video_screen_xr_visible[i] ? "true" : "false");
      else
         config_unset(conf, cfg);
   }

   if (   !minimal
       || settings->floats.video_openxr_menu_xr_x != defaults->floats.video_openxr_menu_xr_x)
      config_set_float(conf, "video_openxr_menu_xr_x", settings->floats.video_openxr_menu_xr_x);
   else
      config_unset(conf, "video_openxr_menu_xr_x");
   if (   !minimal
       || settings->floats.video_openxr_menu_xr_y != defaults->floats.video_openxr_menu_xr_y)
      config_set_float(conf, "video_openxr_menu_xr_y", settings->floats.video_openxr_menu_xr_y);
   else
      config_unset(conf, "video_openxr_menu_xr_y");
   if (   !minimal
       || settings->floats.video_openxr_menu_xr_z != defaults->floats.video_openxr_menu_xr_z)
      config_set_float(conf, "video_openxr_menu_xr_z", settings->floats.video_openxr_menu_xr_z);
   else
      config_unset(conf, "video_openxr_menu_xr_z");
   if (   !minimal
       || settings->floats.video_openxr_menu_xr_yaw != defaults->floats.video_openxr_menu_xr_yaw)
      config_set_float(conf, "video_openxr_menu_xr_yaw", settings->floats.video_openxr_menu_xr_yaw);
   else
      config_unset(conf, "video_openxr_menu_xr_yaw");
   if (   !minimal
       || settings->floats.video_openxr_menu_xr_pitch != defaults->floats.video_openxr_menu_xr_pitch)
      config_set_float(conf, "video_openxr_menu_xr_pitch", settings->floats.video_openxr_menu_xr_pitch);
   else
      config_unset(conf, "video_openxr_menu_xr_pitch");
   if (   !minimal
       || settings->floats.video_openxr_menu_xr_roll != defaults->floats.video_openxr_menu_xr_roll)
      config_set_float(conf, "video_openxr_menu_xr_roll", settings->floats.video_openxr_menu_xr_roll);
   else
      config_unset(conf, "video_openxr_menu_xr_roll");
   if (   !minimal
       || settings->floats.video_openxr_menu_xr_scale != defaults->floats.video_openxr_menu_xr_scale)
      config_set_float(conf, "video_openxr_menu_xr_scale", settings->floats.video_openxr_menu_xr_scale);
   else
      config_unset(conf, "video_openxr_menu_xr_scale");
   if (   !minimal
       || settings->bools.video_openxr_menu_placed != defaults->bools.video_openxr_menu_placed)
      config_set_string(conf, "video_openxr_menu_placed",
            settings->bools.video_openxr_menu_placed ? "true" : "false");
   else
      config_unset(conf, "video_openxr_menu_placed");

   for (i = 0; i < MAX_USERS; i++)
   {
      size_t _len;
      char cfg[64];
      char formatted_number[4];
      formatted_number[0] = '\0';

      snprintf(formatted_number, sizeof(formatted_number), "%u", i + 1);

      /* Written for years, and never read */
      _len = strlcpy_lit(cfg, "input_device_p",     sizeof(cfg));
      strlcpy(cfg + _len, formatted_number,     sizeof(cfg) - _len);
      config_unset(conf, cfg);

      _len  = strlcpy_lit(cfg, "input_player",          sizeof(cfg));
      _len += strlcpy(cfg + _len, formatted_number, sizeof(cfg) - _len);

      strlcpy_lit(cfg + _len, "_mouse_index",       sizeof(cfg) - _len);
      if (   !minimal
          || settings->uints.input_mouse_index[i] != defaults->uints.input_mouse_index[i])
         config_set_int(conf, cfg, settings->uints.input_mouse_index[i]);
      else
         config_unset(conf, cfg);

      strlcpy_lit(cfg + _len, "_keyboard_index",    sizeof(cfg) - _len);
      if (   !minimal
          || settings->uints.input_keyboard_index[i] != defaults->uints.input_keyboard_index[i])
         config_set_int(conf, cfg, settings->uints.input_keyboard_index[i]);
      else
         config_unset(conf, cfg);

#define PLAYER_SAVE(field, tag, label, def, fmt, low, high, step) \
      strlcpy_lit(cfg + _len, "_" #field, sizeof(cfg) - _len); \
      if (settings->floats.input_player_##field[i] != settings->floats.input_##field) \
         config_set_float(conf, cfg, settings->floats.input_player_##field[i]); \
      else \
         config_unset(conf, cfg);
      PLAYER_ANALOG_FLOATS(PLAYER_SAVE)
#undef PLAYER_SAVE
      strlcpy_lit(cfg + _len, "_trigger_full_range", sizeof(cfg) - _len);
      if (settings->bools.input_player_trigger_full_range[i] != settings->bools.input_trigger_full_range)
         config_set_string(conf, cfg, settings->bools.input_player_trigger_full_range[i] ? "true" : "false");
      else
         config_unset(conf, cfg);

      strlcpy_lit(cfg + _len, "_aim_stick",         sizeof(cfg) - _len);
      if (   !minimal
          || settings->uints.input_aim_stick[i] != defaults->uints.input_aim_stick[i])
         config_set_int(conf, cfg, settings->uints.input_aim_stick[i]);
      else
         config_unset(conf, cfg);

      strlcpy_lit(cfg + _len, "_touchpad",          sizeof(cfg) - _len);
      if (   !minimal
          || settings->uints.input_touchpad[i] != defaults->uints.input_touchpad[i])
         config_set_int(conf, cfg, settings->uints.input_touchpad[i]);
      else
         config_unset(conf, cfg);

      strlcpy_lit(cfg + _len, "_touchpad_left",     sizeof(cfg) - _len);
      if (   !minimal
          || settings->uints.input_touchpad_left[i] != defaults->uints.input_touchpad_left[i])
         config_set_int(conf, cfg, settings->uints.input_touchpad_left[i]);
      else
         config_unset(conf, cfg);

      strlcpy_lit(cfg + _len, "_touchpad_right",    sizeof(cfg) - _len);
      if (   !minimal
          || settings->uints.input_touchpad_right[i] != defaults->uints.input_touchpad_right[i])
         config_set_int(conf, cfg, settings->uints.input_touchpad_right[i]);
      else
         config_unset(conf, cfg);

      /* What the user configured, which is not what the setting holds
       * while a driver restart has put controllers back on their
       * ports. */
      strlcpy_lit(cfg + _len, "_joypad_index",      sizeof(cfg) - _len);
      if (   !minimal
          || input_config_get_saved_joypad_index(i) != defaults->uints.input_joypad_index[i])
         config_set_int(conf, cfg, input_config_get_saved_joypad_index(i));
      else
         config_unset(conf, cfg);

      strlcpy_lit(cfg + _len, "_analog_dpad_mode",  sizeof(cfg) - _len);
      if (   !minimal
          || settings->uints.input_analog_dpad_mode[i] != defaults->uints.input_analog_dpad_mode[i])
         config_set_int(conf, cfg, settings->uints.input_analog_dpad_mode[i]);
      else
         config_unset(conf, cfg);

      strlcpy_lit(cfg + _len, "_device_reservation_type",  sizeof(cfg) - _len);
      if (   !minimal
          || settings->uints.input_device_reservation_type[i] != defaults->uints.input_device_reservation_type[i])
         config_set_int(conf, cfg, settings->uints.input_device_reservation_type[i]);
      else
         config_unset(conf, cfg);
   }

   /* Boolean settings */
   memset(rows->numbers.bools, 0, sizeof(rows->numbers.bools));
   bool_settings = populate_settings_bool_into(settings,
         &bool_settings_size, rows->numbers.bools);
   if (bool_settings && (bool_settings_size > 0))
   {
      for (i = 0; i < (unsigned)bool_settings_size; i++)
      {
         if (   !bool_settings[i].override
             || !retroarch_override_setting_is_set(bool_settings[i].override, NULL))
         {
            /* In minimal mode, only save if value differs from default */
            const bool *def = (const bool*)config_row_twin(
                  settings, defaults, bool_settings[i].ptr);
            if (   !minimal
                || *bool_settings[i].ptr != (def ? *def : bool_settings[i].def))
            {
               config_set_string(conf, bool_settings[i].ident,
                     *bool_settings[i].ptr
                     ? "true" : "false");
            }
            else
            {
               /* Remove key if it matches default */
               config_unset(conf, bool_settings[i].ident);
            }
         }
      }
   }

   free(rows);

#ifdef HAVE_NETWORKGAMEPAD
   {
      char tmp[64];
      size_t _len = strlcpy_lit(tmp, "network_remote_enable_user_p", sizeof(tmp));
      for (i = 0; i < MAX_USERS; i++)
      {
         snprintf(tmp + _len, sizeof(tmp) - _len, "%u", i + 1);
         if (   !minimal
             || settings->bools.network_remote_enable_user[i] != defaults->bools.network_remote_enable_user[i])
         {
            config_set_string(conf, tmp,
                  settings->bools.network_remote_enable_user[i]
                  ? "true" : "false");
         }
         else
         {
            config_unset(conf, tmp);
         }
      }
   }
#endif

#ifdef HAVE_MENU
   /* menu_show_start_screen is force-written in minimal mode because the SETTING_BOOL
    * default (false) doesn't match DEFAULT_MENU_SHOW_START_SCREEN (true) - see TODO
    * comment at line 2095. This workaround ensures the config file is written correctly
    * even though the default mismatch would normally cause it to be omitted.
    * TODO: Remove this force-write when the default at line 2095 is fixed. */
   if (minimal)
   {
#ifdef HAVE_OZONE
      /* Preserve an explicit Home choice through minimal saves. */
      config_set_int(conf, "ozone_main_menu_layout", settings->uints.menu_ozone_main_menu_layout);
#endif
      config_set_string(conf, "rgui_show_start_screen",
            settings->bools.menu_show_start_screen ? "true" : "false");
   }
#endif

   /* Verbosity isn't in bool_settings since it needs to be loaded differently */
   if (!retroarch_override_setting_is_set(RARCH_OVERRIDE_SETTING_VERBOSITY, NULL))
   {
      bool verbosity_enabled = verbosity_is_enabled();
      bool default_verbosity = false; /* Default is disabled */

      if (   !minimal
          || verbosity_enabled != default_verbosity)
      {
         config_set_string(conf, "log_verbosity",
               verbosity_enabled ? "true" : "false");
      }
      else
      {
         config_unset(conf, "log_verbosity");
      }
   }

   /* perfcnt_enable */
   {
      bool perfcnt_enabled = retroarch_ctl(RARCH_CTL_IS_PERFCNT_ENABLE, NULL);
      bool default_perfcnt = false; /* Default is disabled */

      if (   !minimal
          || perfcnt_enabled != default_perfcnt)
      {
         config_set_string(conf, "perfcnt_enable",
               perfcnt_enabled ? "true" : "false");
      }
      else
      {
         config_unset(conf, "perfcnt_enable");
      }
   }

   msg_color = (((int)(settings->floats.video_msg_color_r * 255.0f) & 0xff) << 16) +
               (((int)(settings->floats.video_msg_color_g * 255.0f) & 0xff) <<  8) +
               (((int)(settings->floats.video_msg_color_b * 255.0f) & 0xff));

   /* Hexadecimal settings */
   /* video_message_color */
   {
      uint32_t default_msg_color = DEFAULT_MESSAGE_COLOR;
      if (minimal && defaults)
      {
         default_msg_color = (((int)(defaults->floats.video_msg_color_r * 255.0f) & 0xff) << 16) +
                             (((int)(defaults->floats.video_msg_color_g * 255.0f) & 0xff) <<  8) +
                             (((int)(defaults->floats.video_msg_color_b * 255.0f) & 0xff));
      }

      if (   !minimal
          || msg_color != default_msg_color)
      {
         config_set_hex(conf, "video_message_color", msg_color);
      }
      else
      {
         config_unset(conf, "video_message_color");
      }
   }

   /* Release the snapshot before building keybinds and writing the file. */
   free(defaults);

#ifdef HAVE_LAKKA
   if (settings->bools.ssh_enable)
      filestream_close(filestream_open(LAKKA_SSH_PATH,
               RETRO_VFS_FILE_ACCESS_WRITE,
               RETRO_VFS_FILE_ACCESS_HINT_NONE));
   else
      filestream_delete(LAKKA_SSH_PATH);
   if (settings->bools.samba_enable)
      filestream_delete(LAKKA_SAMBA_DISABLED_FILE_PATH);
   else
      filestream_close(filestream_open(LAKKA_SAMBA_DISABLED_FILE_PATH,
               RETRO_VFS_FILE_ACCESS_WRITE,
               RETRO_VFS_FILE_ACCESS_HINT_NONE));
   if (settings->bools.bluetooth_enable)
      filestream_close(filestream_open(LAKKA_BLUETOOTH_PATH,
               RETRO_VFS_FILE_ACCESS_WRITE,
               RETRO_VFS_FILE_ACCESS_HINT_NONE));
   else
      filestream_delete(LAKKA_BLUETOOTH_PATH);
#ifdef HAVE_RETROFLAG
   if (settings->bools.safeshutdown_enable)
      filestream_close(filestream_open(LAKKA_SAFESHUTDOWN_PATH,
               RETRO_VFS_FILE_ACCESS_WRITE,
               RETRO_VFS_FILE_ACCESS_HINT_NONE));
   else
      filestream_delete(LAKKA_SAFESHUTDOWN_PATH);
#endif
#endif

   {
      /* A sparse file has no stale defaults to remove for players
       * it never mentions. Still write every non-default bind. */
      uint32_t named = minimal ? input_config_users_named(conf, NULL) : 0;
      for (i = 0; i < MAX_USERS; i++)
         input_config_save_keybinds_user(conf, i, minimal,
               (named & ((uint32_t)1 << i)) != 0);
   }

   for (i = RARCH_FIRST_META_KEY; i < RARCH_BIND_LIST_END; i++)
   {
      char name[128];
      size_t used;
      if (i == RARCH_ENABLE_HOTKEY || i == RARCH_GAME_FOCUS_TOGGLE
            || !(used = input_config_bind_key(name, sizeof(name), 0, i)))
         continue;
      memcpy(name + used, "_direct", sizeof("_direct"));
      if (BIT_GET(settings->uints.input_hotkey_direct, i))
         config_set_string(conf, name, "true");
      else
         config_unset(conf, name);
   }

   /* the entries and macros, as they are now */
   input_entries_write(conf);
   /* and the controllers' own players */
   input_plays_as_write(conf);

   /* Remove unused "quit_press_twice" after migrating to "confirm_quit" */
   {
      const char *tmp_key = "quit_press_twice";
      struct config_entry_list *tmp = config_get_entry(conf, tmp_key);
      if (tmp)
         config_unset(conf, tmp->key);
   }

   /* Remove unused "menu_throttle_framerate" after migrating to
    * "menu_frame_rate" */
   {
      const char *tmp_key = "menu_throttle_framerate";
      struct config_entry_list *tmp = config_get_entry(conf, tmp_key);
      if (tmp)
         config_unset(conf, tmp->key);
   }

   if (string_is_equal(path, path_get(RARCH_PATH_CONFIG)))
   {
      config_main_keep(path);
      ret = config_file_write_synced(conf, path, true);
   }
   else
      ret = config_file_write(conf, path, true);
#if defined(HAVE_CONFIGFILE) && defined(HAVE_MENU)
   /* What was just written is the baseline: no read back */
   if (ret && string_is_equal(path, path_get(RARCH_PATH_CONFIG)))
      config_baseline_global_changed(conf);
#endif
   config_file_free(conf);

   /* the session's Plays As entries as the main config now has them */
   if (ret && string_is_equal(path, path_get(RARCH_PATH_CONFIG)))
      input_plays_as_lay_out();

#if TARGET_OS_TV
   if (ret && string_is_equal(path, path_get(RARCH_PATH_CONFIG)))
       write_userdefaults_config_file();
#endif

   return ret;
}

/* Whether @slot of @set, -1 the default, has a value to save */
static bool config_video_layout_used(const video_layout_set_t *set, int slot)
{
   if (slot < 0)
      return set->set != 0;
   return set->display[slot].set && *set->display[slot].name;
}

static bool config_video_layouts_used(const video_layout_set_t *set)
{
   int slot;
   for (slot = -1; slot < VIDEO_LAYOUT_DISPLAYS_MAX; slot++)
      if (config_video_layout_used(set, slot))
         return true;
   return false;
}

/* The values @set has to @conf, each slot's under its own number */
static void config_save_video_layouts(config_file_t *conf,
      const video_layout_set_t *set)
{
   int slot;
   for (slot = -1; slot < VIDEO_LAYOUT_DISPLAYS_MAX; slot++)
   {
      char key[64];
      unsigned p;
      const video_layout_values_t *values = &set->values;
      unsigned bits                       = set->set;
      if (!config_video_layout_used(set, slot))
         continue;
      if (slot >= 0)
      {
         values = &set->display[slot].values;
         bits   = set->display[slot].set;
         config_video_layout_key(slot, VIDEO_LAYOUT_PREF_COUNT,
               key, sizeof(key));
         config_set_string(conf, key, set->display[slot].name);
      }
      for (p = 0; p < VIDEO_LAYOUT_PREF_COUNT; p++)
      {
         if (!(bits & VIDEO_LAYOUT_PREF_BIT(p)))
            continue;
         config_video_layout_key(slot, p, key, sizeof(key));
         switch (p)
         {
            case VIDEO_LAYOUT_PREF_LAYOUT:
               config_set_uint(conf, key, values->layout);
               break;
            case VIDEO_LAYOUT_PREF_SWAP:
               config_set_string(conf, key, values->swap ? "true" : "false");
               break;
            case VIDEO_LAYOUT_PREF_RATIO:
               config_set_float(conf, key, values->ratio);
               break;
            case VIDEO_LAYOUT_PREF_GAP:
               config_set_uint(conf, key, values->gap);
               break;
            case VIDEO_LAYOUT_PREF_SMALL_POSITION:
               config_set_uint(conf, key, values->small_position);
               break;
            case VIDEO_LAYOUT_PREF_SMALL_SIZE:
               config_set_uint(conf, key, values->small_size);
               break;
            case VIDEO_LAYOUT_PREF_ROTATION:
               config_set_uint(conf, key, values->rotation);
               break;
            default:
               break;
         }
      }
   }
}

bool config_save_video_screen_prefs(const char *library_name,
      video_screen_prefs_t *prefs, const video_screen_shaders_t *shaders)
{
   unsigned i, p;
   config_file_t *conf;
   char *path;
   bool any = config_video_layouts_used(&prefs->layouts);
   bool ret = false;
   if (!prefs->dirty && !prefs->layouts.dirty)
      return false;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      if (prefs->set[i])
         any = true;
   if (!(path = (char*)malloc(PATH_MAX_LENGTH)))
      return false;
   if (!config_video_screen_prefs_path(path, PATH_MAX_LENGTH,
            library_name, library_name, ".screens.cfg", any))
   {
      free(path);
      return false;
   }
   if (config_file_is_missed(path))
   {
      free(path);
      return false;
   }
   if (!any)
   {
      if ((ret = retro_vfs_file_remove_if_exists_impl(path)))
         prefs->dirty = prefs->layouts.dirty = false;
      free(path);
      return ret;
   }
   if (!(conf = config_file_new_alloc()))
   {
      free(path);
      return false;
   }
   conf->flags |= CONF_FILE_FLG_POOL_STRINGS;
   config_save_video_layouts(conf, &prefs->layouts);
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      video_screen_values_t *values = &prefs->values[i];
      for (p = 0; p < VIDEO_SCREEN_PREF_COUNT; p++)
      {
         char key[64];
         float *xr;
         if (!(prefs->set[i] & VIDEO_SCREEN_PREF_BIT(p)))
            continue;
         video_screen_prefs_key(i, p, key, sizeof(key));
         switch (p)
         {
            case VIDEO_SCREEN_PREF_DISPLAY:
               config_set_string(conf, key, values->display);
               break;
            case VIDEO_SCREEN_PREF_WINDOW_FULLSCREEN:
               config_set_string(conf, key,
                     values->window_fullscreen ? "true" : "false");
               break;
            case VIDEO_SCREEN_PREF_WINDOW_X:
               config_set_int(conf, key, VIDEO_POS_X(values->window_pos));
               break;
            case VIDEO_SCREEN_PREF_WINDOW_Y:
               config_set_int(conf, key, VIDEO_POS_Y(values->window_pos));
               break;
            case VIDEO_SCREEN_PREF_WINDOW_WIDTH:
               config_set_uint(conf, key, VIDEO_SCALE_W(values->window_dims));
               break;
            case VIDEO_SCREEN_PREF_WINDOW_HEIGHT:
               config_set_uint(conf, key, VIDEO_SCALE_H(values->window_dims));
               break;
            case VIDEO_SCREEN_PREF_WINDOW_POS_SET:
               config_set_string(conf, key,
                     values->window_pos_set ? "true" : "false");
               break;
            case VIDEO_SCREEN_PREF_XR_VISIBLE:
               config_set_string(conf, key,
                     values->xr.visible ? "true" : "false");
               break;
            case VIDEO_SCREEN_PREF_CORNER:
               config_set_uint(conf, key, values->corner);
               break;
            case VIDEO_SCREEN_PREF_SIZE:
               config_set_uint(conf, key, values->size);
               break;
            case VIDEO_SCREEN_PREF_OPACITY:
               config_set_uint(conf, key, values->opacity);
               break;
            case VIDEO_SCREEN_PREF_SHADER:
               if (values->shader == VIDEO_SCREEN_SHADER_FILE)
               {
                  if (shaders && *shaders->path[i])
                     config_set_string(conf, key, shaders->path[i]);
               }
               else
                  config_set_string(conf, key,
                        values->shader == VIDEO_SCREEN_SHADER_NONE
                        ? "none" : "game");
               break;
            case VIDEO_SCREEN_PREF_FILTER:
               config_set_string(conf, key,
                     values->filter == VIDEO_SCREEN_FILTER_SHARP
                     ? "sharp" : "smooth");
               break;
            case VIDEO_SCREEN_PREF_INTEGER:
               config_set_string(conf, key,
                     values->integer == VIDEO_SCREEN_INTEGER_ON
                     ? "true" : "false");
               break;
            default:
               if ((xr = config_video_screen_prefs_xr(&values->xr, p)))
                  config_set_float(conf, key, *xr);
               break;
         }
      }
   }
   if ((ret = config_file_write_synced(conf, path, true)))
      prefs->dirty = prefs->layouts.dirty = false;
   free(path);
   config_file_free(conf);
   return ret;
}

bool config_save_video_game_layouts(const char *library_name,
      const char *game, video_layout_set_t *set)
{
   char *path;
   config_file_t *conf = NULL;
   bool any            = config_video_layouts_used(set);
   bool ret            = false;
   if (!set->dirty)
      return true;
   if (!(path = (char*)malloc(PATH_MAX_LENGTH)))
      return false;
   if (config_video_game_layouts_path(path, PATH_MAX_LENGTH,
            library_name, game, any)
         && !config_file_is_missed(path))
   {
      if (!any)
         ret = retro_vfs_file_remove_if_exists_impl(path);
      else if ((conf = config_file_new_alloc()))
      {
         conf->flags |= CONF_FILE_FLG_POOL_STRINGS;
         config_save_video_layouts(conf, set);
         ret = config_file_write_synced(conf, path, true);
         config_file_free(conf);
      }
   }
   if (ret)
      set->dirty = false;
   free(path);
   return ret;
}

/* What the config on disk says of the settings that the frontend keeps
 * itself (config_row_in()): a load for comparison does not read those. */
typedef struct
{
   const char *ident[8];
   bool        bools[8];
   unsigned    count;
   unsigned    language;
} config_frontend_base_t;

static config_frontend_base_t *config_frontend_base_new(config_file_t *conf,
      settings_t *settings)
{
   int i;
   int tmp                      = 0;
   int size                     = SETTINGS_BOOL_COUNT_MAX;
   config_frontend_base_t *base = (config_frontend_base_t*)calloc(1, sizeof(*base));
   union config_setting_rows *rows =
         (union config_setting_rows*)malloc(sizeof(*rows));
   if (!base || !rows)
   {
      free(base);
      free(rows);
      return NULL;
   }
   memset(rows->bools, 0, sizeof(rows->bools));
   populate_settings_bool_into(settings, &size, rows->bools);
   for (i = 0; i < size && base->count < ARRAY_SIZE(base->ident); i++)
   {
      const struct config_bool_setting *row = &rows->bools[i];
      if (!row->ptr || config_row_in(settings, row->ptr))
         continue;
      base->ident[base->count] = row->ident;
      base->bools[base->count] = (row->flags & CFG_BOOL_FLG_DEF_ENABLE) && row->def;
      if (conf)
         config_get_bool(conf, row->ident, &base->bools[base->count]);
      base->count++;
   }
   free(rows);
   base->language = frontend_driver_get_user_language();
   if (conf && config_get_int(conf, "user_language", &tmp))
      base->language = (unsigned)tmp;
   return base;
}

static const bool *config_frontend_base_bool(const config_frontend_base_t *base,
      const char *ident)
{
   unsigned i;
   for (i = 0; base && i < base->count; i++)
      if (string_is_equal(base->ident[i], ident))
         return &base->bools[i];
   return NULL;
}

/**
 * config_save_overrides:
 * @path            : Path that shall be written to.
 *
 * Writes a config file override to disk.
 *
 * Returns: true (1) on success, (-1) if nothing to write, otherwise returns false (0).
 **/
/* The active override list (config_load_override() joins the files it
 * applied with '|') without @path; as it is when @path is not in it */
static void config_override_path_drop(const char *path)
{
   char *list, *p;
   size_t _len        = strlen(path);
   const char *active = path_get(RARCH_PATH_CONFIG_OVERRIDE);
   if (!active || !*active || !(list = strdup(active)))
      return;
   for (p = list; p; )
   {
      char *end  = strchr(p, '|');
      size_t seg = end ? (size_t)(end - p) : strlen(p);
      if (seg == _len && !strncmp(p, path, _len))
      {
         if (end)
            memmove(p, end + 1, strlen(end + 1) + 1);
         else
            p[p > list ? -1 : 0] = '\0';
         if (*list)
            path_set(RARCH_PATH_CONFIG_OVERRIDE, list);
         else
            path_clear(RARCH_PATH_CONFIG_OVERRIDE);
         break;
      }
      p = end ? end + 1 : NULL;
   }
   free(list);
}

int8_t config_save_overrides(enum override_type type,
      void *data, bool remove, const char *path)
{
   unsigned i                                  = 0;
   int8_t ret                                  = 0;
   input_config_binds_copy_t *input_override_binds = NULL;
   input_plays_as_copy_t *input_override_plays_as  = NULL;
   config_file_t *conf                         = NULL;
   config_file_t *base_conf                    = NULL;
   const char *path_config                     = NULL;
   settings_t *settings                        = NULL;
   char config_directory[DIR_MAX_LENGTH];
   char override_directory[DIR_MAX_LENGTH];
   char override_path[PATH_MAX_LENGTH];
   char base_savefile[PATH_MAX_LENGTH];
   char base_savestate[PATH_MAX_LENGTH];
   bool savefile_cmdline                       = false;
   bool savestate_cmdline                      = false;
   settings_t *overrides                       = config_st;
   config_frontend_base_t *front               = NULL;
   bool unread                                 = false;
   int bool_settings_size                      = SETTINGS_BOOL_COUNT_MAX;
   int float_settings_size                     = SETTINGS_FLOAT_COUNT_MAX;
   int int_settings_size                       = SETTINGS_INT_COUNT_MAX;
   int uint_settings_size                      = SETTINGS_UINT_COUNT_MAX;
   int size_settings_size                      = SETTINGS_SIZE_COUNT_MAX;
   int array_settings_size                     = SETTINGS_ARRAY_COUNT_MAX;
   int path_settings_size                      = SETTINGS_PATH_COUNT_MAX;
   rarch_system_info_t *sys_info               = (rarch_system_info_t*)data;
   const char *core_name                       = sys_info ? sys_info->info.library_name : NULL;
   const char *rarch_path_basename             = path_get(RARCH_PATH_BASENAME);
   const char *game_name                       = NULL;
   bool has_content                            = (rarch_path_basename && *rarch_path_basename);

   override_path[0]      = '\0';

   /* > Cannot save an override if we have no core
    * > Cannot save a per-game or per-content-directory
    *   override if we have no content */
   if (   (!core_name || !*core_name)
       || (!has_content && (type != OVERRIDE_CORE)))
      return false;

   settings = (settings_t*)calloc(1, sizeof(settings_t));
   conf     = config_file_new_alloc();
   /* A copy of the binds, and one of the Plays As entries, is kept off
    * the stack (this function is reachable on small-stack platforms
    * such as the 3DS). Made here so it shares the OOM bail below and is
    * freed at the function-end cleanup. */
   input_override_binds    = input_config_binds_copy_new();
   input_override_plays_as = input_plays_as_copy_new();

   /* NULL-check: both calloc and config_file_new_alloc can
    * return NULL on OOM.  config_load_file at line ~6552
    * dereferences settings unconditionally, and all the
    * config_set_* calls later dereference conf.  Rather than
    * sprinkle NULL-guards through a 300-line function, bail
    * out here.  The function-end cleanup at line ~6866 does
    * free(settings) which is NULL-safe, but conf needs
    * explicit config_file_free + NULL guard.
    *
    * Return -1 to signal hard failure (as distinct from
    * 'override was not needed' = false/0 at line 6529).
    * int8_t return value accommodates -1. */
   if (!settings || !conf || !input_override_binds || !input_override_plays_as)
   {
      if (conf)
         config_file_free(conf);
      free(settings);
      if (input_override_binds)
         input_config_binds_copy_free(input_override_binds);
      if (input_override_plays_as)
         input_plays_as_copy_free(input_override_plays_as);
      return -1;
   }

   conf->flags |= CONF_FILE_FLG_POOL_STRINGS;

   /* What the config on disk does not have is the default: one that has
    * only what was changed leaves most of it out */
   config_set_defaults(settings);

   /* Get base config directory */
   fill_pathname_application_special(config_directory,
         sizeof(config_directory),
         APPLICATION_SPECIAL_DIRECTORY_CONFIG);

   fill_pathname_join_special(override_directory,
      config_directory, core_name,
      sizeof(override_directory));

   /* Ensure base config directory exists */
   if (     !path_is_directory(override_directory)
         && !path_dir_is_away(config_directory))
      path_mkdir(override_directory);

   /* Store current binds as override binds */
   input_config_binds_copy_take(input_override_binds);

   /* Load the original config file in memory */
   path_config = path_get(RARCH_PATH_CONFIG);
   base_conf   = config_open_file(path_config, &unread);
   if (unread)
   {
      /* Nothing to tell the changes from */
      config_file_free(conf);
      ret = -1;
      goto restore_binds;
   }

   /* savefile_directory and savestate_directory are backed by a single
    * global runtime buffer (dir_get_ptr) rather than a per-settings
    * field, so populate_settings_path() returns the same pointer for
    * both 'settings' (base) and 'overrides' (live). The generic path
    * diff below is therefore blind to changes in these two dirs
    * (issue #18809). Read the pre-override baseline straight from the
    * on-disk config so the live dirs can be diffed against it explicitly.
    * "default" is resolved the same way the loader does, so an unchanged
    * default does not register as a spurious change. The command-line
    * --save/--savestate overrides mirror the loader's gate: when set,
    * the dir cannot be applied from an override on load, so leave it to
    * the (no-op) generic comparison instead. */
   base_savefile[0]  = '\0';
   base_savestate[0] = '\0';
   if (base_conf)
   {
      if (config_get_path(base_conf, "savefile_directory",
               base_savefile, sizeof(base_savefile))
            && string_is_equal(base_savefile, "default"))
         strlcpy(base_savefile, g_defaults.dirs[DEFAULT_DIR_SRAM],
               sizeof(base_savefile));
      if (config_get_path(base_conf, "savestate_directory",
               base_savestate, sizeof(base_savestate))
            && string_is_equal(base_savestate, "default"))
         strlcpy(base_savestate, g_defaults.dirs[DEFAULT_DIR_SAVESTATE],
               sizeof(base_savestate));
   }
   config_path_strip_trailing_slash(base_savefile);
   config_path_strip_trailing_slash(base_savestate);

   /* Read before the load merges anything into it, and frees it */
   front = config_frontend_base_new(base_conf, overrides);
   input_entries_write_changed(conf, base_conf);
   /* A bind that the config does not have is the default there, not what
    * it is now */
   input_config_reset_binds();
   if (base_conf)
   {
      if (!config_load_conf(base_conf, path_config, settings, true))
      {
         config_file_free(conf);
         ret = -1;
         goto restore_binds;
      }
   }
   else
      config_load_conf(NULL, path_config, settings, true);
   savefile_cmdline  = retroarch_override_setting_is_set(
         RARCH_OVERRIDE_SETTING_SAVE_PATH, NULL);
   savestate_cmdline = retroarch_override_setting_is_set(
         RARCH_OVERRIDE_SETTING_STATE_PATH, NULL);

   if (conf->flags & CONF_FILE_FLG_MODIFIED)
      RARCH_LOG("[Override] Looking for changed settings...\n");

   if (conf)
   {
      /* Build each table once. The corresponding base field has the
       * same offset, while frontend-owned values are shared. */
      union config_setting_rows *rows =
            (union config_setting_rows*)malloc(sizeof(*rows));
      if (!rows)
      {
         config_file_free(conf);
         ret = -1;
         goto restore_binds;
      }

      /* Turbo fire settings are saved to remaps and therefore skipped from overrides
       * Also savestate slot is saved to runtime logs, so skip it here */
      memset(rows->bools, 0, sizeof(rows->bools));
      populate_settings_bool_into(overrides, &bool_settings_size, rows->bools);
      for (i = 0; i < (unsigned)bool_settings_size; i++)
      {
         const struct config_bool_setting *row = &rows->bools[i];
         const bool *base = (const bool*)config_row_twin(
               overrides, settings, row->ptr);
         if (!base && !(base = config_frontend_base_bool(front, row->ident)))
            continue;
         if (string_starts_with(row->ident, "input_turbo"))
            continue;

         if (*base != *row->ptr)
         {
            config_set_string(conf, row->ident,
                  *row->ptr ? "true" : "false");
            RARCH_DBG("[Override] %s = \"%s\"\n",
                  row->ident,
                  *row->ptr ? "true" : "false");
         }
      }

      memset(rows->ints, 0, sizeof(rows->ints));
      populate_settings_int_into(overrides, &int_settings_size, rows->ints);
      for (i = 0; i < (unsigned)int_settings_size; i++)
      {
         const struct config_int_setting *row = &rows->ints[i];
         const int *base = (const int*)config_row_twin(
               overrides, settings, row->ptr);
         if (!base)
            continue;
         if (string_starts_with(row->ident, "input_turbo"))
            continue;
         if (string_starts_with(row->ident, "state_slot"))
            continue;

         if (cfg_int_at(row, base) != cfg_int_get(row))
         {
            config_set_int(conf, row->ident,
                  cfg_int_get(row));
            RARCH_DBG("[Override] %s = \"%d\"\n",
                  row->ident, cfg_int_get(row));
         }
      }

      memset(rows->uints, 0, sizeof(rows->uints));
      populate_settings_uint_into(overrides, &uint_settings_size, rows->uints);
      for (i = 0; i < (unsigned)uint_settings_size; i++)
      {
         const struct config_uint_setting *row = &rows->uints[i];
         const unsigned *base = (const unsigned*)config_row_twin(
               overrides, settings, row->ptr);
         if (!base)
         {
            /* The language is the only one */
            unsigned chosen = *msg_hash_get_uint(MSG_HASH_USER_LANGUAGE_CHOSEN);
            if (     front && row->ptr == msg_hash_get_uint(MSG_HASH_USER_LANGUAGE)
                  && front->language != chosen)
               config_set_uint(conf, row->ident, chosen);
            continue;
         }
         if (string_starts_with(row->ident, "input_turbo"))
            continue;

         if (cfg_uint_at(row, base) != cfg_uint_get(row))
         {
            config_set_int(conf, row->ident,
                  cfg_uint_get(row));
            RARCH_DBG("[Override] %s = \"%d\"\n",
                  row->ident,
                  cfg_uint_get(row));
         }
      }

      memset(rows->sizes, 0, sizeof(rows->sizes));
      populate_settings_size_into(overrides, &size_settings_size, rows->sizes);
      for (i = 0; i < (unsigned)size_settings_size; i++)
      {
         const struct config_size_setting *row = &rows->sizes[i];
         const size_t *base = (const size_t*)config_row_twin(
               overrides, settings, row->ptr);
         if (!base)
            continue;
         if (*base != *row->ptr)
         {
            config_set_int(conf, row->ident,
                  (int)(*row->ptr));
            RARCH_DBG("[Override] %s = \"%d\"\n",
                  row->ident, *row->ptr);
         }
      }

      memset(rows->floats, 0, sizeof(rows->floats));
      populate_settings_float_into(overrides, &float_settings_size, rows->floats);
      for (i = 0; i < (unsigned)float_settings_size; i++)
      {
         const struct config_float_setting *row = &rows->floats[i];
         const float *base = (const float*)config_row_twin(
               overrides, settings, row->ptr);
         if (!base)
            continue;
         if (*base != *row->ptr)
         {
            config_set_float(conf, row->ident,
                  *row->ptr);
            RARCH_DBG("[Override] %s = \"%f\"\n",
                  row->ident, *row->ptr);
         }
      }

      memset(rows->arrays, 0, sizeof(rows->arrays));
      populate_settings_array_into(overrides, &array_settings_size, rows->arrays);
      for (i = 0; i < (unsigned)array_settings_size; i++)
      {
         const struct config_array_setting *row = &rows->arrays[i];
         const char *base = (const char*)config_row_twin(
               overrides, settings, row->ptr);
         if (!base)
            continue;
         if (!string_is_equal(base, row->ptr))
         {
            /* Authentication tokens stored in overrides become stale
             * when they expire and get regenerated in the master
             * config, forcing users to reauthenticate per override.
             * Originally applied to cheevos credentials, now
             * generalized to all sensitive settings via
             * retroarch-keychain.cfg. */
            if (row->flags & CFG_BOOL_FLG_SENSITIVE)
               continue;
            config_set_string(conf, row->ident,
                  row->ptr);
            RARCH_DBG("[Override] %s = \"%s\"\n",
                  row->ident, row->ptr);
         }
      }

      memset(rows->paths, 0, sizeof(rows->paths));
      populate_settings_path_into(overrides, &path_settings_size, rows->paths);
      for (i = 0; i < (unsigned)path_settings_size; i++)
      {
         const struct config_path_setting *row = &rows->paths[i];
         const char *base = (const char*)config_row_twin(
               overrides, settings, row->ptr);
         const char *cur  = row->ptr;
         char        cur_buf[PATH_MAX_LENGTH];

         if (!base)
            base = cur;

         /* Sensitive settings are managed via retroarch-keychain.cfg */
         if (row->flags & CFG_BOOL_FLG_SENSITIVE)
            continue;

         /* savefile_directory / savestate_directory alias a global
          * buffer, so the base and override paths point at the
          * same string and the generic comparison never fires. Diff the
          * live dir against the on-disk baseline read above instead,
          * normalising a trailing separator on both sides. When the
          * matching command-line override is set the dir cannot be
          * applied from an override on load, so fall through to the
          * (equal -> no-op) generic comparison. */
         if (     !savefile_cmdline
               && string_is_equal(row->ident, "savefile_directory"))
         {
            strlcpy(cur_buf, cur ? config_dir_away_value(row->ident, cur) : "",
                  sizeof(cur_buf));
            config_path_strip_trailing_slash(cur_buf);
            cur  = cur_buf;
            base = base_savefile;
         }
         else if (!savestate_cmdline
               && string_is_equal(row->ident, "savestate_directory"))
         {
            strlcpy(cur_buf, cur ? config_dir_away_value(row->ident, cur) : "",
                  sizeof(cur_buf));
            config_path_strip_trailing_slash(cur_buf);
            cur  = cur_buf;
            base = base_savestate;
         }

         if (!string_is_equal(base, cur))
         {
#if TARGET_OS_IPHONE
            if (string_is_equal(row->ident, "libretro_directory"))
               continue;
#endif
            config_set_path(conf, row->ident, cur);
            RARCH_DBG("[Override] %s = \"%s\"\n",
                  row->ident, cur);
         }
      }

      free(rows);

#ifdef HAVE_NETWORKGAMEPAD
      for (i = 0; i < MAX_USERS; i++)
      {
         char cfg[64];
         if (settings->bools.network_remote_enable_user[i]
               == overrides->bools.network_remote_enable_user[i])
            continue;
         snprintf(cfg, sizeof(cfg), "network_remote_enable_user_p%u", i + 1);
         config_set_string(conf, cfg,
               overrides->bools.network_remote_enable_user[i] ? "true" : "false");
      }
#endif

      for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      {
         char cfg[64];
#ifdef HAVE_VIDEO_WINDOWS
         size_t len = CONFIG_SCREEN_KEY(cfg, i, "window_");

         strlcpy_lit(cfg + len, "x", sizeof(cfg) - len);
         if (VIDEO_POS_X(settings->uints.video_screen_window_pos[i]) != VIDEO_POS_X(overrides->uints.video_screen_window_pos[i]))
            config_set_int(conf, cfg, VIDEO_POS_X(overrides->uints.video_screen_window_pos[i]));

         strlcpy_lit(cfg + len, "y", sizeof(cfg) - len);
         if (VIDEO_POS_Y(settings->uints.video_screen_window_pos[i]) != VIDEO_POS_Y(overrides->uints.video_screen_window_pos[i]))
            config_set_int(conf, cfg, VIDEO_POS_Y(overrides->uints.video_screen_window_pos[i]));

         strlcpy_lit(cfg + len, "width", sizeof(cfg) - len);
         if (VIDEO_SCALE_W(settings->uints.video_screen_window_dims[i]) != VIDEO_SCALE_W(overrides->uints.video_screen_window_dims[i]))
            config_set_int(conf, cfg, VIDEO_SCALE_W(overrides->uints.video_screen_window_dims[i]));

         strlcpy_lit(cfg + len, "height", sizeof(cfg) - len);
         if (VIDEO_SCALE_H(settings->uints.video_screen_window_dims[i]) != VIDEO_SCALE_H(overrides->uints.video_screen_window_dims[i]))
            config_set_int(conf, cfg, VIDEO_SCALE_H(overrides->uints.video_screen_window_dims[i]));

         strlcpy_lit(cfg + len, "pos_set", sizeof(cfg) - len);
         if (settings->bools.video_screen_window_pos_set[i] != overrides->bools.video_screen_window_pos_set[i])
            config_set_string(conf, cfg, overrides->bools.video_screen_window_pos_set[i] ? "true" : "false");

         strlcpy_lit(cfg + len, "fullscreen", sizeof(cfg) - len);
         if (settings->bools.video_screen_window_fullscreen[i] != overrides->bools.video_screen_window_fullscreen[i])
            config_set_string(conf, cfg, overrides->bools.video_screen_window_fullscreen[i] ? "true" : "false");
#endif

         CONFIG_SCREEN_KEY(cfg, i, "display");
         if (!string_is_equal(settings->arrays.video_screen_display[i],
                  overrides->arrays.video_screen_display[i]))
            config_set_string(conf, cfg, overrides->arrays.video_screen_display[i]);

         /* Default too, so it beats a global value */
         video_screen_prefs_key(i, VIDEO_SCREEN_PREF_CORNER, cfg, sizeof(cfg));
         if (settings->uints.video_screen_corner[i] != overrides->uints.video_screen_corner[i])
            config_set_uint(conf, cfg, overrides->uints.video_screen_corner[i]);
         video_screen_prefs_key(i, VIDEO_SCREEN_PREF_SIZE, cfg, sizeof(cfg));
         if (settings->uints.video_screen_size[i] != overrides->uints.video_screen_size[i])
            config_set_uint(conf, cfg, overrides->uints.video_screen_size[i]);
         video_screen_prefs_key(i, VIDEO_SCREEN_PREF_OPACITY, cfg, sizeof(cfg));
         if (settings->uints.video_screen_opacity[i] != overrides->uints.video_screen_opacity[i])
            config_set_uint(conf, cfg, overrides->uints.video_screen_opacity[i]);
      }
#ifdef HAVE_VIDEO_WINDOWS
      if (!string_is_equal(settings->arrays.video_menu_display,
               overrides->arrays.video_menu_display))
         config_set_string(conf, "video_menu_display",
               overrides->arrays.video_menu_display);
#endif

      for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      {
         char cfg[64];
         size_t len = CONFIG_SCREEN_KEY(cfg, i, "xr_");

         if (settings->floats.video_screen_xr_x[i] != overrides->floats.video_screen_xr_x[i])
         {
            strlcpy_lit(cfg + len, "x", sizeof(cfg) - len);
            config_set_float(conf, cfg, overrides->floats.video_screen_xr_x[i]);
         }

         if (settings->floats.video_screen_xr_y[i] != overrides->floats.video_screen_xr_y[i])
         {
            strlcpy_lit(cfg + len, "y", sizeof(cfg) - len);
            config_set_float(conf, cfg, overrides->floats.video_screen_xr_y[i]);
         }

         if (settings->floats.video_screen_xr_z[i] != overrides->floats.video_screen_xr_z[i])
         {
            strlcpy_lit(cfg + len, "z", sizeof(cfg) - len);
            config_set_float(conf, cfg, overrides->floats.video_screen_xr_z[i]);
         }

         if (settings->floats.video_screen_xr_yaw[i] != overrides->floats.video_screen_xr_yaw[i])
         {
            strlcpy_lit(cfg + len, "yaw", sizeof(cfg) - len);
            config_set_float(conf, cfg, overrides->floats.video_screen_xr_yaw[i]);
         }

         if (settings->floats.video_screen_xr_pitch[i] != overrides->floats.video_screen_xr_pitch[i])
         {
            strlcpy_lit(cfg + len, "pitch", sizeof(cfg) - len);
            config_set_float(conf, cfg, overrides->floats.video_screen_xr_pitch[i]);
         }

         if (settings->floats.video_screen_xr_roll[i] != overrides->floats.video_screen_xr_roll[i])
         {
            strlcpy_lit(cfg + len, "roll", sizeof(cfg) - len);
            config_set_float(conf, cfg, overrides->floats.video_screen_xr_roll[i]);
         }

         if (settings->floats.video_screen_xr_scale[i] != overrides->floats.video_screen_xr_scale[i])
         {
            strlcpy_lit(cfg + len, "scale", sizeof(cfg) - len);
            config_set_float(conf, cfg, overrides->floats.video_screen_xr_scale[i]);
         }

         if (settings->bools.video_screen_xr_visible[i] != overrides->bools.video_screen_xr_visible[i])
         {
            strlcpy_lit(cfg + len, "visible", sizeof(cfg) - len);
            config_set_string(conf, cfg,
                  overrides->bools.video_screen_xr_visible[i] ? "true" : "false");
         }
      }

      if (settings->floats.video_openxr_menu_xr_x != overrides->floats.video_openxr_menu_xr_x)
         config_set_float(conf, "video_openxr_menu_xr_x", overrides->floats.video_openxr_menu_xr_x);
      if (settings->floats.video_openxr_menu_xr_y != overrides->floats.video_openxr_menu_xr_y)
         config_set_float(conf, "video_openxr_menu_xr_y", overrides->floats.video_openxr_menu_xr_y);
      if (settings->floats.video_openxr_menu_xr_z != overrides->floats.video_openxr_menu_xr_z)
         config_set_float(conf, "video_openxr_menu_xr_z", overrides->floats.video_openxr_menu_xr_z);
      if (settings->floats.video_openxr_menu_xr_yaw != overrides->floats.video_openxr_menu_xr_yaw)
         config_set_float(conf, "video_openxr_menu_xr_yaw", overrides->floats.video_openxr_menu_xr_yaw);
      if (settings->floats.video_openxr_menu_xr_pitch != overrides->floats.video_openxr_menu_xr_pitch)
         config_set_float(conf, "video_openxr_menu_xr_pitch", overrides->floats.video_openxr_menu_xr_pitch);
      if (settings->floats.video_openxr_menu_xr_roll != overrides->floats.video_openxr_menu_xr_roll)
         config_set_float(conf, "video_openxr_menu_xr_roll", overrides->floats.video_openxr_menu_xr_roll);
      if (settings->floats.video_openxr_menu_xr_scale != overrides->floats.video_openxr_menu_xr_scale)
         config_set_float(conf, "video_openxr_menu_xr_scale", overrides->floats.video_openxr_menu_xr_scale);
      if (settings->bools.video_openxr_menu_placed != overrides->bools.video_openxr_menu_placed)
         config_set_string(conf, "video_openxr_menu_placed",
               overrides->bools.video_openxr_menu_placed ? "true" : "false");

      for (i = 0; i < MAX_USERS; i++)
      {
         size_t _len;
         uint8_t j;
         char cfg[64];
         char formatted_number[4];
         cfg[0] = formatted_number[0] = '\0';

         snprintf(formatted_number, sizeof(formatted_number), "%u", i + 1);

         _len  = strlcpy_lit(cfg, "input_player",          sizeof(cfg));
         _len += strlcpy(cfg + _len, formatted_number, sizeof(cfg) - _len);

         if (settings->uints.input_mouse_index[i]
               != overrides->uints.input_mouse_index[i])
         {
            strlcpy_lit(cfg + _len, "_mouse_index",   sizeof(cfg) - _len);
            config_set_int(conf, cfg, overrides->uints.input_mouse_index[i]);
            RARCH_DBG("[Override] %s = \"%u\"\n", cfg, overrides->uints.input_mouse_index[i]);
         }

         if (settings->uints.input_keyboard_index[i]
               != overrides->uints.input_keyboard_index[i])
         {
            strlcpy_lit(cfg + _len, "_keyboard_index", sizeof(cfg) - _len);
            config_set_int(conf, cfg, overrides->uints.input_keyboard_index[i]);
            RARCH_DBG("[Override] %s = \"%u\"\n", cfg, overrides->uints.input_keyboard_index[i]);
         }

#define PLAYER_OVERRIDE(field, tag, label, def, fmt, low, high, step) \
         if (settings->floats.input_player_##field[i] != overrides->floats.input_player_##field[i]) \
         { \
            strlcpy_lit(cfg + _len, "_" #field, sizeof(cfg) - _len); \
            config_set_float(conf, cfg, overrides->floats.input_player_##field[i]); \
         }
         PLAYER_ANALOG_FLOATS(PLAYER_OVERRIDE)
#undef PLAYER_OVERRIDE
         if (settings->bools.input_player_trigger_full_range[i] != overrides->bools.input_player_trigger_full_range[i])
         {
            strlcpy_lit(cfg + _len, "_trigger_full_range", sizeof(cfg) - _len);
            config_set_string(conf, cfg, overrides->bools.input_player_trigger_full_range[i] ? "true" : "false");
         }

         if (settings->uints.input_aim_stick[i]
               != overrides->uints.input_aim_stick[i])
         {
            strlcpy_lit(cfg + _len, "_aim_stick", sizeof(cfg) - _len);
            config_set_int(conf, cfg, overrides->uints.input_aim_stick[i]);
            RARCH_DBG("[Override] %s = \"%u\"\n", cfg, overrides->uints.input_aim_stick[i]);
         }

         if (settings->uints.input_touchpad[i]
               != overrides->uints.input_touchpad[i])
         {
            strlcpy_lit(cfg + _len, "_touchpad", sizeof(cfg) - _len);
            config_set_int(conf, cfg, overrides->uints.input_touchpad[i]);
            RARCH_DBG("[Override] %s = \"%u\"\n", cfg, overrides->uints.input_touchpad[i]);
         }

         if (settings->uints.input_touchpad_left[i]
               != overrides->uints.input_touchpad_left[i])
         {
            strlcpy_lit(cfg + _len, "_touchpad_left", sizeof(cfg) - _len);
            config_set_int(conf, cfg, overrides->uints.input_touchpad_left[i]);
            RARCH_DBG("[Override] %s = \"%u\"\n", cfg, overrides->uints.input_touchpad_left[i]);
         }

         if (settings->uints.input_touchpad_right[i]
               != overrides->uints.input_touchpad_right[i])
         {
            strlcpy_lit(cfg + _len, "_touchpad_right", sizeof(cfg) - _len);
            config_set_int(conf, cfg, overrides->uints.input_touchpad_right[i]);
            RARCH_DBG("[Override] %s = \"%u\"\n", cfg, overrides->uints.input_touchpad_right[i]);
         }

         /* The live value is what the user configured, not a port a
          * driver restart handed back. */
         if (settings->uints.input_joypad_index[i]
               != input_config_get_saved_joypad_index(i))
         {
            strlcpy_lit(cfg + _len, "_joypad_index",  sizeof(cfg) - _len);
            config_set_int(conf, cfg, input_config_get_saved_joypad_index(i));
            RARCH_DBG("[Override] %s = \"%u\"\n", cfg, input_config_get_saved_joypad_index(i));
         }

         if (settings->uints.input_device_reservation_type[i]
               != overrides->uints.input_device_reservation_type[i])
         {
            strlcpy_lit(cfg + _len, "_device_reservation_type", sizeof(cfg) - _len);
            config_set_int(conf, cfg, overrides->uints.input_device_reservation_type[i]);
            RARCH_DBG("[Override] %s = \"%u\"\n", cfg, overrides->uints.input_device_reservation_type[i]);
         }

         for (j = 0; j < RARCH_BIND_LIST_END; j++)
         {
            const struct retro_keybind *override_bind =
               input_config_binds_copy_bind(input_override_binds, i, j);
            const struct retro_keybind *config_bind   = input_config_bind(i, j);

            if (     config_bind->joyaxis != override_bind->joyaxis
                  || config_bind->joykey  != override_bind->joykey
                  || RETRO_KEYBIND_KEY(config_bind)     != RETRO_KEYBIND_KEY(override_bind)
                  || RETRO_KEYBIND_MBUTTON(config_bind) != RETRO_KEYBIND_MBUTTON(override_bind)
               )
               input_config_save_keybinds_user_override(conf, i, j, override_bind);
         }
      }

      for (i = RARCH_FIRST_META_KEY; i < RARCH_BIND_LIST_END; i++)
      {
         char name[128];
         size_t used;
         bool direct = BIT_GET(overrides->uints.input_hotkey_direct, i) != 0;
         if (     direct == (BIT_GET(settings->uints.input_hotkey_direct, i) != 0)
               || !(used = input_config_bind_key(name, sizeof(name), 0, i)))
            continue;
         memcpy(name + used, "_direct", sizeof("_direct"));
         config_set_string(conf, name, direct ? "true" : "false");
      }

      /* the controllers' own players and hotkeys, where they differ */
      input_plays_as_write_changed(conf, input_override_plays_as);

      ret = 0;

      switch (type)
      {
         case OVERRIDE_CORE:
            fill_pathname_join_special_ext(override_path,
                  config_directory, core_name,
                  core_name,
                  FILE_PATH_CONFIG_EXTENSION,
                  sizeof(override_path));
            break;
         case OVERRIDE_GAME:
            game_name = path_basename_nocompression(rarch_path_basename);
            fill_pathname_join_special_ext(override_path,
                  config_directory, core_name,
                  game_name,
                  FILE_PATH_CONFIG_EXTENSION,
                  sizeof(override_path));
            break;
         case OVERRIDE_CONTENT_DIR:
            {
               char content_dir_name[DIR_MAX_LENGTH];
               content_dir_name[0]   = '\0';
               fill_pathname_parent_dir_name(content_dir_name,
                     rarch_path_basename, sizeof(content_dir_name));
               fill_pathname_join_special_ext(override_path,
                     config_directory, core_name,
                     content_dir_name,
                     FILE_PATH_CONFIG_EXTENSION,
                     sizeof(override_path));
            }
            break;
         case OVERRIDE_AS:
            fill_pathname_join_special_ext(override_path,
                  config_directory, core_name,
                  path,
                  FILE_PATH_CONFIG_EXTENSION,
                  sizeof(override_path));
            break;
         case OVERRIDE_NONE:
         default:
            break;
      }

      if (!(conf->flags & CONF_FILE_FLG_MODIFIED) && !remove)
         ret = -1;

      if (*override_path && !remove && config_file_is_missed(override_path))
         ret = -2;
      else if (*override_path)
      {
         if (!(conf->flags & CONF_FILE_FLG_MODIFIED) && !remove)
            if (path_is_valid(override_path))
               remove = true;

         if (     remove
               && path_is_valid(override_path))
         {
            if (filestream_delete(override_path) == 0)
            {
               ret = -1;
               /* The menu shows the overrides still applied */
               config_override_path_drop(override_path);
               RARCH_LOG("[Override] %s: \"%s\".\n",
                     "Deleted", override_path);
            }
         }
         else if (conf->flags & CONF_FILE_FLG_MODIFIED)
         {
            ret = config_file_write_synced(conf, override_path, true);

            if (ret)
            {
               path_set(RARCH_PATH_CONFIG_OVERRIDE, override_path);
               RARCH_LOG("[Override] %s: \"%s\".\n",
                     "Saved", override_path);
            }
            else
            {
               RARCH_LOG("[Override] %s: \"%s\".\n",
                     "Failed to save", override_path);
            }
         }
      }

      config_file_free(conf);
   }

restore_binds:
   /* Since config_load_file resets binds, restore overrides back to current binds */
   input_config_binds_copy_restore(input_override_binds);
   /* and the Plays As entries it replaced */
   input_plays_as_copy_restore(input_override_plays_as);

   free(settings);
   free(front);
   input_config_binds_copy_free(input_override_binds);
   input_plays_as_copy_free(input_override_plays_as);

   return ret;
}

/* Replaces currently loaded configuration file with
 * another one. Will load a dummy core to flush state
 * properly. */
bool config_replace(bool config_replace_save_on_exit, char *path)
{
   content_ctx_info_t content_info = {0};
   const char *rarch_path_config   = path_get(RARCH_PATH_CONFIG);
#ifdef __PS3__
   char imported_path[PATH_MAX_LENGTH];

   if (!ps3_config_import(path, imported_path, sizeof(imported_path)))
   {
      RARCH_ERR("[Config] Failed to import configuration: %s\n", path);
      return false;
   }
   path = imported_path;
#endif

   /* If config file to be replaced is the same as the
    * current config file, exit. */
   if (string_is_equal(path, rarch_path_config))
      return false;

   if (config_replace_save_on_exit && !path_is_empty(RARCH_PATH_CONFIG))
      config_save_file(rarch_path_config);

   path_set(RARCH_PATH_CONFIG, path);
#if defined(HAVE_CONFIGFILE) && defined(HAVE_MENU)
   /* The load that follows lends its own read of the file; until then
    * the live settings are still the ones the baseline goes with */
   config_baseline_stale = true;
#endif

   retroarch_ctl(RARCH_CTL_UNSET_BLOCK_CONFIG_READ, NULL);

   /* Load core in new (salamander) config. */
   path_clear(RARCH_PATH_CORE);

   return task_push_start_dummy_core(&content_info);
}

/**
 * input_remapping_load_file:
 * @data                     : Path to config file.
 *
 * Loads a remap file from disk to memory.
 *
 * Returns: true (1) if successful, otherwise false (0).
 **/
bool input_remapping_load_file(void *data, const char *path)
{
   unsigned i, j;
   config_file_t *conf                              = (config_file_t*)data;
   settings_t *settings                             = config_st;
   runloop_state_t *runloop_st                      = runloop_state_get_ptr();
   char key_strings[RARCH_ANALOG_BIND_LIST_END][8] =
   {
      "b",      "y",      "select", "start",
      "up",     "down",   "left",   "right",
      "a",      "x",      "l",      "r",
      "l2",     "r2",     "l3",     "r3",
      "l_x+",   "l_x-",   "l_y+",   "l_y-",
      "r_x+",   "r_x-",   "r_y+",   "r_y-"
   };

   if (      !conf
         || (!path || !*path))
      return false;

   /* the remaps are part of what a port's mapping is made from */
   input_config_binds_changed();

   if (runloop_st->name.remapfile && *runloop_st->name.remapfile)
      input_remapping_deinit(false);

   input_remapping_set_defaults(false);
   runloop_st->name.remapfile = strdup(path);

   for (i = 0; i < MAX_USERS; i++)
   {
      size_t _len;
      char prefix[16];
      char s1[32], s2[32], s3[32];
      char formatted_number[4];
      formatted_number[0] = '\0';
      snprintf(formatted_number, sizeof(formatted_number), "%u", i + 1);
      _len       = strlcpy_lit(prefix, "input_player",   sizeof(prefix));
      strlcpy(prefix + _len, formatted_number, sizeof(prefix) - _len);
      _len       = strlcpy(s1, prefix, sizeof(s1));
      strlcpy_lit(s1 + _len, "_btn", sizeof(s1) - _len);
      _len       = strlcpy(s2, prefix, sizeof(s2));
      strlcpy_lit(s2 + _len, "_key", sizeof(s2) - _len);
      _len       = strlcpy(s3, prefix, sizeof(s3));
      strlcpy_lit(s3 + _len, "_stk", sizeof(s3) - _len);

      for (j = 0; j < RARCH_ANALOG_BIND_LIST_END; j++)
      {
         const char *key_string = key_strings[j];

         if (j < RARCH_FIRST_CUSTOM_BIND)
         {
            char ident[128];
            int _remap = -1;

            fill_pathname_join_delim(ident, s1,
                  key_string, '_', sizeof(ident));

            if (config_get_int(conf, ident, &_remap))
            {
               if (_remap == -1)
                  _remap = RARCH_UNMAPPED;

               /* Reject .rmp values outside the legitimate range.
                * Runtime use sites in input_driver.c index a
                * fixed-size analog_value[][8] array using
                * (_remap - RARCH_FIRST_CUSTOM_BIND); pre-this-patch
                * a malformed .rmp could supply an arbitrary int
                * here and OOB-write up to ~1007 elements past
                * analog_value, corrupting adjacent input-state
                * fields and (for the last user) the keys[] mask.
                * Legal values are any concrete bind index in
                * [0, RARCH_ANALOG_BIND_LIST_END) plus the
                * RARCH_UNMAPPED sentinel. */
               if (   _remap != (int)RARCH_UNMAPPED
                   && (_remap < 0 || _remap >= (int)RARCH_ANALOG_BIND_LIST_END))
                  _remap = RARCH_UNMAPPED;

               configuration_set_uint(settings,
                     settings->uints.input_remap_ids[i][j], _remap);
            }

            fill_pathname_join_delim(ident, s2,
                  key_string, '_', sizeof(ident));

            _remap = -1;

            if (!config_get_int(conf, ident, &_remap))
               _remap = RETROK_UNKNOWN;

            if (   _remap < (int)RETROK_UNKNOWN
                || _remap >= (int)RETROK_LAST)
               _remap = RETROK_UNKNOWN;

            configuration_set_uint(settings,
                  settings->uints.input_keymapper_ids[i][j], _remap);
         }
         else
         {
            char ident[256];
            int _remap = -1;

            fill_pathname_join_delim(ident, s3,
                  key_string, '_', sizeof(ident));

            if (config_get_int(conf, ident, &_remap))
            {
               if (_remap == -1)
                  _remap = RARCH_UNMAPPED;

               /* See the matching comment in the button-branch
                * above: same OOB-write primitive, same fix. */
               if (   _remap != (int)RARCH_UNMAPPED
                   && (_remap < 0 || _remap >= (int)RARCH_ANALOG_BIND_LIST_END))
                  _remap = RARCH_UNMAPPED;

               configuration_set_uint(settings,
                     settings->uints.input_remap_ids[i][j], _remap);
            }

            fill_pathname_join_delim(ident, s2,
                  key_string, '_', sizeof(ident));

            _remap = -1;

            if (!config_get_int(conf, ident, &_remap))
               _remap = RETROK_UNKNOWN;

            if (   _remap < (int)RETROK_UNKNOWN
                || _remap >= (int)RETROK_LAST)
               _remap = RETROK_UNKNOWN;

            configuration_set_uint(settings,
                  settings->uints.input_keymapper_ids[i][j], _remap);
         }
      }

      _len = strlcpy_lit(s1, "input_libretro_device_p", sizeof(s1));
      strlcpy(s1 + _len, formatted_number, sizeof(s1) - _len);
      CONFIG_GET_INT_BASE(conf, settings, uints.input_libretro_device[i], s1);

      _len = strlcpy(s1, prefix, sizeof(s1));
      strlcpy_lit(s1 + _len, "_analog_dpad_mode", sizeof(s1) - _len);
      CONFIG_GET_INT_BASE(conf, settings, uints.input_analog_dpad_mode[i], s1);

      _len = strlcpy_lit(s1, "input_remap_port_p", sizeof(s1));
      strlcpy(s1 + _len, formatted_number, sizeof(s1) - _len);
      CONFIG_GET_INT_BASE(conf, settings, uints.input_remap_ports[i], s1);
      /* The mapped port indexes per-port arrays (libretro device,
       * input descriptors, analog requests). MAX_USERS is 'None':
       * the user feeds no core port, and no array is indexed. */
      if (settings->uints.input_remap_ports[i] > MAX_USERS)
         settings->uints.input_remap_ports[i] = i;
   }

   /* Turbo fire settings */
   CONFIG_GET_BOOL_BASE(conf, settings, bools.input_turbo_enable, "input_turbo_enable");
   CONFIG_GET_BOOL_BASE(conf, settings, bools.input_turbo_allow_dpad, "input_turbo_allow_dpad");
   CONFIG_GET_INT_BASE(conf, settings, uints.input_turbo_mode, "input_turbo_mode");
   CONFIG_GET_INT_BASE(conf, settings, ints.input_turbo_bind, "input_turbo_bind");
   CONFIG_GET_INT_BASE(conf, settings, uints.input_turbo_button, "input_turbo_button");
   CONFIG_GET_INT_BASE(conf, settings, uints.input_turbo_period, "input_turbo_period");
   CONFIG_GET_INT_BASE(conf, settings, uints.input_turbo_duty_cycle, "input_turbo_duty_cycle");
   config_sanitize_turbo_binds(settings);

   input_remapping_update_port_map();

   /* Whenever a remap file is loaded, subsequent
    * changes to global remap-related parameters
    * must be reset at the next core deinitialisation */
   input_driver_set_remapping_cache_active();

   return true;
}

/**
 * input_remapping_save_file:
 * @path                     : Path to remapping file.
 *
 * Saves remapping values to file.
 *
 * Returns: true (1) if successful, otherwise false (0).
 **/
bool input_remapping_save_file(const char *path)
{
   bool ret;
   unsigned i, j;
   char remap_file_dir[DIR_MAX_LENGTH];
   char key_strings[RARCH_ANALOG_BIND_LIST_END][8] =
   {
      "b",      "y",      "select", "start",
      "up",     "down",   "left",   "right",
      "a",      "x",      "l",      "r",
      "l2",     "r2",     "l3",     "r3",
      "l_x+",   "l_x-",   "l_y+",   "l_y-",
      "r_x+",   "r_x-",   "r_y+",   "r_y-"
   };
   config_file_t         *conf = NULL;
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   settings_t        *settings = config_st;
   unsigned          max_users = settings->uints.input_max_users;

   if (!path || !*path || config_file_is_missed(path))
      return false;

   /* Create output directory, if required */
   fill_pathname_parent_dir(remap_file_dir, path,
         sizeof(remap_file_dir));

   if (   *remap_file_dir
       && !path_is_directory(remap_file_dir)
       && (   path_dir_is_away(settings->paths.directory_input_remapping)
           || !path_mkdir(remap_file_dir)))
      return false;

   if (!(conf = config_file_new_alloc()))
      return false;

   conf->flags |= CONF_FILE_FLG_POOL_STRINGS;
   for (i = 0; i < MAX_USERS; i++)
   {
      size_t _len;
      bool skip_port = true;
      char formatted_number[4];
      char prefix[16];
      char s1[32];
      char s2[32];
      char s3[32];

      formatted_number[0] = '\0';

      /* We must include all mapped ports + all those
       * with an index less than max_users, and those that
       * have something to lose: the file is written anew,
       * and there may be more users again */
      if (i < max_users || input_remapping_user_changed(i))
         skip_port = false;
      else
      {
         /* Check whether current port is mapped
          * to an input device */
         for (j = 0; j < max_users; j++)
         {
            if (i == settings->uints.input_remap_ports[j])
            {
               skip_port = false;
               break;
            }
         }
      }

      if (skip_port)
         continue;

      _len = snprintf(formatted_number, sizeof(formatted_number), "%u", i + 1);
      if (_len >= sizeof(formatted_number))
      {
         RARCH_ERR("[Config] Unexpectedly high number of users.");
         break;
      }
      _len       = strlcpy_lit(prefix, "input_player",   sizeof(prefix));
      strlcpy(prefix + _len, formatted_number, sizeof(prefix) - _len);
      _len       = strlcpy(s1, prefix, sizeof(s1));
      strlcpy_lit(s1 + _len, "_btn", sizeof(s1) - _len);
      _len       = strlcpy(s2, prefix, sizeof(s2));
      strlcpy_lit(s2 + _len, "_key", sizeof(s2) - _len);
      _len       = strlcpy(s3, prefix, sizeof(s3));
      strlcpy_lit(s3 + _len, "_stk", sizeof(s3) - _len);

      for (j = 0; j < RARCH_ANALOG_BIND_LIST_END; j++)
      {
         char _ident[128];
         const char *key_string = key_strings[j];
         unsigned remap_id      = settings->uints.input_remap_ids[i][j];
         unsigned keymap_id     = settings->uints.input_keymapper_ids[i][j];

         /* Only save modified values. One that is not mapped to anything
          * is, whether the core describes it or not: what it describes
          * goes by the port and the device. */
         if (remap_id != j)
         {
            fill_pathname_join_delim(_ident,
                  j < RARCH_FIRST_CUSTOM_BIND ? s1 : s3,
                  key_string, '_', sizeof(_ident));
            config_set_int(conf, _ident,
                  remap_id == RARCH_UNMAPPED ? -1 : (int)remap_id);
         }

         if (keymap_id != RETROK_UNKNOWN)
         {
            fill_pathname_join_delim(_ident, s2,
                  key_string, '_', sizeof(_ident));
            config_set_int(conf, _ident, keymap_id);
         }
      }

      _len = strlcpy_lit(s1, "input_libretro_device_p", sizeof(s1));
      strlcpy(s1 + _len, formatted_number, sizeof(s1) - _len);
      config_set_int(conf, s1, input_config_get_device(i));

      _len = strlcpy(s1, prefix, sizeof(s1));
      strlcpy_lit(s1 + _len, "_analog_dpad_mode", sizeof(s1) - _len);
      config_set_int(conf, s1, settings->uints.input_analog_dpad_mode[i]);

      /* a port a first press gave is not the user's choice: left
       * out, so the next press decides again */
      if (!input_first_press_assigned(i))
      {
         _len = strlcpy_lit(s1, "input_remap_port_p", sizeof(s1));
         strlcpy(s1 + _len, formatted_number, sizeof(s1) - _len);
         config_set_int(conf, s1, settings->uints.input_remap_ports[i]);
      }
   }

   /* Turbo fire settings */
   config_set_string(conf, "input_turbo_enable", settings->bools.input_turbo_enable ? "true" : "false");
   config_set_string(conf, "input_turbo_allow_dpad", settings->bools.input_turbo_allow_dpad ? "true" : "false");
   config_set_int(conf, "input_turbo_mode", settings->uints.input_turbo_mode);
   config_set_int(conf, "input_turbo_bind", settings->ints.input_turbo_bind);
   config_set_int(conf, "input_turbo_button", settings->uints.input_turbo_button);
   config_set_int(conf, "input_turbo_period", settings->uints.input_turbo_period);
   config_set_int(conf, "input_turbo_duty_cycle", settings->uints.input_turbo_duty_cycle);

   ret = config_file_write_synced(conf, path, true);
   config_file_free(conf);

   /* The remap in use, and written to as the content closes, is still
    * the one it was */
   if (!ret)
      return false;

   /* Cache remap file path
    * > Must guard against the case where
    *   runloop_st->name.remapfile itself
    *   is passed to this function... */
   if (runloop_st->name.remapfile != path)
   {
      if (runloop_st->name.remapfile)
         free(runloop_st->name.remapfile);
      runloop_st->name.remapfile = strdup(path);
   }

   return ret;
}
#endif

#if !defined(HAVE_DYNAMIC)
/* Salamander config file contains a single
 * entry (libretro_path), which is linked to
 * RARCH_PATH_CORE
 * > Used to select which core to load
 *   when launching a salamander build */

static bool config_file_salamander_get_path(char *s, size_t len)
{
   const char *rarch_config_path = g_defaults.path_config;

   if (rarch_config_path && *rarch_config_path)
      fill_pathname_resolve_relative(s,
            rarch_config_path,
            FILE_PATH_SALAMANDER_CONFIG,
            len);
   else
      strlcpy(s, FILE_PATH_SALAMANDER_CONFIG, len);

   return (s && *s);
}

void config_load_file_salamander(void)
{
   char config_path[PATH_MAX_LENGTH];
   config_file_t *config = NULL;

   config_path[0]   = '\0';

   /* Get config file path */
   if (!config_file_salamander_get_path(
         config_path, sizeof(config_path)))
      return;

   /* Open config file */
   if (!(config = config_file_new_from_path_to_string(config_path)))
      return;

   /* Read 'libretro_path' value and update
    * RARCH_PATH_CORE */
   RARCH_LOG("[Config] Loading salamander config from: \"%s\".\n",
         config_path);

   if (config_get_path(config, "libretro_path",
         config_path, sizeof(config_path))
       && *config_path
       && !string_is_equal(config_path, "builtin"))
      path_set(RARCH_PATH_CORE, config_path);

   config_file_free(config);
}

void config_save_file_salamander(void)
{
   config_file_t *conf       = NULL;
   const char *libretro_path = path_get(RARCH_PATH_CORE);
   char config_path[PATH_MAX_LENGTH];

   config_path[0] = '\0';

   if (   (!libretro_path || !*libretro_path)
       || string_is_equal(libretro_path, "builtin"))
      return;

   /* Get config file path */
   if (!config_file_salamander_get_path(
         config_path, sizeof(config_path)))
      return;

   /* Open config file */
   if (     !(conf = config_file_new_from_path_to_string(config_path))
         && !(conf = config_file_new_alloc())
      )
   {
      if (conf)
         config_file_free(conf);
      return;
   }

   /* Update config file */
   config_set_path(conf, "libretro_path", libretro_path);
   /* Leaving for another core: it stays marked, as salamander marks a
    * core it launches, until its frontend comes up. */
   if (frontend_driver_get_fork() != FRONTEND_FORK_NONE)
      config_set_path(conf, SALAMANDER_CONFIG_PENDING_KEY, libretro_path);

   /* Save config file
    * > Only one entry - no need to sort */
   if (config_file_write(conf, config_path, false))
      RARCH_LOG("[Config] Saving salamander config to: \"%s\".\n",
            config_path);
   else
      RARCH_ERR("[Config] Failed to create new salamander config file in: \"%s\".\n",
            config_path);

   if (conf)
      config_file_free(conf);
}

/* This frontend came up: the core salamander launched is not to be
 * passed over at the next boot. */
void config_clear_salamander_pending(void)
{
   config_file_t *conf = NULL;
   char config_path[PATH_MAX_LENGTH];
   char pending[PATH_MAX_LENGTH];

   if (!config_file_salamander_get_path(config_path, sizeof(config_path)))
      return;
   if (!(conf = config_file_new_from_path_to_string(config_path)))
      return;

   if (config_get_path(conf, SALAMANDER_CONFIG_PENDING_KEY,
            pending, sizeof(pending)))
   {
      config_unset(conf, SALAMANDER_CONFIG_PENDING_KEY);
      if (!config_file_write(conf, config_path, false))
         RARCH_ERR("[Config] Failed to update salamander config file in: \"%s\".\n",
               config_path);
   }

   config_file_free(conf);
}
#endif

bool input_config_bind_map_get_valid(unsigned bind_index)
{
   const struct input_bind_map *keybind =
      (const struct input_bind_map*)INPUT_CONFIG_BIND_MAP_GET(bind_index);
   return (keybind && keybind->valid);
}

unsigned input_config_bind_map_get_meta(unsigned bind_index)
{
   const struct input_bind_map *keybind =
      (const struct input_bind_map*)INPUT_CONFIG_BIND_MAP_GET(bind_index);
   if (!keybind)
      return 0;
   return keybind->meta;
}

const char *input_config_bind_map_get_base(unsigned bind_index)
{
   const struct input_bind_map *keybind =
      (const struct input_bind_map*)INPUT_CONFIG_BIND_MAP_GET(bind_index);
   if (!keybind)
      return NULL;
   return keybind->base;
}

const char *input_config_bind_map_get_desc(unsigned bind_index)
{
   const struct input_bind_map *keybind =
      (const struct input_bind_map*)INPUT_CONFIG_BIND_MAP_GET(bind_index);
   if (!keybind)
      return NULL;
   return msg_hash_to_str(keybind->desc);
}

uint8_t input_config_bind_map_get_retro_key(unsigned bind_index)
{
   const struct input_bind_map *keybind =
      (const struct input_bind_map*)INPUT_CONFIG_BIND_MAP_GET(bind_index);
   if (!keybind)
      return 0;
   return keybind->retro_key;
}

void input_config_reset_autoconfig_binds(unsigned port)
{
   unsigned i;
   input_sensor_map_t map;

   if (port >= MAX_USERS)
      return;

   input_autoconf_binds_none(port);
   input_autoconf_bind_names_free(port);

   /* Reset sensor axis map to default identity mapping */
   for (i = 0; i < 6; i++)
   {
      map.axes[i].source = (int8_t)i;
      map.axes[i].sign   = 1;
   }
   input_driver_set_sensor_map(port, &map);
   /* counted again once written: this can run on a task's thread while
    * the frontend polls */
   input_config_binds_changed();
}

/* Borrow from the profile during parsing, retaining config_get_array's limits. */
static const char *input_config_autoconfig_value(config_file_t *conf,
      const char *key, size_t limit)
{
   const struct config_entry_list *entry = config_get_entry(conf, key);
   if (entry && entry->value
         && (entry->value_len ? entry->value_len : strlen(entry->value)) < limit)
      return entry->value;
   return NULL;
}

void input_config_set_autoconfig_binds(unsigned port, void *data)
{
   static const char *sensor_keys[6] = {
      "input_sensor_accel_x", "input_sensor_accel_y", "input_sensor_accel_z",
      "input_sensor_gyro_x",  "input_sensor_gyro_y",  "input_sensor_gyro_z"
   };
   size_t i;
   config_file_t *config       = (config_file_t*)data;
   struct retro_keybind *binds     = NULL;
   const input_sensor_map_t *current;
   input_sensor_map_t map;

   if ((port >= MAX_USERS) || !config)
      return;

   binds  = input_autoconf_bind_edit(port, 0);

   for (i = 0; i < RARCH_BIND_LIST_END; i++)
   {
      const struct input_bind_map *keybind =
         (const struct input_bind_map*)INPUT_CONFIG_BIND_MAP_GET(i);
      if (keybind)
      {
         char str[256];
         const char *base = keybind->base;
         /* the names the profile gives it, if it gives any */
         struct input_bind_label got = { NULL, NULL };

         fill_pathname_join_delim(str, "input", base,  '_', sizeof(str));

         input_config_parse_joy_button(str, config, "input", base, &binds[i],
               &got);
         input_config_parse_joy_axis  (str, config, "input", base, &binds[i],
               &got);
         input_autoconf_bind_names_take(port, (unsigned)i, &got);
      }
   }

   /* Parse sensor axis map overrides from autoconfig profile */
   if (!(current = input_config_get_sensor_map(port)))
      return;
   map = *current;
   for (i = 0; i < 6; i++)
   {
      const char *value = input_config_autoconfig_value(config, sensor_keys[i], 16);
      if (value && (value[0] == '+' || value[0] == '-'))
      {
         int code = (int)strtol(value + 1, NULL, 0);
         if (code >= 0 && code <= 5)
         {
            map.axes[i].source = (int8_t)code;
            map.axes[i].sign   = (value[0] == '-') ? -1 : 1;
         }
      }
   }
   input_driver_set_sensor_map(port, &map);
   /* counted again once written: this can run on a task's thread while
    * the frontend polls */
   input_config_binds_changed();
}

static void input_config_set_mouse_button(struct retro_keybind *bind,
      const char *value)
{
   RETRO_KEYBIND_SET_MBUTTON(bind, NO_BTN);

   if (value[0] == 'w')
   {
      switch (value[1])
      {
         case 'u':
            RETRO_KEYBIND_SET_MBUTTON(bind, RETRO_DEVICE_ID_MOUSE_WHEELUP);
            break;
         case 'd':
            RETRO_KEYBIND_SET_MBUTTON(bind, RETRO_DEVICE_ID_MOUSE_WHEELDOWN);
            break;
         case 'h':
            switch (value[2])
            {
               case 'u':
                  RETRO_KEYBIND_SET_MBUTTON(bind, RETRO_DEVICE_ID_MOUSE_HORIZ_WHEELUP);
                  break;
               case 'd':
                  RETRO_KEYBIND_SET_MBUTTON(bind, RETRO_DEVICE_ID_MOUSE_HORIZ_WHEELDOWN);
                  break;
            }
            break;
      }
   }
   else
   {
      switch (atoi(value))
      {
         case 1:
            RETRO_KEYBIND_SET_MBUTTON(bind, RETRO_DEVICE_ID_MOUSE_LEFT);
            break;
         case 2:
            RETRO_KEYBIND_SET_MBUTTON(bind, RETRO_DEVICE_ID_MOUSE_RIGHT);
            break;
         case 3:
            RETRO_KEYBIND_SET_MBUTTON(bind, RETRO_DEVICE_ID_MOUSE_MIDDLE);
            break;
         case 4:
            RETRO_KEYBIND_SET_MBUTTON(bind, RETRO_DEVICE_ID_MOUSE_BUTTON_4);
            break;
         case 5:
            RETRO_KEYBIND_SET_MBUTTON(bind, RETRO_DEVICE_ID_MOUSE_BUTTON_5);
            break;
      }
   }
}

uint32_t input_config_users_named(const void *conf_data, bool *names)
{
   const struct config_entry_list *list;
   const config_file_t *conf = (const config_file_t*)conf_data;
   const uint32_t all        = (uint32_t)((((uint64_t)1) << MAX_USERS) - 1);
   /* The first one has the hotkeys too, which carry no number */
   uint32_t named            = 1;

   if (names)
      *names = false;

   for (list = conf->entries; list; list = list->next)
   {
      if (named == all && (!names || *names))
         break;
      if (!list->key || strncmp(list->key, "input_", STRLEN_CONST("input_")))
         continue;
      if (named != all && !strncmp(list->key + STRLEN_CONST("input_"),
               "player", STRLEN_CONST("player")))
      {
         const char *n = list->key + STRLEN_CONST("input_player");
         unsigned user;
         /* Generated keys have one or two digits and an underscore.
          * Preserve the old conversion for other spellings. */
         if (n[0] >= '0' && n[0] <= '9' && n[1] == '_')
            user = n[0] - '0';
         else if (n[0] >= '0' && n[0] <= '9'
               && n[1] >= '0' && n[1] <= '9' && n[2] == '_')
            user = (n[0] - '0') * 10 + n[1] - '0';
         else
            user = (unsigned)atoi(n);
         if (user >= 1 && user <= MAX_USERS)
            named |= (uint32_t)1 << (user - 1);
      }
      if (     names && !*names
            && string_ends_with_size(list->key, "_label",
                  list->key_len ? list->key_len : strlen(list->key),
                  STRLEN_CONST("_label")))
         *names = true;
   }
   return named;
}

size_t input_config_bind_key(char *s, size_t len, unsigned user, unsigned id)
{
   size_t _len;
   const struct input_bind_map *map;

   if (!input_config_bind_map_get_valid(id))
      return 0;
   map = (const struct input_bind_map*)INPUT_CONFIG_BIND_MAP_GET(id);
   if (!map->base || (map->meta && user))
      return 0;
   _len = map->meta ? STRLEN_CONST("input_")
                    : STRLEN_CONST("input_player1_") + (user >= 9);
   /* Reserve space for the longest suffix before writing any bytes. */
   if (!map->base_size || _len + map->base_size + STRLEN_CONST("_axis_label") > len)
      return 0;
   if (map->meta)
      memcpy(s, "input_", STRLEN_CONST("input_"));
   else
   {
      memcpy(s, "input_player", STRLEN_CONST("input_player"));
      if (user >= 9)
         s[_len - 3] = (char)('0' + (user + 1) / 10);
      s[_len - 2] = (char)('0' + (user + 1) % 10);
      s[_len - 1] = '_';
   }
   memcpy(s + _len, map->base, map->base_size);
   return _len + map->base_size - 1;
}

void input_config_read_bind(void *conf_data, char *key, size_t _len,
      size_t len, struct retro_keybind *bind, struct input_bind_label *names)
{
   const struct config_entry_list *entry;
   config_file_t *conf = (config_file_t*)conf_data;

   if (_len >= len || len - _len < (names ? sizeof("_axis_label") : sizeof("_axis")))
      return;
   if (     (entry = config_get_entry_len(conf, key, _len))
         && entry->value && *entry->value)
      RETRO_KEYBIND_SET_KEY(bind, input_config_translate_str_to_rk(
               entry->value, entry->value_len ? entry->value_len : strlen(entry->value)));
   /* The size check above covers every suffix. */
#define BIND_ENTRY(suffix) \
   (memcpy(key + _len, suffix, sizeof(suffix)), \
    config_get_entry_len(conf, key, _len + STRLEN_CONST(suffix)))
   entry = BIND_ENTRY("_btn");
   if (entry && entry->value)
      input_config_parse_joykey(entry->value, &bind->joykey);
   entry = BIND_ENTRY("_axis");
   if (entry && entry->value)
      input_config_parse_joyaxis(entry->value, &bind->joyaxis);
   entry = BIND_ENTRY("_mbtn");
   if (entry && entry->value)
      input_config_set_mouse_button(bind, entry->value);

   if (!names)
      return;
   entry = BIND_ENTRY("_btn_label");
   if (entry && entry->value && *entry->value)
      names->joykey  = strdup(entry->value);
   entry = BIND_ENTRY("_axis_label");
   if (entry && entry->value && *entry->value)
      names->joyaxis = strdup(entry->value);
#undef BIND_ENTRY
}

void input_config_parse_joy_axis(char *s,
      void *conf_data, const char *prefix,
      const char *axis, void *bind_data, void *label_data)
{
   struct input_bind_label *label = (struct input_bind_label*)label_data;
   const char *value;
   char key[64];
   config_file_t *conf             = (config_file_t*)conf_data;
   struct retro_keybind *bind      = (struct retro_keybind*)bind_data;
   struct config_entry_list *tmp_a = NULL;

   fill_pathname_join_delim(key, s, "axis", '_', sizeof(key));
   value = input_config_autoconfig_value(conf, key, 64);

   /* "nul" clears it; an axis read makes the bind a set one */
   if (     value
         && input_config_parse_joyaxis(value, &bind->joyaxis)
         && !string_is_equal(value, "nul"))
      RETRO_KEYBIND_SET_VALID(bind, true);

   fill_pathname_join_delim(key, s,
         "axis_label", '_', sizeof(key));

   tmp_a = config_get_entry(conf, key);

   if (tmp_a && tmp_a->value && *tmp_a->value)
   {
      if (label->joyaxis && *label->joyaxis)
         free(label->joyaxis);
      label->joyaxis = strdup(tmp_a->value);
   }
}

void input_config_parse_joy_button(
      char *s,
      void *data, const char *prefix,
      const char *btn, void *bind_data, void *label_data)
{
   struct input_bind_label *label = (struct input_bind_label*)label_data;
   const char *value;
   char key[64];
   config_file_t *conf             = (config_file_t*)data;
   struct retro_keybind *bind      = (struct retro_keybind*)bind_data;
   struct config_entry_list *tmp_a = NULL;
   fill_pathname_join_delim(key, s, "btn", '_', sizeof(key));
   value = input_config_autoconfig_value(conf, key, 64);
   if (value)
   {
      input_config_parse_joykey(value, &bind->joykey);
      /* any value but "nul" makes the bind a set one, read or not */
      if (!string_is_equal(value, "nul"))
         RETRO_KEYBIND_SET_VALID(bind, true);
   }
   fill_pathname_join_delim(key, s,
         "btn_label", '_', sizeof(key));
   tmp_a = config_get_entry(conf, key);
   if (tmp_a && tmp_a->value && *tmp_a->value)
   {
      if (label->joykey && *label->joykey)
         free(label->joykey);
      label->joykey = strdup(tmp_a->value);
   }
}

void retroarch_config_deinit(void)
{
#if defined(HAVE_CONFIGFILE) && defined(HAVE_MENU)
   config_baseline_deinit();
#endif
#ifdef HAVE_CONFIGFILE
   free(config_unread);
   config_unread = NULL;
#endif
   {
      int kind;
      for (kind = 0; kind < CONFIG_MISSED_KINDS; kind++)
         config_missed_clear((enum config_missed_kind)kind);
      for (kind = 0; kind < CONFIG_DIRS_AWAY; kind++)
         config_dir_away_set((enum config_dir_away_type)kind, NULL, NULL);
   }
   if (config_st)
   {
      free(config_st->media_extra);
      free(config_st);
   }
#ifdef HAVE_ASSET_MOUNTS
   file_archive_mount(0, NULL, NULL);
   file_archive_mount(1, NULL, NULL);
#endif
   config_st = NULL;
#if defined(HAVE_CONFIGFILE) && defined(HAVE_KEYCHAIN)
   keychain_deinit();
#endif
}

void retroarch_config_init(void)
{
   if (!config_st)
      config_st = (settings_t*)calloc(1, sizeof(settings_t));
}
