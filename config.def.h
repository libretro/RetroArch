/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2016 - Daniel De Matteis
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

#ifndef __CONFIG_DEF_H
#define __CONFIG_DEF_H

#include <boolean.h>
#include <audio/audio_resampler.h>

#ifdef __MACH__
#include <TargetConditionals.h>
#endif

#include "configuration.h"
#include "gfx/video_defines.h"
#include "input/input_defines.h"

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#ifdef HAVE_NETWORKING
#include "network/netplay/netplay_defines.h"
#endif

/* Required for 3DS display mode setting */
#if defined(_3DS)
#include <3ds.h>
#include "gfx/common/ctr_defines.h"
#endif

/* Required for OpenDingux IPU filter + refresh
 * rate settings */
#if defined(DINGUX)
#include "os/dingux/dingux_utils.h"
#endif

/* Required for 'show inputs on overlay' setting */
#if defined(HAVE_OVERLAY)
#include "../input/input_overlay.h"
#endif

/* Required for Steam enum settings */
#if defined(HAVE_MIST)
#include "steam/steam.h"
#endif

#if defined(HW_RVL)
#define MAX_GAMMA_SETTING 30
#elif defined(GEKKO)
#define MAX_GAMMA_SETTING 2
#else
#define MAX_GAMMA_SETTING 1
#endif

#if defined(XENON) || defined(_XBOX360) || defined(__PSL1GHT__) || defined(__PS3__)
#define DEFAULT_ASPECT_RATIO 1.7778f
#elif defined(_XBOX1) || defined(GEKKO) || defined(ANDROID)
#define DEFAULT_ASPECT_RATIO 1.3333f
#else
#define DEFAULT_ASPECT_RATIO 1.3333f
#endif

#define DEFAULT_VIEWPORT_BIAS_X 0.5
#define DEFAULT_VIEWPORT_BIAS_Y 0.5

#if defined(RARCH_MOBILE)
#define DEFAULT_VIEWPORT_BIAS_PORTRAIT_X 0.5
#define DEFAULT_VIEWPORT_BIAS_PORTRAIT_Y 0.0
#endif

#if defined(GEKKO)
#define DEFAULT_MOUSE_SCALE 1
#endif

#define DEFAULT_TOUCH_SCALE 1

#define DEFAULT_INPUT_STYLUS_PRESSURE_SENSITIVITY 70

#if defined(RARCH_MOBILE) || defined(HAVE_LIBNX) || defined(__WINRT__) || defined(__EMSCRIPTEN__) || defined (VITA)
#define DEFAULT_POINTER_ENABLE true
#else
#define DEFAULT_POINTER_ENABLE false
#endif

/* Certain platforms might have assets stored in the bundle that
 * we need to extract to a user-writable directory on first boot.
 *
 * Examples include: Android, iOS/OSX) */
#if defined(ANDROID) || defined(__APPLE__)
#define DEFAULT_BUNDLE_ASSETS_EXTRACT_ENABLE true
#else
#define DEFAULT_BUNDLE_ASSETS_EXTRACT_ENABLE false
#endif

#ifdef HAVE_MATERIALUI
/* Show icons to the left of each menu entry */
#define DEFAULT_MATERIALUI_ICONS_ENABLE true
/* Show boolean option ON/OFF icons */
#define DEFAULT_MATERIALUI_SWITCH_ICONS true
/* Show system-specific icons in the playlists tab */
#define DEFAULT_MATERIALUI_PLAYLIST_ICONS_ENABLE true
#endif

/* Material UI colour theme */
#define DEFAULT_MATERIALUI_THEME MATERIALUI_THEME_OZONE_DARK

/* Type of animation to use when performing menu transitions
 * > 'Auto' follows Material UI standards:
 *   - Slide when switching between parent menus (tabs)
 *   - Fade when changing levels in a menu
 * Note: Not wrapping this with a HAVE_MATERIALUI ifdef
 * because there's too much baggage involved... */
#define DEFAULT_MATERIALUI_TRANSITION_ANIM MATERIALUI_TRANSITION_ANIM_AUTO

/* Adjust menu padding etc. to better fit the
 * screen when using landscape layouts */
#if defined(RARCH_MOBILE)
#define DEFAULT_MATERIALUI_LANDSCAPE_LAYOUT_OPTIMIZATION MATERIALUI_LANDSCAPE_LAYOUT_OPTIMIZATION_DISABLED
#else
#define DEFAULT_MATERIALUI_LANDSCAPE_LAYOUT_OPTIMIZATION MATERIALUI_LANDSCAPE_LAYOUT_OPTIMIZATION_ALWAYS
#endif

/* Show/hide navigation bar
 * > When hidden, MaterialUI menu navigation
 *   behaves like RGUI */
#define DEFAULT_MATERIALUI_SHOW_NAV_BAR true

/* Reposition navigation bar to make better use
 * of screen space when using landscape layouts */
#define DEFAULT_MATERIALUI_AUTO_ROTATE_NAV_BAR true

/* Default portrait/landscape playlist view modes
 * (when thumbnails are enabled) */
#define DEFAULT_MATERIALUI_THUMBNAIL_VIEW_PORTRAIT MATERIALUI_THUMBNAIL_VIEW_PORTRAIT_LIST_SMALL
#define DEFAULT_MATERIALUI_THUMBNAIL_VIEW_LANDSCAPE MATERIALUI_THUMBNAIL_VIEW_LANDSCAPE_LIST_MEDIUM

/* Enable second thumbnail when using 'list view'
 * thumbnail views
 * Note: Second thumbnail will only be drawn if
 * display has sufficient horizontal real estate */
#if defined(RARCH_MOBILE)
#define DEFAULT_MATERIALUI_DUAL_THUMBNAIL_LIST_VIEW_ENABLE false
#else
#define DEFAULT_MATERIALUI_DUAL_THUMBNAIL_LIST_VIEW_ENABLE true
#endif

/* Draw solid colour 4:3 background when rendering
 * thumbnails
 * > Helps to unify menu appearance when viewing
 *   thumbnails of different sizes */
#define DEFAULT_MATERIALUI_THUMBNAIL_BACKGROUND_ENABLE true
#define DEFAULT_MENU_THUMBNAIL_BACKGROUND_ENABLE false

/* Play the audio track of animated WebM thumbnails (menu preview). */
#define DEFAULT_MENU_THUMBNAIL_PREVIEW_AUDIO false

/* Threads converting each frame of an animated WebM/MP4 thumbnail to
 * pixels; 1 keeps the conversion on the decode thread. */
#define DEFAULT_MENU_THUMBNAIL_PREVIEW_THREADS 1

#define DEFAULT_SCREEN_BRIGHTNESS 100

#define DEFAULT_CRT_SWITCH_RESOLUTION CRT_SWITCH_NONE

#define DEFAULT_CRT_SWITCH_RESOLUTION_SUPER 2560

/* SDL display server: 0 never, 1 only when the native server cannot switch modes, 2 always */
#define DEFAULT_VIDEO_SDL_DISPLAY_SERVER VIDEO_SDL_DISPLAY_SERVER_AUTO

#define DEFAULT_CRT_SWITCH_CENTER_ADJUST 0

#define DEFAULT_CRT_SWITCH_PORCH_ADJUST 0

#define DEFAULT_CRT_SWITCH_VERTICAL_ADJUST 0

#define DEFAULT_CRT_SWITCH_HIRES_MENU true

#define DEFAULT_HISTORY_LIST_ENABLE true

#define DEFAULT_PLAYLIST_ENTRY_RENAME true

#define DEFAULT_WIFI_ENABLE true

#define DEFAULT_ACCESSIBILITY_ENABLE false

#define DEFAULT_ACCESSIBILITY_NARRATOR_SPEECH_SPEED 5

/* espeak is the default narrator engine so existing setups are
 * unaffected. The enum lives in configuration.h. */
#define DEFAULT_ACCESSIBILITY_NARRATOR_ENGINE ACCESSIBILITY_NARRATOR_ENGINE_ESPEAK

#define DEFAULT_DRIVER_SWITCH_ENABLE true

#define DEFAULT_USER_LANGUAGE 0

#define DEFAULT_GAMEMODE_ENABLE true

#ifdef HAVE_LAKKA_SWITCH
#define DEFAULT_SWITCH_OC false
#define DEFAULT_SWITCH_CEC true
#define DEFAULT_BLUETOOTH_ERTM false
#define DEFAULT_REBOOT_FORCE_SELF_ON_UPDATE true
#endif

#if (defined(_WIN32) && !defined(_XBOX)) || (defined(__linux) && !defined(ANDROID) && !defined(HAVE_LAKKA)) || (defined(__MACH__) && !TARGET_OS_IPHONE) || defined(__EMSCRIPTEN__)
#define DEFAULT_MOUSE_ENABLE true
#else
#define DEFAULT_MOUSE_ENABLE false
#endif

#ifdef HAVE_CHEEVOS
#define DEFAULT_CHEEVOS_ENABLE false
#define DEFAULT_CHEEVOS_APPEARANCE_ANCHOR 0 /* CHEEVOS_APPEARANCE_ANCHOR_TOPLEFT */
#define DEFAULT_CHEEVOS_APPEARANCE_PADDING_AUTO true
#define DEFAULT_CHEEVOS_APPEARANCE_PADDING_H 0.0f
#define DEFAULT_CHEEVOS_APPEARANCE_PADDING_V 0.0f
#define DEFAULT_CHEEVOS_VISIBILITY_SUMMARY 1 /* RCHEEVOS_SUMMARY_HASCHEEVOS */
#define DEFAULT_CHEEVOS_VISIBILITY_UNLOCK true
#define DEFAULT_CHEEVOS_VISIBILITY_MASTERY true
#define DEFAULT_CHEEVOS_VISIBILITY_ACCOUNT true
#define DEFAULT_CHEEVOS_VISIBILITY_LBOARD_START true
#define DEFAULT_CHEEVOS_VISIBILITY_LBOARD_SUBMIT true
#define DEFAULT_CHEEVOS_VISIBILITY_LBOARD_CANCEL true
#define DEFAULT_CHEEVOS_VISIBILITY_LBOARD_TRACKERS true
#define DEFAULT_CHEEVOS_VISIBILITY_PROGRESS_TRACKER true
#endif

/* VIDEO */

#if defined(_XBOX360)
#define DEFAULT_GAMMA 1
#else
#define DEFAULT_GAMMA 0
#endif

/* Wii and Xbox: soften the picture (on the Wii, the composite
 * video trap filter). */
#define DEFAULT_SOFT_FILTER false

/* PS3: 720x576 output converted to 60 Hz. */
#define DEFAULT_PAL60_ENABLE false

/* Xbox: flicker filter strength, 0 (off) to 5. */
#define DEFAULT_FLICKER_FILTER 0

/* Windowed
 * Real x resolution = aspect * base_size * x scale
 * Real y resolution = base_size * y scale
 */
#define DEFAULT_SCALE 3

/* Fullscreen */

/* To start in Fullscreen, or not. */

#if defined(HAVE_STEAM) || defined(DINGUX) || defined(__WINRT__) || defined(WINAPI_FAMILY) && WINAPI_FAMILY == WINAPI_FAMILY_PHONE_APP
/* Start in fullscreen mode for Steam and Dingux
 * WinRT and Winapi Family builds */
#define DEFAULT_FULLSCREEN true
#else
#define DEFAULT_FULLSCREEN false
#endif

/* To use windowed mode or not when going fullscreen. */
#if defined(__WINRT__) || defined(WINAPI_FAMILY) && WINAPI_FAMILY == WINAPI_FAMILY_PHONE_APP
/* Do not use windowed mode for WinRT and Winapi Family builds on the Xbox UWP with fixed resolution shrinks the image into the left top corner of the screen with some libretro cores */
#define DEFAULT_WINDOWED_FULLSCREEN false
#else
#define DEFAULT_WINDOWED_FULLSCREEN true
#endif

/* Not platform-specific: how hard to push for exclusive fullscreen
 * where the platform lets the application decide. */
#define DEFAULT_VIDEO_FSE_NEGOTIATION VIDEO_FSE_RELAXED

/* Previews decoded on the GPU where the video driver can */
#define DEFAULT_VIDEO_HW_DECODE VIDEO_HW_DECODE_AUTO

/* Enable automatic switching of the screen refresh rate when using the specified screen mode(s),
 * based on running core/content */
#define DEFAULT_AUTOSWITCH_REFRESH_RATE AUTOSWITCH_REFRESH_RATE_EXCLUSIVE_FULLSCREEN
#define DEFAULT_AUTOSWITCH_PAL_THRESHOLD 54.50f

/* Which monitor to prefer. 0 is any monitor, 1 and up selects
 * specific monitors, 1 being the first monitor. */
#define DEFAULT_MONITOR_INDEX 0

/* Window */

/* DEFAULT_WINDOW_DECORATIONS:
   Whether to show the usual window decorations like border, titlebar etc. */
#ifdef WEBOS
#define DEFAULT_WINDOW_DECORATIONS false
#else
#define DEFAULT_WINDOW_DECORATIONS true
#endif

/* Amount of transparency to use for the main window.
 * 1 is the most transparent while 100 is opaque. */
#define DEFAULT_WINDOW_OPACITY 100

/* DEFAULT_WINDOW_SAVE_POSITIONS:
 * Whether to remember window positions
 * NOTE: Only enabled for desktop Windows
 * at present. */
#define DEFAULT_WINDOW_SAVE_POSITIONS false

/* Whether to use custom (fixed size)
 * window dimensions in windowed mode. */
#ifdef WEBOS
#define DEFAULT_WINDOW_CUSTOM_SIZE_ENABLE true
#else
#define DEFAULT_WINDOW_CUSTOM_SIZE_ENABLE false
#endif

/* Window dimensions when using a fixed size
 * window. A value of 0 disables fixed size
 * windows, using nominal dimensions of
 * window scale multiplied by the core
 * framebuffer size. */
#if defined(WEBOS)
#define DEFAULT_WINDOW_WIDTH  1920
#define DEFAULT_WINDOW_HEIGHT 1080
#else
#define DEFAULT_WINDOW_WIDTH  1280
#define DEFAULT_WINDOW_HEIGHT 720
#endif

/* Maximum auto-set window dimensions
 * when not using a fixed size window */
#define DEFAULT_WINDOW_AUTO_WIDTH_MAX  1920
#define DEFAULT_WINDOW_AUTO_HEIGHT_MAX 1080

/* Fitting the window to the display overrides the sizes above */
#define DEFAULT_WINDOW_FIT_DISPLAY false
#define DEFAULT_WINDOW_FIT_ASPECT_RATIO_IDX ASPECT_RATIO_FULL
#define DEFAULT_WINDOW_FIT_MARGIN 64

/* Fullscreen resolution. A value of 0 uses the desktop
 * resolution. */
#if defined(DINGUX)
#define DEFAULT_FULLSCREEN_X 320
#define DEFAULT_FULLSCREEN_Y 240
#elif defined(__WINRT__) || defined(WINAPI_FAMILY) && WINAPI_FAMILY == WINAPI_FAMILY_PHONE_APP
#define DEFAULT_FULLSCREEN_X 1920
#define DEFAULT_FULLSCREEN_Y 1080
#else
#define DEFAULT_FULLSCREEN_X 0
#define DEFAULT_FULLSCREEN_Y 0
#endif

#if defined(HAVE_WINDOW_OFFSET)
/* Screen offsets to center content in CTRs */
#define DEFAULT_WINDOW_OFFSET_X 0
#define DEFAULT_WINDOW_OFFSET_Y 0
#endif

/* Number of threads to use for video recording */
#define DEFAULT_VIDEO_RECORD_THREADS 2

#if defined(RARCH_CONSOLE)
#define DEFAULT_LOAD_DUMMY_ON_CORE_SHUTDOWN false
#else
#define DEFAULT_LOAD_DUMMY_ON_CORE_SHUTDOWN true
#endif

/* Specifies whether cores are allowed to
 * present core options in category submenus */
#define DEFAULT_CORE_OPTION_CATEGORY_ENABLE true

/* Specifies whether to cache core info
 * into a single (compressed) file for improved
 * load times on platforms with slow IO */
#if defined(__x86_64__) || defined(_M_X64)
#define DEFAULT_CORE_INFO_CACHE_ENABLE false
#else
#define DEFAULT_CORE_INFO_CACHE_ENABLE true
#endif

/* Specifies whether to ignore core info
 * savestate capabilities, allowing to
 * experiment with related features
 * (run ahead, rewind, etc) */
#define DEFAULT_CORE_INFO_SAVESTATE_BYPASS false

/* Specifies whether to 'reload' (fork and quit)
 * RetroArch when launching content with the
 * currently loaded core
 * > Only relevant on platforms without dynamic core
 *   loading support
 * > Setting this to 'false' will decrease loading
 *   times when required core is already running,
 *   but may cause stability issues (if core misbehaves) */
#ifndef HAVE_DYNAMIC
#define DEFAULT_ALWAYS_RELOAD_CORE_ON_RUN_CONTENT true
#endif

/* Forcibly disable composition.
 * Only valid on Windows Vista/7/8 for now. */
#define DEFAULT_DISABLE_COMPOSITION false

/* Video VSYNC (recommended) */
#define DEFAULT_VSYNC true

/* Scanline Sync specific */
#define DEFAULT_SCANLINE_SYNC        false
#define DEFAULT_SCANLINE_SYNC_OFFSET 0
#define MAXIMUM_SCANLINE_SYNC_OFFSET 3000

/* Vulkan specific */
#if defined(__PSL1GHT__) || defined(__PS3__)
/* RSX keeps the core behind each flip with two: lowest input latency */
#define DEFAULT_MAX_SWAPCHAIN_IMAGES 2
#else
#define DEFAULT_MAX_SWAPCHAIN_IMAGES 3
#endif
#define MINIMUM_MAX_SWAPCHAIN_IMAGES 2
#define MAXIMUM_MAX_SWAPCHAIN_IMAGES 4

/* D3D1x specific */
#if defined(__WINRT__) || defined(WINAPI_FAMILY) && WINAPI_FAMILY == WINAPI_FAMILY_PHONE_APP
#define DEFAULT_WAITABLE_SWAPCHAINS false
#else
#define DEFAULT_WAITABLE_SWAPCHAINS true
#endif
#define DEFAULT_MAX_FRAME_LATENCY 1
#define MAXIMUM_MAX_FRAME_LATENCY 4

/* GL specific */
#define DEFAULT_ADAPTIVE_VSYNC false

/* Hands SPIR-V shaders straight to the driver through GL_ARB_gl_spirv
 * rather than cross compiling them to GLSL. Off by default: the win is
 * on a cold driver shader cache, and at least one implementation caches
 * the cross compiled path far more effectively than the SPIR-V one, so
 * this is opt-in until there is per-driver data to key off. */
#define DEFAULT_VIDEO_GL_DIRECT_SPIRV false

/* Attempts to hard-synchronize CPU and GPU.
 * Can reduce latency at cost of performance. */
#define DEFAULT_HARD_SYNC false

/* Configures how many frames the GPU can run ahead of CPU.
 * 0: Syncs to GPU immediately.
 * 1: Syncs to previous frame.
 * 2: Etc ...
 */
#define DEFAULT_HARD_SYNC_FRAMES 0
#define MINIMUM_HARD_SYNC_FRAMES 0
#define MAXIMUM_HARD_SYNC_FRAMES 3

/* Sets how many milliseconds to delay after VSync before running the core.
 * Can reduce latency at cost of higher risk of stuttering.
 */
#define DEFAULT_FRAME_DELAY 0
#define MAXIMUM_FRAME_DELAY 99
#define DEFAULT_FRAME_DELAY_AUTO false

/* When true, the frame-time ring buffer that backs the "Estimated
 * Screen Refresh Rate" diagnostic + the AUTO-apply menu action is
 * sampled only when the runloop is in a "clean" steady state
 * (content running, not paused, not in fast-forward, not in
 * menu-with-paused-libretro, frame time within a sanity envelope
 * around the expected period).
 *
 * Disabled by default to preserve the existing measurement
 * behaviour and the reset toggles that depend on it.  When
 * enabled, the deviation in the diagnostic readout becomes a real
 * signal again (the polluting samples from sleep / menu / save /
 * load never enter the buffer in the first place), at the cost
 * of slower convergence after content load. */
#define DEFAULT_FRAME_TIME_SAMPLE_GATED false

/* Measure the refresh-rate estimate from the display's reported present
 * times rather than the frame loop. Off: the estimate keeps measuring
 * exactly what it always has. */
#define DEFAULT_FRAME_TIME_SAMPLE_FROM_DISPLAY false

/* When true, drains the 'Estimated Screen Refresh Rate' sample
 * buffer after fast-forward, save state, or load state -- events
 * whose timing doesn't reflect normal frame cadence and would
 * skew the deviation measurement.  Best-effort cleanup for users
 * who haven't enabled DEFAULT_FRAME_TIME_SAMPLE_GATED (which
 * prevents the contamination at the source).
 *
 * Replaces three separate per-event reset toggles
 * (frame_time_counter_reset_after_{fastforwarding,load_state,
 * save_state}).  Defaults to false to match the prior aggregate
 * behaviour (all three off). */
#define DEFAULT_FRAME_TIME_COUNTER_AUTO_RESET false

/* Duplicates frames for the purposes of running Shaders at a higher framerate
 * than content framerate. Requires running screen at multiple of 60hz, and
 * don't combine with Swap_interval > 1, or BFI. (Though BFI can be done in a shader
 * with multi-frame shaders.)
 */
#define DEFAULT_SHADER_SUBFRAMES 1

/* Divides implements basic rolling scanning of sub frames - does this simply by scrolling a
 * a scissor rect down the screen according to how many sub frames there are
 */
#define DEFAULT_SCAN_SUBFRAMES false

/* Inserts black frame(s) inbetween frames.
 * Useful for Higher Hz monitors (set to multiples of 60 Hz) who want to play 60 Hz
 * material with CRT-like motion clarity.
 */
#define DEFAULT_BLACK_FRAME_INSERTION 0

/* Black Frame Insertion Dark Frames.
 * Increase for more clarity at the cost of lower brightness. Adjusting can also eliminate
 * any temporary image retention if noticed. Only useful at 180hz or higher 60hz multiples,
 * as 120hz only has one total extra frame for BFI to work with.
 */
#define DEFAULT_BFI_DARK_FRAMES 1

/* Uses a custom swap interval for VSync.
 * Set this to effectively halve monitor refresh rate.
 */
#define DEFAULT_SWAP_INTERVAL 1

/* The range a swap interval may take, whether the user picks one or
 * 'Auto' derives it from the display/content ratio. The ceiling covers
 * the highest whole multiple a panel presents content at: 480 Hz
 * against 30 fps is 16, 360 Hz against 24 fps is 15.
 * runloop_video_swap_interval_for() reads it too, so the range offered
 * and the range derived cannot drift apart.
 */
#define MINIMUM_SWAP_INTERVAL 1
#define MAXIMUM_SWAP_INTERVAL 16

/* Worker threads a CPU video filter runs on; 0 (Automatic) uses one
 * per detected CPU core. */
#define DEFAULT_VIDEO_FILTER_THREADS 0
#define MAXIMUM_VIDEO_FILTER_THREADS 16

/* Threaded video: the core runs on one thread and the video driver
 * presents on another. Off by default, as it has always been; the
 * Switch and Android keep their own default. When it is on,
 * hardware-rendered cores follow it on every API that has a ring,
 * with no setting of their own. */
#if defined(HAVE_LIBNX) || defined(ANDROID)
#define DEFAULT_VIDEO_THREADED true
#else
#define DEFAULT_VIDEO_THREADED false
#endif

/* Pace repeated frames from the display's own report of when a present
 * reached it, where the driver or context can say. Off falls back to the
 * frontend clock, which is also what happens with no reporter. */
#define DEFAULT_VIDEO_PRESENT_TIMING_FROM_DISPLAY true

/* With threaded video, keep presenting the last frame at the display's
 * cadence while the core is late, instead of leaving the last present
 * on screen for longer. Needs a driver that can repeat a frame cheaply
 * (poke->present_last); ignored under BFI and shader sub-frames. */
#define DEFAULT_VIDEO_THREADED_PRESENT_REPEAT false

/* With threaded video, pace the core from the display: start each frame
 * as late as the next refresh allows given measured core and render
 * times. Off: the fixed-timer pacing threaded video always had. */
#define DEFAULT_VIDEO_THREADED_DISPLAY_PACING false

/* With display pacing, vsync off and a present that tears: release
 * each core frame on the display's vblank events instead of a timer.
 * Off: the timer. */
#define DEFAULT_VIDEO_THREADED_PACING_VBLANK false

/* Leave a frame the core marks as a repeat unpresented, so the display
 * sees the content's own frame rate. Off: every repeat is presented. */
#define DEFAULT_VIDEO_SKIP_DUPE_FRAMES false

/* The Direct3D 9 drivers on a Direct3D9Ex device: a window presented
 * through the flip model, and the frame latency settings honoured.
 * Off: the discard swap effect and the runtime's own queue, as before. */
#define DEFAULT_VIDEO_D3D9EX_PRESENT false

/* Screens a core sends as views may go to a window or display of their
 * own. Android puts them on a second display when there is one, the 3DS
 * on its bottom screen. */
#if defined(ANDROID) || defined(_3DS)
#define DEFAULT_VIDEO_WINDOWS_ENABLE true
#else
#define DEFAULT_VIDEO_WINDOWS_ENABLE false
#endif


#if defined(HAVE_THREADS)
#if defined(GEKKO) || defined(PSP) || defined(PS2) || defined(__PSL1GHT__)
/* For single-core consoles right now it's best to have this be disabled. */
#define DEFAULT_THREADED_DATA_RUNLOOP_ENABLE false
#else
#define DEFAULT_THREADED_DATA_RUNLOOP_ENABLE true
#endif
#else
#define DEFAULT_THREADED_DATA_RUNLOOP_ENABLE false
#endif

/* Off everywhere: pinning the main and audio threads to the fast
 * cores of a mixed-core part trades battery for latency, so it is
 * the user's call. */
#define DEFAULT_THREAD_PREFER_FAST_CORES false

/* Schedule the threaded video thread ahead of ordinary threads, never
 * real time; the main thread, which can run unthrottled, only when
 * asked. */
#define DEFAULT_VIDEO_THREAD_PRIORITY true
#define DEFAULT_MAIN_THREAD_PRIORITY false

/* Set to true if HW render cores should get their private context. */
#define DEFAULT_VIDEO_SHARED_CONTEXT false

/* Sets GC/Wii screen width. */
#define DEFAULT_VIDEO_VI_WIDTH 640

#ifdef GEKKO
/* Removes 480i flicker, smooths picture a little. */
#define DEFAULT_VIDEO_VFILTER true

/* Allow overscan to be corrected on displays that
 * do not have proper 'pixel perfect' scaling */
#define DEFAULT_VIDEO_OVERSCAN_CORRECTION_TOP 0
#define DEFAULT_VIDEO_OVERSCAN_CORRECTION_BOTTOM 0
#endif

/* Smooths picture. */
#if defined(_3DS) || defined(GEKKO) || defined(HW_RVL) || defined(PSP) || defined(VITA) || defined(SN_TARGET_PSP2) || defined(PS2) || defined(_XBOX) || defined(DINGUX)
#define DEFAULT_VIDEO_SMOOTH true
#else
#define DEFAULT_VIDEO_SMOOTH false
#endif

/* RSX (PS3) built-in CRT look for the game picture:
 * 0 off, 1 scanlines, 2 scanlines and an aperture-grille mask. */
#define DEFAULT_VIDEO_RSX_CRT 0

/* RSX (PS3): on an SD output, draw each game line on exactly two rows */
#define DEFAULT_VIDEO_RSX_CRT_TV false

/* Graphics context specific scaling */
#define DEFAULT_VIDEO_CTX_SCALING false

/* On resize and fullscreen, rendering area will stay 4:3 */
#define DEFAULT_FORCE_ASPECT true

/* Only applies to Android 9.0 (API 28) and up */
/* Choose if the screen will be able to write around the notch or not */
#define DEFAULT_NOTCH_WRITE_OVER_ENABLE false

/* Enable use of shaders */
#define DEFAULT_SHADER_ENABLE true

/* Which compiler builds slang passes in a build that carries both
 * rslc and the system's glslang + SPIRV-Cross: 0 rslc, 1 glslang. */
#define DEFAULT_VIDEO_SHADER_COMPILER 0

/* When enabled, shaders compile one pass per frame instead of
 * stalling for the entire preset.  Disable to force the legacy
 * synchronous (blocking) shader load path. */
#if defined(ANDROID)
#define DEFAULT_SHADER_DEFERRED_LOADING false
#else
#define DEFAULT_SHADER_DEFERRED_LOADING true
#endif

/* HDR output mode: 0 = off, 1 = HDR10, 2 = scRGB */
#define DEFAULT_VIDEO_HDR_MODE 0

/* Swapchain bit depth when HDR is off: 0 = auto (8), 1 = force 8, 2 = force 10.
 * Only meaningful in SDR; HDR dictates its own swapchain format. */
#define DEFAULT_VIDEO_SWAPCHAIN_BIT_DEPTH 0

/* Brightness of the SDR menu/overlay when composited into the HDR backbuffer */
#define DEFAULT_MENU_HDR_BRIGHTNESS_NITS 200.0f

/* The number of nits that paper white is at */
#define DEFAULT_VIDEO_HDR_PAPER_WHITE_NITS 200.0f

/* Peak luminance of the display, in nits. 1000 is the HDR10 reference peak and
 * roughly what mid-range HDR panels reach, so it is a safe default for a value
 * the frontend cannot query - no platform exposes it portably. */
#define DEFAULT_VIDEO_HDR_MAX_NITS 1000.0f
/* Off: the Peak Brightness setting is used as set, as it always was */
#define DEFAULT_VIDEO_HDR_USE_DISPLAY_PEAK false
/* Off: the Wayland compositor is told the frame is Windows-scRGB and
 * maps it as it always has */
#define DEFAULT_VIDEO_HDR_SEND_LUMINANCE false

/* Should we expand the colour gamut when using hdr */
#define DEFAULT_VIDEO_HDR_EXPAND_GAMUT 0

/* Enable a basic HDR scanline implementation which is the main reason for using HDR in RetroArch */
#define DEFAULT_VIDEO_HDR_SCANLINES true

/* Default to the largely standard RGB layout */
#define DEFAULT_VIDEO_HDR_SUBPIXEL_LAYOUT 0

/* When presets are saved they will be saved using the #reference
 * directive by default */
#define DEFAULT_VIDEO_SHADER_PRESET_SAVE_REFERENCE_ENABLE true

#define DEFAULT_SHADER_DELAY 0

/* Slang passes see this size as the first pass's SourceSize instead of
 * the frame's, so resolution-sensitive shaders treat a large frame like
 * a small one. */
#define DEFAULT_VIDEO_SHADER_SIMULATED_INPUT_RESOLUTION false
#define DEFAULT_VIDEO_SHADER_SIMULATED_INPUT_RESOLUTION_WIDTH 320
#define DEFAULT_VIDEO_SHADER_SIMULATED_INPUT_RESOLUTION_HEIGHT 240
#define MIN_VIDEO_SHADER_SIMULATED_INPUT_RESOLUTION_WIDTH 150
#define MAX_VIDEO_SHADER_SIMULATED_INPUT_RESOLUTION_WIDTH 1920
#define MIN_VIDEO_SHADER_SIMULATED_INPUT_RESOLUTION_HEIGHT 100
#define MAX_VIDEO_SHADER_SIMULATED_INPUT_RESOLUTION_HEIGHT 1440

/* Only scale in integer steps.
 * The base size depends on system-reported geometry and aspect ratio.
 * If video_force_aspect is not set, X/Y will be integer scaled independently.
 * Overscale rounds up instead of down, default is downscale.
 */
#define DEFAULT_SCALE_INTEGER false
#define DEFAULT_SCALE_INTEGER_AXIS 0
#define DEFAULT_SCALE_INTEGER_SCALING 0

/* Controls aspect ratio handling. */

/* 1:1 PAR */
#define DEFAULT_ASPECT_RATIO_AUTO false

#if defined(__PS3__)
/* Each game in its own shape (4:3, 8:7, 10:9...), not stretched to 16:9 */
#define DEFAULT_ASPECT_RATIO_IDX ASPECT_RATIO_CORE
#elif defined(_XBOX360)
#define DEFAULT_ASPECT_RATIO_IDX ASPECT_RATIO_16_9
#elif defined(PSP) || defined(_3DS) || defined(HAVE_LIBNX) || defined(VITA)
#define DEFAULT_ASPECT_RATIO_IDX ASPECT_RATIO_CORE
#elif defined(RARCH_CONSOLE)
#define DEFAULT_ASPECT_RATIO_IDX ASPECT_RATIO_4_3
#else
#define DEFAULT_ASPECT_RATIO_IDX ASPECT_RATIO_CORE
#endif

#if defined(DINGUX)
/* Enables aspect ratio correction (1:1 PAR) when
 * using the IPU hardware scaler in Dingux devices */
#define DEFAULT_DINGUX_IPU_KEEP_ASPECT true
/* Sets image filtering method when using the
 * IPU hardware scaler in Dingux devices */
#if defined(RETROFW)
#define DEFAULT_DINGUX_IPU_FILTER_TYPE DINGUX_IPU_FILTER_NEAREST
#else
#define DEFAULT_DINGUX_IPU_FILTER_TYPE DINGUX_IPU_FILTER_BICUBIC
#endif

#if defined(DINGUX_BETA)
/* Sets refresh rate of integral LCD panel
 * in Dingux devices */
#define DEFAULT_DINGUX_REFRESH_RATE DINGUX_REFRESH_RATE_60HZ
#endif
#if defined(RS90) || defined(MIYOO)
/* Sets image filtering method on the RS90
 * when integer scaling is disabled */
#define DEFAULT_DINGUX_RS90_SOFTFILTER_TYPE DINGUX_RS90_SOFTFILTER_POINT
#endif
#endif

/* Save configuration file on exit. */
#define DEFAULT_CONFIG_SAVE_ON_EXIT true

/* Save minimal configuration (only values that differ from defaults). */
#define DEFAULT_CONFIG_SAVE_MINIMAL false

/* Save active input remap file on exit/close content */
#define DEFAULT_REMAP_SAVE_ON_EXIT true

#define DEFAULT_SHOW_HIDDEN_FILES false
#define DEFAULT_CORE_SUGGEST_ALWAYS false

/* Initialise file browser with the last used start directory */
#define DEFAULT_USE_LAST_START_DIRECTORY false

#define DEFAULT_OVERLAY_BEHIND_MENU false

#define DEFAULT_OVERLAY_HIDE_IN_MENU true

/* Automatically disable overlays when a
 * controller is connected in port 1 */
#define DEFAULT_OVERLAY_HIDE_WHEN_GAMEPAD_CONNECTED false

#define DEFAULT_OVERLAY_SHOW_MOUSE_CURSOR false

#ifdef HAKCHI
#define DEFAULT_INPUT_OVERLAY_OPACITY 0.5f
#else
#define DEFAULT_INPUT_OVERLAY_OPACITY 0.7f
#endif

#define DEFAULT_INPUT_OVERLAY_SCALE_LANDSCAPE 1.0f
#define DEFAULT_INPUT_OVERLAY_ASPECT_ADJUST_LANDSCAPE 0.0f
#define DEFAULT_INPUT_OVERLAY_X_SEPARATION_LANDSCAPE 0.0f
#define DEFAULT_INPUT_OVERLAY_Y_SEPARATION_LANDSCAPE 0.0f
#define DEFAULT_INPUT_OVERLAY_X_OFFSET_LANDSCAPE 0.0f
#define DEFAULT_INPUT_OVERLAY_Y_OFFSET_LANDSCAPE 0.0f

#define DEFAULT_INPUT_OVERLAY_SCALE_PORTRAIT 1.0f
#define DEFAULT_INPUT_OVERLAY_ASPECT_ADJUST_PORTRAIT 0.0f
#define DEFAULT_INPUT_OVERLAY_X_SEPARATION_PORTRAIT 0.0f
#define DEFAULT_INPUT_OVERLAY_Y_SEPARATION_PORTRAIT 0.0f
#define DEFAULT_INPUT_OVERLAY_X_OFFSET_PORTRAIT 0.0f
#define DEFAULT_INPUT_OVERLAY_Y_OFFSET_PORTRAIT 0.0f

/* Draw the overlay on a touch screen of the device's own, apart from
 * the game's display, where the video driver has one */
#define DEFAULT_OVERLAY_TOUCH_SCREEN true

#if defined(RARCH_MOBILE)
#define DEFAULT_OVERLAY_AUTO_ROTATE true
#else
#define DEFAULT_OVERLAY_AUTO_ROTATE false
#endif

#if defined(RARCH_MOBILE)
#define DEFAULT_INPUT_OVERLAY_AUTO_SCALE true
#else
#define DEFAULT_INPUT_OVERLAY_AUTO_SCALE false
#endif

#if defined(RARCH_MOBILE)
#define DEFAULT_INPUT_OVERLAY_POINTER_ENABLE true
#else
#define DEFAULT_INPUT_OVERLAY_POINTER_ENABLE false
#endif

#define DEFAULT_INPUT_OVERLAY_ANALOG_RECENTER_ZONE 0

#define DEFAULT_INPUT_OVERLAY_LIGHTGUN_PORT -1
#define DEFAULT_INPUT_OVERLAY_LIGHTGUN_TRIGGER_ON_TOUCH true
#define DEFAULT_INPUT_OVERLAY_LIGHTGUN_TRIGGER_DELAY 1
#define DEFAULT_INPUT_OVERLAY_LIGHTGUN_MULTI_TOUCH_INPUT 0
#define DEFAULT_INPUT_OVERLAY_LIGHTGUN_ALLOW_OFFSCREEN true
#define DEFAULT_INPUT_OVERLAY_MOUSE_SPEED 1.0f
#define DEFAULT_INPUT_OVERLAY_MOUSE_HOLD_TO_DRAG true
#define DEFAULT_INPUT_OVERLAY_MOUSE_HOLD_MSEC 200
#define DEFAULT_INPUT_OVERLAY_MOUSE_DTAP_TO_DRAG false
#define DEFAULT_INPUT_OVERLAY_MOUSE_DTAP_MSEC 200
#define DEFAULT_INPUT_OVERLAY_MOUSE_SWIPE_THRESHOLD 1.0f
#define DEFAULT_INPUT_OVERLAY_MOUSE_ALT_TWO_TOUCH_INPUT OVERLAY_MOUSE_BTN_NONE

#ifdef UDEV_TOUCH_SUPPORT
#define DEFAULT_INPUT_TOUCH_VMOUSE_POINTER true
#define DEFAULT_INPUT_TOUCH_VMOUSE_MOUSE true
#define DEFAULT_INPUT_TOUCH_VMOUSE_TOUCHPAD true
#define DEFAULT_INPUT_TOUCH_VMOUSE_TRACKBALL false
#define DEFAULT_INPUT_TOUCH_VMOUSE_GESTURE true
#endif

#include "runtime_file_defines.h"
/* Outside the HAVE_MENU gate: the single-source setting rows in
 * configuration.c are expanded in every build, so the enums their
 * defaults name have to be visible without the menu too. */
#include "menu/menu_defines.h"
#ifdef HAVE_MENU
#define DEFAULT_MENU_CHANGED_SETTING_COLOR MENU_CHANGED_SETTING_COLOR_AUTO
#define DEFAULT_MENU_CHANGED_SETTING_SOURCE MENU_CHANGED_SETTING_SOURCE_CONFIG

#ifdef HAVE_LIBNX
#define DEFAULT_MENU_USE_PREFERRED_SYSTEM_COLOR_THEME true
#else
#define DEFAULT_MENU_USE_PREFERRED_SYSTEM_COLOR_THEME false
#endif

#ifdef HAVE_OZONE
#define DEFAULT_OZONE_COLOR_THEME "basic_black"
#define DEFAULT_OZONE_PADDING_FACTOR 1.0f
#define DEFAULT_OZONE_HEADER_ICON 1
#define DEFAULT_OZONE_HEADER_SEPARATOR 1
#define DEFAULT_OZONE_COLLAPSE_SIDEBAR false
#define DEFAULT_OZONE_SHOW_SIDEBAR true
#define DEFAULT_OZONE_SCROLL_CONTENT_METADATA false
#define DEFAULT_OZONE_THUMBNAIL_SCALE_FACTOR 1.0f
#define DEFAULT_OZONE_FONT_SCALE 0
#define DEFAULT_OZONE_FONT_SCALE_FACTOR_GLOBAL 1.0f
#define DEFAULT_OZONE_FONT_SCALE_FACTOR_TITLE 1.0f
#define DEFAULT_OZONE_FONT_SCALE_FACTOR_SIDEBAR 1.0f
#define DEFAULT_OZONE_FONT_SCALE_FACTOR_LABEL 1.0f
#define DEFAULT_OZONE_FONT_SCALE_FACTOR_SUBLABEL 1.0f
#define DEFAULT_OZONE_FONT_SCALE_FACTOR_TIME 1.0f
#define DEFAULT_OZONE_FONT_SCALE_FACTOR_FOOTER 1.0f
#endif

#if defined(HAVE_OZONE) || defined(HAVE_XMB)
#define DEFAULT_OZONE_TRUNCATE_PLAYLIST_NAME true
#define DEFAULT_OZONE_SORT_AFTER_TRUNCATE_PLAYLIST_NAME false
#endif

#define DEFAULT_SETTINGS_SHOW_DRIVERS true
#define DEFAULT_SETTINGS_SHOW_VIDEO true
#define DEFAULT_SETTINGS_SHOW_AUDIO true
#define DEFAULT_SETTINGS_SHOW_INPUT true
#define DEFAULT_SETTINGS_SHOW_LATENCY true
#define DEFAULT_SETTINGS_SHOW_CORE true
#define DEFAULT_SETTINGS_SHOW_CONFIGURATION true
#define DEFAULT_SETTINGS_SHOW_SAVING true
#define DEFAULT_SETTINGS_SHOW_LOGGING true
#define DEFAULT_SETTINGS_SHOW_FILE_BROWSER true
#define DEFAULT_SETTINGS_SHOW_FRAME_THROTTLE true
#define DEFAULT_SETTINGS_SHOW_RECORDING true
#define DEFAULT_SETTINGS_SHOW_CAMERA true
#define DEFAULT_SETTINGS_SHOW_ONSCREEN_DISPLAY true
#define DEFAULT_SETTINGS_SHOW_USER_INTERFACE true
#define DEFAULT_SETTINGS_SHOW_AI_SERVICE true
#define DEFAULT_SETTINGS_SHOW_ACCESSIBILITY true
#define DEFAULT_SETTINGS_SHOW_POWER_MANAGEMENT true
#define DEFAULT_SETTINGS_SHOW_ACHIEVEMENTS true
#define DEFAULT_SETTINGS_SHOW_BLUETOOTH true
#define DEFAULT_SETTINGS_SHOW_NETWORK true
#define DEFAULT_SETTINGS_SHOW_PLAYLISTS true
#define DEFAULT_SETTINGS_SHOW_USER true
#define DEFAULT_SETTINGS_SHOW_DIRECTORY true
#define DEFAULT_SETTINGS_SHOW_STEAM true
#define DEFAULT_SETTINGS_SHOW_SMB_CLIENT true

#define DEFAULT_QUICK_MENU_SHOW_RESUME_CONTENT true
#define DEFAULT_QUICK_MENU_SHOW_RESTART_CONTENT true
#define DEFAULT_QUICK_MENU_SHOW_CLOSE_CONTENT true
#define DEFAULT_QUICK_MENU_SHOW_TAKE_SCREENSHOT true
#define DEFAULT_QUICK_MENU_SHOW_SAVESTATE_SUBMENU true
#define DEFAULT_QUICK_MENU_SHOW_SAVE_LOAD_STATE true
#define DEFAULT_QUICK_MENU_SHOW_UNDO_SAVE_LOAD_STATE true
#define DEFAULT_QUICK_MENU_SHOW_REPLAY false
#define DEFAULT_QUICK_MENU_SHOW_ADD_TO_FAVORITES true
#define DEFAULT_QUICK_MENU_SHOW_ADD_TO_PLAYLIST false
#define DEFAULT_QUICK_MENU_SHOW_START_RECORDING true
#define DEFAULT_QUICK_MENU_SHOW_START_STREAMING true
#define DEFAULT_QUICK_MENU_SHOW_SET_CORE_ASSOCIATION true
#define DEFAULT_QUICK_MENU_SHOW_RESET_CORE_ASSOCIATION true
#define DEFAULT_QUICK_MENU_SHOW_CORE_OPTIONS true
#define DEFAULT_QUICK_MENU_SHOW_CORE_OPTIONS_FLUSH false
#define DEFAULT_QUICK_MENU_SHOW_CONTROLS true
#define DEFAULT_QUICK_MENU_SHOW_LATENCY true
#define DEFAULT_QUICK_MENU_SHOW_REWIND true
#define DEFAULT_QUICK_MENU_SHOW_OVERLAYS true
#define DEFAULT_QUICK_MENU_SHOW_CHEATS true
#define DEFAULT_QUICK_MENU_SHOW_SHADERS true
#define DEFAULT_QUICK_MENU_SHOW_INFORMATION true
#define DEFAULT_QUICK_MENU_SHOW_SAVE_CORE_OVERRIDES true
#define DEFAULT_QUICK_MENU_SHOW_SAVE_GAME_OVERRIDES true
#define DEFAULT_QUICK_MENU_SHOW_SAVE_CONTENT_DIR_OVERRIDES true
#ifdef HAVE_NETWORKING
#define DEFAULT_QUICK_MENU_SHOW_DOWNLOAD_THUMBNAILS true
#endif

#define DEFAULT_MENU_SHOW_ONLINE_UPDATER true
#if defined(HAVE_LAKKA) || defined(VITA)
#define DEFAULT_MENU_SHOW_CORE_UPDATER false
#else
#define DEFAULT_MENU_SHOW_CORE_UPDATER true
#endif
#define DEFAULT_MENU_SHOW_LOAD_CORE true
#define DEFAULT_MENU_SHOW_LOAD_CONTENT true
#ifdef HAVE_CDROM
#define DEFAULT_MENU_SHOW_LOAD_DISC true
#define DEFAULT_MENU_SHOW_DUMP_DISC true
#ifdef HAVE_LAKKA
#define DEFAULT_MENU_SHOW_EJECT_DISC true
#endif /* HAVE_LAKKA */
#endif
#define DEFAULT_MENU_SHOW_INFORMATION true
#define DEFAULT_MENU_SHOW_CONFIGURATIONS true
#if defined(ANDROID)
/* Android's navigation model expects the user to leave via Home or the
 * task switcher rather than an in-app control, and the Android TV
 * guidelines state outright that an exit item should not appear in the
 * menu. Default the entry off; the toggle stays available under
 * Settings -> User Interface -> Menu Item Visibility for anyone who
 * wants it back, and existing configs that already set the key are
 * left untouched. */
#define DEFAULT_MENU_SHOW_QUIT false
#else
#define DEFAULT_MENU_SHOW_QUIT true
#endif
#define DEFAULT_MENU_SHOW_RESTART true
#define DEFAULT_MENU_SHOW_REBOOT true
#define DEFAULT_MENU_SHOW_SHUTDOWN true
#ifdef HAVE_MIST
#define DEFAULT_MENU_SHOW_CORE_MANAGER_STEAM true
#endif
#define DEFAULT_MENU_SHOW_SUBLABELS true
#define DEFAULT_MENU_SHOW_SUBLABELS_CURRENT_SELECTION_ONLY false
#define DEFAULT_MENU_SHOW_CONFIRM true
#define DEFAULT_MENU_DYNAMIC_WALLPAPER_ENABLE true

#define DEFAULT_MENU_SCROLL_QUICK true
#define DEFAULT_MENU_SCROLL_FAST false
#define DEFAULT_MENU_SCROLL_DELAY 256

#define DEFAULT_KIOSK_MODE_ENABLE false
#define DEFAULT_MENU_HORIZONTAL_ANIMATION true
#define DEFAULT_MENU_SHOW_FULL_PATHS true

#define DEFAULT_MENU_TICKER_TYPE (TICKER_TYPE_LOOP)
#define DEFAULT_MENU_TICKER_SPEED 2.0f
#define DEFAULT_MENU_TICKER_SMOOTH true

/* Don't skip rendering assets based on the absence of other assets */
#define DEFAULT_MENU_IGNORE_MISSING_ASSETS false

#if defined(HAVE_THREADS)
#define DEFAULT_MENU_SAVESTATE_RESUME true
#else
#define DEFAULT_MENU_SAVESTATE_RESUME false
#endif

#define DEFAULT_MENU_INSERT_DISK_RESUME true
#define DEFAULT_MENU_AUTO_INSERT_DISK true

#define DEFAULT_QUIT_ON_CLOSE_CONTENT QUIT_ON_CLOSE_CONTENT_DISABLED

/* While the menu is active, supported drivers
 * will display a screensaver after SCREENSAVER_TIMEOUT
 * seconds of inactivity. A timeout of zero disables
 * the screensaver */
#if defined(WEBOS)
/* OLED TVs: blank an idle menu after 3 minutes */
#define DEFAULT_MENU_SCREENSAVER_TIMEOUT 180
#else
#define DEFAULT_MENU_SCREENSAVER_TIMEOUT 0
#endif

#if defined(HAVE_MATERIALUI) || defined(HAVE_XMB) || defined(HAVE_OZONE)
/* When menu screensaver is enabled, specifies
 * animation effect and animation speed */
#define DEFAULT_MENU_SCREENSAVER_ANIMATION MENU_SCREENSAVER_BLANK
#define DEFAULT_MENU_SCREENSAVER_ANIMATION_SPEED 1.0f
#endif

#define DEFAULT_CONTENT_SHOW_SETTINGS true
#define DEFAULT_CONTENT_SHOW_HISTORY true
#define DEFAULT_CONTENT_SHOW_FAVORITES true
#define DEFAULT_CONTENT_SHOW_FAVORITES_FIRST false
#if defined(__PS3__)
/* No pictures to browse on a PS3: no Images tab */
#define DEFAULT_CONTENT_SHOW_IMAGES false
#elif defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
#define DEFAULT_CONTENT_SHOW_IMAGES true
#endif
#define DEFAULT_CONTENT_SHOW_MUSIC false
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
#define DEFAULT_CONTENT_SHOW_VIDEO true
#endif

#if defined(__PS3__)
/* Import Content in the Main Menu: the system lists are seeded (0013),
 * so it needs no tab of its own among them */
#define DEFAULT_MENU_CONTENT_SHOW_ADD_ENTRY MENU_ADD_CONTENT_ENTRY_DISPLAY_MAIN_TAB
#else
#define DEFAULT_MENU_CONTENT_SHOW_ADD_ENTRY MENU_ADD_CONTENT_ENTRY_DISPLAY_PLAYLISTS_TAB
#endif

/* Share 'Import Content' values */
#if defined(HAVE_NETWORKING)
#if defined(_3DS)
#define DEFAULT_CONTENT_SHOW_NETPLAY MENU_ADD_CONTENT_ENTRY_DISPLAY_HIDDEN
#else
#define DEFAULT_CONTENT_SHOW_NETPLAY MENU_ADD_CONTENT_ENTRY_DISPLAY_PLAYLISTS_TAB
#endif
#endif

#define DEFAULT_CONTENT_SHOW_PLAYLISTS true
#define DEFAULT_CONTENT_SHOW_PLAYLIST_TABS true

#if defined(HAVE_LIBRETRODB)
#define DEFAULT_MENU_CONTENT_SHOW_EXPLORE true
#endif
#define DEFAULT_MENU_CONTENT_SHOW_CONTENTLESS_CORES MENU_CONTENTLESS_CORES_DISPLAY_SINGLE_PURPOSE

/* Shared with the Ozone driver. */
#if defined(HAVE_XMB) || defined(HAVE_OZONE)
#define DEFAULT_XMB_ANIMATION                      0
#endif
#ifdef HAVE_XMB
#define DEFAULT_XMB_VERTICAL_FADE_FACTOR           100
#define DEFAULT_XMB_SHOW_HORIZONTAL_LIST           true
#define DEFAULT_XMB_SHOW_TITLE_HEADER              true
#define DEFAULT_XMB_TITLE_ICONS                    true
#define DEFAULT_XMB_ENTRY_ICONS                    true
#define DEFAULT_XMB_SWITCH_ICONS                   true
#define DEFAULT_XMB_CURRENT_MENU_ICON              1
#define DEFAULT_XMB_TITLE_MARGIN                   3
#define DEFAULT_XMB_TITLE_MARGIN_HORIZONTAL_OFFSET 0
#define MAXIMUM_XMB_TITLE_MARGIN                   12
#define DEFAULT_XMB_ALPHA_FACTOR                   90
#define DEFAULT_XMB_RIBBON_OPACITY                 100

#define DEFAULT_MENU_FONT_COLOR_RED 255
#define DEFAULT_MENU_FONT_COLOR_GREEN 255
#define DEFAULT_MENU_FONT_COLOR_BLUE 255
#ifdef HAVE_ODROIDGO2
#define DEFAULT_XMB_MENU_LAYOUT 2
#else
#define DEFAULT_XMB_MENU_LAYOUT 0
#endif
#define DEFAULT_XMB_ICON_THEME XMB_ICON_THEME_MONOCHROME
#if defined(__PS3__)
#define DEFAULT_XMB_THEME XMB_THEME_DARK_PURPLE
#else
#define DEFAULT_XMB_THEME XMB_THEME_ELECTRIC_BLUE
#endif
#define DEFAULT_XMB_PLASTIC_EFFECT_ENABLE false
#define DEFAULT_XMB_RIBBON_BLOOM_ENABLE false
#define DEFAULT_XMB_RIBBON_PARTICLES_ENABLE false

#if defined(HAVE_LAKKA) || defined(__arm__) || defined(__PPC64__) || defined(__ppc64__) || defined(__powerpc64__) || defined(__powerpc__) || defined(__ppc__) || defined(__POWERPC__)
#define DEFAULT_XMB_SHADOWS_ENABLE false
#else
#define DEFAULT_XMB_SHADOWS_ENABLE true
#endif
#endif

#define DEFAULT_MENU_FRAMEBUFFER_OPACITY 0.900f
#define DEFAULT_MENU_WALLPAPER_OPACITY 0.900f
#define DEFAULT_MENU_FOOTER_OPACITY 1.000f
#define DEFAULT_MENU_HEADER_OPACITY 1.000f

#if defined(__PS3__)
/* The RSX driver has no menu shaders: XMB's plain background. */
#define DEFAULT_MENU_SHADER_PIPELINE XMB_SHADER_PIPELINE_WALLPAPER
#elif (defined(HAVE_OPENGLES2) && !defined(__EMSCRIPTEN__)) || (defined(__MACH__)  && defined(MAC_OS_X_VERSION_MAX_ALLOWED) && (MAC_OS_X_VERSION_MAX_ALLOWED < 101200))
#define DEFAULT_MENU_SHADER_PIPELINE XMB_SHADER_PIPELINE_SIMPLE_RIBBON
#else
#define DEFAULT_MENU_SHADER_PIPELINE XMB_SHADER_PIPELINE_RIBBON
#endif

#define DEFAULT_SHOW_ADVANCED_SETTINGS true

#define DEFAULT_RGUI_COLOR_THEME RGUI_THEME_CLASSIC_GREEN
#define DEFAULT_RGUI_TRANSPARENCY true

#define DEFAULT_RGUI_INLINE_THUMBNAILS false
#define DEFAULT_RGUI_SWAP_THUMBNAILS false

/* Dithering trades banding for a fine pattern, which is the better
 * bargain at normal menu scales.  It is magnified by the menu's
 * nearest-neighbour upscale though, so users running a large scale
 * factor may prefer it off. */
#define DEFAULT_RGUI_THUMBNAIL_DITHER true
#define DEFAULT_RGUI_THUMBNAIL_DOWNSCALER RGUI_THUMB_SCALE_POINT
#define DEFAULT_RGUI_THUMBNAIL_DELAY 0
#define DEFAULT_RGUI_INTERNAL_UPSCALE_LEVEL RGUI_UPSCALE_NONE
#define DEFAULT_RGUI_FULL_WIDTH_LAYOUT true
#define DEFAULT_RGUI_ASPECT RGUI_ASPECT_RATIO_4_3
#define DEFAULT_RGUI_ASPECT_LOCK RGUI_ASPECT_RATIO_LOCK_NONE
#define DEFAULT_RGUI_SHADOWS false

#define DEFAULT_PIX16_WIDESCREEN false
#define DEFAULT_PIX16_BOOT_SCREEN true
#define DEFAULT_PIX16_START_SCREEN true
#define DEFAULT_PIX16_SCREEN_ASKED false
#define DEFAULT_PIX16_BUTTON_STYLE PIX16_BUTTONS_PLAYSTATION
#define DEFAULT_PIX16_TRANSITION PIX16_TRANSITION_RANDOM
#define DEFAULT_PIX16_BACKGROUND PIX16_BACKGROUND_DIAMONDS
#define DEFAULT_PIX16_PALETTE PIX16_PALETTE_SIXTEEN
#define DEFAULT_PIX16_REDUCED_MOTION false
#define DEFAULT_RGUI_PARTICLE_EFFECT RGUI_PARTICLE_EFFECT_NONE
#define DEFAULT_RGUI_PARTICLE_EFFECT_SPEED 1.0f
#define DEFAULT_RGUI_PARTICLE_EFFECT_SCREENSAVER true
#define DEFAULT_RGUI_EXTENDED_ASCII false
#define DEFAULT_RGUI_SWITCH_ICONS true
#endif

#ifdef HAVE_MENU
#define DEFAULT_BLOCK_CONFIG_READ true
#else
#define DEFAULT_BLOCK_CONFIG_READ false
#endif

#define DEFAULT_GAME_SPECIFIC_OPTIONS true
#define DEFAULT_AUTO_OVERRIDES_ENABLE true
#define DEFAULT_AUTO_REMAPS_ENABLE true
#define DEFAULT_INITIAL_DISK_CHANGE_ENABLE true
#define DEFAULT_GLOBAL_CORE_OPTIONS false
#define DEFAULT_AUTO_SHADERS_ENABLE true

#define DEFAULT_SORT_SAVEFILES_ENABLE true
#define DEFAULT_SORT_SAVESTATES_ENABLE true
#define DEFAULT_SORT_SAVEFILES_BY_CONTENT_ENABLE false
#define DEFAULT_SORT_SAVESTATES_BY_CONTENT_ENABLE false
#define DEFAULT_SORT_SCREENSHOTS_BY_CONTENT_ENABLE false

#define DEFAULT_SAVESTATES_IN_CONTENT_DIR false
#define DEFAULT_SAVEFILES_IN_CONTENT_DIR false
#define DEFAULT_SYSTEMFILES_IN_CONTENT_DIR false
#define DEFAULT_SCREENSHOTS_IN_CONTENT_DIR false

#if defined(RS90) || defined(RETROFW) || defined(MIYOO) || defined(SWITCH) || defined(ORBIS) || defined(__WINRT__)
#define DEFAULT_MENU_TOGGLE_GAMEPAD_COMBO INPUT_COMBO_START_SELECT
#elif defined(_XBOX1) || defined(__PS3__) || defined(_XBOX360) || defined(DINGUX)
#define DEFAULT_MENU_TOGGLE_GAMEPAD_COMBO INPUT_COMBO_L3_R3
#elif defined(PS2) || defined(PSP)
#define DEFAULT_MENU_TOGGLE_GAMEPAD_COMBO INPUT_COMBO_HOLD_START
#elif defined(VITA)
#define DEFAULT_MENU_TOGGLE_GAMEPAD_COMBO INPUT_COMBO_L1_R1_START_SELECT
#elif TARGET_OS_TV
#define DEFAULT_MENU_TOGGLE_GAMEPAD_COMBO INPUT_COMBO_DOWN_Y_L_R
#else
#define DEFAULT_MENU_TOGGLE_GAMEPAD_COMBO INPUT_COMBO_NONE
#endif

#define DEFAULT_QUIT_GAMEPAD_COMBO INPUT_COMBO_NONE

#if defined(VITA)
#define DEFAULT_INPUT_BACKTOUCH_ENABLE false
#define DEFAULT_INPUT_BACKTOUCH_TOGGLE false
#endif

#if defined(ANDROID) || TARGET_OS_IPHONE
#define DEFAULT_OVERLAY_ENABLE_AUTOPREFERRED true
#else
#define DEFAULT_OVERLAY_ENABLE_AUTOPREFERRED false
#endif

#if defined(HAVE_OVERLAY)
#if defined(RARCH_MOBILE)
#define DEFAULT_OVERLAY_SHOW_INPUTS OVERLAY_SHOW_INPUT_TOUCHED
#else
#define DEFAULT_OVERLAY_SHOW_INPUTS OVERLAY_SHOW_INPUT_PHYSICAL
#endif
#endif

#define DEFAULT_OVERLAY_SHOW_INPUTS_PORT 0

#define DEFAULT_OVERLAY_DPAD_DIAGONAL_SENSITIVITY 80
#define DEFAULT_OVERLAY_ABXY_DIAGONAL_SENSITIVITY 50
/* How the overlay's D-pad and face buttons read a touch: the way its
 * centre lies (OVERLAY_CONTACT_METHOD_VECTOR), as they always have */
#define DEFAULT_OVERLAY_DPAD_METHOD 0
#define DEFAULT_OVERLAY_ABXY_METHOD 0
#define DEFAULT_OVERLAY_CONTACT_SCALE 100

/* The PS3 pad driver already puts the console's enter button on OK */
#if defined(HAVE_LIBNX) || defined(__PS3__)
#define DEFAULT_MENU_SWAP_OK_CANCEL_BUTTONS false
#else
#define DEFAULT_MENU_SWAP_OK_CANCEL_BUTTONS true
#endif

#define DEFAULT_MENU_SWAP_SCROLL_BUTTONS false
#define DEFAULT_MENU_SINGLECLICK_PLAYLISTS false
#define DEFAULT_MENU_ALLOW_TABS_BACK true

#if defined(WIIU)
#define DEFAULT_ALL_USERS_CONTROL_MENU true
#else
#define DEFAULT_ALL_USERS_CONTROL_MENU false
#endif

#define DEFAULT_CONFIRM_QUIT true
#define DEFAULT_CONFIRM_CLOSE true
#define DEFAULT_CONFIRM_RESET true

#define DEFAULT_LOG_TO_FILE false
#define DEFAULT_LOG_TO_FILE_TIMESTAMP false

/* Crop overscanned frames. */
#define DEFAULT_CROP_OVERSCAN true

/* Font size for on-screen messages. */
#if defined(DINGUX)
#define DEFAULT_FONT_SIZE 12
#elif defined(PS2)
#define DEFAULT_FONT_SIZE 16
#else
#define DEFAULT_FONT_SIZE 32
#endif

/* Offset for where messages will be placed on-screen.
 * Values are in range [0.0, 1.0]. */
#define DEFAULT_MESSAGE_POS_OFFSET_X 0.05f
#define DEFAULT_MESSAGE_POS_OFFSET_Y 0.05f

/* Color of the message.
 * RGB hex value. */
#define DEFAULT_MESSAGE_COLOR 0xffffff

#define DEFAULT_MESSAGE_BGCOLOR_ENABLE false
#define DEFAULT_MESSAGE_BGCOLOR_RED 0
#define DEFAULT_MESSAGE_BGCOLOR_GREEN 0
#define DEFAULT_MESSAGE_BGCOLOR_BLUE 0
#define DEFAULT_MESSAGE_BGCOLOR_OPACITY 1.0f

/* Record post-filtered (CPU filter) video,
 * rather than raw game output. */
#define DEFAULT_POST_FILTER_RECORD false

/* Screenshots named automatically. */
#define DEFAULT_AUTO_SCREENSHOT_FILENAME true

/* Screenshots post-shaded GPU output if available. */
#define DEFAULT_GPU_SCREENSHOT false

/* Record post-shaded GPU output instead of raw game footage if available. */
#define DEFAULT_GPU_RECORD false

/* Drop recorded video frames when the encoder queue is full, instead
 * of stalling the frontend until it drains. */
#define DEFAULT_VIDEO_RECORD_ALLOW_FRAME_DROP true

/* Record only the game: GPU recordings leave out the menu, OSD,
 * widgets and overlays, and menu time is left out of recordings. */
#define DEFAULT_VIDEO_RECORD_GAME_ONLY false

/* Use a hardware H.264 encoder for recording/streaming when the FFmpeg
 * build has one that works, falling back to libx264. */
#ifdef HAVE_LAKKA_SWITCH
#define DEFAULT_VIDEO_RECORD_HW_ENCODER true
#else
#define DEFAULT_VIDEO_RECORD_HW_ENCODER false
#endif

/* Depth of the recording video queue, in frames. */
#define DEFAULT_VIDEO_RECORD_FIFO_FRAMES 32
#define MIN_VIDEO_RECORD_FIFO_FRAMES 8
#define MAX_VIDEO_RECORD_FIFO_FRAMES 128

/* Watch shader files for changes and auto-apply as necessary. */
#define DEFAULT_VIDEO_SHADER_WATCH_FILES false

/* Initialise file browser with last used directory
 * when selecting shader presets/passes via the menu,
 * and step the next/prev shader hotkeys from the
 * loaded preset instead of the shader directory root */
#define DEFAULT_VIDEO_SHADER_REMEMBER_LAST_DIR true

/* OSD-messages. */
#define DEFAULT_FONT_ENABLE true

/* The accurate refresh rate of your monitor (Hz).
 * This is used to calculate audio input rate with the formula:
 * audio_input_rate = game_input_rate * display_refresh_rate /
 * game_refresh_rate.
 *
 * If the implementation does not report any values,
 * NTSC defaults will be assumed for compatibility.
 * This value should stay close to 60Hz to avoid large pitch changes.
 * If your monitor does not run at 60Hz, or something close to it,
 * disable VSync, and leave this at its default. */
#ifdef _3DS
#define DEFAULT_REFRESH_RATE ((32730.0f * 8192.0f) / 4481134.0f)
#elif defined(RARCH_CONSOLE)
#define DEFAULT_REFRESH_RATE (60 / 1.001f)
#else
#define DEFAULT_REFRESH_RATE (60)
#endif
#define DEFAULT_CRT_REFRESH_RATE (DEFAULT_REFRESH_RATE)

/* Allow games to set rotation. If false, rotation requests are
 * honored, but ignored.
 * Used for setups where one manually rotates the monitor. */
#define DEFAULT_ALLOW_ROTATE true

#ifdef _3DS
/* Enable New3DS clock and L2 cache */
#define DEFAULT_NEW_3DS_SPEEDUP_ENABLE true
/* Enable bottom LCD screen */
#define DEFAULT_VIDEO_3DS_LCD_BOTTOM true
/* Sets video display mode (3D, 2D, etc.) */
#define DEFAULT_VIDEO_3DS_DISPLAY_MODE CTR_VIDEO_MODE_3D

#define DEFAULT_BOTTOM_FONT_ENABLE true
#define DEFAULT_BOTTOM_FONT_COLOR 255
#define DEFAULT_BOTTOM_FONT_SCALE 1.48f
#endif

#ifdef WIIU
/* On Wii U, whether to optimize for the native TV resolution
 * or exactly 2x the Wii U GamePad resolution. */
#define DEFAULT_WIIU_PREFER_DRC false
#endif

/* AUDIO */

/* Will enable audio or not. */
#define DEFAULT_AUDIO_ENABLE true

/* Enable menu audio sounds. */
#define DEFAULT_AUDIO_ENABLE_MENU false
#define DEFAULT_AUDIO_ENABLE_MENU_OK false
#define DEFAULT_AUDIO_ENABLE_MENU_CANCEL false
#define DEFAULT_AUDIO_ENABLE_MENU_NOTICE false
#define DEFAULT_AUDIO_ENABLE_MENU_BGM    false
#define DEFAULT_AUDIO_ENABLE_MENU_SCROLL false

#ifdef HAVE_GFX_WIDGETS
#define DEFAULT_MENU_ENABLE_WIDGETS true
#else
#define DEFAULT_MENU_ENABLE_WIDGETS false
#endif

/* Display an animation when loading content
 * > Currently implemented only as a widget */
#define DEFAULT_MENU_SHOW_LOAD_CONTENT_ANIMATION DEFAULT_MENU_ENABLE_WIDGETS

/* Display a notification when successfully
 * connecting/disconnecting an autoconfigured
 * controller
 * > Disabled by default on the Switch */
#if defined(HAVE_LIBNX) && defined(HAVE_GFX_WIDGETS)
#define DEFAULT_NOTIFICATION_SHOW_AUTOCONFIG false
#else
#define DEFAULT_NOTIFICATION_SHOW_AUTOCONFIG true
#endif

/* Display a notification when controller
 * autoconfiguration fails. */
#define DEFAULT_NOTIFICATION_SHOW_AUTOCONFIG_FAILS true

/* Display a notification when cheats are being
 * applied */
#define DEFAULT_NOTIFICATION_SHOW_CHEATS_APPLIED true

/* Display a notification when applying an
 * IPS/BPS/UPS/Xdelta patch file */
#define DEFAULT_NOTIFICATION_SHOW_PATCH_APPLIED true

#ifdef HAVE_CORE_SIGNING_TEST_KEY
/* Display the reminder that this build trusts
 * a test signing key */
#define DEFAULT_NOTIFICATION_SHOW_CORE_SIGNING_TEST_KEY true
#endif

/* Display a notification when loading an
 * input remap file */
#define DEFAULT_NOTIFICATION_SHOW_REMAP_LOAD true

/* Display a notification when loading a
 * configuration override file */
#define DEFAULT_NOTIFICATION_SHOW_CONFIG_OVERRIDE_LOAD true

/* Display a notification when automatically restoring
 * at launch the last used disk of multi-disk content */
#define DEFAULT_NOTIFICATION_SHOW_SET_INITIAL_DISK true

/* Display disc control notifications */
#define DEFAULT_NOTIFICATION_SHOW_DISK_CONTROL true

/* Display save state notifications */
#define DEFAULT_NOTIFICATION_SHOW_SAVE_STATE true

/* Display a notification when fast forwarding
 * content */
#define DEFAULT_NOTIFICATION_SHOW_FAST_FORWARD true

#if defined(HAVE_SCREENSHOTS)
/*Display a notification when taking a screenshot*/
#define DEFAULT_NOTIFICATION_SHOW_SCREENSHOT true

/*Desired duration of the screenshot notification*/
#define DEFAULT_NOTIFICATION_SHOW_SCREENSHOT_DURATION 0

/* Display a white flashing effect with the desired
 * duration when taking a screenshot*/
#define DEFAULT_NOTIFICATION_SHOW_SCREENSHOT_FLASH 0
#endif

/* Display a notification when setting the refresh rate*/
#if defined(_3DS) || (defined(DINGUX) && defined(DINGUX_BETA))
/* 3DS and OpenDingux Beta devices set refresh rate
 * on gfx driver init - set default notification
 * state to 'false' in order to avoid OSD log spam */
#define DEFAULT_NOTIFICATION_SHOW_REFRESH_RATE false
#else
#define DEFAULT_NOTIFICATION_SHOW_REFRESH_RATE true
#endif

#ifdef HAVE_NETWORKING
#define DEFAULT_NOTIFICATION_SHOW_NETPLAY_EXTRA false
#endif

#ifdef HAVE_MENU
#define DEFAULT_NOTIFICATION_SHOW_WHEN_MENU_IS_ALIVE false
#endif

/* Output samplerate. */
#if defined(GEKKO) || defined(MIYOO)
#define DEFAULT_OUTPUT_RATE 32000
#define DEFAULT_INPUT_RATE  32000
#elif defined(_3DS) || defined(RETROFW)
#define DEFAULT_OUTPUT_RATE 32730
#define DEFAULT_INPUT_RATE  32730
#elif defined(__EMSCRIPTEN__)
#define DEFAULT_OUTPUT_RATE 44100
#define DEFAULT_INPUT_RATE  44100
#else
#define DEFAULT_OUTPUT_RATE 48000
#define DEFAULT_INPUT_RATE  48000
#endif

/* Audio device (e.g. hw:0,0 or /dev/audio). If NULL, will use defaults. */
/* The floor applied to the audio latency setting before any driver
 * sees it, in milliseconds. Eight is what it was fixed at, and the
 * reason it existed: zero used to reach the drivers and each handled
 * it differently. Lower it and an exclusive-mode driver - WASAPI,
 * ASIO, WDM-KS - will negotiate a shorter period with the device
 * where the device allows one; a driver that cannot goes no lower
 * than its own hardware floor either way. */
#define DEFAULT_AUDIO_LATENCY_FLOOR 8

#define DEFAULT_AUDIO_DEVICE NULL

/* Desired audio latency in milliseconds. Might not be honored
 * if driver can't provide given latency. */
#if defined(ANDROID) || defined(RETROFW) || defined(MIYOO) || (defined(__EMSCRIPTEN__) && defined(HAVE_AL))
/* For most Android devices, 64ms is way too low. */
#define DEFAULT_OUT_LATENCY 128
#define DEFAULT_IN_LATENCY 128
#else
#define DEFAULT_OUT_LATENCY 64
#define DEFAULT_IN_LATENCY 64
#endif

/* Will sync audio. (recommended) */
#define DEFAULT_AUDIO_SYNC true

/* Run the audio pipeline (convert, DSP, resample, volume) on the audio
 * thread instead of inside the frame.
 *
 * On wherever there are threads to run it on. The latency is the same
 * as the frame-synchronous path at any Audio Latency setting - the
 * pipeline moves off the frame, it does not add a buffer - while rate
 * control gets measured at the device's own pace instead of once a
 * frame, and the resampler leaves the frame budget.
 *
 * Nothing here forces it on a driver that cannot take it: audio_driver
 * requires wait_writable() and no core audio callback, and falls back
 * to the inline path with a log line otherwise, so this is the default
 * for the drivers that can and a no-op for the rest. */
#if defined(HAVE_THREADS)
#define DEFAULT_AUDIO_THREADED_PIPELINE true
#else
#define DEFAULT_AUDIO_THREADED_PIPELINE false
#endif

/* The threaded pipeline's queue held to the frame-synchronous path's:
 * see audio_driver_pipe_cap_frames(). Off, rate control holds the
 * device near full with a publish on top, and an audio-paced core is
 * held only by a full ring. */
#define DEFAULT_AUDIO_PIPELINE_FILL_CAP true

/* Ask the OS to schedule the audio thread ahead of the rest of the
 * frontend. Best effort: a system that refuses keeps the default
 * priority. On wherever there is an audio thread to raise. */
#if defined(HAVE_THREADS)
#define DEFAULT_AUDIO_THREAD_PRIORITY true
#else
#define DEFAULT_AUDIO_THREAD_PRIORITY false
#endif

/* Audio rate control. */
#if !defined(RARCH_CONSOLE)
#define DEFAULT_RATE_CONTROL true
#else
#define DEFAULT_RATE_CONTROL false
#endif

/* Rate control delta. Defines how much rate_control
 * is allowed to adjust input rate. */
#define DEFAULT_RATE_CONTROL_DELTA  0.005f

/* Maximum timing skew. Defines how much adjust_system_rates
 * is allowed to adjust input rate. */
#define DEFAULT_MAX_TIMING_SKEW  0.05f

/* Default audio volume in dB. (0.0 dB == unity gain). */
#define DEFAULT_AUDIO_VOLUME 0.0f

/* Default audio volume of the audio mixer in dB. (0.0 dB == unity gain). */
#define DEFAULT_AUDIO_MIXER_VOLUME 0.0f

#ifdef HAVE_WASAPI
/* WASAPI defaults */
#define DEFAULT_WASAPI_EXCLUSIVE_MODE false
#define DEFAULT_WASAPI_FLOAT_FORMAT false
/* Automatic shared mode buffer */
#define DEFAULT_WASAPI_SH_BUFFER_LENGTH 0
#endif

#if TARGET_OS_IOS
/* Respect silent mode (false will render audio in silent mode) */
#define DEFAULT_AUDIO_RESPECT_SILENT_MODE true
#endif

/* Automatically mute audio when fast forward is enabled. */
#define DEFAULT_AUDIO_FASTFORWARD_MUTE false
/* Speed up audio to match fast forward speed up. */
#define DEFAULT_AUDIO_FASTFORWARD_SPEEDUP false
/* Apply fast-forward audio handling to cores that render audio
 * through their own callback. Off keeps their audio at real time,
 * as stable RetroArch always did. */
#define DEFAULT_AUDIO_FASTFORWARD_CALLBACK false
/* When a core outputs 16-bit integer audio, the deterministic
 * fixed-point (int16) resampler variant of the selected backend
 * (sinc, nearest, or CC) can be preferred over the float one for any
 * needed resampling, avoiding the s16<->float round-trip
 * (bit-reproducible). Opt-in; the float path remains the default. */
#define DEFAULT_AUDIO_FASTPATH_S16 false
/* Requested output sample format for negotiable audio drivers:
 * AUDIO_FORMAT_NEGOTIATION_INT16 (0) or AUDIO_FORMAT_NEGOTIATION_FLOAT (1).
 * Float by default, matching RetroArch's historical driver behaviour. */
#define DEFAULT_AUDIO_FORMAT_NEGOTIATION AUDIO_FORMAT_NEGOTIATION_FLOAT

/* Speaker layout to open the output device with: 0 stereo, the
 * pipeline as it always was; 1 quad, 2 5.1, 3 5.1 with the rear pair
 * at the sides, 4 7.1 - upmixed from the stereo mix. */
#define DEFAULT_AUDIO_OUTPUT_LAYOUT 0

/* Headphone virtual surround on a stereo device: off; it is for
 * headphones and narrows the stereo on speakers. */
#define DEFAULT_AUDIO_HEADPHONE_VIRTUAL_SURROUND false
/* Automatically mute audio when rewind is enabled. */
#define DEFAULT_AUDIO_REWIND_MUTE false

#ifdef HAVE_MICROPHONE
/* Microphone support */
#define DEFAULT_MICROPHONE_ENABLE true
#define DEFAULT_MICROPHONE_DEVICE NULL

#ifdef HAVE_WASAPI
#define DEFAULT_WASAPI_MICROPHONE_SH_BUFFER_LENGTH 0
#endif
#endif

/* MISC */

/* Enables displaying the current frames per second. */
#define DEFAULT_FPS_SHOW false

/* FPS display will be updated at the set interval (in frames) */
#define DEFAULT_FPS_UPDATE_INTERVAL 256

/* Memory status display will be updated at the set interval (in frames) */
#define DEFAULT_MEMORY_UPDATE_INTERVAL 256

/* Enables displaying the current frame count. */
#define DEFAULT_FRAMECOUNT_SHOW false

/* Includes displaying the current memory usage/total with FPS/Frames. */
#define DEFAULT_MEMORY_SHOW false

/* Displays the current time in the preferred format. */
#define DEFAULT_TIME_SHOW TIME_SHOW_OFF

/* Enables displaying various timing statistics. */
#define DEFAULT_STATISTICS_SHOW false
#define DEFAULT_STATISTICS_HIDE_IN_MENU true

/* Enables displaying the current netplay room ping. */
#define DEFAULT_NETPLAY_PING_SHOW false

/* Enables use of rewind. This will incur some memory footprint
 * depending on the save state buffer. */
#define DEFAULT_REWIND_ENABLE false

/* When set, any time a cheat is toggled it is immediately applied. */
#define DEFAULT_APPLY_CHEATS_AFTER_TOGGLE false

/* When set, all enabled cheats are auto-applied when a game is loaded. */
#define DEFAULT_APPLY_CHEATS_AFTER_LOAD false


#if defined(RETROFW) || defined(MIYOO)
/*RETROFW jz4760 has significant slowdown with default settings */
#define DEFAULT_REWIND_BUFFER_SIZE (1 << 20)
#define DEFAULT_REWIND_BUFFER_SIZE_STEP 1
#define DEFAULT_REWIND_GRANULARITY 6
#else
/* The buffer size for the rewind buffer. This needs to be about
 * 15-20MB per minute. Very game dependant. */
#define DEFAULT_REWIND_BUFFER_SIZE (20 << 20) /* 20MiB */

/* The amount of MB to increase/decrease the rewind_buffer_size when it is changed via the UI. */
#define DEFAULT_REWIND_BUFFER_SIZE_STEP 10 /* 10MB */

/* How many frames to rewind at a time. */
#define DEFAULT_REWIND_GRANULARITY 1
#endif

/* Pause gameplay when window loses focus. */
#define DEFAULT_PAUSE_NONACTIVE true

/* Pause gameplay when controller disconnects. */
#define DEFAULT_PAUSE_ON_DISCONNECT false

/* Saves non-volatile SRAM at a regular interval.
 * It is measured in seconds. A value of 0 disables autosave. */
#if defined(__i386__) || defined(__i486__) || defined(__i686__) || defined(__x86_64__) || defined(_M_X64) || defined(_WIN32) || TARGET_OS_OSX || defined(ANDROID) || TARGET_OS_IPHONE || defined(DINGUX)
/* Flush to file every 10 seconds on modern platforms by default */
#define DEFAULT_AUTOSAVE_INTERVAL 10
#else
/* Default to disabled on I/O-constrained platforms */
#define DEFAULT_AUTOSAVE_INTERVAL 0
#endif

/* Netplay lobby filters */
#define DEFAULT_NETPLAY_SHOW_ONLY_CONNECTABLE     true
#define DEFAULT_NETPLAY_SHOW_ONLY_INSTALLED_CORES false
#define DEFAULT_NETPLAY_SHOW_PASSWORDED           true

/* Publicly announce netplay */
#if defined(__PS3__)
/* Off on the PS3: hosting is meant for a home network first, and a room
 * should only reach the public lobby when the player asks for it. */
#define DEFAULT_NETPLAY_PUBLIC_ANNOUNCE false
#else
#define DEFAULT_NETPLAY_PUBLIC_ANNOUNCE true
#endif

/* Start netplay in spectator mode */
#define DEFAULT_NETPLAY_START_AS_SPECTATOR false

/* Netplay chat fading toggle */
#define DEFAULT_NETPLAY_FADE_CHAT true

/* Netplay chat colors */
#define DEFAULT_NETPLAY_CHAT_COLOR_NAME 0x008000
#define DEFAULT_NETPLAY_CHAT_COLOR_MSG 0xFFFFFF

/* Allow players to pause */
#define DEFAULT_NETPLAY_ALLOW_PAUSING false

/* Sync both analog sticks of joypad ports. Clients older than
 * netplay protocol 8 cannot join a host with this on. */
#define DEFAULT_NETPLAY_ANALOG_JOYPADS true

/* Wait for every player's input instead of guessing and rewinding.
 * Cores whose states are too large or not deterministic enough to
 * rewind on play lockstep whatever this says. */
#define DEFAULT_NETPLAY_LOCKSTEP false

/* Allow connections in slave mode */
#define DEFAULT_NETPLAY_ALLOW_SLAVES true

/* Require connections only in slave mode */
#define DEFAULT_NETPLAY_REQUIRE_SLAVES false

#define DEFAULT_NETPLAY_NAT_TRAVERSAL false

#define DEFAULT_NETPLAY_CHECK_FRAMES 600

#define DEFAULT_NETPLAY_USE_MITM_SERVER false

#define DEFAULT_NETPLAY_MITM_SERVER "nyc"

#ifdef HAVE_NETWORKING
#define DEFAULT_NETPLAY_MAX_CONNECTIONS 3
#define DEFAULT_NETPLAY_MAX_PING 0

#define DEFAULT_NETPLAY_SHARE_DIGITAL RARCH_NETPLAY_SHARE_DIGITAL_NO_SHARING
#define DEFAULT_NETPLAY_SHARE_ANALOG  RARCH_NETPLAY_SHARE_ANALOG_NO_SHARING

/* TLS certificate-verification policy - 0 == TLS_VERIFY_REQUIRED (the safe,
 * fail-closed default; see network/tls_config.h). Literal here so config.def.h
 * needn't pull in a network header. */
#define DEFAULT_TLS_VERIFY_MODE 0
#endif

/* On save state load, block SRAM from being overwritten.
 * This could potentially lead to buggy games. */
#define DEFAULT_BLOCK_SRAM_OVERWRITE false

/* When saving savestates, state index is automatically
 * incremented before saving.
 * When the content is loaded, state index will be set
 * to the highest existing value. */
#define DEFAULT_SAVESTATE_AUTO_INDEX false

/* Specifies the maximum number of savestates to keep
 * when savestate auto index is enabled
 * > When limit is exceeded, savestate with the lowest
 *   index will be deleted automatically when creating
 *   a new savestate
 * > Setting value to zero disables the limit (no
 *   savestates will be deleted in this case) */
#define DEFAULT_SAVESTATE_MAX_KEEP 0

/* When recording replays, replay index is automatically
 * incremented before recording starts.
 * When the content is loaded, replay index will be set
 * to the highest existing value. */
#define DEFAULT_REPLAY_AUTO_INDEX true

/* Specifies the maximum number of replays to keep
 * when replay auto index is enabled
 * > When limit is exceeded, replay with the lowest
 *   index will be deleted automatically when creating
 *   a new replay
 * > Setting value to zero disables the limit (no
 *   replays will be deleted in this case) */
#define DEFAULT_REPLAY_MAX_KEEP 0

/* Specifies how often checkpoints will be saved to replay files during recording.
 * > Setting value to zero disables recording checkpoints. */
#define DEFAULT_REPLAY_CHECKPOINT_INTERVAL 0
/* Specifies whether checkpoints in replay files should be loaded
 * during playback.  This can be helpful for cores that are not
 * deterministic but in some cores produces janky results depending on
 * when inputs are processed. */
#define DEFAULT_REPLAY_CHECKPOINT_DESERIALIZE true

/* Automatically saves a savestate at the end of RetroArch's lifetime.
 * The path is $SRAM_PATH.auto.
 * RetroArch will automatically load any savestate with this path on
 * startup if savestate_auto_load is set. */
#define DEFAULT_SAVESTATE_AUTO_SAVE false
#define DEFAULT_SAVESTATE_AUTO_LOAD false

/* Automatically saves a savestate at a regular interval.
 * It is measured in seconds. A value of 0 disables automatic savestate saving. */
#if defined(__i386__) || defined(__i486__) || defined(__i686__) || defined(__x86_64__) || defined(_M_X64) || defined(_WIN32) || TARGET_OS_OSX || defined(ANDROID) || TARGET_OS_IPHONE || defined(DINGUX)
/* Disabled by default but can be enabled by user */
#define DEFAULT_SAVESTATE_AUTOMATIC_INTERVAL 0
#else
/* Default to disabled on I/O-constrained platforms */
#define DEFAULT_SAVESTATE_AUTOMATIC_INTERVAL 0
#endif

/* Number of state slots: the hotkeys, the menu and the slot
 * dropdown stop at the last one */
#define DEFAULT_SAVESTATE_SLOT_SIZE 1000

/* Take screenshots for save states */
#if defined(__x86_64__) || defined(_M_X64) || defined(__PS3__)
#define DEFAULT_SAVESTATE_THUMBNAIL_ENABLE true
#else
#define DEFAULT_SAVESTATE_THUMBNAIL_ENABLE false
#endif

/* When creating save (srm) files, compress
 * written data */
#define DEFAULT_SAVE_FILE_COMPRESSION false

/* When creating save state files, compress
 * written data */
#if (defined(WINAPI_FAMILY) && WINAPI_FAMILY == WINAPI_FAMILY_PHONE_APP) || defined(__PSL1GHT__)
#define DEFAULT_SAVESTATE_FILE_COMPRESSION false
#else
#define DEFAULT_SAVESTATE_FILE_COMPRESSION true
#endif

/* The codec compressed saves are written with: 0 deflate, 1
 * Zstandard. Zstandard where the built-in codec is compiled in. */
#ifdef HAVE_RZSTD
#define DEFAULT_SAVE_COMPRESSION_CODEC 1
#else
#define DEFAULT_SAVE_COMPRESSION_CODEC 0
#endif

/* Slowmotion ratio. */
#define DEFAULT_SLOWMOTION_RATIO 3.0f

/* Maximum fast forward ratio. */
#define DEFAULT_FASTFORWARD_RATIO 0.0f
#define MAXIMUM_FASTFORWARD_RATIO 50.0f

/* Skip frames when fast forwarding. */
#define DEFAULT_FASTFORWARD_FRAMESKIP true

/* Enable runloop for variable refresh rate screens. Force x1 speed while handling fast forward too. */
#define DEFAULT_VRR_RUNLOOP_ENABLE false

/* Driver Pacing (NVIDIA Reflex through VK_NV_low_latency2): off, so pacing is
 * what it was; VIDEO_DRIVER_PACING_ON or VIDEO_DRIVER_PACING_BOOST to use it. */
#define DEFAULT_VIDEO_DRIVER_PACING 0

/* Temporal Upscaler: off; VIDEO_TEMPORAL_UPSCALER_DLSS, _FSR or _XESS
 * runs that upscaler where its library is found. */
#define DEFAULT_VIDEO_TEMPORAL_UPSCALER 0
#define DEFAULT_VIDEO_TEMPORAL_UPSCALER_QUALITY 0
#define DEFAULT_VIDEO_TEMPORAL_UPSCALER_PRESET 0
#define DEFAULT_VIDEO_TEMPORAL_UPSCALER_SHARPNESS 0
/* DLSS Neural Rendering: off; the model's own defaults (skin structure
 * -5 follows local structure) */
#define DEFAULT_VIDEO_DLSS_NR_ENABLE false
#define DEFAULT_VIDEO_DLSS_NR_PRESET 0
#define DEFAULT_VIDEO_DLSS_NR_STYLE 0
#define DEFAULT_VIDEO_DLSS_NR_INTENSITY 100
#define DEFAULT_VIDEO_DLSS_NR_LOCAL_STRUCTURE 100
#define DEFAULT_VIDEO_DLSS_NR_LOCAL_TONE 100
#define DEFAULT_VIDEO_DLSS_NR_SKIN_STRUCTURE -5
#define DEFAULT_VIDEO_DLSS_NR_AUTO_MASK true

/* The menu runs at the display's refresh rate while content is loaded */
#define DEFAULT_MENU_FRAME_RATE MENU_FRAME_RATE_DISPLAY

/* Run core logic one or more frames ahead then load the state back to reduce perceived input lag. */
#define DEFAULT_RUN_AHEAD_FRAMES 1

/* When using the Run Ahead feature, use a secondary instance of the core. */
#define DEFAULT_RUN_AHEAD_SECONDARY_INSTANCE true

/* Hide warning messages when using the Run Ahead feature. */
#define DEFAULT_RUN_AHEAD_HIDE_WARNINGS false

/* Enable stdin/network command interface. */
#define DEFAULT_NETWORK_CMD_ENABLE false
#define DEFAULT_NETWORK_CMD_PORT 55355

/* The MCP server: off, and only on this machine, unless chosen. */
#define DEFAULT_MCP_SERVER_ENABLE false
#define DEFAULT_MCP_SERVER_PORT 55357
#define DEFAULT_NETWORK_REMOTE_BASE_PORT 55400
#define DEFAULT_STDIN_CMD_ENABLE false

#define DEFAULT_NETWORK_BUILDBOT_AUTO_EXTRACT_ARCHIVE true
#define DEFAULT_NETWORK_BUILDBOT_SHOW_EXPERIMENTAL_CORES false

/* Automatically create a backup whenever a core is
 * updated via the online updater
 * > Enable by default on all modern platforms with
 *   online updater support */
#if defined(HAVE_ONLINE_UPDATER) && (defined(__i386__) || defined(__i486__) || defined(__i686__) || defined(__x86_64__) || defined(_M_X64) || defined(_WIN32) || TARGET_OS_OSX || defined(ANDROID) || TARGET_OS_IPHONE)
#define DEFAULT_CORE_UPDATER_AUTO_BACKUP true
#else
#define DEFAULT_CORE_UPDATER_AUTO_BACKUP false
#endif
/* Number of automatic core backups to retain
 * (oldest backup will be deleted when creating
 * a new one) */
#define DEFAULT_CORE_UPDATER_AUTO_BACKUP_HISTORY_SIZE 1
/* Store automatic core backups compressed (off: the
 * replaced core is moved into the backups as it is) */
#define DEFAULT_CORE_UPDATER_AUTO_BACKUP_COMPRESS true

#if defined(__PS3__)
/* Thumbnails are fetched as a playlist is browsed */
#define DEFAULT_NETWORK_ON_DEMAND_THUMBNAILS true
#else
#define DEFAULT_NETWORK_ON_DEMAND_THUMBNAILS false
#endif

/* Number of entries that will be kept in content history playlist file. */
#define DEFAULT_CONTENT_HISTORY_SIZE 200

/* Number of entries that will be kept in content favorites playlist file.
 * -1 == 'unlimited' (99999) */
#define DEFAULT_CONTENT_FAVORITES_SIZE 200

/* Sort all playlists (apart from histories) alphabetically */
#define DEFAULT_PLAYLIST_SORT_ALPHABETICAL true

/* Tell in the menu when a newer version of RetroRSX is out */
#define DEFAULT_NEW_VERSION_NOTIFY true

/* File format to use when writing playlists to disk */
#define DEFAULT_PLAYLIST_USE_OLD_FORMAT false

/* When creating/updating playlists, compress written data */
#define DEFAULT_PLAYLIST_COMPRESSION false

#ifdef HAVE_MENU
/* Specify when to display 'core name' inline on playlist entries */
#if defined(__PS3__)
/* A static build: the core a game starts in is worth seeing */
#define DEFAULT_PLAYLIST_SHOW_INLINE_CORE_NAME PLAYLIST_INLINE_CORE_DISPLAY_ALWAYS
#else
#define DEFAULT_PLAYLIST_SHOW_INLINE_CORE_NAME PLAYLIST_INLINE_CORE_DISPLAY_HIST_FAV
#endif

/* Specifies which runtime record to use on playlist sublabels */
#define DEFAULT_PLAYLIST_SUBLABEL_RUNTIME_TYPE PLAYLIST_RUNTIME_PER_CORE

/* Specifies time/date display format for runtime 'last played' data */
#define DEFAULT_PLAYLIST_SUBLABEL_LAST_PLAYED_STYLE PLAYLIST_LAST_PLAYED_STYLE_YMD_HM

#define DEFAULT_PLAYLIST_ENTRY_REMOVE_ENABLE PLAYLIST_ENTRY_REMOVE_ENABLE_ALL
#endif

#define DEFAULT_SCAN_WITHOUT_CORE_MATCH false

#define DEFAULT_SCAN_SERIAL_AND_CRC false

#ifdef __WINRT__
/* Be paranoid about WinRT file I/O performance, and leave this disabled by
 * default */
#define DEFAULT_PLAYLIST_SHOW_SUBLABELS false
#else
#define DEFAULT_PLAYLIST_SHOW_SUBLABELS true
#endif

#define DEFAULT_PLAYLIST_SHOW_HISTORY_ICONS PLAYLIST_SHOW_HISTORY_ICONS_CONTENT

/* Show the indices of playlist entries in
 * a menu-driver-specific fashion */
#define DEFAULT_PLAYLIST_SHOW_ENTRY_IDX true

#define DEFAULT_PLAYLIST_FUZZY_ARCHIVE_MATCH false

#define DEFAULT_PLAYLIST_PORTABLE_PATHS false

#define DEFAULT_PLAYLIST_USE_FILENAME false

#define DEFAULT_PLAYLIST_ALLOW_NON_PNG false

#define DEFAULT_PLAYLIST_THUMBNAIL_OTHER_REGIONS false

/* Show Menu start-up screen on boot. */
#define DEFAULT_MENU_SHOW_START_SCREEN true

/* Default scale factor for non-framebuffer-based display
 * drivers and display widgets */
#if defined(VITA)
#define DEFAULT_MENU_SCALE_FACTOR 1.5f
#elif defined(__ANDROID__)
#define DEFAULT_MENU_SCALE_FACTOR 0.75f
#else
#define DEFAULT_MENU_SCALE_FACTOR 1.0f
#endif
/* Specifies whether menu images (icons, thumbnails,
 * wallpapers) are uploaded with mip-mapped filtering.
 * Keeps images smooth when drawn below their native size,
 * at the cost of slightly higher video memory usage. */
#define DEFAULT_MENU_TEXTURE_MIPMAPPING true
/* Specifies whether display widgets should be scaled
 * automatically using the default menu scale factor */
#define DEFAULT_MENU_WIDGET_SCALE_AUTO true
/* Default scale factor for display widgets when widget
 * auto scaling is disabled (fullscreen mode) */
#define DEFAULT_MENU_WIDGET_SCALE_FACTOR 1.0f
/* Default scale factor for display widgets when widget
 * auto scaling is disabled (windowed mode) */
#define DEFAULT_MENU_WIDGET_SCALE_FACTOR_WINDOWED 1.0f

/* Log level for the frontend */
#define DEFAULT_FRONTEND_LOG_LEVEL 1

/* Log level for libretro cores (GET_LOG_INTERFACE). */
#define DEFAULT_LIBRETRO_LOG_LEVEL 1

#ifndef RARCH_DEFAULT_PORT
#ifndef VITA
#define RARCH_DEFAULT_PORT 55435
#else
#define RARCH_DEFAULT_PORT 19492
#endif
#endif

#ifndef RARCH_STREAM_DEFAULT_PORT
#define RARCH_STREAM_DEFAULT_PORT 56400
#endif

/* KEYBINDS, JOYPAD */

/* Axis threshold (between 0.0 and 1.0)
 * How far an axis must be tilted to result in a button press. */
#define DEFAULT_AXIS_THRESHOLD 0.5f
#define DEFAULT_ANALOG_DEADZONE 0.0f
/* An analog trigger's or pressure-sensitive button's own deadzone, on
 * its own travel. */
#define DEFAULT_ANALOG_TRIGGER_DEADZONE 0.0f
/* The sticks' outer deadzone (a tilt this close to the edge is full)
 * and anti-deadzone (movement starts at this share of full). */
#define DEFAULT_ANALOG_OUTER_DEADZONE 0.0f
#define DEFAULT_ANALOG_ANTI_DEADZONE 0.0f
/* The sticks' response curve: the tilt to this power (1 a straight line). */
#define DEFAULT_ANALOG_RESPONSE_CURVE 1.0f
#define DEFAULT_ANALOG_SENSITIVITY 1.0f
#define DEFAULT_SENSOR_ACCELEROMETER_SENSITIVITY 1.0f
#define DEFAULT_SENSOR_GYROSCOPE_SENSITIVITY 1.0f


/* Describes speed of which turbo-enabled buttons toggle. */
#define DEFAULT_TURBO_ENABLE true
#define DEFAULT_TURBO_PERIOD 6
#define DEFAULT_TURBO_DUTY_CYCLE 0
#define DEFAULT_TURBO_MODE 0
#define DEFAULT_TURBO_BIND -1
#define DEFAULT_TURBO_BUTTON RETRO_DEVICE_ID_JOYPAD_B
#define DEFAULT_TURBO_ALLOW_DPAD false

/* Enable automatic mouse grab by default
 * only on Android */
#if defined(ANDROID)
#define DEFAULT_INPUT_AUTO_MOUSE_GRAB true
#else
#define DEFAULT_INPUT_AUTO_MOUSE_GRAB false
#endif

/* Take controller input while RetroArch is not the active window.
 * On by default: one controller can drive several instances. */
#define DEFAULT_INPUT_JOYPAD_BACKGROUND true

#if TARGET_OS_IPHONE
#define DEFAULT_INPUT_KEYBOARD_GAMEPAD_ENABLE false
#else
#define DEFAULT_INPUT_KEYBOARD_GAMEPAD_ENABLE true
#endif

/* Enable input auto-detection. Will attempt to autoconfigure
 * gamepads, plug-and-play style. */
#define DEFAULT_INPUT_AUTODETECT_ENABLE true

/* Enables accelerometer/gyroscope/illuminance
 * sensor input, if supported */
#define DEFAULT_INPUT_SENSORS_ENABLE true

/* Use the Android system (IME) keyboard for menu text entry instead of
 * the built-in on-screen keyboard. On by default: it is the keyboard
 * the device's users already know, and it brings clipboard paste and
 * password managers. Gamepad-only and no-touch devices whose input
 * method cannot be driven from a pad can turn it off to get the
 * navigable on-screen keyboard back. */
#define DEFAULT_INPUT_ANDROID_SYSTEM_KEYBOARD true

/* Use the system screen keyboard for menu text entry on SDL3
 * platforms that provide one. Off by default so gamepad-only
 * devices such as TVs keep the navigable on-screen keyboard.
 *
 * webOS is the exception: its own panel is the one the remote is
 * built to drive, and the built-in OSK is the awkward option there. */
#ifdef WEBOS
#define DEFAULT_INPUT_SDL3_SYSTEM_KEYBOARD true
#else
#define DEFAULT_INPUT_SDL3_SYSTEM_KEYBOARD false
#endif

/* Automatically enable game focus when running or
 * resuming content */
#define DEFAULT_INPUT_AUTO_GAME_FOCUS AUTO_GAME_FOCUS_OFF

/* Make simultaneous buttons easier to hit on Android */
#if defined(ANDROID)
#define DEFAULT_INPUT_BLOCK_TIMEOUT 1
#endif

/* Show the input descriptors set by the core instead
 * of the default ones. */
#define DEFAULT_INPUT_DESCRIPTOR_LABEL_SHOW true
#define DEFAULT_INPUT_DESCRIPTOR_HIDE_UNBOUND false

#if defined(DINGUX)
#define DEFAULT_INPUT_MAX_USERS 1
#else
#define DEFAULT_INPUT_MAX_USERS 8
#endif

#define DEFAULT_INPUT_BIND_TIMEOUT 3
#if defined(ANDROID)
#define DEFAULT_INPUT_BIND_HOLD 1
#else
#define DEFAULT_INPUT_BIND_HOLD 0
#endif
#define DEFAULT_INPUT_POLL_TYPE_BEHAVIOR 2
#define DEFAULT_INPUT_HOTKEY_BLOCK_DELAY 5
/* Off: the hotkey enabler reaches the game as it is pressed */
#define DEFAULT_INPUT_HOTKEY_TAP_DELAY 0
#define DEFAULT_INPUT_HOTKEY_DEVICE_MERGE false
#define DEFAULT_INPUT_HOTKEY_FOLLOWS_PLAYER1 false

#define DEFAULT_GFX_THUMBNAILS_DEFAULT 3

#if defined(__PS3__)
/* Title screens beside the box art */
#define DEFAULT_MENU_LEFT_THUMBNAILS_DEFAULT 2
#else
#define DEFAULT_MENU_LEFT_THUMBNAILS_DEFAULT 0
#endif
#define DEFAULT_MENU_ICON_THUMBNAILS_DEFAULT 0

#define DEFAULT_GFX_THUMBNAIL_UPSCALE_THRESHOLD 0

#ifdef HAVE_MENU
#if defined(RS90) || defined(MIYOO)
/* The RS-90 has a hardware clock that is neither
 * configurable nor persistent, rendering it useless.
 * We therefore hide it in the menu by default. */
#define DEFAULT_MENU_TIMEDATE_ENABLE false
#else
#define DEFAULT_MENU_TIMEDATE_ENABLE true
#endif
#define DEFAULT_MENU_TIMEDATE_STYLE          MENU_TIMEDATE_STYLE_YMD_HM
#define DEFAULT_MENU_TIMEDATE_MODE           MENU_TIMEDATE_MODE_MANUAL
#define DEFAULT_MENU_TIMEDATE_12HOUR         false
#define DEFAULT_MENU_TIMEDATE_DATE_SEPARATOR MENU_TIMEDATE_DATE_SEPARATOR_HYPHEN
#define DEFAULT_MENU_BACKDROP_BLUR true
#define DEFAULT_MENU_REMEMBER_SELECTION      MENU_REMEMBER_SELECTION_ALWAYS
#define DEFAULT_MENU_STARTUP_PAGE            MENU_STARTUP_PAGE_MAIN_MENU
#endif

#define DEFAULT_XMB_VERTICAL_THUMBNAILS false

#define DEFAULT_XMB_THUMBNAIL_SCALE_FACTOR 100

#if TARGET_OS_IPHONE
#define DEFAULT_UI_COMPANION_START_ON_BOOT false
#else
#define DEFAULT_UI_COMPANION_START_ON_BOOT true
#endif

#define DEFAULT_UI_COMPANION_ENABLE false
/* Currently only used to show the WIMP UI on startup */
#define DEFAULT_UI_COMPANION_TOGGLE false

/* Only init the WIMP UI for this session if this is enabled */
#define DEFAULT_DESKTOP_MENU_ENABLE true

/* Desktop companion presentation settings, shared by the Qt, Win32 and
 * Cocoa companions. */
#define DEFAULT_DESKTOP_MENU_VIEW_TYPE 0            /* 0 list, 1 icons */
#define DEFAULT_DESKTOP_MENU_THUMBNAIL_TYPE 0       /* 0 boxart, 1 screenshot, 2 title, 3 logo */
#define DEFAULT_DESKTOP_MENU_SUGGEST_LOADED_CORE_FIRST false
#define DEFAULT_DESKTOP_MENU_SAVE_LAST_TAB false
#define DEFAULT_DESKTOP_MENU_TOGGLE_CYCLE false
#define DEFAULT_DESKTOP_MENU_QUICK_MENU_OPACITY 1.0f
#define DEFAULT_DESKTOP_MENU_LAST_TAB 0
#define DEFAULT_DESKTOP_MENU_SAVE_GEOMETRY false
#define DEFAULT_DESKTOP_MENU_SAVE_DOCK_POSITIONS false
#define DEFAULT_DESKTOP_MENU_SHOW_WELCOME_SCREEN true
#define DEFAULT_DESKTOP_MENU_SCAN_FINISH_CONFIRM true
#define DEFAULT_DESKTOP_MENU_THUMBNAIL_CACHE_LIMIT 500
#define DEFAULT_DESKTOP_MENU_THUMBNAIL_MAX_SIZE 0   /* 0 = unlimited */
#define DEFAULT_DESKTOP_MENU_THUMBNAIL_QUALITY 0     /* 0 = default */
#define DEFAULT_DESKTOP_MENU_ICON_VIEW_ZOOM 50
#define DEFAULT_DESKTOP_MENU_ALL_PLAYLISTS_LIST_MAX_COUNT 0
#define DEFAULT_DESKTOP_MENU_ALL_PLAYLISTS_GRID_MAX_COUNT 0
#define DEFAULT_DESKTOP_MENU_THEME 0                 /* 0 system, 1 dark, 2 custom */

/* Keep track of how long each core+content has been running for over time */

#ifdef __WINRT__
/* Be paranoid about WinRT file I/O performance, and leave this disabled by
 * default */
#define DEFAULT_CONTENT_RUNTIME_LOG false
#else
#define DEFAULT_CONTENT_RUNTIME_LOG true
#endif

/* Keep track of how long each content has been running
 * for over time (ignores core) */
#define DEFAULT_CONTENT_RUNTIME_LOG_AGGREGATE false

#define DEFAULT_UI_MENUBAR_ENABLE true

#if defined(__QNX__) || defined(_XBOX1) || defined(_XBOX360) || (defined(__MACH__) && TARGET_OS_IPHONE) || defined(ANDROID) || defined(WIIU) || defined(HAVE_NEON) || defined(GEKKO) || defined(__ARM_NEON) || defined(__ARM_NEON__) || defined(__PS3__)
#define DEFAULT_AUDIO_RESAMPLER_QUALITY_LEVEL RESAMPLER_QUALITY_LOWER
#elif defined(PSP) || defined(_3DS) || defined(VITA) || defined(PS2) || defined(DINGUX)
#define DEFAULT_AUDIO_RESAMPLER_QUALITY_LEVEL RESAMPLER_QUALITY_LOWEST
#else
#define DEFAULT_AUDIO_RESAMPLER_QUALITY_LEVEL RESAMPLER_QUALITY_NORMAL
#endif

/* MIDI */
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
#define DEFAULT_MIDI_OUTPUT "Microsoft GS Wavetable Synth"
#else
#define DEFAULT_MIDI_OUTPUT "OFF"
#endif
#define DEFAULT_MIDI_INPUT  "OFF"
#define DEFAULT_MIDI_VOLUME 100

#ifdef HAVE_MIST
/* Steam */
#define DEFAULT_STEAM_RICH_PRESENCE_FORMAT STEAM_RICH_PRESENCE_FORMAT_CONTENT_SYSTEM
#endif

/* Only applies to Android 7.0 (API 24) and up */
#define DEFAULT_SUSTAINED_PERFORMANCE_MODE false

/* Windows: activate the low-latency copy of the power plan */
#define DEFAULT_WIN32_POWER_PLAN false
#define DEFAULT_WIN32_POWER_PLAN_IDLE_DISABLE false

#if defined(ANDROID) || TARGET_OS_IPHONE
#define DEFAULT_VIBRATE_ON_KEYPRESS true
#else
#define DEFAULT_VIBRATE_ON_KEYPRESS false
#endif

#if TARGET_OS_IPHONE
#define DEFAULT_ENABLE_DEVICE_VIBRATION true
#else
#define DEFAULT_ENABLE_DEVICE_VIBRATION false
#endif

/* Defines the strength of rumble effects
 * on OpenDingux devices */
#if defined(DINGUX) && defined(__linux__)
#define DEFAULT_RUMBLE_GAIN 50
#else
#define DEFAULT_RUMBLE_GAIN 100
#endif

#ifdef HAVE_VULKAN
#define DEFAULT_VULKAN_GPU_INDEX 0
#endif

#ifdef HAVE_EGL
/* 0: the EGL implementation chooses, as before a GPU could be picked */
#define DEFAULT_GL_GPU_INDEX 0
#endif

#ifdef HAVE_D3D10
#define DEFAULT_D3D10_GPU_INDEX 0
#endif

#ifdef HAVE_D3D11
#define DEFAULT_D3D11_GPU_INDEX 0
#endif

#ifdef HAVE_D3D12
#define DEFAULT_D3D12_GPU_INDEX 0
#endif

#ifdef HAVE_METAL
#define DEFAULT_METAL_GPU_INDEX 0
#endif

#if defined(HAKCHI)
#define DEFAULT_BUILDBOT_SERVER_URL "http://hakchicloud.com/Libretro_Cores/"
#elif defined(WEBOS)
#if defined(__arm__)
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/webos/armv7a/latest/"
#else
#define DEFAULT_BUILDBOT_SERVER_URL "http://retroarch-cores.webosbrew.org/aarch64/"
#endif
#elif defined(ANDROID)
#if defined(ANDROID_ARM_V7)
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/android/latest/armeabi-v7a/"
#elif defined(ANDROID_ARM)
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/android/latest/armeabi/"
#elif defined(ANDROID_AARCH64)
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/android/latest/arm64-v8a/"
#elif defined(ANDROID_X86)
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/android/latest/x86/"
#elif defined(ANDROID_X64)
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/android/latest/x86_64/"
#else
#define DEFAULT_BUILDBOT_SERVER_URL ""
#endif
#elif defined(__QNX__)
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/blackberry/latest/"
#elif TARGET_OS_IPHONE
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/apple/ios/latest/"
#elif TARGET_OS_OSX
#if defined(__x86_64__)
#if defined(HAVE_SSL)
#define DEFAULT_BUILDBOT_SERVER_URL "https://buildbot.libretro.com/nightly/apple/osx/x86_64/latest/"
#else
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/apple/osx/x86_64/latest/"
#endif
#elif defined(__i386__) || defined(__i486__) || defined(__i686__)
#define DEFAULT_BUILDBOT_SERVER_URL "http://bot.libretro.com/nightly/apple/osx/x86/latest/"
#elif defined(__aarch64__)
#if defined(HAVE_SSL)
#define DEFAULT_BUILDBOT_SERVER_URL "https://buildbot.libretro.com/nightly/apple/osx/arm64/latest/"
#else
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/apple/osx/arm64/latest/"
#endif
#else
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/apple/osx/ppc/latest/"
#endif
#elif defined(_WIN32) && !defined(_XBOX)
#if _MSC_VER >= 1910
#ifndef __WINRT__
#if defined(__x86_64__) || defined(_M_X64)
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/windows/x86_64/latest/"
#elif defined(__i386__) || defined(__i486__) || defined(__i686__) || defined(_M_IX86) || defined(_M_IA64)
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/windows-msvc2017-desktop/x86/latest/"
#elif defined(__arm__) || defined(_M_ARM)
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/windows-msvc2017-desktop/arm/latest/"
#elif defined(__aarch64__) || defined(_M_ARM64)
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/windows-msvc2017-desktop/arm64/latest/"
#endif
#else
#if defined(__x86_64__) || defined(_M_X64)
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/windows/x86_64/latest/"
#elif defined(__i386__) || defined(__i486__) || defined(__i686__) || defined(_M_IX86) || defined(_M_IA64)
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/windows/x86/latest/"
#elif defined(__arm__) || defined(_M_ARM)
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/windows-msvc2017-uwp/arm/latest/"
#elif defined(__aarch64__) || defined(_M_ARM64)
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/windows-msvc2017-uwp/arm64/latest/"
#endif
#endif
#elif _MSC_VER == 1600
#if defined(__x86_64__) || defined(_M_X64)
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/windows-msvc2010/x86_64/latest/"
#elif defined(__i386__) || defined(__i486__) || defined(__i686__) || defined(_M_IX86) || defined(_M_IA64)
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/windows-msvc2010/x86/latest/"
#endif
#elif _MSC_VER == 1400
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/windows-msvc2005/x86/latest/"
#elif _MSC_VER == 1310
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/windows-msvc2003/x86/latest/"
#else
#if defined(__x86_64__) || defined(_M_X64)
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/windows/x86_64/latest/"
#elif defined(__i386__) || defined(__i486__) || defined(__i686__) || defined(_M_IX86) || defined(_M_IA64)
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/windows/x86/latest/"
#elif defined(__aarch64__) || defined(_M_ARM64)
/* No official MinGW/clang ARM64 buildbot yet – use empty default */
#define DEFAULT_BUILDBOT_SERVER_URL ""
#endif
#endif
#elif defined(__linux__)
#if defined(__x86_64__)
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/linux/x86_64/latest/"
#elif defined(__i386__) || defined(__i486__) || defined(__i686__)
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/linux/x86/latest/"
#elif defined(__aarch64__)
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/linux/aarch64/latest/"
#elif defined(__arm__) && __ARM_ARCH == 7 && defined(__ARM_PCS_VFP)
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/linux/armhf/latest/"
#else
#define DEFAULT_BUILDBOT_SERVER_URL ""
#endif
#elif defined(WIIU)
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/nintendo/wiiu/latest/"
#elif defined(__SWITCH2__)
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/nintendo/switch2/libounce/latest/"
#elif defined(HAVE_LIBNX)
#define DEFAULT_BUILDBOT_SERVER_URL "http://buildbot.libretro.com/nightly/nintendo/switch/libnx/latest/"
#elif defined(__PS3__) && defined(PS3_BUILDBOT_URL)
/* A build's own cores: each is a whole RetroArch, so only cores from
 * the same release fit */
#define DEFAULT_BUILDBOT_SERVER_URL PS3_BUILDBOT_URL
#elif defined(_3DS)
#define DEFAULT_BUILDBOT_SERVER_URL envIsHomebrew() ? "http://buildbot.libretro.com/nightly/nintendo/3ds/latest/3dsx/" : "http://buildbot.libretro.com/nightly/nintendo/3ds/latest/cia/"
#else
#define DEFAULT_BUILDBOT_SERVER_URL ""
#endif

#ifdef __EMSCRIPTEN__
#define DEFAULT_BUILDBOT_ASSETS_SERVER_URL "https://buildbot.libretro.com/assets/"
#else
#define DEFAULT_BUILDBOT_ASSETS_SERVER_URL "http://buildbot.libretro.com/assets/"
#endif

#define DEFAULT_DISCORD_APP_ID "475456035851599874"

#define DEFAULT_AI_SERVICE_SOURCE_LANG 0

#define DEFAULT_AI_SERVICE_TARGET_LANG 0

#define DEFAULT_AI_SERVICE_ENABLE false

#define DEFAULT_AI_SERVICE_PAUSE false

#define DEFAULT_AI_SERVICE_MODE 1

#define DEFAULT_AI_SERVICE_URL "http://localhost:4404/"

#if defined(HAVE_FFMPEG) || defined(HAVE_MPV) || defined(HAVE_WEBMPLAYER) \
      || (defined(HAVE_MENU) && (defined(HAVE_RMP4) || defined(HAVE_RWEBM)))
#define DEFAULT_BUILTIN_MEDIAPLAYER_ENABLE true
#else
#define DEFAULT_BUILTIN_MEDIAPLAYER_ENABLE false
#endif

#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
#define DEFAULT_BUILTIN_IMAGEVIEWER_ENABLE true
#else
#define DEFAULT_BUILTIN_IMAGEVIEWER_ENABLE false
#endif

#define DEFAULT_FILTER_BY_CURRENT_CORE false
#define DEFAULT_MENU_FILE_BROWSER_EXTENSION_DISPLAY MENU_FILE_BROWSER_EXTENSION_DISPLAY_ALWAYS

#endif

#ifdef HAVE_SMBCLIENT
#define DEFAULT_SMB_CLIENT_AUTH_MODE 1
#define DEFAULT_SMB_CLIENT_NUM_CONTEXTS 4
#define DEFAULT_SMB_CLIENT_MAX_CONTEXTS 20
#define DEFAULT_SMB_CLIENT_TIMEOUT 5
#define DEFAULT_SMB_CLIENT_MAX_TIMEOUT 60
/* Read-ahead window per open file, KiB: small sequential reads are
 * served from one pipelined fetch of this size. */
#define DEFAULT_SMB_CLIENT_READAHEAD 0
#define DEFAULT_SMB_CLIENT_MAX_READAHEAD 16384
#endif

/* NFS client (nfs://): pool size, timeout in seconds, and the NFS and
 * MOUNT ports, 0 meaning ask the server's portmapper. */
#define DEFAULT_NFS_NUM_CONTEXTS 4
#define DEFAULT_NFS_TIMEOUT 5
#define DEFAULT_NFS_PORT 0
#define DEFAULT_NFS_MOUNT_PORT 0

/* NFS protocol version for nfs://: 3 (default) or 4. Version 4 needs
 * no portmapper or MOUNT service and takes the export as the server's
 * pseudo-filesystem path. */
#define DEFAULT_NFS_VERSION 3
#define DEFAULT_NFS_READAHEAD 0
#define DEFAULT_NFS_MAX_READAHEAD 16384
