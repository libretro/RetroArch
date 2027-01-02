/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2021 - Daniel De Matteis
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

#ifndef RARCH_VIDEO_DRIVER_H__
#define RARCH_VIDEO_DRIVER_H__

#include <stddef.h>

#include <libretro.h>
#include <retro_common_api.h>
#include <retro_atomic.h>
#include <boolean.h>
#include "gpu_names.h"

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif

#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#endif

#include <gfx/scaler/pixconv.h>
#include <gfx/scaler/scaler.h>
#include <formats/image.h>
#include <formats/video_color.h>
#include <formats/rpng.h>
#include "../tasks/task_notify.h"

#include "../configuration.h"
#include "../input/input_driver.h"
#include "../input/input_types.h"

#include "video_defines.h"
#include "video_hdr_metadata.h"
#include "video_views.h"
#include "video_windows.h"
#include "video_screen_prefs.h"
#include "video_screen_shaders.h"

#ifdef HAVE_MODELINE
#include "video_crt_switch.h"
#endif

#include "video_shader_parse.h"
#include "video_filter.h"

#define RARCH_SCALE_BASE 256

#define MEASURE_FRAME_TIME_SAMPLES_COUNT (2 * 1024)

/* Room for the window title, terminator included */
#define VIDEO_WINDOW_TITLE_LEN            512

#define VIDEO_SHADER_STOCK_BLEND          (GFX_MAX_SHADERS - 1)
#define VIDEO_SHADER_STOCK_HDR            (GFX_MAX_SHADERS - 8)
#define VIDEO_SHADER_STOCK_NOBLEND_HDR    (GFX_MAX_SHADERS - 9)
#define VIDEO_SHADER_STOCK_NOBLEND        (GFX_MAX_SHADERS - 10)
#define VIDEO_SHADER_STOCK_BLEND_HDR      (GFX_MAX_SHADERS - 11)
#define VIDEO_SHADER_XMB_PLASTIC          GFX_MAX_SHADERS
#define VIDEO_SHADER_XMB_FONT_PLASTIC     (GFX_MAX_SHADERS + 1)
#define VIDEO_SHADER_PROGRAM_COUNT        (GFX_MAX_SHADERS + 2)

#ifndef MAX_EGLIMAGE_TEXTURES
#define MAX_EGLIMAGE_TEXTURES 32
#endif

#define MAX_VARIABLES 64

#ifdef HAVE_THREADS
/* The setting first: without threaded video the answer is known
 * without video_driver_is_hw_context()'s atomic load */
#define VIDEO_DRIVER_IS_THREADED_INTERNAL(video_st) ((video_st)->threaded && (!video_driver_is_hw_context() || video_thread_hw_allowed()) && !video_driver_render_context_is_main_thread_only())
#else
#define VIDEO_DRIVER_IS_THREADED_INTERNAL(video_st) (false)
#endif

#define VIDEO_DRIVER_GET_HW_CONTEXT_INTERNAL(video_st) (&video_st->hw_render)

/* The output size as one value, from one load of
 * video_driver_state_t::output_dims. Take it once and read both
 * halves from it: two loads could pair a width with another size's
 * height. */
#define VIDEO_DRIVER_OUTPUT_DIMS(video_st) ((unsigned)retro_atomic_load_acquire_int(&(video_st)->output_dims))

#define VIDEO_HAS_FOCUS(video_st) ((video_st->current_video && video_st->data && video_st->current_video->focus) ? (video_st->current_video->focus(video_st->data)) : true)

/* Force a helper out of line even though it has a single call site.
 * Follows the RXML_NOINLINE precedent in
 * libretro-common/formats/xml/rxml.c.
 *
 * video_driver_frame() is the hottest function outside the cores
 * themselves -- once per emulated frame, forever -- and the helpers it
 * calls exactly once get inlined straight back into it, so work that
 * is conditional on a pixel format, a scanline racing mode or a
 * per-frame toggle still occupies its fall-through path.  Under -Os
 * the compiler already optimises for size and the outlining only adds
 * call overhead, so it is disabled there. */
#if defined(__OPTIMIZE_SIZE__)
#define VIDEO_NOINLINE
#elif defined(__GNUC__) && (__GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 3))
#define VIDEO_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define VIDEO_NOINLINE __declspec(noinline)
#else
#define VIDEO_NOINLINE
#endif

RETRO_BEGIN_DECLS

/* Internal shape of a headset content request, fed by the view-map
 * adapter; the recommended_* members are outputs. */
typedef struct video_vr_content_info
{
   bool stereo_native;
   enum retro_vr_reference_space reference_space;
   unsigned recommended_eye_width;
   unsigned recommended_eye_height;
} video_vr_content_info_t;

enum video_driver_state_flags
{
   VIDEO_FLAG_DEFERRED_VIDEO_CTX_DRIVER_SET_FLAGS = (1 << 0 ),
   /* The four VIDEO_FLAG_WIDGETS_* bits and VIDEO_FLAG_ACTIVE live in
    * video_driver_state_t::main_flags, not in 'flags' */
   VIDEO_FLAG_WIDGETS_PAUSED                      = (1 << 2 ),
   VIDEO_FLAG_WIDGETS_FASTMOTION                  = (1 << 3 ),
   VIDEO_FLAG_WIDGETS_SLOWMOTION                  = (1 << 4 ),
   VIDEO_FLAG_WIDGETS_REWINDING                   = (1 << 5 ),
   VIDEO_FLAG_STARTED_FULLSCREEN                  = (1 << 6 ),
   /* Graphics driver requires RGBA byte order data (ABGR on little-endian)
    * for 32-bit.
    * This takes effect for overlay and shader cores that wants to load
    * data into graphics driver. Kinda hackish to place it here, it is only
    * used for GLES.
    * TODO: Refactor this better. */
   VIDEO_FLAG_USE_RGBA                            = (1 << 7 ),
   /* Graphics driver supports HDR displays
    * Currently only D3D11/D3D12/Vulkan supports HDR displays
    * on Windows and whether we've enabled it */
   VIDEO_FLAG_HDR_SUPPORT                         = (1 << 8 ),
   /* If set during context deinit, the driver should keep
    * graphics context alive to avoid having to reset all
    * context state. */
   VIDEO_FLAG_CACHE_CONTEXT                       = (1 << 9 ),
   /* (1 << 10) was VIDEO_FLAG_CACHE_CONTEXT_ACK.  It was the only bit in
    * this word written off the main thread -- the context drivers set it
    * during context reset, which runs on the video thread when threading
    * is active -- so a non-atomic RMW here from the main thread could
    * clobber it.  It now lives in an atomic behind the
    * video_driver_cache_context_ack_* accessors in video_driver.c.
    * Bit left reserved rather than reused. */
   VIDEO_FLAG_ACTIVE                              = (1 << 11),
   VIDEO_FLAG_STATE_OUT_RGB32                     = (1 << 12),
   /* main_flags: the fast-forward frameskip drops this iteration's
    * frame (video_driver_ff_frameskip_decide) */
   VIDEO_FLAG_FF_SKIP_FRAME                       = (1 << 13),
   VIDEO_FLAG_FORCE_FULLSCREEN                    = (1 << 14),
   VIDEO_FLAG_IS_SWITCHING_DISPLAY_MODE           = (1 << 15),
   VIDEO_FLAG_SHADER_PRESETS_NEED_RELOAD          = (1 << 16),
   VIDEO_FLAG_CLI_SHADER_DISABLE                  = (1 << 17),
   VIDEO_FLAG_RUNAHEAD_IS_ACTIVE                  = (1 << 18),
   VIDEO_FLAG_HDR10_SUPPORT                       = (1 << 19),
   VIDEO_FLAG_SCRGB_SUPPORT                       = (1 << 20),
   VIDEO_FLAG_GPU_DEVICE_LOST                     = (1 << 21),
   /* Free. The wrapper-active state lives in
    * video_driver_state_t::thread_wrapper_active, not in this word:
    * the video thread reads it (through
    * video_driver_thread_wrapper_active(), from inside driver frame
    * callbacks) while the main thread read-modify-writes this word for
    * unrelated bits, and a bit in a shared word cannot be read from
    * another thread without the lock the write side takes. */
   VIDEO_FLAG_THREAD_WRAPPER_ACTIVE_UNUSED        = (1 << 22),
   /* A driver that failed to finish something it built its device for
    * asks the main thread to rebuild video. */
   VIDEO_FLAG_DRIVER_REINIT                       = (1 << 23),
   /* main_flags: a frameskip turn went to a dupe, so the core is asked
    * for video until a real frame comes */
   VIDEO_FLAG_FF_FRAME_OWED                       = (1 << 24),
   /* main_flags: a frameskip decision waits for its frame */
   VIDEO_FLAG_FF_DECIDED                          = (1 << 25),
   /* main_flags: frames go to video_null.frame, whichever driver
    * is up (video_driver_set_stub_frame) */
   VIDEO_FLAG_STUB_FRAME                          = (1 << 26),
   VIDEO_FLAG_KEEP_VULKAN_SESSION                 = (1 << 27)
};

/* Driver pacing: the graphics driver releases each frame (NVIDIA
 * Reflex through VK_NV_low_latency2 today), video_driver_pacing */
enum video_driver_pacing_mode
{
   VIDEO_DRIVER_PACING_OFF = 0,
   VIDEO_DRIVER_PACING_ON,
   VIDEO_DRIVER_PACING_BOOST,
   VIDEO_DRIVER_PACING_LAST
};

/* Why the requested mode is not in effect; the first is "it is".
 * Reported beside the requested mode so a setting that reads On is
 * never taken for one that is working. */
enum video_driver_pacing_reason
{
   VIDEO_DRIVER_PACING_REASON_NONE = 0,   /* in effect */
   VIDEO_DRIVER_PACING_REASON_OFF,        /* not asked for */
   VIDEO_DRIVER_PACING_REASON_DRIVER,     /* the video driver has no backend */
   VIDEO_DRIVER_PACING_REASON_PENDING,    /* asked; the driver's thread has
                                             not answered yet */
   VIDEO_DRIVER_PACING_REASON_DEVICE,     /* the GPU driver does not offer it */
   VIDEO_DRIVER_PACING_REASON_SWAPCHAIN,  /* no native swapchain to pace */
   VIDEO_DRIVER_PACING_REASON_MODE,       /* Scanline Sync paces the present */
   VIDEO_DRIVER_PACING_REASON_FAILED,     /* the backend errored; fell back */
   VIDEO_DRIVER_PACING_REASON_SUSPENDED,  /* menu, pause, fast-forward,
                                             unfocused, no content frame */
   VIDEO_DRIVER_PACING_REASON_CORE,       /* the core made the device
                                             without what it needs */
   VIDEO_DRIVER_PACING_REASON_LAST
};

/* The latency markers the runloop reports through driver_pacing_mark;
 * the values are VkLatencyMarkerNV's and NV_LATENCY_MARKER_TYPE's,
 * which agree this far. The driver reports the render and present
 * ones itself. */
enum video_driver_pacing_mark
{
   VIDEO_DRIVER_PACING_MARK_SIMULATION_START = 0,
   VIDEO_DRIVER_PACING_MARK_SIMULATION_END   = 1,
   VIDEO_DRIVER_PACING_MARK_INPUT_SAMPLE     = 6
};

enum video_driver_scanline
{
   SCANLINE_TARGET = 0,
   SCANLINE_ACTIVE,
   SCANLINE_OFFSET,
   SCANLINE_TOTAL,
   SCANLINE_HOLD,
   SCANLINE_TIME,
   SCANLINE_LAST
};

struct LinkInfo
{
   struct video_shader_pass *pass;
   /* The size of the texture the pass renders into, packed. */
   unsigned tex_dims;
};

struct shader_program_info
{
   void *data;
   const char *vertex;
   const char *fragment;
   const char *combined;
   unsigned idx;
   bool is_file;
};

struct uniform_info
{
   bool enabled;

   int32_t location;
   int32_t count;
   unsigned type; /* shader uniform type */

   struct
   {
      enum shader_program_type type;
      const char *ident;
      uint32_t idx;
      bool add_prefix;
      bool enable;
   } lookup;

   struct
   {
      float *floatv;
      intptr_t *integerv;
      uintptr_t *unsigned_integerv;

      struct
      {
         intptr_t v0;
         intptr_t v1;
         intptr_t v2;
         intptr_t v3;
      } integer;

      struct
      {
         uintptr_t v0;
         uintptr_t v1;
         uintptr_t v2;
         uintptr_t v3;
      } unsigned_integer;

      struct
      {
         float v0;
         float v1;
         float v2;
         float v3;
      } f;

   } result;
};

typedef struct shader_backend
{
   void *(*init)(void *data, const char *path);
   void (*deinit)(void *data);

   /* Set shader parameters. */
   void (*set_params)(void *data, void *shader_data);

   void (*set_uniform_parameter)(void *data, struct uniform_info *param,
         void *uniform_data);

   /* Compile a shader program. */
   bool (*compile_program)(void *data, unsigned idx,
         void *program_data, struct shader_program_info *program_info);

   /* Use a shader program specified by variable 'index'. */
   void (*use)(void *data, void *shader_data, unsigned index, bool set_active);

   /* Returns the number of currently loaded shaders. */
   unsigned (*num_shaders)(void *data);

   bool (*filter_type)(void *data, unsigned index, bool *smooth);
   enum gfx_wrap_type (*wrap_type)(void *data, unsigned index);
   void (*shader_scale)(void *data,
         unsigned index, struct gfx_fbo_scale *scale);
   bool (*set_coords)(void *shader_data, const struct video_coords *coords);
   bool (*set_mvp)(void *shader_data, const void *mat_data);
   unsigned (*get_prev_textures)(void *data);
   bool (*get_feedback_pass)(void *data, unsigned *pass);
   bool (*mipmap_input)(void *data, unsigned index);

   struct video_shader *(*get_current_shader)(void *data);

   void (*get_flags)(uint32_t*);

   enum rarch_shader_type type;

   /* Human readable string. */
   const char *ident;
   /* A borrowed preset drawing a viewer: zero restores core semantics. */
   void (*set_media_source)(void *shader_data, unsigned dims);
   /* Select precompiled viewer programs and upload sampling colour rows. */
   bool (*set_media_colour)(void *shader_data, const float *rows);
} shader_backend_t;

typedef struct video_shader_ctx_params
{
   const void *info;
   const void *prev_info;
   const void *feedback_info;
   const void *fbo_info;
   /* Each size is one word in VIDEO_SCALE_PACK's layout. */
   unsigned vp_dims;
   unsigned dims;
   unsigned tex_dims;
   unsigned out_dims;
   unsigned frame_counter;
   /* Presents the display had seen before this frame's first one; see
    * video_frame_info_t::swap_count. Zero when the caller has none. */
   unsigned swap_counter;
   unsigned fbo_info_cnt;
} video_shader_ctx_params_t;

typedef struct video_shader_ctx
{
   struct video_shader *data;
} video_shader_ctx_t;

typedef struct video_pixel_scaler
{
   struct scaler_ctx *scaler;
   void *scaler_out;
} video_pixel_scaler_t;

typedef void (*gfx_ctx_proc_t)(void);

typedef struct video_info
{
   const char *path_font;

   uintptr_t parent;

   int swap_interval;


   /* The window size, both axes in one word, VIDEO_SCALE_PACK's
    * layout. If fullscreen mode is requested, a zero axis means the
    * resolution of the desktop should be used for it. */
   unsigned dims;

#ifdef GEKKO
   /* TODO - we can't really have driver system-specific
    * variables in here. There should be some
    * kind of publicly accessible driver implementation
    * video struct for specific things like this.
    */

   /* Wii-specific settings. Ignored for everything else. */
   unsigned viwidth;
#endif

   /*
    * input_scale defines the maximum size of the picture that will
    * ever be used with the frame callback.
    *
    * The maximum resolution is a multiple of 256x256 size (RARCH_SCALE_BASE),
    * so an input scale of 2 means you should allocate a texture or of 512x512.
    *
    * Maximum input size: RARCH_SCALE_BASE * input_scale
    */
   unsigned input_scale;

   float font_size;

   bool adaptive_vsync;

#ifdef GEKKO
   bool vfilter;
#endif

   /* If true, applies bilinear filtering to the image,
    * otherwise nearest filtering. */
   bool smooth;

   bool ctx_scaling;

   bool is_threaded;

   /* Use 32bit RGBA rather than native RGB565/XBGR1555.
    *
    * XRGB1555 format is 16-bit and has byte ordering: 0RRRRRGGGGGBBBBB,
    * in native endian.
    *
    * ARGB8888 is AAAAAAAARRRRRRRRGGGGGGGGBBBBBBBB, native endian.
    * Alpha channel should be disregarded.
    * */
   bool rgb32;

   /* Set when the source frame is a native XRGB2101010 (10-bit per channel)
    * surface. Only meaningful when rgb32 is also true (a 10-bit source is a
    * 32-bit source); a driver that advertises GFX_CTX_FLAGS_SCREEN_10BPC_SOURCE
    * uses this to select a 10-bit texture format instead of 8-bit BGRA. Drivers
    * that do not advertise that capability never see this set, because the
    * frontend down-converts to XRGB8888 first. */
   bool source_10bit;
   /* The core's frame is already PQ-encoded Rec.2020 at absolute luminance
    * (RETRO_PIXEL_FORMAT_HDR10_2101010).  The HDR composition must then pass
    * the samples through untouched: no inverse tonemap, no Rec.709->Rec.2020
    * rotation and no paper-white scaling, because the core applied all of
    * that when it encoded them. */
   bool source_hdr10;
   /* Native linear scRGB binary16 RGBA, eight bytes per pixel. */
   bool source_fp16;

   /* Launch in fullscreen mode instead of windowed mode. */
   bool fullscreen;

   /* Start with V-Sync enabled. */
   bool vsync;

   /* If true, the output image should have the aspect ratio
    * as set in aspect_ratio. */
   bool force_aspect;

   bool font_enable;

   /* A driver whose shader_loads_away is set starts with its stock
    * picture: the frontend loads the preset beside the frames, so
    * neither init() nor a frame waits on it. */
   bool shader_later;
} video_info_t;

/* What the menu drivers read from the settings while they draw. The
 * draw runs on the video thread under the threaded wrapper; the
 * settings are written on the main thread, by the menu itself. So they
 * are taken here, on the main thread, as the frame is built, and the
 * driver reads the frame's copy. The two paths are pointers into the
 * settings for a caller on the main thread, and into the frame's own
 * copies for one on the video thread - the wrapper repoints them as
 * it hands the frame over, as it does the widget paths. */
/* Flags of video_frame_menu_settings_t.flags, one per menu bool. */
enum video_frame_menu_flags
{
   VIDEO_MENU_FLAG_RGUI_SHADOWS                                 = (1u << 0),
   VIDEO_MENU_FLAG_RGUI_EXTENDED_ASCII                          = (1u << 1),
   VIDEO_MENU_FLAG_RGUI_TRANSPARENCY                            = (1u << 2),
   VIDEO_MENU_FLAG_RGUI_BACKGROUND_FILLER_THICKNESS_ENABLE      = (1u << 3),
   VIDEO_MENU_FLAG_RGUI_BORDER_FILLER_THICKNESS_ENABLE          = (1u << 4),
   VIDEO_MENU_FLAG_RGUI_BORDER_FILLER_ENABLE                    = (1u << 5),
   VIDEO_MENU_FLAG_RGUI_PARTICLE_EFFECT_SCREENSAVER             = (1u << 6),
   VIDEO_MENU_FLAG_NETWORK_ON_DEMAND_THUMBNAILS                 = (1u << 7),
   VIDEO_MENU_FLAG_MOUSE_ENABLE                                 = (1u << 8),
   VIDEO_MENU_FLAG_POINTER_ENABLE                               = (1u << 9),
   VIDEO_MENU_FLAG_THUMBNAIL_BACKGROUND_ENABLE                  = (1u << 10),
   VIDEO_MENU_FLAG_CORE_ENABLE                                  = (1u << 11),
   VIDEO_MENU_FLAG_XMB_SHOW_TITLE_HEADER                        = (1u << 12),
   VIDEO_MENU_FLAG_XMB_VERTICAL_THUMBNAILS                      = (1u << 13),
   VIDEO_MENU_FLAG_TICKER_SMOOTH                                = (1u << 14),
   VIDEO_MENU_FLAG_XMB_TITLE_ICONS                              = (1u << 15),
   VIDEO_MENU_FLAG_XMB_ENTRY_ICONS                              = (1u << 16),
   VIDEO_MENU_FLAG_XMB_SWITCH_ICONS                             = (1u << 17),
   VIDEO_MENU_FLAG_OZONE_SORT_AFTER_TRUNCATE_PLAYLIST_NAME      = (1u << 18),
   VIDEO_MENU_FLAG_OZONE_SCROLL_CONTENT_METADATA                = (1u << 19),
   VIDEO_MENU_FLAG_SHOW_SUBLABELS_CURRENT_SELECTION_ONLY        = (1u << 20),
   VIDEO_MENU_FLAG_PLAYLIST_SHOW_ENTRY_IDX                      = (1u << 21),
   VIDEO_MENU_FLAG_KIOSK_MODE_ENABLE                            = (1u << 22),
   VIDEO_MENU_FLAG_CONTENT_RUNTIME_LOG                          = (1u << 23),
   VIDEO_MENU_FLAG_CONTENT_RUNTIME_LOG_AGGREGATE                = (1u << 24),
   VIDEO_MENU_FLAG_XMB_FONT_IS_DEFAULT                          = (1u << 25),
   VIDEO_MENU_FLAG_USE_PREFERRED_SYSTEM_COLOR_THEME             = (1u << 26),
   VIDEO_MENU_FLAG_SAVESTATE_THUMBNAIL_ENABLE                   = (1u << 27),
   VIDEO_MENU_FLAG_SHOW_SUBLABELS                               = (1u << 28),
   VIDEO_MENU_FLAG_XMB_RIBBON_BLOOM_ENABLE                      = (1u << 29),
   VIDEO_MENU_FLAG_XMB_RIBBON_PARTICLES_ENABLE                  = (1u << 30)
};
/* Past what an enum constant may hold in C89 */
#define VIDEO_MENU_FLAG_XMB_PLASTIC_EFFECT_ENABLE (1u << 31)

typedef struct video_frame_menu_settings
{
   const char *rgui_theme_preset;
   const char *dynamic_wallpapers_dir;
   const char *ozone_color_theme;
   /* The message box's text this frame, NULL for none: the menu's
    * own, or under the threaded wrapper the frame's copy */
   const char *msgbox;
   unsigned rgui_color_theme;
   unsigned rgui_aspect_ratio;
   unsigned rgui_aspect_ratio_lock;
   unsigned rgui_particle_effect;
   unsigned rgui_thumbnail_delay;
   unsigned xmb_current_menu_icon;
   unsigned icon_thumbnails;
   unsigned xmb_thumbnail_scale_factor;
   unsigned xmb_vertical_fade_factor;
   unsigned timedate_style;
   unsigned timedate_date_separator;
   unsigned ticker_type;
   unsigned font_color_red;
   unsigned font_color_green;
   unsigned font_color_blue;
   unsigned changed_setting_color;
   unsigned playlist_show_history_icons;
   unsigned right_thumbnails;
   unsigned left_thumbnails;
   unsigned ozone_header_icon;
   unsigned ozone_header_separator;
   unsigned input_turbo_button;
   int      input_turbo_bind;
   unsigned startup_page;
   int      xmb_title_margin;
   int      xmb_title_margin_horizontal_offset;
   uint32_t flags; /* enum video_frame_menu_flags */
   bool     backdrop_blur;
   bool     disable_search_button;
   bool     xmb_hide_submenu_background_icons;
   bool     xmb_hide_selection_glow;
   /* Derived: whether path_menu_xmb_font is the FILE_PATH_UNKNOWN
    * placeholder, i.e. no custom menu font is configured. The path
    * itself stays out of the per-frame snapshot; the one frame-path
    * consumer only ever asks this predicate. */
} video_frame_menu_settings_t;

typedef struct video_frame_info
{
   /* Presents the display had seen before this frame's first one.
    * Every swap counts - core frame, BFI dark frame, shader sub-frame,
    * repeat - so it advances at the monitor's cadence, not the core's.
    * Owned by whichever thread presents: video_driver_frame() on the
    * direct path, the video thread under the threaded wrapper. */
   uint64_t swap_count;
   /* Driver Pacing: the identity the runloop released this frame under,
    * 0 when the driver's release does not own the frame, and the
    * minimum present interval it wants kept after this frame's
    * present (0 for none). The presenter attributes the frame's
    * markers, its present and the sleep that follows to the identity,
    * whichever thread it is on. */
   uint64_t driver_pacing_id;
   uint64_t recording_gpu_timestamp;
   uint64_t recording_pyrowave_duration;
   /* cpu_features_get_time_usec() as video_driver_frame() read it for
    * this frame: what anything drawn with the frame animates by, on
    * whichever thread draws it */
   retro_time_t frame_time;
   /* The CPU_FEATURES_MARK() frame_time is the instant of: a later
    * instant is frame_time plus CPU_FEATURES_MARK_TO_USEC() of the span
    * since, with no clock read for it where the perf counter is cheap */
   retro_perf_tick_t frame_mark;
   void *recording_gpu;
   void *userdata;
   void *widgets_userdata;
   void *disp_userdata;

   int custom_vp_x;
   int custom_vp_y;
   int crt_switch_center_adjust;
   int crt_switch_porch_adjust;
   int crt_switch_vert_adjust;

   unsigned hard_sync_frames;
   unsigned runahead_frames;
   unsigned aspect_ratio_idx;
   unsigned max_swapchain_images;
   unsigned driver_pacing_interval_us;
   unsigned fse_negotiation;
   /* Settings a driver reads while it draws a frame: they arrive with
    * the frame, so the thread that draws never reads what the menu
    * writes on the main thread. */
   unsigned hdr_expand_gamut;
   unsigned swapchain_bit_depth;
   /* Read by a driver answering set_filtering(), which the threaded
    * wrapper runs on the video thread */
   unsigned dingux_ipu_filter_type;
   unsigned dingux_rs90_softfilter_type;
#ifdef GEKKO
   unsigned overscan_correction_top;
   unsigned overscan_correction_bottom;
   /* The A/V encoder's gamma, set by the driver's resize from frame() */
   unsigned video_gamma;
#endif
   unsigned monitor_index;
   unsigned crt_switch_resolution;
   unsigned crt_switch_resolution_super;
   /* The output size the frame was built for, and the axes each of the
    * three below mean, all in one word, VIDEO_SCALE_PACK's layout. */
   unsigned dims;
   unsigned scale_dims;
   unsigned xmb_color_theme;
   unsigned menu_shader_pipeline;
   unsigned materialui_color_theme;
   /* Both axes in one word, VIDEO_SCALE_PACK's layout. */
   unsigned custom_vp_dims;
   unsigned black_frame_insertion;
   unsigned bfi_dark_frames;
   unsigned shader_subframes;
   unsigned current_subframe;
   unsigned fps_update_interval;
   unsigned memory_update_interval;
   unsigned time_show;
   unsigned msg_queue_delay;

   /* The display's peak in nits where Use Display Peak asks for it and
    * it is known, else 0: HDR metadata a driver sets while drawing comes
    * from here, not the settings. */
   float hdr_display_peak;
   float menu_wallpaper_opacity;
   float menu_framebuffer_opacity;
   float refresh_rate;
   float font_size;
   float font_msg_pos_x;
   float font_msg_pos_y;
   float font_msg_color_r;
   float font_msg_color_g;
   float font_msg_color_b;
   float xmb_alpha_factor;
   float xmb_ribbon_opacity;

   struct
   {
      /* Drop shadow offset.
       * If both are 0, no drop shadow will be rendered. */
      int drop_x, drop_y;
      /* ABGR. Use the macros. */
      uint32_t color;
      /* Must mirror struct font_params exactly: this struct is cast to
       * struct font_params* when handed to the font backends, so its layout
       * has to match field for field. */
      const float *color_hp;
      float x;
      float y;
      float scale;
      float x_scale;
      /* Drop shadow color multiplier. */
      float drop_mod;
      /* Drop shadow alpha */
      float drop_alpha;
      enum text_alignment text_align;
      bool full_screen;
   } osd_stat_params;

   uint32_t video_st_flags;
   uint16_t menu_st_flags;

   uint16_t frame_time_target;

   /* The statistics overlay's text, or an empty string when it is not
    * shown: a pointer, so a frame descriptor stays small enough to
    * build and hand over cheaply. The threaded wrapper keeps the
    * text with its frame slot until the worker is done. Never NULL. */
   const char *stat_text;
   size_t stat_text_len;

#ifdef GEKKO
   /* The A/V encoder's trap filter, set beside video_gamma */
   bool video_soft_filter;
#endif
#ifdef WIIU
   bool video_wiiu_prefer_drc;
#endif
   uint8_t remote_pad_bar;
   bool widgets_active;
   /* The widgets are off and their pass draws only the camera's
    * picture-in-picture (widgets_active is set for it) */
   bool camera_pip_only;
   /* gfx_widgets_visible() for this frame, answered once on the thread
    * that draws the widgets: whether the frame carries any of them */
   bool widgets_visible;
   bool notifications_hidden;
   bool menu_mouse_enable;
   bool input_menu_swap_ok_cancel_buttons;
   bool input_driver_nonblock_state;
   bool input_driver_grab_mouse_state;
   /* When the input this frame was made from was read; 0 if not
    * stamped. input_driver_get_poll_time(). */
   retro_time_t input_poll_time;
   bool hard_sync;
   bool scanline_sync;
   bool runahead;
   bool runahead_second_instance;
   bool preemptive_frames;
   bool fps_show;
   bool filter_enable;
   bool memory_show;
   bool statistics_show;
   bool statistics_hide_in_menu;
   bool framecount_show;
   bool core_status_msg_show;
   bool post_filter_record;
   bool windowed_fullscreen;
   bool vsync;
   bool adaptive_vsync;
   bool fullscreen;
   bool font_enable;
   bool hdr_support;
   bool menu_linear_filter;
   bool widget_volume_preview;
   bool widget_volume_placing;
   bool widget_tracker_preview;
   uint8_t widget_tracker_position;
   uint32_t widget_tracker_score_color;
   uint32_t widget_tracker_progress_color;
   uint8_t widget_unlock_preview; /* One-based anchor, zero during gameplay. */
   uint32_t widget_unlock_title_color;
   uint32_t widget_unlock_name_color;
   bool widget_shot_placing;
   uint8_t widget_shot_position;
   uint32_t widget_shot_title_color;
   uint32_t widget_shot_name_color;
   bool widget_load_placing;
   uint8_t widget_load_position;
   bool widget_notification_placing;
   uint8_t widget_notification_position;
   uint8_t widget_playback_position;
   uint8_t widget_status_position;
   bool widget_playback_placing;
   bool widget_status_placing;
   uint8_t widget_stats_position;
   bool widget_stats_placing;
   bool widget_core_message_placing;
   uint8_t widget_core_message_position;
   uint8_t widget_volume_position;
   uint8_t widget_volume_height;
   uint8_t widget_volume_rounding;
   uint8_t widget_preview_sample;
   uint32_t widget_playback_color;
   uint32_t widget_status_color;
   uint32_t widget_stats_color;
   uint32_t widget_load_title_color;
   uint32_t widget_load_system_color;
   uint32_t widget_notification_color;
   uint32_t widget_core_message_color;
   uint32_t widget_volume_color;
   /* Read by gfx_widgets_worker_step(), which the threaded wrapper runs
    * on the video thread. The two paths point at the settings for a
    * caller on the main thread, and at the frame's own copies for one
    * on the video thread - the wrapper repoints them as it hands the
    * frame over, as it does the statistics text. */
   const char *widget_dir_assets;
   const char *widget_path_font;
   /* The scale the worker lays the widgets out at, worked out from the
    * settings as the frame is built */
   float widget_scale_factor;
   /* video_driver_ui_display_aspect() as the frame is built */
   float widget_display_aspect;
#ifdef HAVE_OPENXR
   /* 1 + the host's token for the eyes the core drew this frame from,
    * given on the drawing thread before it is drawn; 0 for none */
   unsigned vr_give;
#endif
   /* Read by the menu driver's frame(), on the video thread */
   video_frame_menu_settings_t menu;
   float menu_ticker_speed;
   /* Read by a driver answering set_aspect_ratio(), which the threaded
    * wrapper runs on the video thread */
   bool ctx_scaling;
   /* Read by a driver answering apply_state_changes(), which the video
    * thread runs from thread_update_driver_state() */
   bool dingux_ipu_keep_aspect;
   bool scale_integer;
   bool video_smooth;
   bool libretro_running;
   /* The core ran this iteration: not paused, and not stopped under
    * the menu by menu_pause_libretro. The threaded wrapper's display
    * pacing holds to the content's period while it runs and to the
    * display's while it does not. */
   bool core_running;
   /* The menu is up at Menu Frame Rate 'Content Rate': the hold keeps
    * the content's period over the stopped core, as nothing else then
    * holds the menu to it. */
   bool menu_content_rate;
   bool xmb_shadows_enable;
   bool battery_level_enable;
   bool timedate_enable;
   bool runloop_is_slowmotion;
   bool runloop_is_paused;
   bool fastforward_frameskip;
   bool msg_bgcolor_enable;
   bool crt_switch_hires_menu;
   unsigned hdr_mode;
   float hdr_menu_nits;
   float hdr_paper_white_nits;
   float hdr_max_nits;
   /* Use Display Peak: a screen window's display gives its own */
   bool hdr_use_display_peak;
   bool overlay_behind_menu;
   bool scan_subframes;
   bool shader_active;
   bool media_shader_active;
   /* Ask the driver to keep a copy of what this frame put on screen,
    * so a later poke->present_last() can show it again without
    * re-rendering. Off unless a presenter is going to repeat frames. */
   bool retain_output;
   /* GPU recording is on, for a driver that reads frames back as it
    * draws them: it travels with the frame, so the thread that draws
    * never reads the recording state the main thread writes. */
   bool gpu_recording;
   bool recording_gpu_pending;
   bool recording_gpu_capture;
   bool recording_pyrowave;
   bool recording_pyrowave_full_output;
   bool recording_pyrowave_receive;
   bool recording_pyrowave_clock_valid;
   /* Record Game Only: the driver reads the recording's frame back
    * before drawing any UI over it. */
   bool record_game_only;
   bool threaded_present_repeat;
   /* The threaded presenter is holding each push to the display's
    * vblank: the setting is on and the wrapper is running. */
   bool threaded_display_pacing;
   /* ...and may hold on the display's vblank events instead of a
    * timer: its setting is on, no variable refresh rate is in use,
    * and the output is fullscreen. */
   bool threaded_pacing_vblank;
   bool present_timing_from_display;
   /* This frame's views and where each is drawn. views.num_views is 0
    * when the frame is drawn whole. */
   video_views_map_t views;
   video_views_layout_settings_t views_settings;
#ifdef HAVE_THREADS
   unsigned cached_replay;
#endif
   /* The screens' own windows: NULL while they are off or the driver
    * has none. Owned by video_driver_state_t, or under the threaded
    * wrapper by the frame's slot. */
   const video_windows_frame_t *windows;
   /* Each screen's placement from its menu rows, normalized. */
   video_screen_xr_t headset_screens[RETRO_VIDEO_VIEWS_MAX];
   /* The menu's own place, used once headset_menu_placed. */
   video_screen_xr_t headset_menu;
   /* Headset output: the screens' distance and width in metres, where
    * they are kept (enum video_openxr_placement), and a count of
    * recenter requests the driver compares with the last it saw. */
   float headset_distance;
   float headset_width;
   unsigned headset_placement;
   unsigned headset_recenter;
   /* Edit mode's count of let-go grabs: a quad set planned with it
    * shows them where the hands left them. */
   unsigned headset_edit_seq;
   /* Each core frame shows for this many headset frames and waits for
    * them in place of the window's vsync; 0 while the window paces. */
   unsigned headset_interval;
   /* The rate to ask the headset for, 0 for none. */
   float headset_request_hz;
   bool stereo_swap_eyes;
   bool headset_menu_placed;
   /* An unplaced menu opens in front of screen 1, not at its spot. */
   bool headset_menu_follow;
   /* The last frame sent again (paused, menu), not a new core frame. */
   bool frame_repeat;
   /* Threaded wrapper: names the frame's pixels, the same id only for the
    * same ones; 0 when it has none. Its buffers' addresses do not. */
   uint32_t frame_pixels_id;
   /* Backend output: success without consuming the supplied frame. */
   bool frame_not_consumed;
   /* Edit mode moves the headset's items: the menu's quad stays up. */
   bool headset_editing;
   /* Windows are on, but this redraw's targets use an older display
    * mapping and were held back. */
   bool windows_suppressed;
   /* The tracked eyes' views, which the headset shows as its
    * projection; -1 while it shows none. */
   int headset_eye[2];
   /* Last, as its placements are: VIDEO_FRAME_INFO_BYTES() */
   video_views_layout_t views_layout;
} video_frame_info_t;

/* The bytes of @info that are in use */
#define VIDEO_FRAME_INFO_BYTES(info) \
   (offsetof(video_frame_info_t, views_layout) \
    + VIDEO_VIEWS_LAYOUT_BYTES((info)->views_layout.num_placements))

enum gfx_ctx_shared_kind
{
   GFX_CTX_SHARED_NONE = 0,
   GFX_CTX_SHARED_EGL,
   GFX_CTX_SHARED_GLX,
   GFX_CTX_SHARED_WGL
};

/* A second context in the window context's share group, for a thread
 * of its own: textures and syncs are shared with the window's context,
 * framebuffers and vertex arrays are not. The handles are the context
 * driver's own, kept opaque here. */
typedef struct gfx_ctx_shared_context
{
   enum gfx_ctx_shared_kind kind;
   void *display;          /* EGLDisplay, or the X Display */
   void *config;           /* EGLConfig, or GLXFBConfig */
   void *context;          /* EGLContext, GLXContext or HGLRC */
   void *surface;          /* EGL: its own pbuffer, NULL surfaceless */
   unsigned long drawable; /* GLX: its own pbuffer */
   unsigned visual_id;     /* GLX: the config's visual */
   unsigned api;           /* EGL: the client API it binds */
   gfx_ctx_proc_t (*get_proc_address)(const char *);
} gfx_ctx_shared_context_t;

typedef void (*update_window_title_cb)(void*);
typedef bool (*get_metrics_cb)(void *data, enum display_metric_types type,
      float *value);
typedef bool (*set_resize_cb)(void*, unsigned dims);

typedef struct gfx_ctx_driver
{
   /* The opaque pointer is the underlying video driver data (e.g. gl_t for
    * OpenGL contexts). Although not advised, the context driver is allowed
    * to hold a pointer to it as the context never outlives the video driver.
    *
    * The context driver is responsible for it's own data.*/
   void* (*init)(void *video_driver);
   void (*destroy)(void *data);

   enum gfx_ctx_api (*get_api)(void *data);

   /* Which API to bind to. */
   bool (*bind_api)(void *video_driver, enum gfx_ctx_api,
         unsigned major, unsigned minor);

   /* Sets the swap interval. */
   void (*swap_interval)(void *data, int);

   /* Sets video mode. Creates a window, etc. The size is one word,
    * VIDEO_SCALE_PACK's layout. */
   bool (*set_video_mode)(void*, unsigned, bool);

   /* Gets current window size.
    * If not initialized yet, it returns current screen size. */
   /* Writes the size as one word, VIDEO_SCALE_PACK's layout. */
   void (*get_video_size)(void*, unsigned*);

   float (*get_refresh_rate)(void*);

   void (*get_video_output_size)(void*, unsigned*, char *, size_t);

   void (*get_video_output_prev)(void*);

   void (*get_video_output_next)(void*);

   get_metrics_cb get_metrics;

   /* Translates a window size to an aspect ratio.
    * In most cases this will be just width / height, but
    * some contexts will better know which actual aspect ratio is used.
    * This can be NULL to assume the default behavior.
    */
   float (*translate_aspect)(void*, unsigned, unsigned);

   /* Asks driver to update window title (FPS, etc). */
   update_window_title_cb update_window_title;

   /* Queries for resize and quit events.
    * Also processes events. The size is one word in
    * VIDEO_SCALE_PACK's layout, read and written through it. */
   void (*check_window)(void*, bool*, bool*, unsigned*);

   /* Acknowledge a resize event. This is needed for some APIs.
    * Most backends will ignore this. */
   set_resize_cb set_resize;

   /* Checks if window has input focus. */
   bool (*has_focus)(void*);

   /* Should the screensaver be suppressed? */
   bool (*suppress_screensaver)(void *data, bool enable);

   /* Checks if context driver has windowed support. */
   bool has_windowed;

   /* Swaps buffers. VBlank sync depends on
    * earlier calls to swap_interval. */
   void (*swap_buffers)(void*);

   /* Most video backends will want to use a certain input driver.
    * Checks for it here. */
   /* says what kind of window the context made:
    * input_driver_video_window() */
   void (*input_driver)(void*, const char *);

   /* Wraps whatever gl_proc_address() there is.
    * Does not take opaque, to avoid lots of ugly wrapper code. */
   gfx_ctx_proc_t (*get_proc_address)(const char*);

   /* Returns true if this context supports EGLImage buffers for
    * screen drawing and was initialized correctly. */
   bool (*image_buffer_init)(void*, const video_info_t*);

   /* Writes the frame to the EGLImage and sets image_handle to it.
    * Returns true if a new image handle is created.
    * Always returns true the first time it's called for a new index.
    * The graphics core must handle a change in the handle correctly. */
   bool (*image_buffer_write)(void*, const void *frame, unsigned width,
         unsigned height, unsigned pitch, bool rgb32,
         unsigned index, void **image_handle);

   /* Shows or hides mouse. Can be NULL if context doesn't
    * have a concept of mouse pointer. */
   void (*show_mouse)(void *data, bool state);

   /* Human readable string. */
   const char *ident;

   uint32_t (*get_flags)(void *data);

   void     (*set_flags)(void *data, uint32_t flags);

   /* Optional. Binds HW-render offscreen context. */
   void (*bind_hw_render)(void *data, bool enable);

   /* Optional. Gets base data for the context which is used by the driver.
    * This is mostly relevant for graphics APIs such as Vulkan
    * which do not have global context state. */
   void *(*get_context_data)(void *data);

   /* Optional. Makes driver context (only GL right now)
    * active for this thread. */
   void (*make_current)(bool release);

   /* Optional. Creates and binds a replacement window surface without
    * reinitializing the underlying graphics context/device. Returns true on
    * success and false on error. */
   bool (*create_surface)(void *data);

   /* Optional. Destroys the current window surface without reinitializing the
    * underlying graphics context/device. Returns true on success, or if no
    * window surface is bound, and false on error. */
   bool (*destroy_surface)(void *data);

   /* Optional. False while the context has nothing to present to - a
    * minimised or zero-sized window, a surface the compositor has
    * suspended, a swapchain that could not be created. swap_buffers()
    * still has to be called and still does the right thing; this only
    * tells the layer above that the frame went nowhere, so that it can
    * pace the loop itself instead of the context sleeping inside the
    * frame path where the frontend's own pacing cannot see it.
    *
    * A NULL entry means "always presentable", which is what every
    * driver that does not implement it did before.
    *
    * Placed last so drivers using positional initializers leave it
    * NULL without shifting any other vtable slot. */
   bool (*presentable)(void *data);

   /* When the most recent swap reached the display, in microseconds on
    * the clock cpu_features_get_time_usec() keeps; 0 when the context
    * cannot say. Never blocks. Read by the video driver's
    * get_last_present_time() poke for the presenter. Also placed last,
    * for the same reason as presentable. */
   retro_time_t (*last_present_time)(void *data);

   /* Make no context current on the calling thread. The threaded
    * wrapper's hardware ring binds the core's context on the main
    * thread with bind_hw_render(true) and, at teardown, gives it up
    * here rather than with bind_hw_render(false), which would bind the
    * driver's own context - the video thread's - on the main thread.
    * Optional; the ring lets the context driver's teardown handle a
    * still-current context when it is missing. Placed last, as above. */
   void (*release_current)(void *data);

   /* Optional, desktop GL: a context in the window context's share
    * group (gfx_ctx_shared_context_t). New and free run on a thread
    * with a context of the group current - the video thread with the
    * window's, or a hardware core's thread with the core's
    * (RETRO_ENVIRONMENT_GET_HW_SHARED_CONTEXT_INTERFACE) - and leave it
    * so; bind and unbind run on the thread that uses the context, which
    * never gets the window's surface. NULL where the driver has none. Placed
    * last, as above. */
   bool (*shared_context_new)(void *data, gfx_ctx_shared_context_t *out);
   bool (*shared_context_bind)(gfx_ctx_shared_context_t *ctx, bool bind);
   void (*shared_context_free)(gfx_ctx_shared_context_t *ctx);
   /* Optional: windows of their own for secondary screens, on the
    * thread that runs the context. Placed last, as above. */
   const gfx_ctx_window_driver_t *windows;
   /* Optional, for a video driver with no present_immediate poke of
    * its own: the same question, asked on the thread that runs the
    * context. Placed last, as above. */
   bool (*present_immediate)(void *data);
} gfx_ctx_driver_t;

typedef struct gfx_ctx_mode
{
   unsigned dims; /* VIDEO_SCALE_PACK(width, height) */
   bool fullscreen;
} gfx_ctx_mode_t;

typedef struct gfx_ctx_metrics
{
   float *value;
   enum display_metric_types type;
} gfx_ctx_metrics_t;

typedef struct gfx_ctx_ident
{
   const char *ident;
} gfx_ctx_ident_t;

/* Optionally implemented interface to poke more
 * deeply into video driver. */

enum video_texture_update
{
   VIDEO_TEXTURE_UPDATE_REFUSED = 0, /* no in-place path: load instead */
   VIDEO_TEXTURE_UPDATE_DONE,
   /* No staging free without waiting: the texture keeps what it had. */
   VIDEO_TEXTURE_UPDATE_DROPPED
};

/* The device a driver draws with, for a producer that makes frames on
 * it - a hardware video decoder - so its frames are imported rather
 * than copied (see import_texture). */
enum video_device_api
{
   VIDEO_DEVICE_NONE = 0,
   VIDEO_DEVICE_VULKAN,
   VIDEO_DEVICE_D3D11,
   VIDEO_DEVICE_D3D12,
   VIDEO_DEVICE_METAL,
   VIDEO_DEVICE_OPENGL
};

enum video_device_recording_cap
{
   VIDEO_DEVICE_CAP_ANDROID_CAPTURE_INTEROP = 1,
   VIDEO_DEVICE_CAP_VULKAN_ENCODE = 2
};

typedef struct video_device_info
{
   enum video_device_api api;
   /* Vulkan: VkInstance, VkPhysicalDevice, VkDevice, and the loader's
    * vkGetInstanceProcAddr. D3D11, D3D12: the ID3D11Device or
    * ID3D12Device in @device. Metal: borrowed id<MTLDevice> in
    * @device, valid until driver teardown; no ownership transfer. */
   void *instance;
   void *physical_device;
   void *device;
   /* Vulkan/D3D12 render queue, or D3D11 immediate context; borrowed. */
   void *queue;
   /* Existing Vulkan queue serialization; cold render-owner jobs only. */
   void *queue_lock;
   /* Optional immutable recording device descriptor, owned by the renderer. */
   const void *recording;
   retro_proc_address_t get_instance_proc_addr;
   retro_proc_address_t (*get_gl_proc_address)(const char *name);
   /* Render-owner jobs: enter frontend context, then restore core context. */
   void (*bind_gl_context)(void *data, bool enter);
   /* The driver's queue family: an image the driver imports is either
    * exclusive to it or shared with it (concurrent). */
   unsigned queue_family;
   /* API-specific final output format and precision, for cold capture setup. */
   unsigned output_format, output_bit_depth;
   /* image_pixfmt bits import_texture takes; 0 when it takes none. */
   uint32_t import_formats;
   uint32_t recording_caps;
   /* Bit positions from enum video_hw_decode, frozen at device creation. */
   uint32_t decode_backends;
} video_device_info_t;

/* A frame that lives on the driver's device; handles are given as
 * their bytes (a Vulkan non-dispatchable handle is 64 bits wide on
 * every target). Vulkan: a VkImage of
 * VK_FORMAT_G8_B8R8_2PLANE_420_UNORM for IMAGE_PIXFMT_NV12, and two
 * timeline semaphores - the driver's reads wait for @wait to reach
 * @wait_value, and it signals @done with @done_value once it reads the
 * frame no more. The frame is left in @layout, or in GENERAL from
 * UNDEFINED or PREINITIALIZED. Optional Y/UV plane views share the image's
 * lease and use R8/R8G8 or R16/R16G16 UNORM; both handles must be present.
 * D3D11, D3D12: NT handles - a shared DXGI_FORMAT_NV12 texture, and
 * two shared fences waited for and signalled as above; @layout names
 * the producer's set of handles, so that what a driver opened of them
 * is opened again when it changes. D3D12 may import a decoder array element
 * with an even visible crop origin; standalone textures use zeros. */
typedef struct video_frame_import
{
   uint64_t image;
   uint64_t plane_views[2]; /* optional Vulkan Y/UV views; same lease */
   uint64_t wait;
   uint64_t wait_value;
   uint64_t done;
   uint64_t done_value;
   uint32_t pixfmt;
   unsigned dims;
   unsigned layout;
   unsigned yuv;           /* IMAGE_YUV_FLAG_* */
   /* Destination: 0/8888 for SDR RGBA8, FP16 for linear scRGB.
    * Release the texture before changing this request. */
   uint32_t output_pixfmt;
   video_color_metadata_t color;
   unsigned array_slice;
   unsigned crop_x, crop_y;
   /* The producer's, for a consumer that will not have the frame read
    * after all: signals @done in the driver's place. The driver never
    * calls it for a GPU frame. NULL: nothing to do. */
   void (*abandon)(void *owner, uint64_t done, uint64_t done_value);
   void *owner;
   /* A frame in memory (@planar.planes[0] set, @image 0): 8-bit 4:2:0
    * planes the producer lends, @planar.yuv its colour space. Only
    * import_movie_frame takes one, from a driver listing
    * IMAGE_PIXFMT_I420 in video_device_info_t::import_formats; @abandon
    * is the planes' release, which that driver calls once its upload
    * has copied them, when it returns DONE - for any other answer the
    * caller releases or retries them, as it would a GPU frame. */
   struct texture_planar planar;
} video_frame_import_t;

#define VIDEO_FRAME_IMPORT_IS_CPU(f) ((f)->planar.planes[0] != NULL)

/* A mapping is valid until frame() consumes it; renew on the driver thread. */
typedef struct video_frame_memory
{
   void *data;
   size_t size;
   size_t pitch; /* zero for linear storage with flexible row pitch */
   unsigned width;
   unsigned height;
   enum retro_pixel_format format; /* UNKNOWN is permitted for linear storage. */
   /* Optional: producer sets before exposing pixels; driver clears after retire. */
   retro_atomic_int_t *cache_exposed;
} video_frame_memory_t;

/* A frame on its way back from the GPU (read_viewport_begin). The driver
 * may draw on before it is read. */
typedef struct video_readback
{
   void *handle;
   /* NULL, or for who began it alone, on that thread: whether wait() and
    * wait_hdr() do not block any more, or fail. It is asked until it says
    * so, before either is called; with @block it may wait for that. The
    * thread is release()'s too then. */
   bool (*poll)(void *handle, bool block);
   /* Any thread, and may block until the GPU is there: the topmost of the
    * rows, 32-bit B,G,R,X, and in *@pitch the bytes from one down to the
    * next, less than none where they lie from the bottom up. They stay the
    * driver's, and good until release(). NULL when the read failed. */
   const void *(*wait)(void *handle, ptrdiff_t *pitch);
   /* Instead of wait() for a frame that is HDR: the same rows as RGB of 16
    * bits a channel, packed, into @rgb, and what a PNG says of them */
   bool (*wait_hdr)(void *handle, uint16_t *rgb,
         struct rpng_hdr_metadata *meta);
   /* Any thread, unless there is a poll(); once, whether or not it was
    * waited for */
   void (*release)(void *handle);
   unsigned dims;                /* VIDEO_SCALE_PACK, of what is visible */
   /* It is made of the driver's device and has to be released before the
    * driver is freed. Without, it outlives the driver. */
   bool holds_driver;
} video_readback_t;

struct record_video_data;
struct record_video_lease;
typedef struct video_poke_interface
{
   uint32_t (*get_flags)(void *data);
   uintptr_t (*load_texture)(void *video_data, void *data,
         bool threaded, enum texture_filter_type filter_type);
   void (*unload_texture)(void *data, bool threaded, uintptr_t id);
   /* dims is one word, VIDEO_SCALE_PACK's layout. */
   void (*set_video_mode)(void *data, unsigned dims, bool fullscreen);
   float (*get_refresh_rate)(void *data);
   void (*set_filtering)(void *data, unsigned index, bool smooth, bool ctx_scaling);
   void (*get_video_output_size)(void *data,
         unsigned *dims, char *s, size_t len);

   /* Move index to previous resolution */
   void (*get_video_output_prev)(void *data);

   /* Move index to next resolution */
   void (*get_video_output_next)(void *data);

   uintptr_t (*get_current_framebuffer)(void *data);
   retro_proc_address_t (*get_proc_address)(void *data, const char *sym);
   void (*set_aspect_ratio)(void *data, unsigned aspectratio_index);
   void (*apply_state_changes)(void *data);

   /* Update texture. */
   void (*set_texture_frame)(void *data, const void *frame, bool rgb32,
         unsigned dims, float alpha);
   /* Enable or disable rendering. */
   void (*set_texture_enable)(void *data, bool enable, bool full_screen);
   void (*set_osd_msg)(void *data,
         const char *msg, size_t msg_len,
         const struct font_params *params, void *font);

   void (*show_mouse)(void *data, bool state);
   void (*grab_mouse_toggle)(void *data);

   struct video_shader *(*get_current_shader)(void *data);
   bool (*get_current_software_framebuffer)(void *data,
         struct retro_framebuffer *framebuffer);
   bool (*get_hw_render_interface)(void *data,
         const struct retro_hw_render_interface **iface);

   /* hdr settings */
   void (*set_hdr_menu_nits)(void *data, float menu_nits);
   void (*set_hdr_paper_white_nits)(void *data, float paper_white_nits);
   void (*set_hdr_expand_gamut)(void *data, unsigned expand_gamut);
   void (*set_hdr_scanlines)(void *data, bool scanlines);
   void (*set_hdr_subpixel_layout)(void *data, unsigned subpixel_layout);

   /* Optional GPU-native compressed-texture path (BCn/ETC/ASTC).
    * Drivers that can sample the format implement both; leaving them
    * NULL (the default) makes video_driver_texture_load() fall back to
    * a CPU decode + the normal RGBA8 load_texture.
    * supports_texture_format also answers TEXTURE_GPU_FORMAT_RGB10A2:
    * whether load_texture and update_texture take a pix10 image as
    * 10-bit. Without it such an image is narrowed to 8 bits first. */
   bool      (*supports_texture_format)(void *data,
         enum texture_gpu_format fmt);
   uintptr_t (*load_texture_compressed)(void *video_data,
         const struct texture_compressed *tc, bool threaded,
         enum texture_filter_type filter_type);

   /* Present the output retained by the last frame() that ran with
    * video_frame_info_t::retain_output set, again: no shader chain, no
    * menu, no OSD, a copy into the next swapchain image and a present.
    * Under BFI the whole group that frame made is replayed - its light
    * presents and its dark ones - so the strobe pattern holds. Returns
    * the number of swaps made, 0 when there is nothing retained or
    * nothing to present to. Drivers without a cheap way to do this
    * leave it NULL. */
   unsigned (*present_last)(void *data);

   /* When the driver's most recent present reached the display, on the
    * cpu_features_get_time_usec() clock; 0 when the driver cannot tell.
    * Never blocks. The presenter phase-locks its repeat deadline to
    * this, so repeats land on the display's cadence rather than a
    * timer's. */
   retro_time_t (*get_last_present_time)(void *data);

   /* Hardware-rendered cores under the threaded wrapper. The wrapper
    * keeps its own ring of the core's frames - image, semaphores,
    * command buffers - and these let it drive the driver with one of
    * them from the video thread and know when the driver is done with
    * it. All optional; a driver without them keeps hardware cores on
    * the unthreaded path. The image/semaphore/command pointers are the
    * driver's own API types behind void: retro_vulkan_image,
    * VkSemaphore, VkCommandBuffer for the Vulkan driver. */
   bool (*hw_ring_install)(void *data, const void *image,
         const void *semaphores, unsigned num_semaphores,
         unsigned src_queue_family,
         const void *cmd, unsigned num_cmd);
   /* A fence the wrapper owns: created unsignalled, signalled by
    * hw_ring_fence_signal after the frame the driver just submitted,
    * waited and reset by hw_ring_fence_wait from any thread. The wait
    * returns true once the fence has signalled and been reset, false
    * when timeout_us passed first; HW_RING_WAIT_FOREVER is the single
    * unbounded wait, which is what every platform but Cocoa uses -
    * there the video thread may need the main thread to run a job
    * before it can signal, so the wrapper waits in slices and pumps
    * between them, and only there. */
   bool (*hw_ring_fence_new)(void *data, void **fence);
   void (*hw_ring_fence_free)(void *data, void *fence);
   void (*hw_ring_fence_signal)(void *data, void *fence);
   bool (*hw_ring_fence_wait)(void *data, void *fence, unsigned timeout_us);
#define HW_RING_WAIT_FOREVER ((unsigned)-1)
   /* For drivers whose hardware cores hand over a whole texture each
    * frame rather than an image plus synchronisation (Direct3D 12): the
    * driver keeps a copy per ring slot. capture copies the core's
    * texture into the slot on the calling thread and submits the copy,
    * so it is ordered on the queue before anything the core submits
    * next; present_slot points the driver's frame at that slot's copy,
    * from the video thread. The texture pointer is the driver's own
    * type behind void (ID3D12Resource). */
   bool (*hw_ring_capture)(void *data, unsigned slot,
         const void *source, unsigned format);
   bool (*hw_ring_present_slot)(void *data, unsigned slot);
   /* For drivers whose core-facing context is not safe to share with
    * the video thread (Direct3D 11's immediate context): a context of
    * the core's own, recorded on the core's thread and replayed by the
    * driver from the video thread. capture then takes the context as
    * its source rather than a texture. */
   bool (*hw_ring_context_new)(void *data, void **ctx);
   void (*hw_ring_context_free)(void *data, void *ctx);
   /* For OpenGL, whose core renders into a framebuffer the driver
    * hands it: the framebuffer for a ring slot, valid in the core's
    * context. Called from the core's thread. */
   uintptr_t (*hw_ring_framebuffer)(void *data, unsigned slot);

   /* Replace the contents of a texture load_texture returned, in
    * place: @ti carries pixels of the same width, height and channel
    * order the texture was created with. The handle stays valid and
    * bound descriptors stay correct, so a streaming producer updates
    * one persistent resource instead of creating and destroying one
    * per frame. REFUSED when this handle cannot be updated in place,
    * in which case the caller loads a replacement. An update the
    * driver cannot take without waiting for the GPU (a busy staging
    * slot) is DROPPED, never reported as DONE. Optional; NULL when the
    * driver has no in-place path, and video_driver_texture_can_update()
    * reports that so callers never post updates it cannot run. */
   enum video_texture_update (*update_texture)(void *video_data,
         uintptr_t id, const struct texture_image *ti, bool threaded);

   /* The largest swap interval this driver can hold a frame for, or 0
    * when it has no limit of its own. The D3D APIs carry the interval
    * as a present parameter that stops at four, so those drivers
    * report that bound and the derived interval stays inside it - a
    * value the driver cannot express would otherwise present at one
    * while the audio rate was scaled for the full multiple. Drivers
    * that hold a frame for as long as they are asked leave it NULL. */
   unsigned (*get_swap_interval_cap)(void *data);

   /* Lending a streamed texture's upload memory, so a producer writes
    * a frame where update_texture copies it to the GPU from and the
    * copy into it goes away. Called on the driver's own thread: under
    * the thread wrapper the video thread lends after an update node
    * that asks (video_thread_async_load_t.lend) and answers readiness
    * itself (video_thread_lend_ready), so the wrapper's poke leaves
    * both NULL.
    *
    * texture_lend hands out slot @slot of texture @id's upload memory,
    * mapped and writable, when its rows lie the @pitch bytes apart the
    * caller writes them at; NULL, with nothing lent, otherwise. The
    * memory is the texture's until it is unloaded. With
    * texture_lend_per_write it expires on update: readiness then a new
    * texture_lend call acquires its replacement. Non-NULL @out_pitch
    * permits wider rows and receives their actual pitch; NULL requires
    * an exact match. update_texture given a texture_image whose pixels
    * are a lent slot uploads from there; with any slot lent, an update
    * from other memory only ever goes through the slots not lent.
    *
    * texture_lend_ready answers whether lent slot @slot may be written:
    * false while the GPU may still read the last upload from it. Never
    * waits. */
   void *(*texture_lend)(void *video_data, uintptr_t id, unsigned slot,
         size_t pitch, size_t *out_pitch);
   bool (*texture_lend_ready)(void *video_data, uintptr_t id,
         unsigned slot);

   /* How long the most recent frame call spent in its present waiting
    * for the display, in microseconds; 0 where it did not wait or the
    * driver cannot say. @shown is set when the frame is on the display
    * as the call returns - a swap that waits for the vertical blank
    * and comes back when it has passed - and cleared when the frame is
    * queued for a later one.
    *
    * For the threaded presenter. It times the frame call to know how
    * long a frame takes to draw, and holds the core back by that much
    * before each vblank; and it takes a frame to go out on the first
    * vblank after the call returns. A present that waits for the
    * vblank makes both wrong: the wait is counted as drawing, and the
    * frame is counted to the vblank after the one it went out on.
    * Placed last: a table that stops short of it leaves it NULL. */
   retro_time_t (*get_last_present_wait)(void *video_data, bool *shown);

   /* Hold filter chains for count views; 0 frees them. The main thread
    * calls it, or waits while the video thread runs it, so a driver may
    * parse its shader preset here. */
   void (*set_view_count)(void *data, unsigned count);

   /* The core's hardware context goes next: from its context_destroy
    * to its unload the core may wait on the device without the queue
    * lock, so stop the driver's own threads that submit to the core's
    * queue. The driver may present on until it is freed: a staged
    * content load keeps it up until the next session's drivers. The
    * main thread calls it, or waits while the video thread runs it. */
   void (*hw_context_destroying)(void *data);

   /* A headset's refresh, for the main thread: the rate it runs at as
    * measured, 0 until known, and up to cap of the rates it can be
    * asked for into rates, *count of them. */
   float (*get_headset_refresh)(void *data, float *rates, unsigned cap,
         unsigned *count);

   /* The frames the driver gets from now on are @rgb32 (XRGB8888, else
    * RGB565) and up to RARCH_SCALE_BASE * @input_scale on a side: a
    * software filter was chosen, removed, or turned on or off. True
    * when the driver takes them as it is set up now, adapting in place;
    * false, and the frontend sets the driver up again. Called from the
    * main thread with no frame in flight, or under the threaded video
    * wrapper from the video thread while the main thread waits.
    * Optional. */
   bool (*set_frame_format)(void *data, bool rgb32, unsigned input_scale);

   /* Frame memory, for the threaded video wrapper's frame buffers: a
    * frame pushed from inside one is read by the GPU where it lies, so
    * a frame the wrapper took in is never copied a second time on its
    * way up. All three are called on the driver's own thread.
    *
    * frame_mem_alloc maps @size bytes the CPU writes and the GPU reads,
    * at least 64-byte aligned (16 with frame_mem_map), names them in @id, sets @cached when
    * the CPU reads them back at cached speed, and @pitch_align to the
    * row pitch multiple frame() reads them at in place; NULL when it
    * has none.
    * frame() given a frame inside them uploads from there.
    * frame_mem_ready answers whether @id may be written: false while a
    * frame submitted from it may still be read. Never waits.
    * frame_mem_free lets @id go once nothing in flight reads it.
    * Optional, all three or none. */
   void *(*frame_mem_alloc)(void *data, size_t size, uintptr_t *id,
         bool *cached, unsigned *pitch_align);
   bool  (*frame_mem_ready)(void *data, uintptr_t id);
   void  (*frame_mem_free)(void *data, uintptr_t id);

   /* The device the driver draws with; false when it has none to share.
    * Any thread: the handles stand for the driver's life. */
   bool (*get_device)(void *data, video_device_info_t *info);
   /* Converts @frame into texture *@id on the GPU, the frame never
    * reaching the CPU: *@id 0 makes the texture (RGBA, @filter) and
    * sets it. Never waits for the frame: the GPU does. DROPPED when no
    * conversion slot is free, and then @frame->done is not signalled;
    * REFUSED when the frame cannot be imported. Called on the driver's
    * own thread. Optional. */
   enum video_texture_update (*import_texture)(void *data, uintptr_t *id,
         const video_frame_import_t *frame,
         enum texture_filter_type filter);

   /* What the last frame's present waited for besides the display, in
    * microseconds: @fence_wait the frame's own GPU work, where a driver
    * waits it out before presenting (the Vulkan driver does for a
    * hardware core under the threaded wrapper); @lock_wait the queue
    * lock, held by a core submitting from its own thread. Read on the
    * video thread next to get_last_present_wait. Optional. */
   void (*get_last_present_sync)(void *video_data,
         retro_time_t *fence_wait, retro_time_t *lock_wait);

   /* Reads back the frame just drawn for a GPU recording, never
    * redrawing it: BGR24 bottom up, or with @bgrx 32-bit B,G,R,X with
    * *bottom_up set to the row order written; viewport width * 3 or * 4
    * per row. Called on the video thread; the threaded wrapper records
    * through it. Optional. */
   bool (*record_read)(void *data, uint8_t *buffer, bool bgrx,
         bool *bottom_up);
   /* Imports a movie frame for the following NULL refresh. NULL clears
    * the movie source. Same ownership results as import_texture. */
   enum video_texture_update (*import_movie_frame)(void *data,
         const video_frame_import_t *frame);
   /* Driver-thread menu loan. Publish with set_texture_frame, identical
    * dimensions/format, before any other driver call. NULL declines.
    * The row pitch may include padding. Optional. */
   void *(*get_menu_framebuffer)(void *data, bool rgb32,
         unsigned dims, size_t *pitch);
   /* Worker-owned menu uploads; zero pitch alignment means tight rows.
    * set_texture_frame retains storage until frame_mem_ready;
    * frame_mem_free releases it.
    * Optional, requires both frame-memory lifetime callbacks. */
   void *(*menu_mem_alloc)(void *data, size_t size, uintptr_t *id);
   unsigned menu_mem_pitch_align;
   /* Lent pointers expire on update; acquire fresh pointer/pitch once ready. */
   bool texture_lend_per_write;

   /* Driver Pacing: the graphics driver's release of each frame, where
    * the driver's presentation API has one (NVIDIA Reflex through
    * VK_NV_low_latency2, NVAPI). All optional; a driver without them
    * leaves the runloop on its own pacing.
    *
    * driver_pacing_set asks for @mode (enum video_driver_pacing_mode)
    * and answers with the enum video_driver_pacing_reason it ended up
    * in: NONE when the mode is in effect, the reason otherwise. Called
    * on the thread that runs the frame loop, every frame while the
    * mode is wanted, since a replaced swapchain comes up without it.
    * Never blocks on the GPU. All three are called on the frame loop's
    * thread while the driver's frame may be running on the video
    * thread; a driver whose mode lives with its swapchain applies the
    * answer from its own thread and reports the last one it gave.
    *
    * driver_pacing_wait is the release: called once per content frame,
    * after the frame @frame_id was handed to the driver and before the
    * next frame's input is sampled, only while driver_pacing_set
    * answered NONE. It holds the calling thread, @max_wait_us at most,
    * until that frame has been presented and the driver's sleep that
    * follows it says the next frame may start; @next_id is the identity
    * the released frame will carry, for a backend that names it at its
    * input. Returns false when the backend could not release and the
    * caller is to pace as before.
    * The identity of each frame, and the minimum present interval the
    * driver is to keep after it, travel in video_frame_info_t
    * (driver_pacing_id, driver_pacing_interval_us), so the presenter
    * attributes markers, present and sleep whichever thread it is on.
    *
    * driver_pacing_mark reports the latency marker @marker (enum
    * video_driver_pacing_mark) for the frame @frame_id; the runloop
    * reports the input sample and simulation boundaries, the driver
    * its own render and present ones. Cheap, never blocks, ignored
    * when the mode is not in effect. */
   unsigned (*driver_pacing_set)(void *data, unsigned mode);
   bool (*driver_pacing_wait)(void *data, uint64_t frame_id,
         uint64_t next_id, unsigned max_wait_us);
   void (*driver_pacing_mark)(void *data, uint64_t frame_id, unsigned marker);
   /* Cold owner-thread preparation; all results retain the source lease. */
   enum video_texture_update (*prepare_import_texture)(void *data, uintptr_t id,
         const video_frame_import_t *frame);
   /* Optional renewable frame memory. Requires all three frame_mem callbacks.
    * After alloc() or ready(), returns the current mapping. No GPU calls on
    * the producer.
    * All mappings in a pool must use the same pitch (zero permits any pitch). */
   bool (*frame_mem_map)(void *data, uintptr_t id,
         video_frame_memory_t *mapping);
   /* Whether a present made now, with vsync off, goes straight to the
    * scanout - it tears - rather than waiting for a vblank or a
    * compositor. Called after a frame, on its thread. A driver that
    * cannot tell leaves it NULL. */
   bool (*present_immediate)(void *data);

   /* The core's context_destroy has run and its library closes next:
    * the driver lets go of whatever it holds of the core's, calling
    * any teardown callback of the core's now, while its code is still
    * loaded. The driver may present on, as after hw_context_destroying.
    * The main thread calls it, or waits while the video thread runs it. */
   void (*hw_context_destroyed)(void *data);

   /* Which frame the time get_last_present_time() last gave is of, by
    * the driver's own count of the frames it drew; 0 when the driver
    * cannot tell. A driver whose reports arrive late or several at a
    * time has this: two reports are then this many frames apart, where
    * without it they are taken as one frame apart. Read right after
    * get_last_present_time(), on its thread. */
   uint32_t (*get_last_present_frame)(void *data);

   /* A screenshot that does not hold up its caller: draws the cached
    * frame, as read_viewport does, and sets the visible part of the
    * viewport on its way into @rb, which waits for it later. The caller
    * releases it. With @hdr an HDR frame may come as one (wait_hdr);
    * without, it is tonemapped. False when nothing was begun; read_viewport is the way
    * then. A driver with this draws in read_viewport and
    * read_viewport_hdr too: a screenshot does not draw ahead of them. */
   bool (*read_viewport_begin)(void *data, video_readback_t *rb, bool hdr);

   /* Optional, on the video thread. Immutable white menu masks drawn
    * as ordinary sprites only. With r8, each pixels pointer lends tightly
    * packed coverage bytes instead of RGBA. Return independently unloadable handles
    * for every image, or false with no resources retained. */
   bool (*load_menu_masks)(void *data, const struct texture_image *images,
         unsigned count, enum texture_filter_type filter, uintptr_t *ids, bool r8);

   /* Optional. The frame to record next where it lies: the newest on the
    * wrapper's thread, with @in_turn each once and in order, as
    * read_viewport has them without the wrapper. False requests
    * record_read, or read_viewport. True
    * with NULL data means nothing ready. Otherwise lend the frame, 32
    * bits a pixel, by its data, pitch and rgba, with 64 bytes readable
    * after it. The owner and release callback must outlive the driver. */
   bool (*record_acquire)(void *data, unsigned dims, bool in_turn,
         struct record_video_data *vid, struct record_video_lease *lease);

   /* Optional. set_view_count() for a larger count that builds nothing
    * and that nobody waits for. Where it leaves views without a filter
    * chain of the preset, they draw without it until the load that the
    * driver asks for (video_driver_views_load_want()) or a preset has
    * built them. False where set_view_count() is to be called. */
   bool (*grow_view_count)(void *data, unsigned count);

   /* set_shader() without a preset needs nothing of the main thread's
    * and hands it nothing to do: no one waits for it */
   bool shader_off_posts;

   /* As much for set_view_count() with a larger count, which builds
    * nothing */
   bool views_grow_posts;
} video_poke_interface_t;

/* dims is the frame's size, VIDEO_SCALE_PACK'd; msg is for showing a
 * message on the screen along with the video frame. */
typedef bool (*video_driver_frame_t)(void *data,
      const void *frame, unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info);

/* ---- Deferred (per-frame) shader loading ---- */

enum shader_load_state
{
   SHADER_LOAD_IDLE = 0,       /* No pending work                        */
   SHADER_LOAD_COMPILING,      /* Compiling passes, one per frame        */
   SHADER_LOAD_DONE,           /* Complete - swap into active chain       */
   SHADER_LOAD_FAILED          /* Error - revert to previous or stock    */
};

/* The load belongs to two threads: the main thread, which starts it,
 * ticks it and tells the menu, and the thread the video driver runs
 * on, which builds the passes.  Without threaded video they are one
 * thread.  With it, a step runs on the video thread between frames
 * while busy is set, and the main thread reads nothing else of this
 * while it is: the clear of busy is what publishes the step's writes. */
struct slang_text_target;

/* A main load's begin, once its preset has been read */
enum shader_load_begin_state
{
   SHADER_LOAD_BEGIN_NONE = 0,
   SHADER_LOAD_BEGIN_WANTED, /* the next tick asks the driver           */
   SHADER_LOAD_BEGIN_POSTED  /* the video thread's, answered in the
                              * state it publishes as busy clears       */
};

/* What was asked for while a main load was in the driver's hands, which
 * has to let go of it first */
struct shader_load_next
{
   char     preset_path[PATH_MAX_LENGTH]; /* "": no shader */
   unsigned type;
   bool     message;
   void    *read;          /* the preset, being read meanwhile, or NULL */
};

typedef struct shader_load_deferred
{
   enum shader_load_state state;    /* COMPILING while it is read, too */
   char                   preset_path[PATH_MAX_LENGTH];
   unsigned               type;         /* enum rarch_shader_type        */
   unsigned               current_pass; /* next pass to compile          */
   unsigned               total_passes;
   void                  *driver_data;  /* driver-specific work state    */
   task_notify_t          done;         /* told once the load ends       */
   void                  *precompile;   /* the passes compiling ahead    */
   void                  *stepper;      /* the passes stepping on the task thread */
   retro_atomic_int_t     busy;         /* a step runs on another thread */
   retro_atomic_int_t     cancel;       /* the next step ends the load   */
   /* Behind the wrapper, the main load's begin or cancel step sent next:
    * a screen preset's load has the offers, and the step leaves them. */
   bool                   offers_away;
   bool                   begin_offers_away; /* as its begin was sent */
   /* The driver's own tasks building the load's passes: a cancel waits
    * for none to be left before its step frees what they build into,
    * and the driver's steps end the load only once none are. */
   retro_atomic_int_t     builds;
   /* Set by the driver's begin: its step may run on any thread but the
    * finalizing one, since the chain is not on screen before that and
    * a pass's objects are made at device level. */
   bool                   step_any_thread;
   /* Set by the driver's begin, in what it keeps for the load: the source
    * text its steps will want of a slang pass, printed ahead with it. */
   const struct slang_text_target *text;
   /* Set by the driver's begin, unless lent: the preset it parsed and
    * keeps, whose passes compile ahead. Read before the first step only,
    * which may write it. */
   const struct video_shader *preset;
   /* The menu's own, set by it before it asks for a load: what the driver
    * parsed is copied there as the load starts, and this is NULL again.
    * The menu may have let go of it by then where the preset is read
    * first: it is compared with the menu's and not looked into. */
   struct video_shader   *fill;
   /* The preset's files being read on a task: the driver's begin comes
    * after, with what was parsed of them */
   void                  *read;
   struct video_shader   *parsed;  /* video_shader_deferred_preset() */
   struct glslang_last_pass *last_pass; /* of parsed, or NULL: not read */
   enum shader_load_begin_state begin; /* the main thread's to write */
   /* This load is ending, for that one to follow it. The video thread
    * reads whether there is one only once cancel is set. */
   struct shader_load_next *next;
   bool                   message; /* tell the user how it goes */
   /* The load's reference to the files its passes are made of, read once
    * for all of them: set before the driver's begin, with those that the
    * parse read, or by it. The driver's steps and the tasks compiling
    * ahead read through it (glslang_util.h, video_shader_files_text()).
    * NULL where there is none. */
   void                  *include_cache;
   /* Set by the driver's steps: the finalizing one hands work to the
    * thread that posts it (video_thread_call_on_waiter), which waits. */
   bool                   finish_waits;
   bool                   preview; /* build for Quick Menu, never replace the preset */
   bool                   confirm_preview; /* scoped to a matching Load Preset action */
   bool                   ahead; /* a screen's: its passes were started compiling */
   /* The main load, but of no new preset: the filter chains of the one on
    * screen that views were counted without (grow_view_count). The
    * driver's begin refuses where none is missing. */
   bool                   views;
   const struct video_shader *lent; /* a screen's preset: begin builds from it and parses nothing */
   unsigned               screen_slot;  /* with lent: the slot the result belongs to */
   int                    screen_gen;   /* with lent: the generation it builds */
} shader_load_deferred_t;

/* shader_load_deferred_t.cancel as the driver's teardown stores it: a
 * screen preset's cancel step too is sent with a wait. */
#define SHADER_LOAD_CANCEL_WAIT 2

typedef struct video_driver
{
   /* Should the video driver act as an input driver as well?
    * A driver starts no input driver: it says what kind of window it
    * made (input_driver_video_window()) and the frontend starts the
    * input driver that goes with it. */
   void *(*init)(const video_info_t *video);

   /* Updates frame on the screen.
    * Frame can be either XRGB1555, RGB565 or ARGB32 format
    * depending on rgb32 setting in video_info_t.
    * Pitch is the distance in bytes between two scanlines in memory.
    *
    * When msg is non-NULL,
    * it's a message that should be displayed to the user. */
   video_driver_frame_t frame;

   /* Should we care about syncing to vblank? Fast forwarding.
    *
    * Requests nonblocking operation.
    *
    * True = VSync is turned off.
    * False = VSync is turned on.
    * */
   void (*set_nonblock_state)(void *data, bool toggle,
         bool adaptive_vsync_enabled,
         unsigned swap_interval);

   /* Is the window still active? */
   bool (*alive)(void *data);

   /* Does the window have focus? */
   bool (*focus)(void *data);

   /* Should the screensaver be suppressed? */
   bool (*suppress_screensaver)(void *data, bool enable);

   /* Does the graphics context support windowed mode? */
   bool (*has_windowed)(void *data);

   /* Sets shader. Might not be implemented. Will be moved to
    * poke_interface later. */
   bool (*set_shader)(void *data, enum rarch_shader_type type,
         const char *path);

   /* Frees driver. */
   void (*free)(void *data);

   /* Human-readable identifier. */
   const char *ident;

   void (*set_viewport)(void *data, unsigned dims,
         bool force_full, bool allow_rotate);

   void (*set_rotation)(void *data, unsigned rotation);
   void (*viewport_info)(void *data, struct video_viewport *vp);

   /* Reads out in BGR byte order (24bpp). */
   bool (*read_viewport)(void *data, uint8_t *buffer, bool is_idle);

#ifdef HAVE_OVERLAY
   void (*overlay_interface)(void *data,
         const video_overlay_interface_t **iface);
#endif
   void (*poke_interface)(void *data, const video_poke_interface_t **iface);
   unsigned (*wrap_type_to_enum)(enum gfx_wrap_type type);

   /* Optional: Begin deferred (per-frame) shader compilation.
    * Prepares pass 0 for compilation. Returns true on success.
    * If NULL, falls through to synchronous set_shader(). */
   bool (*shader_load_begin)(void *data,
         shader_load_deferred_t *deferred);

   /* Optional: Compile one shader pass per call.
    * Called once per frame from the runloop.
    * Returns true when more work remains, false when done.
    * On completion, the driver swaps in the new filter chain. */
   bool (*shader_load_step)(void *data,
         shader_load_deferred_t *deferred);

#if defined(HAVE_GFX_WIDGETS)
   /* if set to true, will use display widgets when applicable
    * if set to false, will use OSD as a fallback */
   bool (*gfx_widgets_enabled)(void *data);
#endif
   /* Optional. Invoked by the runloop immediately before core_reset()
    * (and any other path that may invalidate core-owned GPU resources
    * referenced by the driver's HW render cache). Implementations must
    * wait for any in-flight GPU work that could still reference those
    * resources, then drop all cached pointers/handles supplied by the
    * core through the libretro HW render interface. May be called
    * when no HW context is active; implementations must tolerate that. */
   void (*invalidate_hw_render_cache)(void *data);

   /* Optional. Reads the current viewport as native HDR pixels for an HDR
    * screenshot: three uint16_t per pixel (R,G,B, host order) written to
    * @buffer (which must hold width*height*6 bytes), bottom-up like
    * read_viewport, without the HDR->SDR tone-map that read_viewport applies.
    * With a NULL buffer, report whether the current output mode allows
    * HDR capture without rendering, reading pixels or writing metadata.
    * A subsequent read can still fail if the mode or viewport changes.
    * Fills *out_meta with the colour-space metadata to tag the PNG (PQ /
    * Rec.2020 etc.). Returns false if HDR read-back is unavailable (the
    * caller then falls back to the ordinary SDR read_viewport); a NULL vtable
    * entry is treated the same as returning false.
    *
    * Placed last in the struct so drivers using positional initializers
    * (which stop well before here) leave it NULL without shifting any other
    * vtable slot. */
   bool (*read_viewport_hdr)(void *data, uint16_t *buffer, bool is_idle,
         struct rpng_hdr_metadata *out_meta);

   /* Optional. When non-NULL, the OSD font is created and
    * destroyed for this driver by the layer above - by
    * video_driver_init_internal()/video_driver_free_internal() when
    * running unthreaded, and by the CMD_INIT/CMD_FREE handlers in
    * video_thread_wrapper.c (which run on the video thread) when
    * threaded. Drivers that declare it must not call
    * font_driver_init_osd()/font_driver_free_osd() themselves.
    *
    * Leaving it NULL keeps the driver responsible for its own
    * OSD font, which is what every unmigrated driver still does.
    *
    * Placed last, after read_viewport_hdr, so drivers using positional
    * initializers leave it zero (== DONT_CARE) without shifting any
    * other vtable slot. */
   const struct font_renderer *font_backend;

#ifdef HAVE_OPENXR
   bool (*set_vr_content_info)(void *data, const video_vr_content_info_t *info);
#endif

   /* Optional: read_viewport as 32-bit B,G,R,X, viewport width * 4
    * per row, with *bottom_up set to the row order written. Lets GPU
    * recording skip the BGR24 conversion. */
   bool (*read_viewport_bgrx)(void *data, uint8_t *buffer, bool is_idle,
         bool *bottom_up);

   /* Software maxima may change within the initial input-scale capacity. */
   bool max_geometry_in_place;
   /* Draws image screens on every output it has, or reports
    * GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK there. */
   bool views_images;
   /* 1u << RARCH_SHADER_ type bits it runs a screen's own preset in */
   unsigned screen_presets;
   /* frame() reads only visible pixels from a pitched host frame.
    * The last row need not have trailing pitch padding.
    * Zero requires packing; otherwise this is the required power-of-two
    * byte alignment of the source address and pitch. */
   unsigned char unpadded_tail_alignment;
   /* shader_load_step() leaves a preset's compiling to other threads,
    * and init() leaves the preset to it when the info says so */
   bool shader_loads_away;
   /* Set up for packed 10-bit frames it takes them whatever its output,
    * and not only while GFX_CTX_FLAGS_SCREEN_10BPC_SOURCE is there */
   bool source_10bit_sdr;
} video_driver_t;

#ifdef HAVE_OPENXR
/* What the headset's host says of it. */
enum video_xr_headset_bits
{
   /* Its session is alive and the driver doesn't hide it. */
   VIDEO_XR_HEADSET_PRESENTING = (1 << 0),
   VIDEO_XR_HEADSET_FOCUSED    = (1 << 1),
   /* The pose calls answer: a core's RETRO_VIDEO_VIEWS_STATUS_HMD. */
   VIDEO_XR_HEADSET_TRACKING   = (1 << 2),
   /* The headset shows its frames. */
   VIDEO_XR_HEADSET_VISIBLE    = (1 << 3)
};

/* What owns the OpenXR session: the desktop's XR thread, or a Quest
 * context's own frame. It registers from its driver's init and clears
 * itself when it stops; the driver's free forgets it too. */
typedef struct video_xr_host
{
   /* Any thread: VIDEO_XR_HEADSET_ bits. */
   unsigned (*state)(void *user);
   /* The thread that draws the host's frames. sample runs once a frame,
    * for the core's next, @ahead frames past those already handed over,
    * and writes the frame's RETRO_VR_FRAME_ bits. eye_state hands out
    * the sampled eyes and a token for them; give, before the frame the
    * core drew from them is drawn, has the projection show them. */
   bool (*sample)(void *user, unsigned ahead, uint32_t *frame_flags);
   bool (*eye_state)(void *user, struct retro_vr_eye_state out[2],
         unsigned *token);
   void (*give)(void *user, unsigned token);
   /* The space tracked content is in, and one eye's recommended image
    * size; what was granted is written back. */
   bool (*set_space)(void *user, enum retro_vr_reference_space *space,
         unsigned *eye_width, unsigned *eye_height);
   /* The drawing thread, after sample: the head as sampled. */
   bool (*head_pose)(void *user, struct retro_vr_head_pose *out);
   /* The drawing thread, after sample: locates the hands at the
    * sample's time. Asked once a core has asked for the hands. NULL if
    * the host has none. */
   bool (*locate_hands)(void *user);
   /* The drawing thread, after locate_hands: the hands as located.
    * NULL if the host has none. */
   bool (*controller_poses)(void *user,
         struct retro_vr_controller_poses *out);
   /* Any thread: one eye's recommended image size. */
   bool (*eye_size)(void *user, unsigned *eye_width, unsigned *eye_height);
   /* The drawing thread, after a reinit set the same content's space
    * again: the host places the views the core was last given in it,
    * through the room, and tells a core whose origin moved. NULL if the
    * host keeps none. */
   void (*resume)(void *user);
   void *user;
} video_xr_host_t;

/* NULL forgets the host. */
void video_driver_set_xr_host(const video_xr_host_t *host);
/* Whether the current context is a headset's own (its get_flags). */
bool video_context_driver_headset_inline(void);
/* Whether this build shows a headset through the video driver named:
 * the menu lists the headset's settings for it. */
bool video_driver_has_headset_path(const char *ident);
/* VIDEO_XR_HEADSET_ bits; 0 without a host. */
unsigned video_driver_xr_headset(void);
/* After a video init: the core's VR content goes to the new driver. */
void video_driver_vr_driver_changed(void);

void video_driver_vr_content_clear(void);
bool video_driver_vr_sample_tracking(void);
/* The drawing thread: after each frame under the threaded wrapper, a
 * sample for the core @ahead frames past those handed over; and the
 * eyes a frame was drawn from (video_frame_info_t::vr_give - 1) given
 * before it is drawn. */
void video_driver_vr_publish(unsigned ahead);
void video_driver_vr_give(unsigned token);
/* Main thread: 1 + the token of the eyes handed to the core since the
 * last frame, or 0 */
unsigned video_driver_vr_give_take(void);
bool video_driver_get_vr_head_pose(struct retro_vr_head_pose *out);
bool video_driver_get_vr_controller_poses(
      struct retro_vr_controller_poses *out);
bool video_driver_get_vr_frame_state(struct retro_vr_frame_state *out);
#endif

/* A window's bounds as the user left them, for its screen's settings */
typedef struct video_window_bounds
{
   unsigned pos;
   unsigned dims;
   /* The screens of the window they are from */
   unsigned screens;
   /* The edit count of what it was made for at the last save, and at
    * the last move */
   unsigned edit;
   unsigned pos_edit;
   /* Count moves, and moves or resizes; 0 for none yet */
   unsigned moves;
   unsigned sizes;
} video_window_bounds_t;

/* A screen's own window's layout, as its renderer last published it;
 * generation 0 for none */
/* What a window's layout was laid out from: its frame's parameters,
 * screens and size, and the generation of the frame's core map */
typedef struct video_window_layout_key
{
   float single_aspect;
   float ratio;
   unsigned gap;
   unsigned small_position;
   unsigned small_size;
   unsigned core_gen;
   unsigned screens;
   unsigned dims;
   unsigned stereo_mode;
   unsigned screen_layout;
   unsigned rotation;
   unsigned core_rotation;
   unsigned layout_rotation;
   bool stretch;
   bool swap_eyes;
   bool scale_integer;
} video_window_layout_key_t;

typedef struct video_window_layout
{
   video_views_layout_t layout;
   video_views_map_t core_map;
   video_window_bounds_t bounds;
   /* The frame's core map taken into core_map this lend, or NULL */
   const video_views_map_t *core_lent;
   /* layout's, while key_valid; core_map is of core_gen while
    * core_valid */
   video_window_layout_key_t key;
   unsigned core_gen;
   unsigned core_dims;
   unsigned window_dims;
   /* The display it was drawn on */
   unsigned display;
   /* The serial of the frame snapshot it was drawn from */
   unsigned serial;
   unsigned generation;
   /* It had the keyboard focus */
   bool focused;
   bool key_valid;
   bool core_valid;
} video_window_layout_t;

/* One window's published layouts, handed over by index as the window
 * title is (see window_title_slot): the publisher fills a slot no
 * reader holds and exchanges its index into 'published', the main
 * thread exchanges it out and reads that slot until it takes another. */
typedef struct video_window_layouts
{
   video_window_layout_t slot[3];
   video_window_bounds_t bounds;  /* the publisher's */
   retro_atomic_int_t published;  /* slot + 1; 0: nothing new */
   unsigned next;                 /* the publisher's: slot to fill */
   unsigned last;                 /* the publisher's: slot + 1 */
   unsigned focus;                /* the publisher's: focused generation */
   unsigned held;                 /* the main thread's: slot + 1 */
   unsigned bounds_moves;         /* the main thread's: last taken */
   unsigned bounds_sizes;
   /* The main thread's: the serial of the snapshot that last asked
    * for the window differently; a layout drawn before it is not
    * shown */
   unsigned from;
} video_window_layouts_t;

/* The platform's displays, handed over by index as the window layouts
 * are: the UI thread fills a slot no reader holds and exchanges its
 * index into 'published'; the app thread takes it at its frame. */
typedef struct video_window_displays
{
   video_window_display_t slot[3][VIDEO_WINDOW_DISPLAYS_MAX];
   unsigned count[3];
   retro_atomic_int_t published;  /* slot + 1; 0: nothing new */
   unsigned next;                 /* the publisher's: slot to fill */
   unsigned last;                 /* the publisher's: slot + 1 */
   unsigned held;                 /* the app thread's: slot + 1 */
   bool pending[3];               /* one is coming; own is a guess */
#ifdef HAVE_THREADS
   int ordinal_gen[3];
   retro_atomic_int_t latest_ordinal_gen; /* invalidates a retained route */
#endif
} video_window_displays_t;

/* The app thread's route for a redraw, which may run on the video
 * thread: video_window_displays_t's three slots */
typedef struct video_windows_routes
{
   video_windows_route_t slot[3];
   retro_atomic_int_t published;  /* slot + 1; 0: nothing new */
   unsigned next;                 /* the app thread's: slot to fill */
   unsigned last;                 /* the app thread's: slot + 1 */
   unsigned held;                 /* the redraw's: slot + 1 */
#ifdef HAVE_THREADS
   unsigned frame_gen;            /* app thread: retained part changed */
   unsigned frame_published;      /* frame_gen in views_published */
#endif
} video_windows_routes_t;

/* App thread: the last frame's display key, layout slot and cache stamps.
 * The key stays valid when a new list renumbers the displays. */
typedef struct video_layout_window
{
   unsigned gen;        /* the layouts_gen */
   unsigned displays;   /* the display list */
   unsigned from;       /* video_hdr_poll.gen, or the display's ordinal */
   int slot;            /* -1 for none */
   char key[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
} video_layout_window_t;

/* What the menu's rows show for one screen, published by the main
 * thread when it changes (rthreads/retro_seqlatch.h, as the names) */
typedef struct video_screen_shown
{
   video_screen_values_t values;
   /* The screen's own file's name, kept while its Shader is not File;
    * "" none */
   char name[NAME_MAX_LENGTH];
   unsigned defaults;   /* resolve()'s return */
   bool inset;
   bool failed;         /* the file does not run: drawn as None */
} video_screen_shown_t;

#define VIDEO_SCREEN_SHOWN_WORDS \
   RETRO_SEQLATCH_WORDS(sizeof(video_screen_shown_t))

typedef struct video_screen_shown_box
{
   retro_atomic_int_t seq;
   retro_atomic_int_t words[2 * VIDEO_SCREEN_SHOWN_WORDS];
} video_screen_shown_box_t;

/* One frame's maps and settings, including whether its routes apply. */
typedef struct video_views_redraw
{
   video_views_map_t core;
   /* Scaling changes only the views. The rest belongs to core. */
   struct retro_video_view scaled[RETRO_VIDEO_VIEWS_MAX];
   video_views_layout_settings_t settings;
   unsigned core_dims;
   unsigned core_gen;
   unsigned serial;
#ifdef HAVE_VIDEO_WINDOWS
   video_screen_values_t resolved[RETRO_VIDEO_VIEWS_MAX];
#else
   video_screen_xr_t xr[RETRO_VIDEO_VIEWS_MAX];
#endif
   bool presented;
   bool fallback;
   bool threaded;
#ifdef HAVE_VIDEO_WINDOWS
   bool windows_active;
   /* Last: only VIDEO_WINDOWS_ROUTE_FRAME_BYTES of it are copied, and
    * only while windows_active is true. A redraw reads it in place. */
   video_windows_route_t window_route;
#endif
} video_views_redraw_t;

#ifdef HAVE_VIDEO_WINDOWS
#define VIDEO_VIEWS_REDRAW_BASE_BYTES \
   offsetof(video_views_redraw_t, window_route)
#define VIDEO_VIEWS_REDRAW_BYTES \
   (VIDEO_VIEWS_REDRAW_BASE_BYTES + VIDEO_WINDOWS_ROUTE_FRAME_BYTES)
#else
#define VIDEO_VIEWS_REDRAW_BASE_BYTES sizeof(video_views_redraw_t)
#define VIDEO_VIEWS_REDRAW_BYTES sizeof(video_views_redraw_t)
#endif

static INLINE size_t video_views_redraw_bytes(
      const video_views_redraw_t *rd)
{
#ifdef HAVE_VIDEO_WINDOWS
   if (!rd->windows_active)
      return VIDEO_VIEWS_REDRAW_BASE_BYTES;
#else
   (void)rd;
#endif
   return VIDEO_VIEWS_REDRAW_BYTES;
}

static INLINE void video_views_redraw_copy(video_views_redraw_t *dst,
      const video_views_redraw_t *src)
{
   memcpy(dst, src, video_views_redraw_bytes(src));
}

#ifdef HAVE_THREADS
void video_driver_redraw_views(video_frame_info_t *info, unsigned dims,
      const video_views_redraw_t *retained);
#endif

#define VIDEO_VIEWS_REDRAW_WORDS \
   RETRO_SEQLATCH_WORDS(VIDEO_VIEWS_REDRAW_BYTES)

/* The main thread publishes it for the redraw (rthreads/retro_seqlatch.h) */
typedef struct video_views_redraw_box
{
   retro_atomic_int_t seq;
   retro_atomic_int_t words[2 * VIDEO_VIEWS_REDRAW_WORDS];
} video_views_redraw_box_t;

static INLINE void video_views_redraw_publish(
      video_views_redraw_box_t *box, const video_views_redraw_t *src)
{
   retro_seqlatch_publish_part(&box->seq, box->words,
         VIDEO_VIEWS_REDRAW_WORDS, src, video_views_redraw_bytes(src));
}

static INLINE int video_views_redraw_read(
      video_views_redraw_box_t *box, video_views_redraw_t *dst)
{
   for (;;)
   {
      int s                    = retro_seqlatch_begin(&box->seq);
      retro_atomic_int_t *copy = box->words
         + ((s & 1) ? VIDEO_VIEWS_REDRAW_WORDS : 0);
      retro_seqlatch_load(copy, dst, 0, VIDEO_VIEWS_REDRAW_BASE_BYTES);
#ifdef HAVE_VIDEO_WINDOWS
      /* Not a bool's value until the read is known to be whole */
      if (*(const unsigned char*)&dst->windows_active)
         retro_seqlatch_load(copy, dst, VIDEO_VIEWS_REDRAW_BASE_BYTES,
               VIDEO_VIEWS_REDRAW_BYTES);
#endif
      if (retro_seqlatch_valid(&box->seq, s))
         return s;
   }
}

/* Slots of video_driver_state_t::vp_params_bits in use. The array has
 * headroom above this so a parameter can be added without moving
 * anything after it; the count is what the publish and the read walk.
 *
 * The portrait bias pair is read only under RARCH_MOBILE -- the two
 * sites that reach for it pick it on the window being taller than it
 * is wide, and both are inside that #if -- so off mobile it is not
 * published at all rather than published as a copy of the landscape
 * pair. Those two sit last so every other slot keeps its index on
 * both. */
#if defined(RARCH_MOBILE)
#define VIDEO_VP_SLOT_BIAS_PORTRAIT_X 8
#define VIDEO_VP_SLOT_BIAS_PORTRAIT_Y 9
#define VIDEO_VP_SLOT_FOLD 10
#define VIDEO_VP_PARAM_SLOTS 11
#else
#define VIDEO_VP_PARAM_SLOTS 8
#endif

/* A session's consoles: each hands its frame to the iteration's one
 * present */
#define VIDEO_SESSION_CONSOLES 4

typedef struct video_session_frame
{
   const void *data;
   size_t pitch;
   unsigned width;
   unsigned height;
} video_session_frame_t;

typedef struct
{
#ifdef HAVE_MODELINE
   videocrt_switch_t crt_switch_st;     /* double alignment */
#endif
   struct retro_system_av_info av_info; /* double alignment */
   retro_time_t frame_time_samples[MEASURE_FRAME_TIME_SAMPLES_COUNT];
   uint64_t frame_time_count;
   uint64_t frame_count;
   /* See video_frame_info_t::swap_count. */
   uint64_t swap_count;
   /* See video_frame_info_t::driver_pacing_id; the runloop's, set at
    * the release and built into the next frame's info. */
   uint64_t driver_pacing_id;
   /* Display timestamp of the previous present, when the refresh-rate
    * estimate is measured from the display rather than the frame loop;
    * 0 when it is not, or before the driver reports one. */
   retro_time_t last_present_time;
   /* The frame that present was of, where the driver counts them
    * (get_last_present_frame); 0 where it does not. */
   uint32_t last_present_frame;
   /* Where the most recent frame-time sample came from: the display's
    * reported present times (true) or the frame loop (false). Stats. */
   bool frame_time_from_display;
   /* Nonzero for viewport recording. The fallback buffer is only
    * needed when neither the wrapper nor the recorder lends storage. */
   size_t record_gpu_size;
   uint8_t *record_gpu_buffer;
   /* By console, the frame it last handed over: a borrow of its core's
    * memory until it hands over another, resets or unloads (a duplicate
    * reads it again); main thread */
   video_session_frame_t session_frames[VIDEO_SESSION_CONSOLES];
   /* From video_driver_session_begin(); 0 outside a session */
   unsigned session_consoles;
   /* From video_driver_session_size(): a console's cell, the frame the
    * cells pack into and each cell's origin; 0 outside a session */
   unsigned session_cell_dims;
   unsigned session_frame_dims;
   unsigned session_origins[VIDEO_SESSION_CONSOLES];
   /* By console, its own view map, merged into views at the present
    * after one changes or a frame changes size */
   video_views_map_t session_maps[VIDEO_SESSION_CONSOLES];
   /* By console, the aspect its frame shows at without a map */
   float session_aspects[VIDEO_SESSION_CONSOLES];
   /* Bit k: console k handed over a frame since the last present */
   unsigned session_fresh;
   /* The session frame where no lend is taken: console 0's pixel
    * format, zeroed at begin */
   void *session_fallback;
   unsigned session_fallback_pitch;
   /* Bit k: console k's cell of the fallback holds its current frame,
    * so a duplicate packs nothing there */
   unsigned session_fallback_held;
   bool session_map_dirty;
#ifdef HAVE_VIDEO_FILTER
   rarch_softfilter_t *state_filter;
   void               *state_buffer;
   /* The core's frame that state_buffer holds filtered, with its size
    * and pitch, for its redraws: NULL when it holds none. Not under the
    * threaded wrapper, which keeps its own. */
   const void         *state_kept;
   size_t              state_kept_pitch;
   unsigned            state_kept_dims;
   /* Counts the filters freed */
   unsigned            state_serial;
#endif
   void *data;
   video_driver_t *current_video;
   /* Interface for "poking". */
   const video_poke_interface_t *poke;
   gfx_ctx_driver_t current_video_context;               /* ptr alignment */
   struct retro_hw_render_callback hw_render;            /* ptr alignment */
   struct rarch_dir_shader_list dir_shader_list;         /* ptr alignment */
   /* VIDEO_CACHE_KEEPER of a thread whose retires leave the cached frame
    * be: drawing a filter into lent memory, in which it never lies.
    * Without threads the one thread is keeper 1 */
   retro_atomic_size_t frame_cache_keeper;
#ifdef HAVE_THREADS
   /* Whether the threaded video wrapper is installed. Its own storage
    * rather than a bit in ::flags, because the video thread reads it
    * while the main thread writes other bits of that word; see the
    * comment on VIDEO_FLAG_THREAD_WRAPPER_ACTIVE_UNUSED. Written by
    * the main thread only, once the wrapper is built and once it has
    * been torn down and the thread joined. */
   bool thread_wrapper_active;
#if defined(HAVE_THREADS) && !defined(RETRO_ATOMIC_HAS_PTR)
   /* Only the backend without pointer atomics has a lock here, and
    * only for the window-title fallback protocol; on every other
    * backend the title rides the mailbox, and everything else on
    * this struct that crosses threads is atomic. */
   slock_t *display_lock;
#endif
#endif

   /* hw_render.context_type, published for cross-thread readers:
    * every writer runs on the main thread and store-releases this
    * mirror after its edit lands - SET_HW_RENDER after copying
    * the callback in, video_driver_free_hw_context() after
    * context_destroy() and the memset, and whoever puts a saved
    * request back (video_driver_hw_request_restore(), a driver
    * restart) after the copy - so an acquire load reading
    * RETRO_HW_CONTEXT_NONE is guaranteed the teardown completed.
    * video_driver_is_hw_context() reads only this; the hw_render
    * struct itself stays main-thread state. */
   retro_atomic_int_t hw_context_type;
   /* enum retro_hw_context_type of a request taken out for a driver
    * teardown, until it is restored: the context the next driver
    * builds, which that teardown cannot read from hw_render. */
   int hw_request_taken;

   /* Used for 15-bit -> 16-bit conversions that take place before
    * being passed to video driver. */
   video_pixel_scaler_t *scaler_ptr;

   void *current_display_server_data;

   const struct
      retro_hw_render_context_negotiation_interface *
      hw_render_context_negotiation;

#ifdef HAVE_MENU
   struct video_shader *menu_driver_shader;
#endif

   void *context_data;

   /* Opaque handles to currently running window.
    * Used by e.g. input drivers which bind to a window.
    * Drivers are responsible for setting these if an input driver
    * could potentially make use of this. */
   uintptr_t display_userdata;
   uintptr_t display;
   uintptr_t window;
   /* The window title's lengths; see window_title_slot_buf */
#if defined(HAVE_THREADS) && defined(RETRO_ATOMIC_HAS_PTR)
   /* Written with each slot, before its publish */
   size_t window_title_slot_len[3];
#else
   size_t window_title_len;
#ifdef HAVE_THREADS
   size_t window_title_lent_len;
#endif
#endif

   /* VIDEO_FLAG_* bits. Atomic: read with relaxed loads anywhere,
    * modified only through video_driver_modify_disp_flags(), whose
    * combined clear-then-set is one CAS step where the backend has
    * one. No lock is involved on any path. */
   retro_atomic_int_t flags;
   /* Display state only the main thread writes and reads - the
    * VIDEO_FLAG_WIDGETS_* bits and VIDEO_FLAG_ACTIVE, several of them
    * changed every frame - apart from 'flags', which the video
    * thread's drivers also change, so it takes no display_lock. The
    * frame's snapshot (video_frame_info_t::video_st_flags) carries
    * both words. */
   uint32_t main_flags;
   /* The fast-forward frameskip's clock: main thread, see
    * video_driver_ff_frameskip_decide() */
   retro_time_t ff_last_time;
   int32_t      ff_accumulator;
   int8_t       ff_nonblock_active;

   /* Whether CRT switching is on. Not a bit of main_flags: the video
    * thread reads it, through the refresh rate its driver answers
    * with, and a read-modify-write of that word on the main thread
    * races such a read. */
   retro_atomic_int_t crt_switching_active;

   /* Initial software-frame capacity, in pixels on each axis; zero opts out. */
   unsigned max_geometry_capacity;
   enum retro_pixel_format max_geometry_format;
   /* The (inner) driver's views_images and screen_presets, cached at
    * init, and whether the last arranged frame had
    * RETRO_VIDEO_VIEWS_STATUS_IMAGES */
   bool views_images;
   bool views_images_arranged;
   retro_atomic_int_t views_caps;
   retro_atomic_int_t views_hdr_restricted;
   /* Main-thread history for HDR layers a core stopped submitting. */
   unsigned views_hdr_layers;
   uint32_t views_hdr_bases;
   bool views_hdr_described;
   unsigned screen_presets;
   /* The driver was set up for packed 10-bit frames, so an XRGB2101010
    * core's are not narrowed if it has the means to show them */
   bool     source_10bit;
   bool     source_10bit_sdr;

#ifdef HAVE_VIDEO_FILTER
   unsigned state_scale;
   unsigned state_out_bpp;
   /* What the driver was last set up or told the frames are: 32-bit
    * or not, and the input scale (see set_frame_format) */
   unsigned frame_scale;
   bool     frame_rgb32;
#endif
   /* The output size: width in the high 16 bits, height in the low
    * 16, one value so a reader gets a matching pair without a lock.
    * Set by the drivers - on the video thread under the threaded video
    * wrapper - and read by the main thread, the menu and tasks, through
    * video_driver_set_output_dims() / video_driver_get_output_dims(). */
   retro_atomic_int_t output_dims;
   /* Where the statistics overlay's text is built, for the frame
    * descriptor to point at (video_frame_info_t::stat_text) */
   char stat_text[VIDEO_STAT_TEXT_SIZE];
#ifdef HAVE_OVERLAY
   /* The active overlay's viewport override, published by the main
    * thread whenever the active overlay changes
    * (video_driver_set_overlay_viewport()) and read by
    * video_driver_update_viewport() on whichever thread draws, which
    * never touches the overlay itself: the main thread frees and
    * replaces it. overlay_vp_flags (OVERLAY_HAS_VIEWPORT,
    * OVERLAY_VIEWPORT_FILL) alone says whether there is one; the
    * rectangle - x, y, w, h - is read and written under display_lock. */
   retro_atomic_int_t overlay_vp_flags;
   /* x, y, w, h as float bits in atomic ints, under a seqlock:
    * overlay_vp_seq is bumped odd before a rewrite and even after,
    * and a reader retries while it is odd or changed across the
    * copy. Written on the main thread at overlay load, read on
    * whichever thread scales the viewport. */
   retro_atomic_int_t overlay_vp_seq;
   /* video_driver_set_overlay_on_touch_screen()'s, for the input driver */
   retro_atomic_int_t overlay_touch_screen;

   retro_atomic_int_t overlay_vp_bits[4];
#endif

   /* Viewport parameters the frame path needs, seqlock-published so
    * video_driver_update_viewport() and video_driver_get_core_aspect()
    * never read live settings or runloop state from the video thread:
    * scale-integer flag, both rotations, the aspect ratio, the
    * aspect index, integer-scaling mode and axis, the viewport
    * biases (landscape and portrait), and the custom viewport
    * rectangle. Written on the main thread - at init, in set_aspect_ratio
    * and set_rotation (both ordered before their video-thread
    * consumers by the wrapper's command handoff), and once per
    * video_driver_frame as the catch-all for plain settings toggles -
    * and read under the same seq discipline as the overlay viewport. */
   retro_atomic_int_t vp_params_seq;
   retro_atomic_int_t vp_params_bits[16];
#if defined(RARCH_MOBILE)
   /* See video_driver_set_display_fold(); main thread */
   unsigned display_fold;
#endif
   /* The content scale the viewport maths produced, both axes in one
    * word - width in the high half, height in the low, the layout the
    * threaded wrapper's scale_packed already carries this value in, so
    * publishing it there is a copy rather than a second place that
    * knows the packing. Set and read as a pair everywhere; 16 bits an
    * axis, clamped, since a viewport past 65535 is beyond what any
    * driver here allocates. */
   unsigned scale_dims;
   /* The window title's words; see window_title_slot_buf */
#if defined(HAVE_THREADS) && defined(RETRO_ATOMIC_HAS_PTR)
   retro_atomic_int_t window_title_slot;
   /* Producer-owned (main thread): the slot the next publish fills,
    * and the slot the previous publish used. */
   unsigned window_title_next_slot;
   unsigned window_title_last_slot;
   /* Consumer-owned: (slot + 1) of the lend, or 0 */
   int window_title_held;
#else
   retro_atomic_int_t window_title_update;
#endif
   /* Microseconds between the last two frames handed to the video
    * driver, for the shader chains' FrameTimeDelta. Written once per
    * frame in video_driver_frame() from the reading that path already
    * takes, and read by every pass of every chain - on the video
    * thread under the threaded wrapper, so it is a relaxed atomic:
    * a whole value every time, with no ordering it does not need. */
   retro_atomic_int_t frame_time_delta_us;

   float core_hz;
   /* The bits of the aspect ratio, not the float: the main thread
    * writes it and whichever thread draws reads it, with nothing
    * between them to order the two. Reached through
    * VIDEO_DRIVER_ASPECT_RATIO() and video_driver_store_aspect_ratio(). */
   retro_atomic_int_t aspect_ratio_bits;
   float video_refresh_rate_original;
   float video_refresh_rate_switched;
   /* The refresh rate of the output the window is on, as
    * video_driver_get_window_refresh_rate() last read it, and whether
    * that reading still stands; main thread only. */
   float window_refresh_rate;
   /* The same, as a windowing system that follows the window from
    * output to output by events reported it (Wayland); 0 = none */
   float window_refresh_hint;

   enum retro_pixel_format pix_fmt;
   enum rarch_display_type display_type;
   enum rotation initial_screen_orientation;
   enum rotation current_screen_orientation;

   /**
    * dynamic.c:dynamic_request_hw_context will try to set flag data when the context
    * is in the middle of being rebuilt; in these cases we will save flag
    * data and set this to true.
    * When the context is reinit, it checks this, reads from
    * deferred_flag_data and cleans it.
    *
    * TODO - Dirty hack, fix it better
    */
   gfx_ctx_flags_t deferred_flag_data;          /* uint32_t alignment */

   char cli_shader_path[PATH_MAX_LENGTH];
   char window_title_prev[VIDEO_WINDOW_TITLE_LEN];
   /* A new window title waits for the thread that draws. Where the
    * atomics have an exchange (RETRO_ATOMIC_HAS_PTR marks the same
    * backends that carry it) it crosses through a three-slot buffer
    * published by index, so the frame path allocates and copies
    * nothing. window_title_slot holds (slot + 1), or 0 for empty. The
    * main thread assembles the title straight into a free slot and
    * publishes it with an exchange;
    * video_driver_lend_window_title() exchanges the word back to 0
    * and lends the slot itself. Three slots make the protocol correct
    * without any timing assumption: at any moment at most one slot
    * is published and at most one is held by the consumer (it holds
    * only the slot it exchanged out last, until it takes again). The
    * producer's exchange tells it which is which - a nonzero return
    * is the untaken previous publish (the consumer cannot be holding
    * it, so it is free to reuse); a zero return means the consumer
    * took the previous publish and still holds that slot, so the
    * producer writes the remaining third. The held slot is therefore
    * never rewritten, however long the consumer keeps the lend. One
    * word flips per publish and per take, no allocation, no lock.
    * On the one backend without the exchange the lock protocol
    * stands: window_title is shared and rewritten under display_lock,
    * window_title_update is the pending bit read first so a frame
    * with no new title takes no lock, and the consumer copies it
    * into window_title_lent, which it owns. Without threads one
    * thread builds and draws, and window_title is lent directly. */
#if defined(HAVE_THREADS) && defined(RETRO_ATOMIC_HAS_PTR)
   char window_title_slot_buf[3][VIDEO_WINDOW_TITLE_LEN];
#else
   char window_title[VIDEO_WINDOW_TITLE_LEN];
#ifdef HAVE_THREADS
   char window_title_lent[VIDEO_WINDOW_TITLE_LEN];
#endif
#endif
   char title_buf[64];
   char cached_driver_id[32];

   uint16_t scanline[SCANLINE_LAST];

   uint16_t frame_drop_count;
   uint16_t frame_time_reserve;
   uint8_t frame_delay_target;
   uint8_t frame_delay_effective;
   bool frame_delay_pause;
   uint8_t title_buf_len; /* Stored bytes in title_buf, excluding NUL */
   /* What the driver pacing backend last answered: the mode the
    * runloop asked it for, and why it is or is not in effect. Main
    * thread. */
   unsigned driver_pacing_interval_us;
   uint8_t driver_pacing_mode;
   uint8_t driver_pacing_reason;
   /* Skip Duplicate Frames: the core frames left before the runloop
    * stops pacing for skipped repeats, rearmed by each one skipped.
    * Main thread. */
   uint8_t dupe_skip_hold;

   bool threaded;

   /* Main thread. SET_HW_RENDER can precede a failed content load.
    * Only a context handed to the core has a teardown to run. */
   bool hw_context_live;

   /* Deferred shader loading state */
   shader_load_deferred_t shader_deferred;

   /* Scratch buffer + capacity (in pixels) for the XRGB2101010 -> XRGB8888
    * fallback down-conversion, used when the active driver cannot present a
    * native 10-bit source surface. Allocated lazily on first use. */
   uint32_t *pix10_convert_buf;
   size_t    pix10_convert_cap;

   /* The OSD font, and the video driver instance it was built
    * against. Created and destroyed alongside that instance by
    * video_driver_init_internal()/video_driver_free_internal(), or by
    * the threaded wrapper's CMD_INIT/CMD_FREE. font_driver.c reads it
    * as the implicit font when a caller passes NULL, and keys
    * creation and destruction on the owner so that a teardown running
    * out of order cannot strand or steal it. */
   struct font_data *osd_font;
   void             *osd_font_owner;
   bool              movie_frame;
   bool              movie_refused;
   bool              window_refresh_known;

   /* The core's view map, and what the last frame presented with views
    * used: the core's map and frame size (touch maps back into those),
    * the map scaled to the frame the driver got, and the layout.
    * video_driver_frame() writes them on the main thread; the video
    * thread's redraw of the cached frame only reads them, views_core
    * and views_frame through views_redraw_box. */
   video_views_map_t views;
   /* Split Frame Into Screens' map for a core without one, from its
    * last frame */
   video_views_map_t views_split;
   video_views_map_t views_core;
   video_views_screens_t views_core_screens;
   video_views_map_t views_frame;
   /* Main-thread metadata for the software pixels the frame cache
    * accepted on a skipped refresh. */
   video_views_map_t views_skipped;
   video_views_screens_t views_skipped_screens;
   video_views_layout_t views_layout;
   /* What views_layout was laid out from, main thread: the parameters
    * (map pointing at views_core, custom_vp at views_layout_custom) and
    * views_core's generation */
   video_views_layout_params_t views_layout_key;
   video_views_rect_t views_layout_custom;
   /* What the map in use (views or views_split) last snapshotted from */
   const video_views_map_t *views_snap_map;
   float views_split_aspect;
#ifdef HAVE_THREADS
   /* What the main thread last published for the redraw, and the
    * redraw's copy */
   video_views_redraw_t views_published;
   video_views_redraw_box_t views_redraw_box;
   retro_atomic_int_t views_redraw_pending;
   video_views_redraw_t views_redraw;
#endif
   /* The core's screens, main thread, and their names for any thread */
   video_views_screens_t views_screens;
   video_views_names_box_t views_names;
   /* The running core's per-screen choices and its screens' own files,
    * and each screen's values as RetroArch uses them, with the
    * VIDEO_SCREEN_PREF_BIT()s of those that are the core's defaults.
    * Main thread; a redraw reads the values through views_redraw_box. */
   video_screen_prefs_t screen_prefs;
   video_screen_shaders_t screen_shaders;
   video_screen_values_t screens_resolved[RETRO_VIDEO_VIEWS_MAX];
   unsigned screens_defaults[RETRO_VIDEO_VIEWS_MAX];
   /* What the menu's rows show: the main thread's last published copy
    * and its insets, a bit a screen, and the box any thread reads */
   video_screen_shown_t screens_shown[RETRO_VIDEO_VIEWS_MAX];
   video_screen_shown_box_t screens_shown_box[RETRO_VIDEO_VIEWS_MAX];
   unsigned screens_insets;
   unsigned views_frame_dims;
   /* Bumped whenever views or views_split changes, and views_core_gen
    * whenever views_core does; main thread */
   unsigned views_gen;
   unsigned views_skipped_gen;
   unsigned views_core_gen;
   unsigned views_layout_gen;
   unsigned views_snap_gen;
   unsigned views_snap_core;
   unsigned views_snap_dims;
   unsigned views_split_mode;
   unsigned views_split_gap;
   unsigned views_split_core;
   /* The screens the last snapshot drew with pixels, a bit a screen */
   unsigned views_drawn;
   /* The core's emphasis as the layouts take it, main thread */
   video_views_emphasis_t views_emphasis;
   /* The view count the driver instance was last told. */
   unsigned views_driver_count;
   /* A load for its views is to follow (video_driver_views_load_want()),
    * and whether the main thread would begin one */
   retro_atomic_int_t views_load_wanted;
   retro_atomic_int_t views_load_may;
   /* The status video_driver_views_status_changed() last saw. */
   unsigned views_status_seen;
   /* The keys above hold: the snapshot's, the split's, the layout's */
   bool views_snap_valid;
   bool views_snap_ok;
   bool views_split_valid;
   bool views_layout_valid;
   bool views_presented;
   /* The driver drew frames with the map whole
    * (GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK), so touch, overlays and the
    * UI follow the packed frame. */
   bool views_fallback;
   /* Recenter requests for a headset, counted. */
   unsigned headset_recenter;
   /* enum video_headset_view: the Headset View hotkey's choice, reset
    * when content closes. */
   unsigned headset_view;
   /* Edit mode's let-go grabs, counted, main thread. */
   unsigned headset_edit_seq;
   /* The headset's runtime asked RetroArch to exit (OpenXR EXITING). */
   retro_atomic_int_t headset_exit;
   /* Headset pacing, main thread, never saved: the headset's measured
    * rate, which stands in for the display's while it fits the core,
    * and how many headset frames each core frame shows for (0: the
    * window paces). */
   float headset_hz;
   /* The headset's rate while the runloop iterates at it: a headset's
    * own context with no fit, under no wrapper. 0 otherwise. */
   float headset_runloop_hz;
   unsigned headset_interval;
   /* The rate to ask the headset for, 0 for none. */
   float headset_request_hz;
   /* The headset rate and core fps the misfit notice was last shown
    * for; the rate is cleared when content unloads. */
   double headset_notice_fps;
   unsigned headset_notice_hz;
   bool headset_vsync;
   bool headset_editing;
   /* Set while video_driver_cached_frame() sends the last frame again. */
   bool frame_repeat;
#ifdef HAVE_VIDEO_WINDOWS
   /* Each secondary's published layouts */
   video_window_layouts_t window_layouts[RETRO_VIDEO_VIEWS_MAX - 1];
   /* RetroArch's display, and the one the placed window is on */
   video_layout_window_t layout_main;
   video_layout_window_t layout_placed;
   /* This frame's default, and whether every window has it */
   video_layout_values_t layout_default;
   bool layout_default_only;
   video_window_displays_t window_displays;
   /* 1 while a core runs that has shown two screens; set by the main
    * thread, read by any */
   retro_atomic_int_t window_displays_wanted;
   /* The screens' own windows: this frame's snapshot, and the screens
    * a close attached until video_driver_restore_windows() and its
    * count; main thread. */
   video_windows_frame_t windows;
#ifdef HAVE_THREADS
   /* The video thread's redraw of the cached frame fills its own. */
   video_windows_frame_t windows_redraw;
#endif
   /* The main thread's last route, and the redraw's copy of it,
    * handed over when it changes */
   video_windows_route_t windows_route;
   video_windows_routes_t windows_routes;
   /* RetroArch's moves between displays; app thread */
   video_windows_host_t windows_host;
#ifdef ANDROID
   /* What the log last showed, hashed, and the refusals it showed, a
    * bit an ordinal; app thread */
   unsigned windows_list_logged;
   unsigned windows_route_logged;
   unsigned windows_refused_logged;
#endif
   /* Each UI layer's target as this frame laid it out, and the next */
   video_window_ui_target_t windows_ui[VIDEO_WINDOW_UI_LAYERS];
   /* When a UI layer's window was first wanted and had not shown; 0
    * for none */
   retro_time_t windows_ui_asked;
   /* The Presentation's display windows_ui_asked counts for, or a
    * desktop screen window's (VIDEO_WINDOWS_UI_WINDOW_KEY()) */
   unsigned windows_ui_display;
   /* The last video_driver_window_generation(); never reset, so a
    * replacement window never reuses one. */
   retro_atomic_int_t window_generation;
   /* Retry tag with pending failures in the low byte. */
   retro_atomic_int_t windows_failed;
   retro_atomic_int_t windows_close_restore;
   /* The app reserves each edit tag; the renderer can mark it closed. */
   retro_atomic_int_t windows_close_edit[RETRO_VIDEO_VIEWS_MAX];
   unsigned windows_forced_attached;
   unsigned windows_closed_attached;
   unsigned windows_restore;
   unsigned windows_retry;
   /* Each screen's video_window_settings_t::edit */
   unsigned windows_edit[RETRO_VIDEO_VIEWS_MAX];
   /* What display routing reads: the resolved Display, "off" when left
    * out */
   char screens_routed[RETRO_VIDEO_VIEWS_MAX][VIDEO_WINDOW_DISPLAY_NAME_SIZE];
   /* The screens routed as their base (views_core's base) */
   unsigned screens_routed_over;
#ifdef HAVE_MENU
   /* A bit a screen: rows a take changed, and of them those that had
    * no size before, until the menu reads them; main thread */
   unsigned windows_rows_moved;
   unsigned windows_rows_sized;
#endif
   /* A bit a window id: those the last snapshot wanted, 0 while
    * windows are off; main thread */
   unsigned windows_wanted;
   /* The serial of the snapshot the driver draws: the video thread's
    * under the wrapper */
   unsigned windows_drawn;
#ifdef ANDROID
   /* Any thread sets it, the app thread takes it: the next frame sends
    * Java the whole set, changed or not */
   retro_atomic_int_t windows_blank_resend;
   video_windows_blank_t windows_blank;
#endif
#endif
   /* The main window's HDR values as its driver was given them, its
    * display's video_hdr_display_state then, and whether a core's HDR
    * frames hold the mode; app thread */
   video_hdr_values_t hdr_main;
   unsigned hdr_main_cap;
   /* Set where the driver asked for hdr_main: it has an HDR path */
   retro_atomic_int_t hdr_main_read;
   bool hdr_main_set;
   bool hdr_main_held;
   /* Device-local capacity reported at driver init, in MiB. Zero
    * means unknown. Never add shared system memory to this figure. */
   unsigned local_memory_mb;
} video_driver_state_t;

typedef struct video_frame_delay_auto
{
   float refresh_rate;
   uint16_t frame_time_target;
   uint8_t frame_time_interval;
   uint8_t delay_decrease;
} video_frame_delay_auto_t;

struct aspect_ratio_elem
{
   float value;
   char name[64];
};

extern struct aspect_ratio_elem aspectratio_lut[ASPECT_RATIO_END];

bool video_driver_fullscreen_is_exclusive(void);

#if !(defined(RARCH_CONSOLE) || defined(RARCH_MOBILE))
bool video_driver_has_windowed(void);
#else
#define video_driver_has_windowed() (false)
#endif

#ifdef HAVE_THREADS
bool video_driver_is_threaded(void);

/* Whether the threaded video wrapper is installed right now.
 *
 * Distinct from video_driver_is_threaded(), which reports whether this
 * session should be using threaded video. The two disagree between a
 * core setting SET_HW_RENDER and the video driver reinit that follows,
 * and it is this one that decides who owns driver resources. */
bool video_driver_thread_wrapper_active(void);
/* A hardware core may run under the wrapper: see video_thread_hw.h. */
bool video_thread_hw_allowed(void);
#else
#define video_driver_is_threaded() (false)
#define video_driver_thread_wrapper_active() (false)
/* No wrapper, no video thread: the count is only ever read and written
 * from this thread. */
#define video_thread_swap_count() (video_state_get_ptr()->swap_count)
#define video_thread_call_on_waiter(fn, data) ((fn)(data))
#define video_thread_main_pump() do { } while (0)
#define video_thread_latency_stats(a, w, d) (*(a) = 0, *(w) = 0, *(d) = false, false)
#endif

bool video_driver_has_focus(void);

/* The player is in the headset: focused for pausing and controllers,
 * never for the keyboard and mouse. */
bool video_driver_headset_focused(void);

void video_driver_set_stub_frame(void);

void video_driver_unset_stub_frame(void);

float video_driver_get_core_aspect(void);

retro_time_t video_driver_get_frame_time_delta_usec(void);

float video_driver_get_original_fps(void);

void video_driver_set_viewport_core(void);

uint32_t video_driver_get_disp_flags(void);

unsigned video_driver_hdr_max_mode(void);

bool video_driver_get_next_video_out(void);

bool video_driver_get_prev_video_out(void);

void video_driver_monitor_reset(void);

void video_driver_set_aspect_ratio(void);

/* Publishes the seqlock'd viewport-parameter snapshot from the main
 * thread; see the field comment on vp_params_seq. */
void video_driver_publish_vp_params(void);

/* Composed rotation from the seqlock'd snapshot; safe on the video
 * thread, unlike retroarch_get_rotation(). */
unsigned video_driver_get_rotation_snapshot(void);

void video_driver_update_viewport(struct video_viewport* vp,
      bool force_full, bool keep_aspect, bool y_down);

void video_driver_apply_state_changes(void);

#if defined(RARCH_MOBILE)
/* A display folded across its width: rows @top to @bottom of the window
 * are the fold, both 0 when it is not folded that way. Main thread. */
void video_driver_set_display_fold(unsigned top, unsigned bottom);
#endif

void video_driver_cached_frame(void);

/**
 * video_driver_cached_frame_info:
 *
 * Reads the metadata of the last cached frame without touching the
 * pixel data.  Returns true if a frame has been cached and the
 * out-parameters are populated; false if no frame is cached yet
 * (post-init / post-content-unload / after a driver reinit
 * invalidation).  has_cpu_pixels is set to false for HW-render
 * frames, and for a software frame whose memory the driver lent the
 * core and has taken back (no CPU-side pixel buffer; read_viewport
 * has the picture, cached_frame_replay shows it again), and true
 * where cached_frame_read would yield pixels.
 *
 * Safe to call from any thread.
 */
bool video_driver_cached_frame_info(
      unsigned *dims, size_t *pitch,
      bool *has_cpu_pixels);

/**
 * video_driver_cached_frame_read:
 *
 * Synchronous, callback-based read of the last cached frame's
 * pixels.  The callback is invoked exactly once with a pointer
 * that is guaranteed valid for the duration of the call; the
 * caller MUST NOT retain the pointer past the callback's return.
 * If no CPU-side pixels are available (HW render, uninitialised,
 * post-invalidation), the callback is invoked with data == NULL
 * so the caller can branch cleanly.
 *
 * Safe to call from any thread.  The pointer is protected by a
 * hazard slot for the duration of the callback, so the memory
 * cannot be freed underneath it; the caller must still copy out
 * anything it needs to retain past the return.  A concurrent
 * teardown (video_driver_cached_frame_retire) spins until the
 * callback returns, so keep it short -- but note that ordinary
 * frame publishing is never blocked by a reader.
 *
 * If every hazard slot is busy or retirement races the read, the
 * callback is invoked with data == NULL rather than waiting.
 */
void video_driver_cached_frame_read(
      void *userdata,
      void (*cb)(void *userdata,
                 const void *data,
                 unsigned dims, size_t pitch));

/**
 * video_driver_cached_frame_is_hw_render:
 *
 * True iff the last cached frame was an HW-render submission
 * (the core passed RETRO_HW_FRAME_BUFFER_VALID rather than a
 * CPU-side pixel buffer).  Cheap pointer compare; safe from any
 * thread.
 *
 * Equivalent to (cached_frame_info(&w,&h,&p,&has)==true && !has),
 * but expressed as a single call for clarity at the savestate /
 * screenshot dispatch sites that only need the sentinel.
 */
bool video_driver_cached_frame_is_hw_render(void);

/**
 * video_driver_cached_frame_publish:
 *
 * Producer-side install: set the cached frame's (data, dims) tuple
 * atomically under the lifetime lock.  Called by video_driver_frame
 * after each successful core frame, and by lifecycle hooks (the
 * command_event_reinit replay path, the SW-readback-and-restore
 * dance in screenshot_dump_choice) that need to publish a frame
 * which didn't come through the regular core->driver pipeline.
 *
 * data == NULL is treated as "do not change the data pointer"
 * (matching the prior direct-field-write behaviour), useful when
 * only dims change.  To clear the cache entirely use
 * video_driver_cached_frame_invalidate() instead.
 *
 * Safe from any thread; blocks until any in-flight
 * cached_frame_read callback has returned.
 */
void video_driver_cached_frame_publish(
      const void *data, unsigned dims, size_t pitch);

/**
 * video_driver_cached_frame_invalidate:
 *
 * Producer-side clear: forget the cached frame.  Does NOT wait for
 * readers.  Use at lifecycle points where the cached frame merely
 * stops being meaningful and the memory it named is not being
 * released (content unload, core deinit, a reinit that leaves core
 * memory alone).
 *
 * If the buffer is about to be freed or unmapped, use
 * video_driver_cached_frame_retire() instead.
 *
 * Safe from any thread.
 */
void video_driver_cached_frame_invalidate(void);

/**
 * video_driver_cached_frame_retire:
 *
 * Producer-side clear that additionally guarantees no reader is
 * still inside the cached frame.  Call immediately before freeing
 * or unmapping memory the cache may point into -- driver teardown,
 * swapchain texture recreation, core close.  On return the memory
 * is safe to release.
 *
 * Spins until in-flight readers finish, so it belongs on lifecycle
 * paths only, never on the frame path.  Correct regardless of who
 * owns the buffer, which is why it needs no predicate.
 *
 * Safe from any thread.
 */
void video_driver_cached_frame_retire(void);
/* Bounded frame-path retirement; false leaves the mapping valid for readers. */
bool video_driver_cached_frame_try_retire(const void *data, size_t size);

bool video_driver_is_hw_context(void);

/* True when the active video driver's render context can only be driven
 * from the main thread, so threaded video must be vetoed for it.  Used as
 * an extra term in VIDEO_DRIVER_IS_THREADED_INTERNAL, alongside the
 * hardware-context check. */
bool video_driver_render_context_is_main_thread_only(void);

void video_driver_invalidate_hw_render_cache(void);

struct retro_hw_render_callback *video_driver_get_hw_context(void);

bool video_driver_get_viewport_info(struct video_viewport *viewport);

uint64_t video_driver_presents_per_frame(const video_frame_info_t *video_info);

/* Narrows an XRGB2101010 frame to XRGB8888 in the state's scratch
 * buffer; returns it and its stride, or NULL if it could not grow */
const void *video_driver_convert_xrgb2101010(
      video_driver_state_t *video_st,
      const void *data, unsigned dims,
      size_t in_pitch, size_t *out_pitch);

void video_driver_convert_xrgb2101010_into(void *output,
      const void *data, unsigned dims, size_t in_pitch, size_t out_pitch);

/* True holds a driver loan and the cached-frame keeper through frame(). */
bool video_driver_convert_frame(video_driver_state_t *video_st,
      const video_poke_interface_t *poke, void *driver_data,
      enum retro_pixel_format format, const void **data,
      unsigned dims, unsigned *pitch, bool allow_lend);

/**
 * config_get_video_driver_options:
 *
 * Get an enumerated list of all video driver names, separated by '|'.
 *
 * Returns: string listing of all video driver names, separated by '|'.
 **/
const char* config_get_video_driver_options(void);

/**
 * video_driver_get_ptr:
 *
 * Use this if you need the real video driver
 * and driver data pointers.
 *
 * Returns: video driver's userdata.
 **/
/* For the input code: see video_driver.c. */
uint64_t video_driver_get_frame_count(void);
const struct retro_game_geometry *video_driver_get_core_geometry(void);
void video_driver_show_mouse(bool state);
#ifdef HAVE_OVERLAY
bool video_driver_get_overlay_interface(
      const video_overlay_interface_t **iface, void **iface_data);
/* Whether placement can put the overlay on a built-in touch panel
 * (VIDEO_WINDOW_UI_OVERLAY): the windows driver is up on a platform
 * that places (VIDEO_WINDOWS_PLACED). */
bool video_driver_overlay_has_touch_screen(void);
#endif
/* The overlay is drawn across a touch panel this frame, or no longer
 * is: said by placement for a screen window's UI layer
 * (VIDEO_WINDOW_UI_OVERLAY). */
void video_driver_set_overlay_on_touch_screen(bool on);
/* Whether the overlay is on the driver's own touch screen, that
 * screen's touches being the overlay's. False without an overlay. */
bool video_driver_overlay_on_touch_screen(void);

void *video_driver_get_ptr(void);

video_driver_state_t *video_state_get_ptr(void);

/**
 * video_driver_shader_deferred_tick:
 *
 * Called once per runloop iteration. If a deferred shader load
 * is in progress, compiles one pass and checks for completion.
 **/
void video_driver_shader_deferred_tick(void);

/* Main thread, each frame after video_driver_shader_deferred_tick():
 * starts, steps and lets go the screen presets' loads, never waiting. */
void video_driver_screen_shaders_tick(void);

/* @cb is told once the deferred shader load in progress ends: task_data
 * is the preset's path, and error is set if it did not load. False
 * when no load is in progress. A caller still waiting is told it was
 * superseded. */
bool video_shader_deferred_notify(retro_task_callback_t cb, void *user_data);

/* Ends the deferred shader load in progress, if any: the chain built so
 * far is freed on the driver's thread before this returns, the chain
 * on screen stays, and a caller waiting on the load is told @why. */
/* Whether the load last asked for of @d is not yet the driver's to step:
 * another is ending, its preset is being read, or its begin has not been
 * answered */
#define SHADER_LOAD_IS_BEGINNING(d) ((d)->next || (d)->read || (d)->begin)
/* That load's preset */
#define SHADER_LOAD_PATH(d) \
   ((d)->next ? (d)->next->preset_path : (d)->preset_path)

/* From a driver, on the thread that draws: has a load begun (shader_load_deferred_t.views)
 * for chains of the preset that it lacks, once no other is under way.
 * False where presets do not load so: they are the frame's to build. */
bool video_driver_views_load_want(void);

/* The preset at @path read and parsed on a task. NULL where there is no
 * thread for it or @path is not a preset. */
void *video_driver_shader_read_start(const char *path);
/* False while *@read is being read. Then *@shader, NULL if it could not
 * be, and *@last_pass and *@files (video_shader_read_adopt) are the
 * caller's, and *@read is NULL. @watch: its files are the ones watched for changes. */
bool video_driver_shader_read_take(void **read, bool watch,
      struct video_shader **shader, struct glslang_last_pass **last_pass,
      void **files);
/* *@read is not wanted, and not waited for */
void video_driver_shader_read_drop(void **read);
void video_driver_shader_deferred_cancel(const char *why);
/* The load in progress is told to end and is not waited for: @path, or
 * none for "", is asked for once it has. False where it has to be waited
 * for: video_driver_shader_deferred_cancel(). */
bool video_driver_shader_deferred_replace(unsigned type, const char *path,
      bool message);

/* Once the driver has begun a deferred load: its passes start
 * compiling ahead on the task thread, when there is one. */
void video_driver_shader_deferred_start(shader_load_deferred_t *d);

/* On the thread that builds chains, before a step: the passes the
 * worker has finished are listed for the step to take; with @end, the
 * load is over and what was listed for it is let go. */
void video_driver_shader_deferred_take(shader_load_deferred_t *d, bool end);

/* Before the main load's begin and at its cancel's step: take() with @end,
 * or on the main load's next tick while a screen preset's load has
 * work on another thread. Behind the wrapper the take is the video
 * thread's, in the step sent next, which leaves the offers to that
 * load (shader_load_deferred_t.offers_away). */
void video_driver_shader_deferred_release(shader_load_deferred_t *d);

void video_driver_publish_rotation(void);

bool video_driver_set_rotation(unsigned rotation);

/* The size, packed with VIDEO_SCALE_PACK, the video driver would ask
 * its window for in the given state; what a fullscreen toggle on the
 * existing window resizes it to. */
unsigned video_driver_window_dims(bool fullscreen);

bool video_driver_set_video_mode(unsigned dims, bool fullscreen);

/* Appends printf-formatted text at @len to a statistics buffer of
 * VIDEO_STAT_TEXT_SIZE, returning the new length. The buffer stays
 * terminated; once it is full nothing more is written and the length
 * stays at its last byte. */
size_t video_driver_stat_appendf(char *s, size_t len, const char *fmt, ...);

bool video_driver_get_video_output_size(
      unsigned *dims, char *s, size_t len);

void video_driver_set_filtering(unsigned index, bool smooth, bool ctx_scaling);

const char *video_driver_get_ident(void);

/**
 * video_driver_get_output_dims / video_driver_set_output_dims:
 *
 * Get or set the output size -- the area where the active video
 * driver presents pixels to the user -- as one word, width in the
 * high half and height in the low, VIDEO_SCALE_PACK's layout.
 *
 * Per-driver mapping of "output area":
 *   desktop GL/D3D/Vulkan/Metal -- the window's client area
 *                                  (matches the backbuffer)
 *   DRM/KMS                     -- the framebuffer scanout
 *                                  resolution
 *   libcaca                     -- the canvas grid (terminal cells)
 *   sixel                       -- the terminal output region
 *
 * NOT the libretro core's frame size.  That lives on each driver's
 * local state (typically the frame_width / frame_height fields after
 * the gl1 / fpga / gdi / network / sixel / caca renames; gl2 / gl3
 * still keep their canonical video_width / video_height which mean
 * the backbuffer size).
 *
 * Read by: menu drivers (RGUI, XMB, Ozone, MaterialUI) to size
 * their canvas; the CRT switcher; the shader subsystem; input
 * drivers (Android, rwebinput) to scale absolute mouse coordinates
 * against the visible output area; and other video drivers for
 * cross-driver coordination.
 *
 * Threaded video: published with a release store and read with an
 * acquire load, so both are safe to call from any thread.
 */
unsigned video_driver_get_output_dims(void);

void video_driver_set_output_dims(unsigned dims);

bool video_driver_set_views(struct retro_video_views *views);

/* The active inner driver's complete mask for the current configuration.
 * Publish no blend bits when an active preset writes HDR10 or scRGB. */
void video_driver_views_publish_caps(unsigned caps);
/* Whether the active views driver supports layout rotation. */
bool video_driver_views_has_rotation(void);

/* A headset is showing the core's own stereo views. */
bool video_driver_vr_content_active(void);
void video_driver_clear_views(void);
/* Any thread: screen @screen's name from the core, else @fmt with
 * @screen + 1. */
size_t video_driver_screen_label(unsigned screen, const char *fmt,
      char *s, size_t len);
/* Main thread. @screen's values as RetroArch uses them; returns the
 * VIDEO_SCREEN_PREF_BIT()s that are the core's default. */
unsigned video_driver_screen_get(unsigned screen, video_screen_values_t *out);
/* Main thread. Writes the @bits of @values: to the running core's store
 * while screen_prefs.in_use, else to the global settings, marking them
 * modified. NULL @values clears the core's entries, or, with no views
 * core running, sets the global ones to their built-in defaults
 * ("" Auto, off, 0, video_views_xr_reset()). A Corner, Size or Opacity
 * of 0, Default, clears the core's entry too. */
void video_driver_screen_set(unsigned screen, unsigned bits,
      const video_screen_values_t *values);
/* Main thread. The layout settings as RetroArch uses them on @display, a
 * display's key; NULL or "" is the default, as is any without
 * HAVE_VIDEO_WINDOWS. A global one out of its range is its default. True
 * when @display has a layout of its own. */
bool video_driver_screen_layout_get(const char *display,
      video_layout_values_t *out);
/* Main thread. Writes the VIDEO_LAYOUT_PREF_BIT()s @bits of @values: to
 * the running game's own layouts, or the core's where it has none, while
 * video_screen_prefs_layouts_used(), else to the global settings, marking
 * them modified. NULL @values clears the core's entries, stores the global
 * settings' values as the game's, or sets the global ones to their
 * defaults.
 * With @display, its own layout in that store, which has no Swap:
 * the first edit copies the default's values, NULL @values takes them
 * again. Nothing is written with no store in use or no slot for it. */
void video_driver_screen_layout_set(const char *display, unsigned bits,
      const video_layout_values_t *values);
/* Main thread. @display uses the default again. */
void video_driver_screen_layout_clear(const char *display);
/* Main thread. The key of RetroArch's display, the last one known while
 * none is listed; "" for none. */
const char *video_driver_main_display_key(void);

enum video_game_layouts
{
   VIDEO_GAME_LAYOUTS_NONE = 0,  /* no content, or no layouts stored */
   VIDEO_GAME_LAYOUTS_CAN_SAVE,
   VIDEO_GAME_LAYOUTS_IN_USE
};

/* Main thread. Whether the running game has layouts of its own, an enum
 * video_game_layouts. */
unsigned video_driver_game_layouts(void);
/* Main thread. Gives it a copy of the core's, the default with all it
 * shows, global values too, in a file written at once. False, and nothing
 * changed, when that failed. */
bool video_driver_game_layouts_save(void);
/* Main thread. Its file goes, and the core's are used again. False, and
 * nothing changed, when the file stayed. */
bool video_driver_game_layouts_remove(void);

#ifdef HAVE_VIDEO_WINDOWS
enum video_layout_unseen
{
   VIDEO_LAYOUT_SEEN = 0,
   VIDEO_LAYOUT_UNSEEN_SCREENS,  /* the display shows fewer than two */
   VIDEO_LAYOUT_UNSEEN_DEFAULT   /* a headset or a session has the default */
};

/* Main thread. Why an edit of @display's layout would have changed nothing
 * in the last frame; an enum video_layout_unseen. */
unsigned video_driver_screen_layout_unseen(const char *display);
/* Main thread. The same for the default's: the key of the display whose
 * own layout was used instead, "" when an edit would have shown.
 * RetroArch's display, or the one with the most screens. Copy it: the
 * next frame or write of a layout can change it. */
const char *video_driver_screen_layout_instead(void);
/* Main thread. The same for Rotation: the key of the display whose own
 * rotation was used instead, "" when an edit would have shown. */
const char *video_driver_screen_rotation_instead(void);
/* Main thread. Whether the core has two screens or more and no display had
 * two to lay out in the last frame, so that no layout showed. */
bool video_driver_screen_layouts_idle(void);
/* Main thread. A number for what those three take from the last frame. They
 * read the stored layouts as well, so ask them again when this moves or
 * screen_prefs.layouts_gen does. */
unsigned video_driver_layouts_shown(void);
#endif

enum video_layout_result
{
   VIDEO_LAYOUT_DONE = 0,
   VIDEO_LAYOUT_ONE_SCREEN,   /* fewer than two roots, or no views drawn */
   VIDEO_LAYOUT_SESSION,      /* local multiplayer has no swap */
   VIDEO_LAYOUT_HEADSET,      /* nor has a headset */
   VIDEO_LAYOUT_ONE_EACH,     /* a screen a display: a swap still shows */
   VIDEO_LAYOUT_NONE_TICKED
};

/* Main thread. Trades the places of the last frame's two main screens,
 * on one display or two, or trades them back; an enum
 * video_layout_result, nothing written but for DONE. */
unsigned video_driver_screens_swap(void);
/* Main thread. Switches the display with the most screens, RetroArch's on
 * a tie, to the next layout of @ticked, a bit a VIDEO_SCREEN_LAYOUT_: its
 * own changes where it has one, else the default. In a session or with a
 * headset that is the default, and Vertical, Horizontal and Auto are all
 * there are. An enum video_layout_result, nothing written but for DONE:
 * then @layout is the layout in use now, the same one when no other is
 * ticked. */
unsigned video_driver_screen_layout_next(unsigned ticked,
      unsigned *layout);

/* Main thread, only while screen_prefs.in_use: screen @screen's Shader
 * set to the file @path, kept as given. */
void video_driver_screen_set_shader(unsigned screen, const char *path);
/* Any thread: the core's screen names, "" where it gave none; returns
 * the stamp they were read at. */
int video_driver_get_screen_names(video_views_names_t *out);
/* Any thread: moves when a name does. */
int video_driver_screen_names_stamp(void);
/* Any thread. Returns the stamp it read at. */
int video_driver_screen_shown_read(unsigned screen, video_screen_shown_t *out);
/* Any thread: moves when screen @screen's published values do. */
int video_driver_screen_shown_stamp(unsigned screen);
enum video_rotation_unseen
{
   VIDEO_ROTATION_UNSEEN_NONE = 0,
   VIDEO_ROTATION_UNSEEN_IDLE,     /* display has no RetroArch or placed screen */
   VIDEO_ROTATION_UNSEEN_IGNORED   /* headset or local multiplayer forces 0 deg */
};

/* Main thread. Why an edit of @display's layout rotation would have
 * changed nothing in the last frame; an enum video_rotation_unseen. */
unsigned video_driver_screen_rotation_unseen(const char *display);

/* RETRO_VIDEO_VIEWS_STATUS_ flags for the current driver and settings. */
unsigned video_driver_views_status(void);
/* Restrict a driver-owned frame after its compositor setup fails. */
void video_driver_views_without_blends(video_frame_info_t *info, unsigned dims);
/* Main thread: true once after the status changes. */
bool video_driver_views_status_changed(void);
/* Main thread: refresh configured per-screen HDR blend restriction. */
void video_driver_views_refresh_hdr(video_driver_state_t *video_st,
      const settings_t *settings);
/* The size the menu and widgets lay out at: the output size, or one
 * eye's UI size when views are drawn side by side or top-bottom. */
unsigned video_driver_get_ui_dims(void);

/* Any thread: the size frame @video_info draws UI layer @layer at: its
 * target's when drawn in another window, else the main window's UI
 * size */
unsigned video_frame_ui_layer_dims(const video_frame_info_t *video_info,
      unsigned layer);

/* App thread: the window UI layer @layer lays out for this frame, 0
 * for the main window */
unsigned video_driver_get_ui_layer_window(unsigned layer);

/* App thread: the size UI layer @layer lays out at this frame */
unsigned video_driver_get_ui_layer_dims(unsigned layer);

/* Main thread: width over height of the screen the output fills when
 * its pixels are not square (a CRT at a super resolution), or 0. */
float video_driver_ui_display_aspect(void);
/* Main thread: the layout the last frame presented a core's views
 * with, or NULL when it was drawn whole. */
const video_views_layout_t *video_driver_get_views_layout(void);
/* @map laid out flat into a display of size @dims by @settings (the
 * frame's), for a driver that places views on displays of its own
 * (GFX_CTX_FLAGS_VIDEO_VIEWS_OWN_EYES); @window: the display the custom
 * viewport is in. */
void video_driver_views_layout_flat(const video_views_map_t *map,
      const video_views_layout_settings_t *settings, unsigned dims,
      bool window, video_views_layout_t *out);
#ifdef _3DS
/* A bottom screen touch at pixel @x, @y to the core's pointer in its
 * packed frame, while placement shows screens there (window 1's
 * published layout); -0x8000 off them. False, with @res_x and @res_y as
 * they were, when it shows none. */
bool ctr_views_touch(int x, int y, int16_t *res_x, int16_t *res_y);
#endif
#ifdef WIIU
/* A GamePad touch, -0x7fff to 0x7fff across its screen, to the core's
 * pointer in its packed frame, while the GamePad shows its views;
 * -0x8000 off them. False, with @res_x and @res_y as they were, when
 * it shows none. */
bool gx2_views_touch(int16_t x, int16_t y, int16_t *res_x, int16_t *res_y);
/* A GamePad touch, as above, on a NO_INPUT screen's part of the packed
 * frame, which views fallback shows whole. */
bool gx2_views_touch_no_input(int16_t x, int16_t y);
bool gx2_overlay_controller_only(void);
bool gx2_overlay_uses_gamepad(void);
void gx2_overlay_gamepad_connected(bool connected);
#endif
#ifdef HAVE_OPENXR
/* Main thread: the core's own view map and frame size the last frame
 * presented with views used, or NULL and the last frame's size when it
 * was drawn whole. False without a frame. */
bool video_driver_get_views_core(const video_views_map_t **map,
      unsigned *frame_dims);
#endif
/* Main thread: ask a headset to place its screens in front of where it
 * looks now. */
void video_driver_headset_recenter(void);
/* Main thread: step the Headset View to the next of enum
 * video_headset_view and return it; VIDEO_HEADSET_VIEW_LAST, unchanged,
 * without a presenting headset. */
unsigned video_driver_headset_view_toggle(void);
/* Main thread: flips Blank Unused Screens for the running content, sets
 * @blanked to whether unused panels are covered now and @covered to how
 * many there are to cover; false, with nothing changed, without content
 * or off Android. */
bool video_driver_blank_unused_toggle(bool *blanked, unsigned *covered);
/* Main thread: the headset's edit mode, on or off, and its count of
 * let-go grabs, for the next frame snapshot. */
void video_driver_headset_edit(bool editing, unsigned seq);
/* Any thread: the headset's runtime asked RetroArch to exit. */
void video_driver_headset_exit_request(void);

/* Main thread: the Headset Refresh Rate choices in menu order,
 * VIDEO_OPENXR_REFRESH_AUTO and _HEADSET, then the headset's rates in
 * whole hertz, rising, or 72, 90, 120 and 144 while it lists none.
 * Returns how many were written. */
unsigned video_driver_headset_rate_choices(unsigned *values, unsigned cap);

#ifdef HAVE_OPENXR
/* Main thread, once an iteration: a new headset rate reruns the rate
 * adjustment. */
void video_driver_headset_poll(void);
#endif

#ifdef HAVE_OVERLAY
struct overlay;
/* Main thread: the viewport override of the overlay now active, or
 * none for NULL, for video_driver_update_viewport(). */
void video_driver_set_overlay_viewport(const struct overlay *active);
#endif

float video_driver_get_aspect_ratio(void);

/* The aspect ratio, as the bits of the float in an atomic word. A
 * union, not a cast through a pointer, so it stays inside what the
 * standard allows and MSVC's aliasing rules. */

/* Core frames a skipped repeat keeps the runloop's dupe-skip pacing on
 * for: long enough to span the gaps between repeats down to 1 in 8. */
#define VIDEO_DUPE_SKIP_HOLD 8

#ifdef HAVE_THREADS
#define VIDEO_CACHE_KEEPER ((size_t)sthread_get_current_thread_id())
#else
#define VIDEO_CACHE_KEEPER ((size_t)1)
#endif

/* Where a software filter draws: memory the driver lends, in the format
 * and size of the frames it makes, and with @read, where the filter or
 * a recording reads them, memory read back at cached speed. NULL when
 * there is none; *pitch is then left alone. */
static INLINE void *video_driver_filter_lend(
      const video_poke_interface_t *poke, void *driver_data,
      unsigned dims, unsigned bpp, unsigned *pitch,
      const void *input, size_t input_pitch, unsigned input_height,
      bool read)
{
   struct retro_framebuffer fb;
   uintptr_t src = (uintptr_t)input;
   uintptr_t dst;
   if (     !poke || !poke->get_current_software_framebuffer || !driver_data)
      return NULL;
   fb.data         = NULL;
   fb.width        = VIDEO_SCALE_W(dims);
   fb.height       = VIDEO_SCALE_H(dims);
   fb.pitch        = 0;
   fb.format       = RETRO_PIXEL_FORMAT_UNKNOWN;
   fb.access_flags = RETRO_MEMORY_ACCESS_WRITE
      | (read ? RETRO_MEMORY_ACCESS_READ : 0);
   fb.memory_flags = 0;
   if (     !poke->get_current_software_framebuffer(driver_data, &fb)
         || !fb.data
         || (read && !(fb.memory_flags & RETRO_MEMORY_TYPE_CACHED))
         || fb.format != (bpp == sizeof(uint32_t)
            ? RETRO_PIXEL_FORMAT_XRGB8888 : RETRO_PIXEL_FORMAT_RGB565)
         /* Filters step through uint16_t or uint32_t pixels. Both the
          * first row and subsequent rows must start on a pixel boundary. */
         || (((uintptr_t)fb.data | fb.pitch) & (bpp - 1))
         || fb.pitch != (unsigned)fb.pitch
         || fb.pitch < (size_t)fb.width * bpp)
      return NULL;
   /* A core may have drawn into the same driver's framebuffer. Keep
    * its pixels intact while the filter reads them. Divide the byte
    * distance by the row count to compare spans without overflow. */
   dst = (uintptr_t)fb.data;
   if (dst >= src
         ? (input_height && (dst - src) / input_height < input_pitch)
         : (VIDEO_SCALE_H(dims) && (src - dst) / VIDEO_SCALE_H(dims) < fb.pitch))
      return NULL;
   *pitch = (unsigned)fb.pitch;
   return fb.data;
}

static INLINE float video_driver_aspect_ratio_of(
      const retro_atomic_int_t *bits)
{
   union { int i; float f; } u;
   u.i = retro_atomic_load_acquire_int((retro_atomic_int_t*)bits);
   return u.f;
}

static INLINE void video_driver_aspect_ratio_put(
      retro_atomic_int_t *bits, float aspect)
{
   union { int i; float f; } u;
   u.f = aspect;
   retro_atomic_store_release_int(bits, u.i);
}

#define VIDEO_DRIVER_ASPECT_RATIO(video_st) \
   video_driver_aspect_ratio_of(&(video_st)->aspect_ratio_bits)

/**
 * video_viewport_get_scaled_aspect2:
 * @vp            : Viewport handle. Fields x, y, width, height will be written, and full_width or full_height might be read.
 * @dims          : Viewport size, packed with VIDEO_SCALE_PACK.
 * @ydown         : Positive y goes "down".
 * @device_aspect : Device aspect ratio.
 * @desired_aspect: Target aspect ratio.
 *
 * Gets viewport scaling dimensions based on
 * scaled non-integer aspect ratio.
 **/
void video_viewport_get_scaled_aspect2(struct video_viewport *vp,
      unsigned dims, bool ydown,
      float device_aspect, float desired_aspect);

/**
 * video_monitor_set_refresh_rate:
 * @hz                 : New refresh rate for monitor.
 *
 * Sets monitor refresh rate to new value.
 **/
void video_monitor_set_refresh_rate(float hz);

/**
 * video_monitor_fps_statistics
 * @refresh_rate       : Monitor refresh rate.
 * @deviation          : Deviation from measured refresh rate.
 * @sample_points      : Amount of sampled points.
 *
 * Gets the monitor FPS statistics based on the current
 * runtime.
 *
 * Returns: true (1) on success.
 * false (0) if:
 * a) threaded video mode is enabled
 * b) less than 2 frame time samples.
 * c) FPS monitor enable is off.
 **/
bool video_monitor_fps_statistics(double *refresh_rate,
      double *deviation, unsigned *sample_points);

#define video_driver_translate_coord_viewport_wrap(vp, mouse_x, mouse_y, res_pos, res_screen_pos) \
   (video_driver_get_viewport_info(vp) ? video_driver_translate_coord_viewport(vp, mouse_x, mouse_y, res_pos, res_screen_pos, true) : false)

#define video_driver_translate_coord_viewport_confined_wrap(vp, mouse_x, mouse_y, res_pos, res_screen_pos) \
   (video_driver_get_viewport_info(vp) ? video_driver_translate_coord_viewport(vp, mouse_x, mouse_y, res_pos, res_screen_pos, false) : false)

/**
 * video_driver_translate_coord_viewport:
 * @mouse_x                        : Pointer X coordinate.
 * @mouse_y                        : Pointer Y coordinate.
 * @res_pos                        : Scaled position, VIDEO_POS_PACK.
 * @res_screen_pos                 : Scaled screen position, VIDEO_POS_PACK.
 * @report_oob                     : Out-of-bounds report mode
 *
 * Translates pointer [X,Y] coordinates into scaled screen
 * coordinates based on viewport info. If report_oob is true,
 * -0x8000 will be returned for the coordinate which is offscreen,
 * otherwise offscreen coordinate is clamped to 0x7fff / -0x7fff.
 * A window whose views layout shows no screen gives @res_pos -0x8000
 * either way.
 *
 * Returns: true (1) if successful, false if video driver doesn't support
 * viewport info.
 **/
bool video_driver_translate_coord_viewport(
      struct video_viewport *vp,
      int mouse_x, int mouse_y,
      uint32_t *res_pos, uint32_t *res_screen_pos,
      bool report_oob);

uintptr_t video_driver_display_userdata_get(void);

uintptr_t video_driver_display_get(void);

enum rarch_display_type video_driver_display_type_get(void);

uintptr_t video_driver_window_get(void);

void video_driver_display_type_set(enum rarch_display_type type);

void video_driver_display_set(uintptr_t idx);

void video_driver_display_userdata_set(uintptr_t idx);

void video_driver_window_set(uintptr_t idx);

bool video_driver_texture_load(void *data,
      enum texture_filter_type  filter_type,
      uintptr_t *id);

bool video_driver_texture_unload(uintptr_t *id);

/* In-place update of a texture video_driver_texture_load() returned,
 * see video_poke_interface::update_texture. @data is a struct
 * texture_image of the same size and channel order. Synchronous: under
 * threaded video the driver marshals the update onto the video thread
 * and this waits for it. */
enum video_texture_update video_driver_texture_update(uintptr_t id,
      void *data);

/* Whether the active driver can update textures in place at all.
 * Callers that stream (gfx_surface) decide between an update and a
 * replacement load on this, once per surface rather than per frame. */
bool video_driver_texture_can_update(void);

bool video_driver_texture_lend_needs_refresh(void);

/* texture_lend / texture_lend_ready of the active driver; NULL and
 * true under the thread wrapper, whose lends come back with an update
 * node, or with a driver that lends nothing. Main thread. */
void *video_driver_texture_lend(uintptr_t id, unsigned slot,
      size_t pitch, size_t *out_pitch);
bool video_driver_texture_lend_ready(uintptr_t id, unsigned slot);

/* Main-thread menu loan; the wrapper lends retired upload or CPU storage without
 * entering the driver. See video_poke_interface::get_menu_framebuffer. */
void *video_driver_get_menu_framebuffer(unsigned dims, bool rgb32,
      size_t *pitch);

/* get_device / import_texture of the active driver. The import is
 * REFUSED under the thread wrapper, which takes imports as nodes
 * (VIDEO_THREAD_ASYNC_IMPORT). Main thread. */
bool video_driver_get_device(video_device_info_t *info);
bool video_driver_hw_decode_offered(unsigned backend);

#ifdef HAVE_GFX_WIDGETS
/* Whether the video driver draws a widget pass, whether or not the
 * widgets are on: the camera's picture-in-picture is drawn in it. */
bool video_driver_widgets_supported(void);
#endif
struct video_hw_frame;
bool video_driver_movie_refresh(void *user, const struct video_hw_frame *frame);
/* The same for a frame in memory (video_hw_frame_t::planes): NULL asks
 * whether the driver takes such frames now. */
bool video_driver_movie_planes(void *user, const struct video_hw_frame *frame);
void video_driver_movie_clear(void);

enum video_texture_update video_driver_texture_import(uintptr_t *id,
      const video_frame_import_t *frame, enum texture_filter_type filter);

/* @ti as the active driver samples it: a 10-bit image it cannot take
 * narrowed to 8 bits in place. False for a half-float image or a
 * planar frame it cannot take, which have no narrower form. Every upload of an image goes
 * through this, so the answer is made once. */
bool video_driver_texture_fit(struct texture_image *ti);

/* Whether the active driver can sample @fmt: a compressed texture, or
 * for TEXTURE_GPU_FORMAT_RGB10A2 a pix10 image as 10-bit. False with
 * no driver, no poke, or a format it declines. */
bool video_driver_supports_texture_format(enum texture_gpu_format fmt);

void video_driver_build_info(video_frame_info_t *video_info);

/* Context-cache acknowledgement.  Set by the context driver (video
 * thread under threaded video), tested and cleared by the main thread.
 * Kept out of video_driver_state_t so the atomic type is not exposed in
 * this header: it is included by C++ translation units, where
 * retro_atomic_int_t is std::atomic<int> rather than the C atomic_int,
 * which would make the struct layout differ between C and C++ TUs.
 * _set uses a release RMW and _test an acquire load, so the rebuilt
 * context is published to the observer. */
/* Set and/or clear bits of the video driver flag word under
 * display_lock.  Required for any write that can run concurrently with
 * video_driver_get_disp_flags(), which task threads call. */
void video_driver_modify_disp_flags(uint32_t set_bits, uint32_t clear_bits);

void video_driver_cache_context_ack_set(void);
/* The hardware render interface a core holds, from when it is handed
 * one until its context is destroyed.
 *
 * _note(): the core was handed @iface.
 * _kept(): after a video restart that did not reset the core (it asked
 * for its context to be kept, and it was), whether the interface it
 * holds is the one in front now. Asking the driver for it again is also
 * what brings it up to date: under the threaded wrapper the hand-over is
 * made anew with each wrapper. False when the driver in front hands out
 * another interface altogether - threaded video was switched across the
 * restart - and the core has to be reset after all. True for a core
 * that holds none. */
void video_driver_hw_render_interface_note(const struct retro_hw_render_interface *iface);

/* RETRO_ENVIRONMENT_GET_HW_SHARED_CONTEXT_INTERFACE's answer: NULL when the
 * core's context is not OpenGL or the context driver cannot make contexts
 * in its share group. */
const struct retro_hw_shared_context_interface
      *video_driver_hw_shared_context_interface(void);
bool video_driver_hw_render_interface_kept(void);
/* Which of a GL driver's contexts a hardware core renders in: its own,
 * shared with the driver's (@shared), or the driver's. Called by the
 * driver once its context is up. When the context was kept across a
 * restart but the core now renders in the other one, the objects it
 * kept are not there: the kept-context acknowledgement is withdrawn, so
 * the core is reset after all. */
void video_driver_hw_context_shared_note(bool shared);
/* The decision itself: the context the core rendered in before
 * (-1 for none known, 0 the driver's, 1 its own) and the one now. */
bool video_driver_hw_context_moved(int before, bool shared);
bool video_driver_cache_context_ack_test(void);
void video_driver_cache_context_ack_clear(void);

void video_driver_reinit(int flags);

/* The next video_driver_reinit() is to recover from a lost GPU device: no
 * context is kept over it (hw_render.cache_context). Main thread. */
void video_driver_hw_device_lost_note(void);

/* Lends the window title published since the last call, or with
 * @held the one lent last when none is new; NULL when there is none.
 * Called by the thread that draws only. The string stays valid until
 * that thread's next call, and @len (may be NULL) is its length. */
const char *video_driver_lend_window_title(size_t *len, bool held);

bool *video_driver_get_threaded(void);

void video_driver_set_threaded(bool val);

void video_frame_delay(video_driver_state_t *video_st,
      settings_t *settings);

void video_driver_scanline_init(void);

/**
 * video_context_driver_init:
 * @core_set_shared_context : Boolean value that tells us whether shared context
 *                            is set.
 * @ctx                     : Graphics context driver to initialize.
 * @ident                   : Identifier of graphics context driver to find.
 * @api                     : API of higher-level graphics API.
 * @major                   : Major version number of higher-level graphics API.
 * @minor                   : Minor version number of higher-level graphics API.
 * @hw_render_ctx           : Request a graphics context driver capable of
 *                            hardware rendering?
 *
 * Initialize graphics context driver.
 *
 * Returns: graphics context driver if successfully initialized,
 * otherwise NULL.
 **/
const gfx_ctx_driver_t *video_context_driver_init(
      bool core_set_shared_context,
      settings_t *settings,
      void *data,
      const gfx_ctx_driver_t *ctx,
      const char *ident,
      enum gfx_ctx_api api, unsigned major,
      unsigned minor, bool hw_render_ctx,
      void **ctx_data);

/**
 * video_context_driver_init_first:
 * @data                    : Input data.
 * @ident                   : Identifier of graphics context driver to find.
 * @api                     : API of higher-level graphics API.
 * @major                   : Major version number of higher-level graphics API.
 * @minor                   : Minor version number of higher-level graphics API.
 * @hw_render_ctx           : Request a graphics context driver capable of
 *                            hardware rendering?
 *
 * Finds first suitable graphics context driver and initializes.
 *
 * Returns: graphics context driver if found, otherwise NULL.
 **/
const gfx_ctx_driver_t *video_context_driver_init_first(
      void *data, const char *ident,
      enum gfx_ctx_api api, unsigned major, unsigned minor,
      bool hw_render_ctx, void **ctx_data);

bool video_context_driver_set(const gfx_ctx_driver_t *data);

bool video_context_driver_get_ident(gfx_ctx_ident_t *ident);

/* Whether the video context in use is the one named. */
bool video_context_driver_is(const char *ident);

/* A context's window surface, for a platform that takes the surface
 * away while the context lives on - Android does when the app goes to
 * the background, and gives one back when it returns. Both run where
 * the context lives: EGL's bindings are per thread, so under threaded
 * video they are handed to the video thread.
 *
 * video_context_surface_can_create() says whether the context can be
 * given a new surface at all; video_context_surface_create() does it
 * and returns false when it cannot or it failed, which leaves a
 * restart of the video driver. video_context_surface_destroy() lets
 * the surface go, after the video thread has finished the frame that
 * may still be using it. */
bool video_context_surface_can_create(void);
bool video_context_surface_create(void);
void video_context_surface_destroy(void);

/* The video driver the configuration names, when a core has forced
 * another for as long as it is loaded and the setting holds that one
 * for now; NULL when the setting is the configured one. For code that
 * writes the configuration out while the core is still loaded. */
const char *video_driver_get_configured_ident(void);

bool video_context_driver_get_refresh_rate(float *refresh_rate);

bool video_context_driver_set_flags(gfx_ctx_flags_t *flags);

bool video_context_driver_get_metrics(gfx_ctx_metrics_t *metrics);

/* False while the context has nothing to present to; see the
 * presentable member of gfx_ctx_driver_t. */
bool video_context_driver_presentable(void);

/* The same question asked of the context itself; only for callers
 * running on the thread that owns it. */
bool video_context_driver_presentable_direct(void);

/* The context's present_immediate, false where it has none; for the
 * thread that owns the context. */
bool video_context_driver_present_immediate_direct(void);

void video_context_driver_bind_hw_render(bool enable);

void video_context_driver_release_current(void);

void video_context_driver_destroy(gfx_ctx_driver_t *ctx_driver);

enum gfx_ctx_api video_context_driver_get_api(void);

void video_context_driver_free(void);

bool video_shader_driver_get_current_shader(video_shader_ctx_t *shader);

/* Sets one runtime parameter of the driver's live shader: one atomic
 * store, which the video thread reads for its next frame. The only
 * field of the live shader that changes outside set_shader's blocking
 * window is a parameter's value (video_shader_param_get/_set()). */
void video_shader_driver_set_parameter(struct video_shader *live_shader,
      unsigned index, float value);

float video_driver_get_refresh_rate(void);

/* The frame rate the core declared, 0 before one did */
float video_driver_get_core_hz(void);

/**
 * video_driver_get_window_refresh_rate:
 *
 * The refresh rate of the output the window is on, or 0 when nothing
 * can say. Read from the display server once and kept until
 * video_driver_window_output_changed() says the window may be on
 * another output, or at another mode. Main thread only.
 **/
float video_driver_get_window_refresh_rate(void);

/* The window may have moved to another output, or its output changed
 * mode: the next video_driver_get_window_refresh_rate() reads again.
 * Main thread only. */
void video_driver_window_output_changed(void);

/* For a windowing system that is told which output the window is on
 * rather than asked (Wayland: surface enter and leave): the refresh rate
 * of that output, in hertz, or 0 when it is not known. Main thread
 * only. */
void video_driver_set_window_refresh_rate(float hz);

bool video_context_driver_get_flags(gfx_ctx_flags_t *flags);

bool video_driver_test_all_flags(enum display_flags testflag);

/**
 * video_driver_supports_10bit_source:
 *
 * Whether a native 10-bit source surface can be presented. Safe to call
 * before the video driver exists, unlike the raw flag test.
 **/
bool video_driver_supports_10bit_source(void);

bool video_driver_supports_fp16_source(void);

void video_driver_force_fallback(const char *driver);

/* string list stays owned by the caller and must be available at all times after the video driver is inited */
void video_driver_set_gpu_api_devices(enum gfx_ctx_api api, const struct gfx_gpu_names *list);

/* The display's peak luminance as its context learned it (a sink's
 * EDID, a compositor's description of the output), in whole nits;
 * 0 while unknown. For the user's information: nothing applies it. */
/* Published after successful output configuration; no GPU query. */
void video_driver_set_hdr_output_mode(unsigned mode);
bool video_driver_get_display_metadata(unsigned cmd, void *data);

void video_driver_set_display_peak_nits(float nits);
unsigned video_driver_get_display_peak_nits(void);

/* Any thread, each a video_hdr_outcome_table() word, 0 for none: the
 * main window's, and screen window @window's (ids 1 to
 * RETRO_VIDEO_VIEWS_MAX - 1; others are not stored and read 0). Its
 * driver writes each where it makes that output; driver init and
 * deinit clear them. */
void video_driver_set_hdr_main_outcome(unsigned word);
unsigned video_driver_hdr_main_outcome(void);
void video_driver_set_hdr_window_outcome(unsigned window, unsigned word);
unsigned video_driver_hdr_window_outcome(unsigned window);

/* Any thread: hdr_main_held as the running driver's init took it */
bool video_driver_hdr_main_held(void);

/* The peak to tell cores: the display's where Use Display Peak is on
 * and one is known, else the Peak Brightness setting. */
float video_driver_get_hdr_max_nits(void);

/* The peak for the HDR metadata a driver sends its display: the
 * display's where Use Display Peak is on and one is known, else the
 * driver's own fixed value, unchanged. */
float video_driver_hdr_metadata_peak(float driver_value);

/* @key's values, a slot's own over Video > HDR's as the running config
 * has them (overrides included); NULL or "" gives Video > HDR's. Reads
 * settings only. */
void video_driver_hdr_resolve(const settings_t *settings, const char *key,
      video_hdr_values_t *out);

#ifdef HAVE_VIDEO_WINDOWS
/* App thread: @key's slot; with @create, a free one or else the lowest
 * whose display is not in @displays, its values Default; -1 for none */
int video_driver_hdr_display_slot(settings_t *settings, const char *key,
      const video_window_display_t *displays, unsigned count, bool create);
#endif

/* The main window's values as its driver was given them, set on the app
 * thread. The mode changes in a driver's lifetime only to one its
 * swapchain serves as made (video_driver_set_hdr_main_serves()), which
 * the frames hand on; the video thread reads the brightness only at
 * driver init, while the app thread waits. A call records that the
 * running driver has an HDR path */
const video_hdr_values_t *video_driver_hdr_main(void);

/* Report the latched mode without registering an HDR path. */
unsigned video_driver_hdr_main_mode(void);

/* App thread: the main window's values, as a driver init takes them */
void video_driver_hdr_main_adopt(void);

/* App thread: brightness goes to the running driver at once, and a
 * mode its swapchain serves as made; true where the mode changed to
 * another or the display's HDR capability changed and the driver has
 * an HDR path, for the caller to restart video with CMD_EVENT_REINIT
 * and DRIVER_VIDEO_AND_INPUT_MASK */
bool video_driver_hdr_main_update(void);

/* App thread, each frame: video_driver_hdr_main_update() when anything
 * it goes by moved since it last ran (a new display list, an HDR
 * setting, the driver's findings), or while a reinit it asked for is
 * still to be made; false at once otherwise */
bool video_driver_hdr_main_poll(void);

/* Any thread, the driver at each main swapchain it makes: the modes
 * asked (bit n for mode n) that would make it again; 0, as at each
 * driver init, for none known */
void video_driver_set_hdr_main_serves(unsigned serves);

/* App thread: Video > HDR is offered: the main output does HDR, or a
 * listed display does, or a screen window's surface lists HDR */
bool video_driver_hdr_menu_offered(void);

/* Any thread: whether any screen window's surface lists an HDR pair;
 * false again at each driver init */
void video_driver_set_window_hdr_seen(bool seen);

/* App thread: a listed display's resolved mode is HDR; with no list,
 * the main window's */
bool video_driver_hdr_any_display_on(void);

/* Any thread: what the main window's display was found to show, a
 * video_hdr_display_state; UNKNOWN again at each driver init */
void video_driver_set_hdr_display(unsigned state);
unsigned video_driver_hdr_display(void);

/* A core may send HDR10_2101010 frames: wanted mode > 0, latch not SDR */
bool video_driver_hdr10_source_allowed(void);

/* The GPU index to use for 'api' out of the devices in 'list'.
 *
 * An index alone is a position in a list that a driver update, a BIOS
 * change or another GPU reorders, after which it names a different
 * device. The device the index was chosen as is remembered with it:
 * where that name has moved, its new position is returned; where it is
 * gone, 0 with a warning, rather than whatever now sits at the index.
 * The name is kept up to date with what was resolved.
 */
int video_driver_gpu_index_resolve(enum gfx_ctx_api api, int index,
      const struct gfx_gpu_names *list);

/* Remember an explicit choice from this API's current device list. */
void video_driver_gpu_index_select(enum gfx_ctx_api api, int index);

const char *video_driver_gpu_device_name(enum gfx_ctx_api api, int index);
const struct gfx_gpu_names *video_driver_get_gpu_api_devices(enum gfx_ctx_api api);

const char *hw_render_context_name(
      enum retro_hw_context_type type, int major, int minor);

video_driver_t *hw_render_context_driver(
      enum retro_hw_context_type type, int major, int minor);

void video_driver_gpu_record_deinit(void);

void video_driver_init_filter(enum retro_pixel_format colfmt_int,
      settings_t *settings);

void video_context_driver_reset(void);

void video_driver_free_internal(void);

/**
 * video_driver_get_current_framebuffer:
 *
 * Gets pointer to current hardware renderer framebuffer object.
 * Used by RETRO_ENVIRONMENT_SET_HW_RENDER.
 *
 * Returns: pointer to hardware framebuffer object, otherwise 0.
 **/
uintptr_t video_driver_get_current_framebuffer(void);
/* By instance slot (core_instance.h); slot 0's is the function itself. */
extern const retro_hw_get_current_framebuffer_t
   video_driver_get_current_framebuffer_slot[];

retro_proc_address_t video_driver_get_proc_address(const char *sym);

void video_driver_free_hw_context(void);

/* A hardware-render request the core made for a context that does not
 * exist yet - a staged content load takes the request during the new
 * core's init, while the previous session's drivers are still up.
 * The pair carries it across the teardown of those drivers: take
 * moves the request out (the teardown then destroys nothing that was
 * never reset), restore puts it back for drivers_init to build the
 * context from, and publishes the type. */
struct video_hw_request
{
   struct retro_hw_render_callback cb;
   const struct retro_hw_render_context_negotiation_interface *negotiation;
};
void video_driver_hw_request_take(struct video_hw_request *req);
void video_driver_hw_request_restore(const struct video_hw_request *req);

#ifdef HAVE_VIDEO_FILTER
void video_driver_filter_free(void);

/* After a software filter was loaded, freed, or turned on or off: the
 * driver is told what its frames are now, in place where it can take
 * them, and set up again where it cannot. */
void video_driver_filter_apply(void);
#endif

void video_driver_lock_new(void);

bool video_driver_find_driver(
      void *settings_data,
      const char *prefix, bool verbosity_enabled);

void video_driver_restore_cached(void *settings_data);

bool video_driver_init_internal(bool *video_is_threaded, bool verbosity_enabled);

/**
 * video_driver_frame:
 * @data                 : pointer to data of the video frame.
 * @width                : width of the video frame.
 * @height               : height of the video frame.
 * @pitch                : pitch of the video frame.
 *
 * Video frame render callback function.
 **/
void video_driver_frame(const void *data, unsigned width,
      unsigned height, size_t pitch);
/* Present a temporary software frame without replacing the cached core
 * frame. The producer owns the pixels through the call. */
void video_driver_frame_transient(const void *data, unsigned width,
      unsigned height, size_t pitch);
/* By instance slot (core_instance.h); slot 0's is the function itself. */
extern const retro_video_refresh_t video_driver_frame_slot[];

/* While a session of @consoles runs, each console's frame is staged and
 * video_driver_session_present() shows the iteration's frames once. */
void video_driver_session_begin(unsigned consoles);
void video_driver_session_end(void);
void video_driver_session_present(void);
/* A pointer reading normalised to the session frame into @console's
 * own; false off its screens. */
bool video_driver_session_point(unsigned console, int16_t *x, int16_t *y);
/* @console's SET_VIDEO_VIEWS; false, its map kept, for a TRACKED map or
 * one the merge would take past RETRO_VIDEO_VIEWS_MAX views or screens. */
bool video_driver_session_set_views(unsigned console,
      const struct retro_video_views *views);
/* False when the consoles' maps merge past RETRO_VIDEO_VIEWS_MAX. */
bool video_driver_session_maps_fit(void);
/* Before @console's image closes: nothing of it is read again. */
void video_driver_session_drop(unsigned console);
/* Before @console's retro_reset, which may free its frame: its last
 * frame is not read again; its cell is empty until its next frame. */
void video_driver_session_retire(unsigned console);
/* Packs @consoles cells of @cell_dims into the session frame; the driver
 * takes it through av_info. */
void video_driver_session_size(unsigned consoles, unsigned cell_dims);
/* The session frame as a core's geometry; false while unsized. */
bool video_driver_session_geometry(struct retro_game_geometry *geom);
/* @console's geometry, for the aspect its frame shows at without a map */
void video_driver_session_aspect(unsigned console,
      const struct retro_game_geometry *geom);

/**
 * video_driver_ff_frameskip_decide:
 * @now                  : the clock read before the core runs.
 *
 * Decides, before the core runs the frame, whether the fast-forward
 * frameskip drops it (VIDEO_FLAG_FF_SKIP_FRAME in main_flags), so the
 * core can be told through GET_AUDIO_VIDEO_ENABLE and skip rendering
 * it. video_driver_frame() consumes the decision.
 **/
void video_driver_ff_frameskip_decide(retro_time_t now);

void video_driver_update_title(void *data);

bool video_coord_array_append(video_coord_array_t *ca,
      const video_coords_t *coords, unsigned count);

void video_coord_array_free(video_coord_array_t *ca);

extern const video_driver_t *video_drivers[];

extern video_driver_t video_gl3;
extern video_driver_t video_gl2;
extern video_driver_t video_gl1;
extern video_driver_t video_vulkan;
extern video_driver_t video_metal;
extern video_driver_t video_psp1;
extern video_driver_t video_gxm;
extern video_driver_t video_ps2;
extern video_driver_t video_ctr;
extern video_driver_t video_gcm;
extern video_driver_t video_switch;
extern video_driver_t video_deko3d;
extern video_driver_t video_d3d8;
extern video_driver_t video_d3d9_cg;
extern video_driver_t video_d3d9_hlsl;
extern video_driver_t video_d3d10;
extern video_driver_t video_d3d11;
extern video_driver_t video_d3d12;
extern video_driver_t video_gx;
extern video_driver_t video_wiiu;
extern video_driver_t video_xenon360;
extern video_driver_t video_xvideo;
extern video_driver_t video_sdl;
extern video_driver_t video_sdl2;
extern video_driver_t video_sdl3;
extern video_driver_t video_sdl_dingux;
extern video_driver_t video_sdl_rs90;
extern video_driver_t video_vg;
extern video_driver_t video_omap;
extern video_driver_t video_exynos;
extern video_driver_t video_dispmanx;
extern video_driver_t video_sunxi;
extern video_driver_t video_drm;
extern video_driver_t video_xshm;
extern video_driver_t video_caca;
extern video_driver_t video_gdi;
extern video_driver_t video_vga;
extern video_driver_t video_fpga;
extern video_driver_t video_sixel;
extern video_driver_t video_network;
extern video_driver_t video_hub75;
extern video_driver_t video_oga;
extern video_driver_t video_null;
bool video_null_frame(void *data, const void *frame, unsigned dims,
      uint64_t count, unsigned pitch, const char *msg, video_frame_info_t *info);

extern const gfx_ctx_driver_t gfx_ctx_osmesa;
extern const gfx_ctx_driver_t gfx_ctx_sdl1_gl;
extern const gfx_ctx_driver_t gfx_ctx_sdl2_gl;
extern const gfx_ctx_driver_t gfx_ctx_sdl3_gl;
extern const gfx_ctx_driver_t gfx_ctx_sdl3_vk;
extern const gfx_ctx_driver_t gfx_ctx_x_egl;
extern const gfx_ctx_driver_t gfx_ctx_uwp;
extern const gfx_ctx_driver_t gfx_ctx_vk_wayland;
extern const gfx_ctx_driver_t gfx_ctx_wayland;
extern const gfx_ctx_driver_t gfx_ctx_x;
extern const gfx_ctx_driver_t gfx_ctx_vk_x;
extern const gfx_ctx_driver_t gfx_ctx_drm;
extern const gfx_ctx_driver_t gfx_ctx_go2_drm;
extern const gfx_ctx_driver_t gfx_ctx_mali_fbdev;
extern const gfx_ctx_driver_t gfx_ctx_vivante_fbdev;
extern const gfx_ctx_driver_t gfx_ctx_android;
extern const gfx_ctx_driver_t gfx_ctx_vk_android;
extern const gfx_ctx_driver_t gfx_ctx_android_vk_openxr;
extern const gfx_ctx_driver_t gfx_ctx_gl_android_openxr;
extern const gfx_ctx_driver_t gfx_ctx_ps3;
extern const gfx_ctx_driver_t gfx_ctx_w_vk;
extern const gfx_ctx_driver_t gfx_ctx_wgl;
extern const gfx_ctx_driver_t gfx_ctx_videocore;
extern const gfx_ctx_driver_t gfx_ctx_qnx;
extern const gfx_ctx_driver_t gfx_ctx_cgl;
extern const gfx_ctx_driver_t gfx_ctx_cocoagl;
extern const gfx_ctx_driver_t gfx_ctx_cocoavk;
extern const gfx_ctx_driver_t gfx_ctx_emscripten;
extern const gfx_ctx_driver_t gfx_ctx_emscripten_webgl;
extern const gfx_ctx_driver_t gfx_ctx_opendingux_fbdev;
extern const gfx_ctx_driver_t gfx_ctx_khr_display;
extern const gfx_ctx_driver_t gfx_ctx_switch_vk;
extern const gfx_ctx_driver_t gfx_ctx_gdi;
extern const gfx_ctx_driver_t gfx_ctx_fpga;
extern const gfx_ctx_driver_t gfx_ctx_sixel;
extern const gfx_ctx_driver_t gfx_ctx_network;
extern const gfx_ctx_driver_t switch_ctx;
extern const gfx_ctx_driver_t orbis_ctx;
extern const gfx_ctx_driver_t vita_ctx;
extern const gfx_ctx_driver_t gfx_ctx_null;

extern const shader_backend_t gl_glsl_backend;
extern const shader_backend_t gl_cg_backend;

/* The screens' windows a driver left up that the next did not take go.
 * On the thread of the context: after a driver's init, and once the
 * last driver is gone. */
void video_driver_release_kept_windows(void);

RETRO_END_DECLS

#endif
