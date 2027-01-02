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

#include <memory/mem_stats.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdlib.h>
#include <limits.h>
#include <math.h>

#include <retro_atomic.h>
#include <formats/image_yuv_blit.h>
#include <queues/retro_triple_buffer.h>
#include <retro_inline.h>
#include <retro_miscellaneous.h>
#include <string/stdstring.h>
#include <file/file_path.h>
#include <retro_math.h>
#include <memalign.h>
#include <retro_timers.h>
#include <time/rtime.h>

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif

#include <gfx/video_frame.h>

#include "../config.def.h"

#include <formats/video_hw_frame.h>
#include "../cores/internal_cores.h"
#include "video_driver.h"
#include "video_session_hw.h"
#include "common/video_mode_select.h"
#include "video_hdr_metadata.h"
#include "video_screen_images.h"
#include "gfx_media_display.h"
#if defined(HAVE_X11) && defined(HAVE_XRANDR)
#include "common/x11_common.h"
#endif
#if defined(HAVE_MENU) && defined(HAVE_MODELINE)
#include "../menu/menu_media_controls.h"
#endif
#include "gfx_instrument.h"
#ifdef HAVE_OPENXR
#include "video_xr.h"
#endif
#if defined(ANDROID) && defined(HAVE_VIDEO_WINDOWS)
#include "../frontend/drivers/platform_unix.h"
#include "common/android_windows.h"
#endif

/* Decided here, at the top, because an #ifdef on a macro defined
 * later in the file is silently false: the first user of this gate
 * is video_driver_lock_new()'s mailbox drain, far above the title
 * protocol block where the rest of the machinery lives. The
 * protocol and the fallback macros live with the title code; see
 * the comment there. */
#if defined(HAVE_THREADS) && defined(RETRO_ATOMIC_HAS_PTR)
#define VIDEO_TITLE_MAILBOX 1
#endif

/* A video_hdr_display_state, written by the context (the video thread
 * when threaded) */
static retro_atomic_int_t video_hdr_display_found;

/* Written by the driver (the video thread when threaded), read by the
 * menu */
static retro_atomic_int_t video_window_hdr_seen;

/* Written by the driver (the video thread when threaded), read by
 * video_driver_hdr_main_update() */
static retro_atomic_int_t video_hdr_main_serves;

/* Written by the driver (the video thread when threaded), and cleared
 * at driver init and deinit; read by the menu */
static retro_atomic_int_t video_hdr_main_outcome;
/* Screen window w's at [w - 1]: window 0 is the main one */
static retro_atomic_int_t video_hdr_window_outcome[RETRO_VIDEO_VIEWS_MAX - 1];
/* Written by video_driver_hdr_main_adopt(), read by the menu */
static retro_atomic_int_t video_hdr_main_held;

/* App thread: what the HDR values were last resolved from, so a frame
 * where none of it moved builds no display keys and compares no slot
 * names */
static struct
{
   /* The HDR settings as last looked at, however they were written */
   video_hdr_values_t globals;
#ifdef HAVE_VIDEO_WINDOWS
   unsigned modes[VIDEO_HDR_DISPLAYS_MAX];
   float papers[VIDEO_HDR_DISPLAYS_MAX];
   float menus[VIDEO_HDR_DISPLAYS_MAX];
   char names[VIDEO_HDR_DISPLAYS_MAX]
         [sizeof(((settings_t*)0)->arrays.video_hdr_display_name[0])];
   char main_display[sizeof(((settings_t*)0)->arrays.video_hdr_main_display)];
   video_windows_hdr_t windows; /* the listed displays' */
   bool display_log_pending;
#endif
   unsigned gen;                /* bumped when they moved */
   unsigned displays;           /* window display lists taken */
   unsigned followed;           /* displays the main key was looked for in */
   unsigned main_gen;           /* gen the main window's were for */
   unsigned main_displays;      /* displays they were for */
   unsigned windows_gen;        /* gen the windows' were for */
   unsigned windows_displays;   /* displays they were for */
   int found;
   int serves;
   int read;
   bool held;
   bool valid;
   bool pending;                /* a reinit asked for and not yet made */
} video_hdr_poll;

#if defined(HAVE_SLANG) || defined(HAVE_GLSL)
/* The main load's start, put off while a screen preset's load had work
 * on another thread: the let go of what was listed before its begin,
 * and its stepper */
static bool video_driver_shader_release_held;
static bool video_driver_shader_stepper_held;
#endif

/* Float <-> bits, for the overlay viewport's atomic fields. */
static INLINE int video_float_bits(float f)
{
   int b;
   memcpy(&b, &f, sizeof(b));
   return b;
}
static INLINE float video_bits_float(int b)
{
   float f;
   memcpy(&f, &b, sizeof(f));
   return f;
}

/* The four bounded selectors of the viewport-parameter publish, in
 * one slot. Each is an enum index or a flag, none of them near its
 * field's width; the sizing check below fails the build if an enum
 * grows past what its field holds.
 *
 * Deliberately not here: rotation and core_req_rotation. Both come
 * from a core's RETRO_ENVIRONMENT_SET_ROTATION, which is an unsigned
 * a core may set to anything, and shader_glsl / shader_gl_cg hand the
 * value to a shader uniform unreduced -- so neither can be narrowed
 * or taken modulo four without changing what a shader sees. */
#define VIDEO_VP_FLAG_SI_BIT      0          /* scale_integer     */
#define VIDEO_VP_ASPECT_IDX_SHIFT 1          /* aspect_ratio_idx  */
#define VIDEO_VP_ASPECT_IDX_BITS  6
#define VIDEO_VP_SI_SCALING_SHIFT 7
#define VIDEO_VP_SI_SCALING_BITS  3
#define VIDEO_VP_SI_AXIS_SHIFT    10
#define VIDEO_VP_SI_AXIS_BITS     3

#define VIDEO_VP_FIELD(v, shift, bits) \
   (((int)(v) & ((1 << (bits)) - 1)) << (shift))
#define VIDEO_VP_GET(w, shift, bits) \
   (((unsigned)(w) >> (shift)) & ((1u << (bits)) - 1u))

/* Build-time sizing check: each enum has to fit the field it goes
 * into. A negative array size is the C89 way to say so. */
typedef char video_vp_flag_fields_fit[
      (  ASPECT_RATIO_END                 <= (1 << VIDEO_VP_ASPECT_IDX_BITS)
      && VIDEO_SCALE_INTEGER_SCALING_LAST <= (1 << VIDEO_VP_SI_SCALING_BITS)
      && VIDEO_SCALE_INTEGER_AXIS_LAST    <= (1 << VIDEO_VP_SI_AXIS_BITS))
      ? 1 : -1];

/* Everything video_driver_update_viewport() and its integer-scaling
 * helper need from settings and runloop state, snapshotted so the
 * video thread's frame closures never read either live. */
struct video_vp_param_snap
{
   float    aspect;
   float    bias_x, bias_y;
#if defined(RARCH_MOBILE)
   /* Guarded with the publish and the read: off mobile nothing sets
    * these, so a reader added outside the #if has to fail the build
    * rather than pick up whatever the stack held. */
   float    bias_portrait_x, bias_portrait_y;
   unsigned fold;        /* VIDEO_SCALE_PACK(top, bottom) */
#endif
   unsigned rotation, core_req_rotation;
   unsigned aspect_ratio_idx, si_scaling, si_axis;
   unsigned custom_pos;  /* VIDEO_POS_PACK */
   unsigned custom_dims; /* VIDEO_SCALE_PACK */
   bool     scale_integer;
};

static void video_driver_read_vp_params(struct video_vp_param_snap *ps);
static unsigned video_driver_read_vp_rotation(bool include_core_request);
#include "video_filter.h"
#include "video_display_server.h"
#include "modeline/modeline_list.h"

#include "gfx_animation.h"
#include "gfx_display.h"
#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
#include "gfx_music_gpu.h"
#endif
#ifdef HAVE_GFX_WIDGETS
#include "gfx_widgets.h"
#endif

#ifdef HAVE_THREADS
#include "video_thread_wrapper.h"
#include "video_thread_hw.h"
#include "font_driver.h"
#include "../frontend/thread_elevation.h"
#endif

#ifdef HAVE_MENU
#include "../menu/menu_driver.h"
#endif

#ifdef _WIN32
#include "common/win32_common.h"
#if (defined(HAVE_D3D10) || defined(HAVE_D3D11) || defined(HAVE_D3D12)) \
   && !defined(_XBOX) && !defined(__WINRT__) && !defined(__cplusplus)
/* common/dxgi_common.h, which brings the Direct3D headers with it */
unsigned dxgi_any_display_hdr(void);
#define VIDEO_HAVE_DXGI_ANY_HDR
#endif
#endif

#ifdef __WINRT__
#include "../os/uwp/uwp_func.h"
#endif

#include "../audio/audio_driver.h"
#include "../frontend/frontend_driver.h"
#include "../record/record_driver.h"
#include "../record/record_fit.h"
#include "../ui/ui_companion_driver.h"
#include "../input/input_overlay.h"
#include "../driver.h"
#include "../file_path_special.h"
#include "../list_special.h"
#include "../performance_counters.h"
#include "../retroarch.h"
#include "../core_instance.h"
#include "../verbosity.h"
#include "../command.h"
#include "../configuration.h"
#include "video_shader_parse.h"
#include <compat/strl.h>
#include <queues/task_queue.h>
#ifdef HAVE_SLANG
#include "drivers_shader/slang_process.h"
#include "drivers_shader/slang_blob.h"
#include "drivers_shader/glslang_util.h"
#endif
#ifdef __MACH__
#include <TargetConditionals.h>
#endif

#define TIME_TO_FPS(last_time, new_time, frames) ((1000000.0f * (frames)) / ((new_time) - (last_time)))

#define FRAME_DELAY_AUTO_DEBUG 0

#ifdef HAVE_WAYLAND
/* gfx/common/wayland_common.c */
void gfx_ctx_wl_release_kept(void);
#if defined(HAVE_VIDEO_WINDOWS) && !defined(WEBOS)
void wl_video_windows_release_kept(void *ctx);
#endif
#endif

/* EGL contexts kept across the reinit (gfx/common/egl_common.c), and the
 * card they may be on (gfx/drivers_context/drm_ctx.c), that the driver
 * that came up did not take back */
#ifdef HAVE_EGL
void egl_release_kept(void);
#ifdef HAVE_KMS
void gfx_ctx_drm_release_kept(void);
#define VIDEO_EGL_RELEASE_KEPT() \
   do { gfx_ctx_drm_release_kept(); egl_release_kept(); } while (0)
#else
#define VIDEO_EGL_RELEASE_KEPT() egl_release_kept()
#endif
#else
#define VIDEO_EGL_RELEASE_KEPT() ((void)0)
#endif

/* and SDL's (gfx/drivers_context/sdl3_gl_ctx.c, sdl2_gl_ctx.c) */
#if defined(HAVE_SDL3) && (defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE) || defined(HAVE_OPENGLES))
void sdl3_gl_release_kept(void);
#define VIDEO_SDL_RELEASE_KEPT() sdl3_gl_release_kept()
#elif defined(HAVE_SDL2) && !defined(HAVE_SDL3) && !defined(HAVE_COCOA) \
   && (defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE))
void sdl2_gl_release_kept(void);
#define VIDEO_SDL_RELEASE_KEPT() sdl2_gl_release_kept()
#else
#define VIDEO_SDL_RELEASE_KEPT() ((void)0)
#endif

#if defined(HAVE_X11) && defined(HAVE_VIDEO_WINDOWS)
/* gfx/common/x11_common.c */
void x11_video_windows_release_kept(void);
#endif
#if defined(HAVE_SDL3) && defined(HAVE_VIDEO_WINDOWS)
/* gfx/common/sdl3_common.c */
void sdl3_video_windows_release_kept(void);
#elif defined(HAVE_SDL2) && defined(HAVE_VIDEO_WINDOWS)
/* gfx/common/sdl2_common.c */
void sdl2_video_windows_release_kept(void);
#endif

void video_driver_release_kept_windows(void)
{
#if defined(HAVE_X11) && defined(HAVE_VIDEO_WINDOWS)
   x11_video_windows_release_kept();
#endif
#if defined(HAVE_SDL3) && defined(HAVE_VIDEO_WINDOWS)
   sdl3_video_windows_release_kept();
#elif defined(HAVE_SDL2) && defined(HAVE_VIDEO_WINDOWS)
   sdl2_video_windows_release_kept();
#endif
#if defined(HAVE_WAYLAND) && defined(HAVE_VIDEO_WINDOWS) && !defined(WEBOS)
   wl_video_windows_release_kept(NULL);
#endif
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__) \
      && defined(HAVE_VIDEO_WINDOWS)
   win32_video_windows_release_kept();
#endif
}

/* A window the last driver left up for this one
 * (gfx/common/win32_common.c): it goes if this one did not take it.
 *
 * For desktop Windows, which is what __WINRT__ not being defined says
 * (retro_environment.h defines it for a UWP build). This also asked
 * that WINAPI_FAMILY not be defined - and <windows.h> defines that in
 * every build, to the desktop family where nothing else was asked for,
 * so on the desktop this was compiled to nothing: a window nobody took
 * was never taken down, and stayed behind the new one. */
#include <retro_environment.h>
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
#define VIDEO_WIN32_RELEASE_KEPT_WINDOW() win32_window_release_kept()
#else
#define VIDEO_WIN32_RELEASE_KEPT_WINDOW() ((void)0)
#endif

/* and the second display's (gfx/common/android_windows.c) */
#if defined(ANDROID) && defined(HAVE_VIDEO_WINDOWS)
#define VIDEO_ANDROID_RELEASE_KEPT_WINDOWS() android_windows_release_kept()
#else
#define VIDEO_ANDROID_RELEASE_KEPT_WINDOWS() ((void)0)
#endif

/* Forward declarations */
VIDEO_NOINLINE static void video_driver_scanline_before_frame(video_driver_state_t *video_st, uint16_t frame_time_target, uint16_t core_run_time);
VIDEO_NOINLINE static void video_driver_scanline_after_frame(video_driver_state_t *video_st, uint16_t frame_time_target, uint16_t core_run_time);

typedef struct
{
   const struct gfx_gpu_names *list;
   enum gfx_ctx_api api;
} gfx_api_gpu_map;

static gfx_api_gpu_map gpu_map[] = {
   { NULL,                   GFX_CTX_VULKAN_API     },
   { NULL,                   GFX_CTX_DIRECT3D10_API },
   { NULL,                   GFX_CTX_DIRECT3D11_API },
   { NULL,                   GFX_CTX_DIRECT3D12_API },
#ifdef HAVE_METAL
   { NULL,                   GFX_CTX_METAL_API      },
#endif
#ifdef HAVE_EGL
   /* The Wayland context's EGL devices, for the GL drivers */
   { NULL,                   GFX_CTX_OPENGL_API     },
   { NULL,                   GFX_CTX_OPENGL_ES_API  },
#endif
};

static const video_display_server_t dispserv_null = {
   NULL, /* init */
   NULL, /* destroy */
   NULL, /* set_window_opacity */
   NULL, /* set_window_progress */
   NULL, /* set_window_decorations */
   NULL, /* set_resolution */
   NULL, /* get_resolution_list */
   NULL, /* get_output_options */
   NULL, /* set_screen_orientation */
   NULL, /* get_screen_orientation */
   NULL, /* get_refresh_rate */
   NULL, /* get_video_output_size */
   NULL, /* get_video_output_prev */
   NULL, /* get_video_output_next */
   NULL, /* get_metrics */
   NULL, /* get_flags */
   NULL, /* get_scanline */
   NULL, /* wait_vblank */
   NULL, /* modeline_list_outputs */
   NULL, /* modeline_open */
   NULL, /* modeline_close */
   NULL, /* modeline_caps */
   NULL, /* modeline_enum */
   NULL, /* modeline_add */
   NULL, /* modeline_update */
   NULL, /* modeline_delete */
   NULL, /* modeline_set */
   NULL, /* modeline_flush */
   NULL, /* get_edid */
   NULL, /* idle_wait */
   "null"
};


static const gfx_ctx_driver_t *gfx_ctx_gl_drivers[] = {
#if defined(ORBIS)
   &orbis_ctx,
#endif
#if defined(HAVE_VITAGL) | defined(HAVE_VITAGLES)
   &vita_ctx,
#endif
#if defined(__PS3__)
   &gfx_ctx_ps3,
#endif
#if defined(HAVE_LIBNX) && defined(HAVE_OPENGL)
   &switch_ctx,
#endif
#if defined(HAVE_VIDEOCORE)
   &gfx_ctx_videocore,
#endif
#if defined(HAVE_MALI_FBDEV)
   &gfx_ctx_mali_fbdev,
#endif
#if defined(HAVE_VIVANTE_FBDEV)
   &gfx_ctx_vivante_fbdev,
#endif
#if defined(HAVE_OPENDINGUX_FBDEV)
   &gfx_ctx_opendingux_fbdev,
#endif
/* SDL3 video driver is higher on the list so that when an OpenGL context
 * is desired while using SDL3, it's used. The sdl3_ctx_enabled() function
 * ensures it's only selected when SDL3 is actively in use. */
#if defined(HAVE_SDL3) && (defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE) || defined(HAVE_OPENGLES))
   &gfx_ctx_sdl3_gl,
#endif
#if defined(_WIN32) && (defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)) && !defined(HAVE_ANGLE)
   &gfx_ctx_wgl,
#endif
#if defined(__WINRT__) && defined(HAVE_OPENGLES)
   &gfx_ctx_uwp,
#endif
#if defined(HAVE_WAYLAND)
   &gfx_ctx_wayland,
#endif
#if defined(HAVE_X11) && !defined(HAVE_OPENGLES)
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
   &gfx_ctx_x,
#endif
#endif
#if defined(HAVE_X11) && defined(HAVE_OPENGL) && defined(HAVE_EGL)
   &gfx_ctx_x_egl,
#endif
#if defined(HAVE_KMS)
#if defined(HAVE_ODROIDGO2)
   &gfx_ctx_go2_drm,
#endif
   &gfx_ctx_drm,
#endif
#if defined(ANDROID)
#if defined(HAVE_OPENXR) && defined(HAVE_OPENGLES3)
   &gfx_ctx_gl_android_openxr,
#endif
   &gfx_ctx_android,
#endif
#if defined(__QNX__)
   &gfx_ctx_qnx,
#endif
#if defined(HAVE_COCOA) || defined(HAVE_COCOATOUCH)
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGLES)
   &gfx_ctx_cocoagl,
#endif
#endif
#if (defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)) && !defined(HAVE_COCOA)
#if defined(HAVE_SDL2)
   &gfx_ctx_sdl2_gl,
#elif defined(HAVE_SDL)
   &gfx_ctx_sdl1_gl,
#endif
#endif
#ifdef HAVE_OSMESA
   &gfx_ctx_osmesa,
#endif
#if (defined(__EMSCRIPTEN__) && defined(HAVE_EGL))
   &gfx_ctx_emscripten,
#endif
#ifdef __EMSCRIPTEN__
   &gfx_ctx_emscripten_webgl,
#endif
   &gfx_ctx_null,
   NULL
};

/* Beware when changing this - it must match with enum aspect_ratio order */
struct aspect_ratio_elem aspectratio_lut[ASPECT_RATIO_END] = {
   { 4.0f / 3.0f  , "4:3"           },
   { 16.0f / 9.0f , "16:9"          },
   { 16.0f / 10.0f, "16:10"         },
   { 16.0f / 15.0f, "16:15"         },
   { 21.0f / 9.0f , "21:9"          },
   { 1.0f / 1.0f  , "1:1"           },
   { 2.0f / 1.0f  , "2:1"           },
   { 3.0f / 2.0f  , "3:2"           },
   { 3.0f / 4.0f  , "3:4"           },
   { 4.0f / 1.0f  , "4:1"           },
   { 9.0f / 16.0f , "9:16"          },
   { 5.0f / 4.0f  , "5:4"           },
   { 6.0f / 5.0f  , "6:5"           },
   { 7.0f / 9.0f  , "7:9"           },
   { 8.0f / 3.0f  , "8:3"           },
   { 8.0f / 7.0f  , "8:7"           },
   { 19.0f / 12.0f, "19:12"         },
   { 19.0f / 14.0f, "19:14"         },
   { 30.0f / 17.0f, "30:17"         },
   { 32.0f / 9.0f , "32:9"          },
   { 0.0f         , ""              }, /* config -        initialized in video_driver_init_internal */
   { 1.0f         , ""              }, /* square pixel -  initialized in video_driver_set_viewport_square_pixel */
   { 1.0f         , ""              }, /* core provided - initialized in video_driver_init_internal */
   { 0.0f         , ""              }, /* custom -        initialized in video_driver_init_internal */
   { 4.0f / 3.0f  , ""              }  /* full -          initialized in video_driver_init_internal */
};

#ifdef HAVE_OPENXR
static uint32_t video_vr_frame_flags;
static video_vr_content_info_t vr_saved_info;
static bool video_driver_set_vr_content_info(video_vr_content_info_t *info);
static void video_driver_vr_resume(void);

static bool vr_saved_valid;
/* The space the accepted map asked for; vr_saved_info has what was
 * granted. */
static enum retro_vr_reference_space vr_asked_space;
/* The last eye size the core was given, and whether the host's moved
 * since without the core being told. */
static unsigned vr_given_w;
static unsigned vr_given_h;
static bool vr_resized;
/* A frame state returned video_vr_frame_flags: the next sample starts
 * without them. */
static bool vr_flags_read;
/* The core asked for the hands: each sample locates them too. */
static bool vr_hands_on;
static video_xr_host_t video_xr_host;

/* What the drawing thread sampled for the core's next frame. It is
 * published whole, and the core reads the newest without waiting on
 * that thread: under the threaded wrapper the video thread samples
 * after each frame it draws, otherwise the main thread does when the
 * runloop asks. */
typedef struct
{
   struct retro_vr_head_pose        head;
   struct retro_vr_controller_poses hands;
   struct retro_vr_eye_state        eyes[2];
   unsigned token;   /* the host's name for the eyes, for give */
   uint8_t  ok;
   uint8_t  head_ok;
   uint8_t  hands_ok;
   uint8_t  eyes_ok;
} video_vr_sample_t;

/* vr_sampling: what the core reads, so the drawing thread samples */
#define VIDEO_VR_SAMPLING        (1 << 0)
#define VIDEO_VR_SAMPLING_HANDS  (1 << 1)

static video_vr_sample_t     vr_samples[3];
static retro_triple_buffer_t vr_sample_tb = {
   { &vr_samples[0], &vr_samples[1], &vr_samples[2] },
   RETRO_ATOMIC_INT_INITIALIZER(1), 0, 2 };
static retro_atomic_int_t    vr_sampling;
/* RETRO_VR_FRAME_ bits sampled and not yet taken by the runloop */
static retro_atomic_int_t    vr_sample_flags;
/* The main thread's: the sample the core is reading, and the eyes it
 * was handed to travel with its next frame */
static video_vr_sample_t     vr_cur;
static unsigned              vr_give_token;
static bool                  vr_give_pending;
#endif

static INLINE bool realloc_checked(void **ptr, size_t len)
{
   void *nptr = NULL;
   if (*ptr)
      nptr = realloc(*ptr, len);
   else
      nptr = malloc(len);
   if (!nptr)
      return false;
   *ptr = nptr;
   return true;
}

/* Grow one stream, or bring it into existence if this is the first
 * append that carries it.  A stream nobody has ever appended stays
 * NULL and costs nothing; consumers already treat a NULL stream as
 * "not present" -- every shader backend binds a stream only when its
 * attribute location is >= 0, and the display drivers substitute a
 * default for one they need and did not get. */
static bool video_coord_array_grow(float **dst, const float *src,
      unsigned comps, unsigned cap, unsigned have)
{
   size_t stride = comps * sizeof(float);

   if (!src && !*dst)
      return true;

   if (!*dst && have)
   {
      /* First appearance of this stream part-way through the array.
       * The vertices already appended have no data for it, so zero
       * them rather than hand the consumer whatever realloc found. */
      if (!(*dst = (float*)calloc(cap, stride)))
         return false;
      return true;
   }

   return realloc_checked((void**)dst, cap * stride);
}

static bool video_coord_array_resize(video_coord_array_t *ca,
   const video_coords_t *coords, unsigned cap)
{
   unsigned have = (unsigned)ca->coords.vertices;

   if (!video_coord_array_grow(&ca->coords.vertex,
            coords->vertex, 2, cap, have))
      return false;
   if (!video_coord_array_grow(&ca->coords.color,
            coords->color, 4, cap, have))
      return false;
   if (!video_coord_array_grow(&ca->coords.tex_coord,
            coords->tex_coord, 2, cap, have))
      return false;
   if (!video_coord_array_grow(&ca->coords.lut_tex_coord,
            coords->lut_tex_coord, 2, cap, have))
      return false;

   ca->allocated = cap;

   return true;
}

bool video_coord_array_append(video_coord_array_t *ca,
      const video_coords_t *coords, unsigned count)
{
   size_t base_size, offset;
   count          = MIN(count, coords->vertices);

   if (     (ca->coords.vertices + count >= ca->allocated)
         || (coords->vertex        && !ca->coords.vertex)
         || (coords->color         && !ca->coords.color)
         || (coords->tex_coord     && !ca->coords.tex_coord)
         || (coords->lut_tex_coord && !ca->coords.lut_tex_coord))
   {
      unsigned cap = next_pow2(ca->coords.vertices + count);
      if (cap < ca->allocated)
         cap       = ca->allocated;
      if (!video_coord_array_resize(ca, coords, cap))
         return false;
   }

   base_size = count * sizeof(float);
   offset    = ca->coords.vertices;

   /* A NULL stream means the caller has nothing to say about that
    * attribute, which is not the same as having zeroes to say about
    * it: the XMB ribbon, the only producer of the shared display
    * array, passes one buffer of zeros as three of the four streams
    * purely to satisfy this function, and its shaders declare a
    * single attribute.  Skip what was not given rather than copy it. */
   if (coords->vertex)
      memcpy(ca->coords.vertex        + offset * 2,
            coords->vertex, base_size * 2);

   if (coords->color)
      memcpy(ca->coords.color         + offset * 4,
            coords->color, base_size * 4);

   if (coords->tex_coord)
      memcpy(ca->coords.tex_coord     + offset * 2,
            coords->tex_coord, base_size * 2);

   if (coords->lut_tex_coord)
      memcpy(ca->coords.lut_tex_coord + offset * 2,
            coords->lut_tex_coord, base_size * 2);

   ca->coords.vertices += count;

   return true;
}

void video_coord_array_free(video_coord_array_t *ca)
{
   /* Streams can be held with nothing counted as allocated: an append
    * whose resize failed after growing some of them */
   if (ca->coords.vertex)
      free(ca->coords.vertex);
   ca->coords.vertex        = NULL;

   if (ca->coords.color)
      free(ca->coords.color);
   ca->coords.color         = NULL;

   if (ca->coords.tex_coord)
      free(ca->coords.tex_coord);
   ca->coords.tex_coord     = NULL;

   if (ca->coords.lut_tex_coord)
      free(ca->coords.lut_tex_coord);
   ca->coords.lut_tex_coord = NULL;

   ca->coords.vertices      = 0;
   ca->allocated            = 0;
}

static void *video_null_init(const video_info_t *video)
{
   frontend_driver_install_signal_handler();

   return (void*)-1;
}

/* The black frame insertion count of the last frame this driver was
 * given. present_last runs on the video thread under the threaded
 * wrapper, and a live read of the setting there races the main thread
 * writing it (ThreadSanitizer, threaded_video harness, present-repeat
 * lane). The frame info is the snapshot the main thread took for the
 * frame, and frame and present_last run on the same thread, wrapper or
 * not - which is how every real driver learns the value too. */
static unsigned video_null_bfi;

bool video_null_frame(void *a, const void *b, unsigned dims,
      uint64_t e, unsigned f, const char *g, video_frame_info_t *h)
{
   if (h)
      video_null_bfi = h->black_frame_insertion;
   return true;
}
static void video_null_free(void *a) { }
static unsigned video_null_present_last(void *a)
{
   /* Nothing to show, but the wrapper paces on what a repeat would
    * have been: the light frame and the dark ones after it. */
   return video_null_bfi + 1;
}
static const video_poke_interface_t video_null_poke_interface = {
   NULL, /* get_flags */
   NULL, /* load_texture */
   NULL, /* unload_texture */
   NULL, /* set_video_mode */
   NULL, /* get_refresh_rate */
   NULL, /* set_filtering */
   NULL, /* get_video_output_size */
   NULL, /* get_video_output_prev */
   NULL, /* get_video_output_next */
   NULL, /* get_current_framebuffer */
   NULL, /* get_proc_address */
   NULL, /* set_aspect_ratio */
   NULL, /* apply_state_changes */
   NULL, /* set_texture_frame */
   NULL, /* set_texture_enable */
   NULL, /* set_osd_msg */
   NULL, /* show_mouse */
   NULL, /* grab_mouse_toggle */
   NULL, /* get_current_shader */
   NULL, /* get_current_software_framebuffer */
   NULL, /* get_hw_render_interface */
   NULL, /* set_hdr_menu_nits */
   NULL, /* set_hdr_paper_white_nits */
   NULL, /* set_hdr_expand_gamut */
   NULL, /* set_hdr_scanlines */
   NULL, /* set_hdr_subpixel_layout */
   NULL, /* supports_texture_format */
   NULL, /* load_texture_compressed */
   video_null_present_last,
   NULL  /* get_last_present_time */
};
static void video_null_get_poke_interface(void *a,
      const video_poke_interface_t **iface) { *iface = &video_null_poke_interface; }
static void video_null_set_nonblock_state(void *a, bool b, bool c, unsigned d) { }
static bool video_null_alive(void *a) { return frontend_driver_get_signal_handler_state() != 1; }
static bool video_null_focus(void *a) { return true; }
static bool video_null_has_windowed(void *a) { return true; }
static bool video_null_suppress_screensaver(void *a, bool b) { return false; }
static bool video_null_set_shader(void *a, enum rarch_shader_type b, const char
*c) { return false; }

video_driver_t video_null = {
   video_null_init,
   video_null_frame,
   video_null_set_nonblock_state,
   video_null_alive,
   video_null_focus,
   video_null_suppress_screensaver,
   video_null_has_windowed,
   video_null_set_shader,
   video_null_free,
   "null",
   NULL, /* set_viewport */
   NULL, /* set_rotation */
   NULL, /* viewport_info */
   NULL, /* read_viewport */

#ifdef HAVE_OVERLAY
  NULL, /* overlay_interface */
#endif
  video_null_get_poke_interface,
   NULL, /* wrap_type_to_enum */
   NULL, /* shader_load_begin */
   NULL, /* shader_load_step */
#ifdef HAVE_GFX_WIDGETS
   NULL, /* gfx_widgets_enabled */
#endif
   NULL, /* invalidate_hw_render_cache */
   NULL, /* read_viewport_hdr */
   NULL, /* font_backend */
#ifdef HAVE_OPENXR
   NULL, /* set_vr_content_info */
#endif
   NULL, /* read_viewport_bgrx */
   false, /* max_geometry_in_place */
   false, /* views_images */
   0, /* screen_presets */
   1, /* unpadded_tail_alignment: frame() consumes metadata only */
   false /* shader_loads_away */
};

/* GL Core needs a shader even for the stock pass. Keep the driver
 * list and hardware context selection in sync in shaderless builds. */
#if defined(HAVE_OPENGL_CORE) && (defined(HAVE_GLSL) || defined(HAVE_SLANG))
#define HAVE_GLCORE_DRIVER
#endif

const video_driver_t *video_drivers[] = {
#ifdef HAVE_GCM
   &video_gcm,
#endif
#ifdef HAVE_GXM
   &video_gxm,
#endif
#ifdef HAVE_VULKAN
   &video_vulkan,
#endif
#if defined(HAVE_GLCORE_DRIVER)
   &video_gl3,
#endif
#ifdef HAVE_OPENGL
   &video_gl2,
#endif
#ifdef HAVE_OPENGL1
   &video_gl1,
#endif
#ifdef HAVE_METAL
   &video_metal,
#endif
#ifdef XENON
   &video_xenon360,
#endif
#if defined(HAVE_D3D12)
   &video_d3d12,
#endif
#if defined(HAVE_D3D11)
   &video_d3d11,
#endif
#if defined(HAVE_D3D10)
   &video_d3d10,
#endif
#if defined(HAVE_D3D9)
#if defined(HAVE_HLSL)
   &video_d3d9_hlsl,
#endif
#if defined(HAVE_CG)
   &video_d3d9_cg,
#endif
#endif
#if defined(HAVE_D3D8)
   &video_d3d8,
#endif
#ifdef PSP
   &video_psp1,
#endif
#ifdef PS2
   &video_ps2,
#endif
#ifdef _3DS
   &video_ctr,
#endif
#ifdef HAVE_DEKO3D
   &video_deko3d,
#endif
#ifdef SWITCH
   &video_switch,
#endif
#ifdef HAVE_ODROIDGO2
   &video_oga,
#endif
#if defined(HAVE_SDL) && !defined(HAVE_SDL_DINGUX)
   &video_sdl,
#endif
#if defined(HAVE_SDL2) && !defined(HAVE_COCOA)
   &video_sdl2,
#endif
#if defined(HAVE_SDL3) && !defined(HAVE_COCOA)
   &video_sdl3,
#endif
#ifdef HAVE_SDL_DINGUX
#if defined(RS90) || defined(MIYOO)
   &video_sdl_rs90,
#else
   &video_sdl_dingux,
#endif
#endif
#ifdef HAVE_XVIDEO
   &video_xvideo,
#endif
#ifdef GEKKO
   &video_gx,
#endif
#ifdef WIIU
   &video_wiiu,
#endif
#ifdef HAVE_VG
   &video_vg,
#endif
#ifdef HAVE_OMAP
   &video_omap,
#endif
#ifdef HAVE_EXYNOS
   &video_exynos,
#endif
#ifdef HAVE_DISPMANX
   &video_dispmanx,
#endif
#ifdef HAVE_SUNXI
   &video_sunxi,
#endif
#ifdef HAVE_PLAIN_DRM
   &video_drm,
#endif
#ifdef HAVE_XSHM
   &video_xshm,
#endif
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
#ifdef HAVE_GDI
   &video_gdi,
#endif
#endif
#ifdef DJGPP
   &video_vga,
#endif
#ifdef HAVE_FPGA
   &video_fpga,
#endif
#ifdef HAVE_SIXEL
   &video_sixel,
#endif
#ifdef HAVE_CACA
   &video_caca,
#endif
#ifdef HAVE_NETWORK_VIDEO
   &video_network,
#endif
#ifdef HAVE_HUB75
   &video_hub75,
#endif
   &video_null,
   NULL,
};

static video_driver_state_t video_driver_st;
static gfx_media_display_owner_t video_media_refresh_owner;
static retro_atomic_int_t video_media_refresh_output_changed = RETRO_ATOMIC_INT_INITIALIZER(0);
#if defined(HAVE_X11) && defined(HAVE_XRANDR)
static int video_media_x11_serial;
#endif
static const video_display_server_t *current_display_server =
&dispserv_null;

#if defined(HAVE_SDL3)
#define dispserv_sdl dispserv_sdl3
#elif defined(HAVE_SDL2)
#define dispserv_sdl dispserv_sdl2
#endif

#if defined(HAVE_SDL2) || defined(HAVE_SDL3)
/* The SDL display server (dispserv_sdl2 or dispserv_sdl3, whichever
 * SDL the build has) switches among listed modes on the SDL
 * window. It never replaces the native server outright: metrics,
 * orientation and decorations stay native. What it can take over is
 * mode switching, decided by video_sdl_display_server: 0 never,
 * 1 only when the native server cannot switch modes at all, 2 always
 * (custom timings are then unavailable, SDL cannot create them). */
static void *sdl_display_server_data = NULL;
/* video_sdl_display_server as the main thread last published it, with
 * each frame and when the display server is set up: the refresh-rate
 * query that consults it also runs on the thread that draws. */
static retro_atomic_int_t video_sdl_display_server_mode;

bool video_display_server_sdl_available(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   gfx_ctx_ident_t ctx;
   const char *ident;
   if (!video_st->display_userdata)
      return false;
   ident = video_driver_get_ident();
   if (ident && string_starts_with(ident, "sdl"))
      return true;
   ctx.ident = NULL;
   video_context_driver_get_ident(&ctx);
   return ctx.ident && string_starts_with(ctx.ident, "sdl");
}

static bool video_display_server_sdl_selected(void)
{
   unsigned mode = (unsigned)retro_atomic_load_acquire_int(
         &video_sdl_display_server_mode);
   if (!mode || !video_display_server_sdl_available())
      return false;
   if (mode == 1 && current_display_server
         && (current_display_server->set_resolution
            || current_display_server->modeline_set))
      return false;
   return true;
}
#else
bool video_display_server_sdl_available(void)
{
   return false;
}
#endif

/* The server that answers mode-switching calls: native, or the SDL
 * layer when the setting selects it. */
static const video_display_server_t *video_display_server_modes(void **data)
{
   video_driver_state_t *video_st = &video_driver_st;
#if defined(HAVE_SDL2) || defined(HAVE_SDL3)
   if (video_display_server_sdl_selected())
   {
      if (!sdl_display_server_data && dispserv_sdl.init)
      {
         sdl_display_server_data = dispserv_sdl.init();
         RARCH_LOG("[Video] SDL display server handles mode switching (native: %s).\n",
               current_display_server ? current_display_server->ident : "none");
      }
      *data = sdl_display_server_data;
      return &dispserv_sdl;
   }
#endif
   *data = video_st->current_display_server_data;
   return current_display_server;
}

/* Cached-frame state.  Private to this TU; all access goes through
 * video_driver_cached_frame_{info,read,is_hw_render,publish,
 * invalidate} (any-thread, locked) or the same-thread
 * video_driver_cached_frame() replay path.  Extracted from
 * video_driver_state_t after the API migration landed so the
 * privacy is structural (file-scope static) rather than
 * convention (struct field accessed only through helpers). */
#if defined(HAVE_THREADS) && defined(RETRO_ATOMIC_LOCK_FREE) \
 && defined(RETRO_ATOMIC_HAS_PTR) && defined(RETRO_ATOMIC_HAS_CAS)
#define FRAME_CACHE_HAZARDS 1
#endif

/* Published as a seqlock where the atomics allow it, so the fields are
 * spelled as relaxed-access atomics: the stamp and the fences around
 * it carry the ordering, and the accesses themselves need only be
 * indivisible.  Elsewhere they are plain words under a lock. */
#ifdef FRAME_CACHE_HAZARDS
static retro_atomic_ptr_t  frame_cache_data;
/* Both dimensions in one word, so they move in one store and arrive
 * from one load, in VIDEO_SCALE_PACK's layout. */
static retro_atomic_int_t  frame_cache_dims;
static retro_atomic_size_t frame_cache_pitch;
static retro_atomic_int_t  frame_cache_undrawn;
#else
static const void *frame_cache_data    = NULL;
static unsigned    frame_cache_dims    = 0;
static size_t      frame_cache_pitch   = 0;
static unsigned    frame_cache_undrawn;
#endif

#define FRAME_CACHE_MAPPED 1u
#define FRAME_CACHE_REPLAY_MASK (~FRAME_CACHE_MAPPED)
#define VIDEO_REPLAY_WORKER_REPEAT 2u
#define VIDEO_REPLAY_WORKER_UPLOAD 3u
#define VIDEO_FRAME_TRANSIENT 4u

#ifdef HAVE_THREADS
/* The producer's callback can run after the cached tuple is retired. */
static unsigned frame_cache_repeat_ticket;
#endif

/* Defined with the rest of the cached-frame machinery further down;
 * declared here because the viewport and replay paths above it read
 * the tuple.  snapshot() is for any thread and retries against the
 * stamp; peek() is the producer reading fields only it writes. */
static bool frame_cache_snapshot(const void **data,
      unsigned *dims, size_t *pitch, unsigned *state);
static void frame_cache_peek(const void **data,
      unsigned *dims, size_t *pitch);
static void frame_cache_store(const void *data,
      unsigned dims, size_t pitch, unsigned state);

/* The producer owns this field; other threads take it with the tuple. */
static INLINE unsigned frame_cache_state(void)
{
#ifdef FRAME_CACHE_HAZARDS
   return (unsigned)retro_atomic_load_relaxed_int(&frame_cache_undrawn);
#else
   return frame_cache_undrawn;
#endif
}

struct retro_hw_render_callback *video_driver_get_hw_context(void)
{
   video_driver_state_t *video_st         = &video_driver_st;
   return VIDEO_DRIVER_GET_HW_CONTEXT_INTERNAL(video_st);
}

video_driver_state_t *video_state_get_ptr(void)
{
   return &video_driver_st;
}

/* @layout for the views, but for Swap: the map has the pairs */
static void video_driver_layout_params(const video_layout_values_t *layout,
      video_views_layout_settings_t *out)
{
   out->screen_layout  = layout->layout;
   out->ratio          = layout->ratio;
   out->gap            = layout->gap;
   out->small_position  = layout->small_position;
   out->small_size      = layout->small_size;
   out->layout_rotation = layout->rotation;
}

#ifdef HAVE_VIDEO_WINDOWS
/* The last generation: held there, below INT_MAX by more than any
 * number of threads asking at once, so the counter never wraps round
 * to a value it gave before. */
#define VIDEO_WINDOW_GENERATION_LAST (INT_MAX - 0xffff)

/* Window failures keep the retry count above the pending screen bits. */
#define VIDEO_WINDOWS_FAILED_TAG(count) ((int)(((count) & 0x7fffffu) << 8))
/* A close reserves the low bit of each screen's edit tag. */
#define VIDEO_WINDOWS_CLOSE_TAG(edit) ((int)(((edit) & 0x3fffffffu) << 1))

unsigned video_driver_window_generation(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   int prev = retro_atomic_fetch_add_int(&video_st->window_generation, 1);
   if (prev < VIDEO_WINDOW_GENERATION_LAST)
      return (unsigned)prev + 1;
   retro_atomic_store_release_int(&video_st->window_generation,
         VIDEO_WINDOW_GENERATION_LAST);
   return 0;
}

void video_driver_restore_windows(void)
{
   unsigned i;
   video_driver_state_t *video_st   = &video_driver_st;
   video_st->windows_closed_attached = 0;
   video_st->windows_restore++;
   video_driver_retry_windows();
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      video_st->windows_edit[i]++;
      retro_atomic_store_relaxed_int(&video_st->windows_close_edit[i],
            VIDEO_WINDOWS_CLOSE_TAG(video_st->windows_edit[i]));
   }
   retro_atomic_store_release_int(&video_st->windows_close_restore,
         (int)(video_st->windows_restore & INT_MAX));
}

void video_driver_retry_windows(void)
{
   video_driver_state_t *video_st   = &video_driver_st;
   video_st->windows_forced_attached = 0;
   video_st->windows_retry++;
   retro_atomic_store_release_int(&video_st->windows_failed,
         VIDEO_WINDOWS_FAILED_TAG(video_st->windows_retry));
}

void video_driver_edit_window(unsigned screen)
{
   video_driver_state_t *video_st = &video_driver_st;
   if (screen >= RETRO_VIDEO_VIEWS_MAX)
      return;
   video_st->windows_edit[screen]++;
   retro_atomic_store_relaxed_int(&video_st->windows_close_edit[screen],
         VIDEO_WINDOWS_CLOSE_TAG(video_st->windows_edit[screen]));
   video_st->windows_closed_attached &= ~(1u << screen);
   video_driver_retry_windows();
}

/* The three-slot protocol of video_title_publish(), latest wins: hands
 * over the slot just filled and picks the next one to fill */
static void video_window_slot_publish(retro_atomic_int_t *published,
      unsigned *next, unsigned *last)
{
   unsigned pub = *next;
   int prev     = retro_atomic_exchange_int(published, (int)pub + 1);
   if (prev)
      /* never taken, so no reader holds it */
      *next = (unsigned)prev - 1;
   else if (*last)
      /* the reader took the last one and may be reading it */
      *next = 3u - pub - (*last - 1);
   else
      *next = (pub + 1) % 3;
   *last = pub + 1;
}

/* The reader's side: holds the newest slot, if one was published since
 * the last take; true when it took one */
static bool video_window_slot_take(retro_atomic_int_t *published,
      unsigned *held)
{
   int taken;
   if (!retro_atomic_load_acquire_int(published))
      return false;
   if (!(taken = retro_atomic_exchange_int(published, 0)))
      return false;
   *held = (unsigned)taken;
   return true;
}

video_window_display_t *video_driver_lend_window_displays(void)
{
   video_window_displays_t *box = &video_driver_st.window_displays;
   return box->slot[box->next];
}

const video_window_display_t *video_driver_published_window_displays(
      unsigned *count)
{
   video_window_displays_t *box = &video_driver_st.window_displays;
   *count = box->last ? box->count[box->last - 1] : 0;
   return box->last ? box->slot[box->last - 1] : NULL;
}

#ifdef HAVE_THREADS
/* Desktop backends may number by enumeration order, so an id alone
 * need not identify a monitor. Changes to HDR or the main window's
 * position do not change which output an ordinal names. */
static bool video_window_ordinals_same(const video_window_displays_t *box,
      unsigned pub, unsigned last)
{
   unsigned i;
   if (     box->count[pub] != box->count[last]
         || box->pending[pub] != box->pending[last])
      return false;
   for (i = 0; i < box->count[pub]; i++)
   {
      const video_window_display_t *a = &box->slot[pub][i];
      const video_window_display_t *b = &box->slot[last][i];
      if (     a->ordinal != b->ordinal
            || a->id != b->id
            || a->monitor != b->monitor
            || (!a->name[0] && (a->monitor || (!a->id && !a->is_default)))
            || strncmp(a->name, b->name, sizeof(a->name)))
         return false;
   }
   return true;
}
#endif

void video_driver_publish_lent_window_displays(unsigned count,
      bool pending)
{
   video_window_displays_t *box = &video_driver_st.window_displays;
   unsigned pub                 = box->next;
   box->count[pub]   = count < VIDEO_WINDOW_DISPLAYS_MAX
      ? count : VIDEO_WINDOW_DISPLAYS_MAX;
   box->pending[pub] = pending;
#ifdef HAVE_THREADS
   {
      int gen = retro_atomic_load_relaxed_int(&box->latest_ordinal_gen);
      if (!box->last || !video_window_ordinals_same(box, pub, box->last - 1))
      {
         gen = gen == INT_MAX ? 1 : gen + 1;
         /* Invalidate the old targets before the app takes the list. */
         retro_atomic_store_release_int(&box->latest_ordinal_gen, gen);
      }
      box->ordinal_gen[pub] = gen;
   }
#endif
   video_window_slot_publish(&box->published, &box->next, &box->last);
}

static void video_driver_publish_window_displays_as(
      const video_window_display_t *displays, unsigned count, bool pending)
{
   if (!displays)
      count = 0;
   else if (count > VIDEO_WINDOW_DISPLAYS_MAX)
      count = VIDEO_WINDOW_DISPLAYS_MAX;
   if (count)
      memcpy(video_driver_lend_window_displays(), displays,
            count * sizeof(*displays));
   video_driver_publish_lent_window_displays(count, pending);
}

void video_driver_publish_window_displays(
      const video_window_display_t *displays, unsigned count)
{
   video_driver_publish_window_displays_as(displays, count, false);
}

void video_driver_publish_window_displays_pending(
      const video_window_display_t *displays, unsigned count)
{
   video_driver_publish_window_displays_as(displays, count, true);
}

#ifdef ANDROID
/* App thread, for each list taken: the list, when it differs from the
 * one the log last showed, and each display newly refusing */
static VIDEO_NOINLINE void video_driver_windows_log_list(
      video_driver_state_t *video_st,
      const video_window_display_t *list, unsigned count)
{
   static const char *const untyped[] =
   {
      "type unknown, unknown connection",
      "type unknown, built-in connection",
      "type unknown, direct connection",
      "type unknown, transitive connection"
   };
   unsigned i, j;
   char key[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
   char size[24];
   unsigned refused = 0;
   uint32_t h       = 2166136261u;
   h = (h ^ count) * 16777619u;
   for (i = 0; i < count; i++)
   {
      const video_window_display_t *d = &list[i];
      unsigned f[4];
      f[0] = (unsigned)d->id;
      f[1] = d->connection;
      f[2] = d->type
         | ((unsigned)d->valid      <<  8)
         | ((unsigned)d->on         <<  9)
         | ((unsigned)d->is_private << 10)
         | ((unsigned)d->physical   << 11)
         | ((unsigned)d->is_default << 12);
      f[3] = d->dims;
      for (j = 0; j < 4; j++)
         h = (h ^ f[j]) * 16777619u;
      /* Above any byte, so it ends each string */
      for (j = 0; j < sizeof(d->name) && d->name[j]; j++)
         h = (h ^ (unsigned char)d->name[j]) * 16777619u;
      h = (h ^ 0x100u) * 16777619u;
      for (j = 0; j < sizeof(d->model) && d->model[j]; j++)
         h = (h ^ (unsigned char)d->model[j]) * 16777619u;
      h = (h ^ 0x100u) * 16777619u;
      /* The default display was never tried. */
      if (d->refused && !d->is_default)
         refused |= VIDEO_WINDOWS_ORDINAL_BIT(d->ordinal);
   }
   if (!h)
      h = 1;
   if (h != video_st->windows_list_logged)
   {
      video_st->windows_list_logged = h;
      RARCH_LOG("[Video] Displays: %u.\n", count);
      for (i = 0; i < count; i++)
      {
         const video_window_display_t *d = &list[i];
         video_windows_display_key(list, i, key, sizeof(key));
         if (d->dims)
            snprintf(size, sizeof(size), "%ux%u",
                  VIDEO_SCALE_W(d->dims), VIDEO_SCALE_H(d->dims));
         else
            strlcpy(size, "size unknown", sizeof(size));
         RARCH_LOG("[Video] Display %u \"%s\": id %d, %s, %s,%s %s%s%s%s%s%s%s.\n",
               d->ordinal, key, d->id,
                 d->type == VIDEO_WINDOW_TYPE_INTERNAL ? "internal"
               : d->type == VIDEO_WINDOW_TYPE_EXTERNAL ? "external"
               : untyped[d->connection < ARRAY_SIZE(untyped)
                  ? d->connection : 0],
               size,
               d->is_default ? " default"  : "",
               d->on         ? "on"        : "off",
               d->valid      ? " valid"    : "",
               d->is_private ? " private"  : "",
               d->physical   ? " physical" : "",
               d->model[0]   ? ", model \"" : "",
               d->model,
               d->model[0]   ? "\""         : "");
      }
   }
   for (i = 0; i < count; i++)
      if (     (refused & VIDEO_WINDOWS_ORDINAL_BIT(list[i].ordinal))
            && !(video_st->windows_refused_logged
               & VIDEO_WINDOWS_ORDINAL_BIT(list[i].ordinal)))
      {
         video_windows_display_key(list, i, key, sizeof(key));
         RARCH_LOG("[Video] Display \"%s\" refused a Presentation.\n",
               key);
      }
   video_st->windows_refused_logged = refused;
}
#endif

/* App thread: the list taken last, or NULL with *count 0 */
static const video_window_display_t *video_driver_held_window_displays(
      const video_driver_state_t *video_st, unsigned *count)
{
   const video_window_displays_t *box = &video_st->window_displays;
   *count = box->held ? box->count[box->held - 1] : 0;
   return *count ? box->slot[box->held - 1] : NULL;
}

/* App thread: the newest list, or NULL with *count 0. Taking a new one
 * gives the failed screens another try. */
static const video_window_display_t *video_driver_take_window_displays(
      video_driver_state_t *video_st, unsigned *count)
{
   const video_window_display_t *list;
   video_window_displays_t *box = &video_st->window_displays;
   bool taken = video_window_slot_take(&box->published, &box->held);
   if (taken)
   {
      video_hdr_poll.displays++;
      video_driver_retry_windows();
   }
   list = video_driver_held_window_displays(video_st, count);
#ifdef ANDROID
   /* Placement's lists, not a desktop's monitors */
   if (taken && list && !list[0].monitor)
      video_driver_windows_log_list(video_st, list, *count);
#endif
   return list;
}

/* App thread: the held list is provisional; its main display is a guess. */
static bool video_driver_window_displays_pending(
      const video_driver_state_t *video_st)
{
   const video_window_displays_t *box = &video_st->window_displays;
   return box->held && box->pending[box->held - 1];
}

const video_window_display_t *video_driver_borrow_window_displays(
      unsigned *count)
{
   return video_driver_take_window_displays(&video_driver_st, count);
}

unsigned video_driver_window_displays_taken(void)
{
   return video_hdr_poll.displays;
}

bool video_driver_window_displays_wanted(void)
{
   return retro_atomic_load_acquire_int(
         &video_driver_st.window_displays_wanted) != 0;
}

/* windows_ui_display for a desktop screen window's UI: past any
 * display ordinal */
#define VIDEO_WINDOWS_UI_WINDOW_KEY(w) (0x100u + (w))

void video_driver_attach_windows(unsigned screens, unsigned retry)
{
   retro_atomic_int_t *word = &video_driver_st.windows_failed;
   int tag = VIDEO_WINDOWS_FAILED_TAG(retry);
   int was;
   if (!(screens &= 0xffu))
      return;
   /* A rejected or retained old frame cannot replace current feedback. */
   do
   {
      was = retro_atomic_load_acquire_int(word);
      if ((was & ~0xff) != tag)
         return;
   } while (!retro_atomic_cas_int(word, was, was | (int)screens));
}

void video_driver_close_windows(const video_windows_frame_t *frame,
      unsigned screens)
{
   unsigned i;
   if (retro_atomic_load_acquire_int(&video_driver_st.windows_close_restore)
         != (int)(frame->restore & INT_MAX))
      return;
   /* Only the current edit can post. A close already pending for it
    * needs no second report. */
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      if (screens & (1u << i))
      {
         unsigned edit = frame->screen_edits
            ? frame->screen_edit[i] : frame->settings[i].edit;
         int tag       = VIDEO_WINDOWS_CLOSE_TAG(edit);
         retro_atomic_cas_int(&video_driver_st.windows_close_edit[i],
               tag, tag | 1);
      }
}

void video_driver_close_held_windows(const video_windows_held_t *held,
      unsigned screens)
{
   unsigned i;
   if (retro_atomic_load_acquire_int(&video_driver_st.windows_close_restore)
         != (int)(held->restore & INT_MAX))
      return;
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
      if (screens & (1u << i))
      {
         int tag = VIDEO_WINDOWS_CLOSE_TAG(held->closed_screen_edit[i]);
         retro_atomic_cas_int(&video_driver_st.windows_close_edit[i],
               tag, tag | 1);
      }
}

void video_driver_publish_window_layout(unsigned window,
      unsigned generation, unsigned display,
      const video_views_layout_t *layout,
      const video_views_map_t *core_map, unsigned core_dims,
      unsigned window_dims)
{
   video_window_layouts_t *box;
   video_window_layout_t *slot;
   if (!window || window >= RETRO_VIDEO_VIEWS_MAX)
      return;
   box  = &video_driver_st.window_layouts[window - 1];
   slot = &box->slot[box->next];
   if (layout && core_map)
   {
      if (layout != &slot->layout)
      {
         video_views_layout_copy(&slot->layout, layout);
         slot->key_valid = false;
      }
      /* Taken already when it was lent laid out */
      if (core_map != slot->core_lent)
      {
         slot->core_map   = *core_map;
         slot->core_valid = false;
      }
      slot->core_dims   = core_dims;
      slot->window_dims = window_dims;
      slot->display     = display;
      slot->serial      = video_driver_st.windows_drawn;
      slot->generation  = generation;
   }
   else
      slot->generation  = 0;
   slot->core_lent      = NULL;
   slot->bounds         = box->bounds;
   slot->focused        = slot->generation
      && slot->generation == box->focus;
   video_window_slot_publish(&box->published, &box->next, &box->last);
}

video_views_layout_t *video_driver_lend_window_layout(unsigned window)
{
   video_window_layout_t *slot;
   if (!window || window >= RETRO_VIDEO_VIEWS_MAX)
      return NULL;
   slot            = &video_driver_st.window_layouts[window - 1].slot[
      video_driver_st.window_layouts[window - 1].next];
   /* The caller writes it as it likes */
   slot->key_valid = false;
   slot->core_lent = NULL;
   return &slot->layout;
}

static bool video_window_layout_key_same(const video_window_layout_key_t *a,
      const video_window_layout_key_t *b)
{
   return     a->single_aspect  == b->single_aspect
           && a->ratio          == b->ratio
           && a->gap            == b->gap
           && a->small_position == b->small_position
           && a->small_size     == b->small_size
           && a->core_gen       == b->core_gen
           && a->screens        == b->screens
           && a->dims           == b->dims
           && a->stereo_mode    == b->stereo_mode
           && a->screen_layout  == b->screen_layout
           && a->rotation        == b->rotation
           && a->core_rotation   == b->core_rotation
           && a->layout_rotation == b->layout_rotation
           && a->stretch        == b->stretch
           && a->swap_eyes      == b->swap_eyes
           && a->scale_integer  == b->scale_integer;
}

static void video_driver_views_layout(
      const video_views_layout_settings_t *settings,
      const video_views_map_t *map, unsigned dims, unsigned stereo_mode,
      bool custom_vp, unsigned exclude, video_views_layout_t *out);

/* With the same core generation, a redraw can restrict caps or move a
 * retained layer's rect. Absent layers still count in stack.bounds. */
static bool video_window_core_restriction_same(const video_views_map_t *a,
      const video_views_map_t *b)
{
   unsigned i;
   if (     a->stack.caps   != b->stack.caps
         || a->stack.bounds != b->stack.bounds
         || a->stack.count  != b->stack.count
         || a->left_out     != b->left_out
         || a->blank        != b->blank
         || a->layer        != b->layer
         || a->upright      != b->upright)
      return false;
   for (i = 0; i < a->stack.count; i++)
   {
      unsigned s = a->stack.order[i];
      const video_views_layer_t *la, *lb;
      if (s != b->stack.order[i] || s >= RETRO_VIDEO_VIEWS_MAX)
         return false;
      la = &a->stack.layers[s];
      lb = &b->stack.layers[s];
      if (     la->root    != lb->root
            || la->blend   != lb->blend
            || la->opacity != lb->opacity
            || la->x       != lb->x
            || la->y       != lb->y
            || la->width   != lb->width
            || la->height  != lb->height)
         return false;
   }
   return true;
}

/* @settings for a window of @frame: one placed on a display has that
 * display's layout, put in @own */
static const video_views_layout_settings_t *video_driver_window_layout_settings(
      const video_windows_frame_t *frame,
      const video_views_layout_settings_t *settings,
      video_views_layout_settings_t *own)
{
   if (!frame->display)
   {
      if (!settings->layout_rotation)
         return settings;
      *own                 = *settings;
      own->layout_rotation = 0;
      return own;
   }
   *own = *settings;
   video_driver_layout_params(&frame->layout, own);
   return own;
}

video_views_layout_t *video_driver_window_layout_lent_caps(
      const video_windows_frame_t *frame,
      const video_views_layout_settings_t *settings, unsigned window,
      unsigned screens, unsigned dims, unsigned caps)
{
   video_views_layout_settings_t own;
   bool core_changed;
   bool restricted;
   unsigned effective_caps;
   video_window_layout_key_t key;
   video_window_layout_t *slot;
   if (!window || window >= RETRO_VIDEO_VIEWS_MAX)
      return NULL;
   slot               = &video_driver_st.window_layouts[window - 1].slot[
      video_driver_st.window_layouts[window - 1].next];
   settings           = video_driver_window_layout_settings(frame,
         settings, &own);
   key.single_aspect  = settings->single_aspect;
   key.ratio          = settings->ratio;
   key.gap            = settings->gap;
   key.small_position = settings->small_position;
   key.small_size     = settings->small_size;
   key.core_gen       = frame->core_gen;
   key.screens        = screens;
   key.dims           = dims;
   key.stereo_mode    = settings->stereo_mode;
   key.screen_layout  = settings->screen_layout;
   key.rotation        = settings->rotation;
   key.core_rotation   = settings->core_rotation;
   key.layout_rotation = settings->layout_rotation;
   key.stretch        = settings->stretch;
   key.swap_eyes      = settings->swap_eyes;
   key.scale_integer  = settings->scale_integer;
   effective_caps     = frame->core.stack.caps & caps;
   restricted         = effective_caps != frame->core.stack.caps;
   if (restricted)
   {
      slot->core_map = frame->core;
      video_views_stack_restrict(&slot->core_map, effective_caps,
            settings->core_rotation != 0);
      video_driver_views_layout(settings, &slot->core_map, dims,
            settings->stereo_mode, false, ~screens, &slot->layout);
      slot->core_gen   = frame->core_gen;
      slot->core_valid = false;
      slot->key_valid  = false;
      slot->core_lent  = &frame->core;
      return &slot->layout;
   }
   core_changed = !slot->core_valid || slot->core_gen != frame->core_gen
      || !video_window_core_restriction_same(&slot->core_map, &frame->core);
   if (core_changed || !slot->key_valid
         || !video_window_layout_key_same(&slot->key, &key))
   {
      video_driver_views_layout(settings, &frame->core, dims,
            settings->stereo_mode, false, ~screens, &slot->layout);
      slot->key       = key;
      slot->key_valid = true;
   }
   if (core_changed)
   {
      slot->core_map   = frame->core;
      slot->core_gen   = frame->core_gen;
      slot->core_valid = true;
   }
   else
   {
      slot->core_map.no_input   = frame->core.no_input;
      slot->core_map.image_argb = frame->core.image_argb;
      slot->core_map.nearest    = frame->core.nearest;
      memcpy(slot->core_map.image_tex, frame->core.image_tex,
            sizeof(slot->core_map.image_tex));
      memcpy(slot->core_map.image_gen, frame->core.image_gen,
            sizeof(slot->core_map.image_gen));
   }
   slot->core_lent = &frame->core;
   return &slot->layout;
}

video_views_layout_t *video_driver_window_layout_lent(
      const video_windows_frame_t *frame,
      const video_views_layout_settings_t *settings, unsigned window,
      unsigned screens, unsigned dims)
{
   return video_driver_window_layout_lent_caps(frame, settings, window,
         screens, dims, frame->core.stack.caps);
}

video_views_layout_t *video_driver_window_layout_blank(unsigned window,
      unsigned dims)
{
   video_views_layout_t *layout = video_driver_lend_window_layout(window);
   if (layout)
   {
      video_views_layout_clear(layout);
      layout->canvas_dims = dims;
   }
   return layout;
}

const video_window_layout_t *video_driver_published_window_layout(
      unsigned window)
{
   video_window_layouts_t *box;
   const video_window_layout_t *slot;
   if (!window || window >= RETRO_VIDEO_VIEWS_MAX)
      return NULL;
   box = &video_driver_st.window_layouts[window - 1];
   if (!box->last)
      return NULL;
   slot = &box->slot[box->last - 1];
   return slot->generation ? slot : NULL;
}

/* The publisher's bounds and focus with the last layout, so input keeps
 * mapping it */
static void video_window_layout_republish(video_window_layouts_t *box)
{
   video_window_layout_t *slot = &box->slot[box->next];
   if (box->last)
      *slot = box->slot[box->last - 1];
   else
      slot->generation = 0;
   slot->bounds  = box->bounds;
   slot->focused = slot->generation && slot->generation == box->focus;
   video_window_slot_publish(&box->published, &box->next, &box->last);
}

void video_driver_publish_window_bounds(unsigned window, unsigned screens,
      unsigned edit, unsigned pos, unsigned dims, bool moved)
{
   video_window_layouts_t *box;
   if (!window || window >= RETRO_VIDEO_VIEWS_MAX || !dims || !screens)
      return;
   box                 = &video_driver_st.window_layouts[window - 1];
   box->bounds.screens = screens;
   box->bounds.edit    = edit;
   box->bounds.dims    = dims;
   box->bounds.sizes++;
   if (moved)
   {
      box->bounds.pos      = pos;
      box->bounds.pos_edit = edit;
      box->bounds.moves++;
   }
   video_window_layout_republish(box);
}

void video_driver_publish_window_focus(unsigned window,
      unsigned generation, bool focused)
{
   video_window_layouts_t *box;
   if (!window || window >= RETRO_VIDEO_VIEWS_MAX)
      return;
   box = &video_driver_st.window_layouts[window - 1];
   if (focused)
      box->focus = generation;
   else if (box->focus == generation)
      box->focus = 0;
   /* At once: a window that loses it as it hides draws no more */
   video_window_layout_republish(box);
}

/* Once the driver has gone, with no publisher left: no window has a
 * layout, and the bounds its last frames left are in settings */
static void video_driver_window_layouts_clear(video_driver_state_t *video_st)
{
   unsigned i;
   video_driver_take_window_bounds();
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX - 1; i++)
   {
      video_window_layouts_t *box = &video_st->window_layouts[i];
      retro_atomic_store_release_int(&box->published, 0);
      box->next         = 0;
      box->last         = 0;
      box->held         = 0;
      box->bounds_moves = 0;
      box->bounds_sizes = 0;
      memset(&box->bounds, 0, sizeof(box->bounds));
   }
}

/* @p in @client pixels to @drawn ones */
static int video_window_point_scale(int p, unsigned drawn, unsigned client)
{
   if (!client || drawn == client)
      return p;
   return (int)floor((double)p * drawn / client);
}

/* Main thread: screen window @window's last published layout, NULL
 * unless it is of @generation */
static const video_window_layout_t *video_window_layout_of(
      unsigned window, unsigned generation)
{
   video_window_layouts_t *box;
   const video_window_layout_t *slot;
   if (!window || window >= RETRO_VIDEO_VIEWS_MAX)
      return NULL;
   box = &video_driver_st.window_layouts[window - 1];
   video_window_slot_take(&box->published, &box->held);
   if (!box->held)
      return NULL;
   slot = &box->slot[box->held - 1];
   if (!slot->generation || slot->generation != generation)
      return NULL;
   return slot;
}

bool video_driver_window_live(unsigned window, unsigned generation)
{
   return video_window_layout_of(window, generation) != NULL;
}

bool video_driver_window_overlay_point(unsigned window,
      unsigned generation, int x, int y, uint32_t *result)
{
   const video_window_layout_t *slot;
   int w, h;
   if (     !window
         || window != video_driver_st.windows_ui[VIDEO_WINDOW_UI_OVERLAY].window
         || !video_driver_overlay_on_touch_screen()
         || !(slot = video_window_layout_of(window, generation)))
      return false;
   w = (int)VIDEO_SCALE_W(slot->window_dims);
   h = (int)VIDEO_SCALE_H(slot->window_dims);
   if (w < 2 || h < 2)
      return false;
   if (x < 0 || y < 0 || x >= w || y >= h)
      *result = VIDEO_POS_PACK(-0x8000, -0x8000);
   else
      *result = VIDEO_POS_PACK(x * 0xfffe / (w - 1) - 0x7fff,
            y * 0xfffe / (h - 1) - 0x7fff);
   return true;
}

bool video_driver_translate_window_point(unsigned window,
      unsigned generation, int x, int y, bool report_oob,
      uint32_t *result)
{
   const video_window_layout_t *slot;
   unsigned drawn;
   if (!window)
   {
      struct video_viewport vp;
      uint32_t screen_pos;
      return video_driver_get_viewport_info(&vp)
         && video_driver_translate_coord_viewport(&vp, x, y,
               result, &screen_pos, report_oob);
   }
   if (!(slot = video_window_layout_of(window, generation)))
      return false;
   /* The window as drawn: the canvas, unless that is offscreen */
   drawn = slot->layout.offscreen
      ? slot->layout.ui_dims : slot->layout.canvas_dims;
   x = video_window_point_scale(x, VIDEO_SCALE_W(drawn),
         VIDEO_SCALE_W(slot->window_dims));
   y = video_window_point_scale(y, VIDEO_SCALE_H(drawn),
         VIDEO_SCALE_H(slot->window_dims));
   return video_views_map_point(&slot->layout, &slot->core_map,
         slot->core_dims, x, y, report_oob, result);
}

/* Main thread: window @window's last published layout, NULL while it
 * has none or has not drawn since the snapshots last asked for it
 * differently */
static const video_window_layout_t *video_driver_window_drawn(
      unsigned window)
{
   video_window_layouts_t *box;
   const video_window_layout_t *slot;
   if (!window || window >= RETRO_VIDEO_VIEWS_MAX)
      return NULL;
   box = &video_driver_st.window_layouts[window - 1];
   video_window_slot_take(&box->published, &box->held);
   if (!box->held)
      return NULL;
   slot = &box->slot[box->held - 1];
   /* Drawn before the snapshot that last asked for the window
    * differently: under the threaded wrapper, a window that may be
    * going. Wrap-safe: from 'from' up to the newest snapshot. */
   if (     !slot->generation
         || slot->serial - box->from
            > video_driver_st.windows.serial - box->from)
      return NULL;
   return slot;
}

unsigned video_driver_window_shown(unsigned window, unsigned *dims)
{
   const video_window_layout_t *slot = video_driver_window_drawn(window);
   if (dims)
      *dims = slot ? slot->window_dims : 0;
   return slot ? slot->display : 0;
}

bool video_driver_window_fullscreen_toggle(void)
{
   unsigned w;
   video_driver_state_t *video_st = &video_driver_st;
   /* A Presentation has no windowed mode. In the background (a pad
    * hotkey) none of ours has the focus, whatever was last published:
    * the unfocused sleep draws no frame to publish a loss. */
   if (video_st->windows.display || !video_driver_has_focus())
      return false;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
   {
      unsigned s;
      video_screen_values_t now;
      const video_window_layout_t *slot;
      unsigned screens = video_st->windows.window_places[w]
         & ~video_st->windows.core.over;
      if (     !screens
            || !(video_st->windows_wanted & (1u << w))
            || !(slot = video_driver_window_drawn(w))
            || !slot->focused)
         continue;
      /* The first of the screens whose window it is */
      for (s = 0; s < RETRO_VIDEO_VIEWS_MAX; s++)
         if (screens & (1u << s))
            break;
      video_driver_screen_get(s, &now);
      now.window_fullscreen = !now.window_fullscreen;
      video_driver_screen_set(s,
            VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_FULLSCREEN), &now);
      video_driver_edit_window(s);
      /* As for the main window: the key may still be down when the
       * focus comes back */
      input_driver_hold_over_window_change();
      return true;
   }
   return false;
}
#endif

/**
 * video_driver_shader_deferred_tick:
 *
 * Called once per runloop iteration. If a deferred shader
 * load is in progress, compiles one pass per frame and
 * handles completion or failure.
 **/
#ifdef HAVE_SLANG
/* The passes of a deferred load compiled ahead on the task threads,
 * while the chain's thread builds them one at a time.  Up to
 * SHADER_PRECOMPILE_TASKS parallel tasks each take the next pass not
 * yet taken, read and compile it (slang_compile_pass_detached) and
 * publish its stages in that pass's slot; the chain's thread lists them
 * in the blob table (slang_blob_offer) before its step, so the step's
 * own compile of the pass takes them and does no work.  A step is held
 * back while its pass is still with a worker, and woken when it lands.
 * The tasks and the load each hold a reference; the slots a chain never
 * took are released by the last, unlisted, so on any thread. */
#define SHADER_PRECOMPILE_TASKS 4

enum shader_precompile_state
{
   SHADER_PRECOMPILE_PENDING = 0,
   SHADER_PRECOMPILE_READY,
   SHADER_PRECOMPILE_FAILED
};

struct shader_precompile_pass
{
   struct slang_blob   *vs;
   struct slang_blob   *fs;
   retro_atomic_int_t   state;
   char                 key[33];
   bool                 taken;
};

struct shader_precompile
{
   struct shader_precompile_pass *pass;
   char                         **path;
   void                          *include_cache;  /* the tasks' and the steps' */
   struct slang_text_target       text;           /* with has_text: the driver's */
   bool                           has_text;
   unsigned                       n;
   retro_atomic_int_t             next;    /* the next pass to take */
   retro_atomic_int_t             refs;
   retro_atomic_int_t             live;    /* tasks not yet through */
   retro_atomic_int_t             stop;    /* the load ended */
   retro_atomic_int_t             waker;   /* the stepper's ident, or -1 */
};

static void shader_precompile_unref(struct shader_precompile *p)
{
   unsigned i;
   if (!p || retro_atomic_fetch_add_int(&p->refs, -1) != 1)
      return;
   for (i = 0; i < p->n; i++)
   {
      slang_blob_unref(p->pass[i].vs);
      slang_blob_unref(p->pass[i].fs);
      free(p->path[i]);
   }
   free(p->pass);
   free(p->path);
   glslang_include_cache_free(p->include_cache);
   free(p);
   slang_arena_pool_drop();
}

static void shader_precompile_handler(retro_task_t *task)
{
   struct shader_precompile *p = (struct shader_precompile*)task->state;
   struct shader_precompile_pass *slot;
   glslang_output output;
   unsigned i, j;
   int waker;

   if (     retro_atomic_load_acquire_int(&p->stop)
         || (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
         || (i = (unsigned)retro_atomic_fetch_add_int(&p->next, 1)) >= p->n)
   {
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
      return;
   }

   /* one pass per call, so the queue's other work gets its turn */
   slot = &p->pass[i];
   for (j = 0; j < i; j++)
      if (!strcmp(p->path[j], p->path[i]))
         break;
   if (j < i)
      /* an earlier pass names the same file: its stages are listed by
       * the time this pass's step runs, and the step takes them */
      retro_atomic_store_release_int(&slot->state, SHADER_PRECOMPILE_FAILED);
   else if (slang_compile_pass_detached(p->path[i], &output,
            slot->key, p->include_cache, p->has_text ? &p->text : NULL))
   {
      slot->vs = slang_blob_ref(output.vertex_blob);
      slot->fs = slang_blob_ref(output.fragment_blob);
      glslang_output_free(&output);
      retro_atomic_store_release_int(&slot->state, SHADER_PRECOMPILE_READY);
   }
   else
      retro_atomic_store_release_int(&slot->state, SHADER_PRECOMPILE_FAILED);

   /* a stepper parked on this pass goes on now */
   if ((waker = retro_atomic_load_acquire_int(&p->waker)) >= 0)
      task_queue_wake((uint32_t)waker);
}

static void shader_precompile_cleanup(retro_task_t *task)
{
   struct shader_precompile *p = (struct shader_precompile*)task->state;
   int waker;
   retro_atomic_fetch_add_int(&p->live, -1);
   /* the last pass may have been left to the stepper by this exit */
   if ((waker = retro_atomic_load_acquire_int(&p->waker)) >= 0)
      task_queue_wake((uint32_t)waker);
   shader_precompile_unref(p);
}

/* Starts the tasks for @shader's passes, reading only their paths;
 * NULL when the work stays with the chain's thread (no task thread, or
 * nothing to read).  @text, unless NULL, is printed with each pass, and
 * @files, unless NULL, has what was already read of them. */
static struct shader_precompile *shader_precompile_start(
      const struct video_shader *shader, const struct slang_text_target *text,
      void *files)
{
   struct shader_precompile *p = NULL;
   retro_task_t *task;
   unsigned i, tasks, pushed;

   if (     !task_queue_is_threaded()
         || !shader->passes
         || !(p = (struct shader_precompile*)calloc(1, sizeof(*p))))
      return NULL;
   /* the load's compiles reuse arenas until the last reference goes */
   slang_arena_pool_hold();
   p->pass = (struct shader_precompile_pass*)calloc(shader->passes,
         sizeof(*p->pass));
   p->path = (char**)calloc(shader->passes, sizeof(*p->path));
   if (!p->pass || !p->path)
      goto fail;
   p->include_cache = files ? glslang_include_cache_ref(files)
      : glslang_include_cache_new();
   if (text)
   {
      p->text     = *text;
      p->has_text = true;
   }
   for (i = 0; i < shader->passes; i++)
   {
      if (!(p->path[i] = strdup(shader->pass[i].source.path)))
         goto fail;
      p->n++;
   }
   tasks = p->n < SHADER_PRECOMPILE_TASKS
      ? p->n : SHADER_PRECOMPILE_TASKS;
   retro_atomic_int_init(&p->next, 0);
   retro_atomic_int_init(&p->refs, (int)tasks + 1);
   retro_atomic_int_init(&p->live, (int)tasks);
   retro_atomic_int_init(&p->stop, 0);
   retro_atomic_int_init(&p->waker, -1);
   for (i = 0; i < p->n; i++)
      retro_atomic_int_init(&p->pass[i].state, SHADER_PRECOMPILE_PENDING);

   for (pushed = 0; pushed < tasks; pushed++)
   {
      if (!(task = task_init()))
         break;
      task->handler = shader_precompile_handler;
      task->cleanup = shader_precompile_cleanup;
      task->state   = p;
      task->flags  |= RETRO_TASK_FLG_MUTE | RETRO_TASK_FLG_PARALLEL;
      if (!task_queue_push(task))
      {
         /* A refused task is still the caller's: the queue neither runs
          * nor frees it, so its cleanup never drops the task's
          * reference. */
         free(task);
         break;
      }
   }
   /* the references and the count of the tasks that never went */
   for (i = pushed; i < tasks; i++)
   {
      retro_atomic_fetch_add_int(&p->live, -1);
      shader_precompile_unref(p);
   }
   if (!pushed)
   {
      shader_precompile_unref(p);
      p = NULL;
   }
   return p;

fail:
   retro_atomic_int_init(&p->refs, 1);
   shader_precompile_unref(p);
   return NULL;
}

/* The load's side letting go, of its files too: the task finishes on
 * its next call. */
static void shader_precompile_stop(shader_load_deferred_t *d)
{
   struct shader_precompile *p = (struct shader_precompile*)d->precompile;
   glslang_include_cache_free(d->include_cache);
   d->include_cache = NULL;
   if (!p)
      return;
   retro_atomic_store_release_int(&p->stop, 1);
   shader_precompile_unref(p);
   d->precompile    = NULL;
}

/* @p compiles ahead of @d's steps. */
static void shader_precompile_attach(shader_load_deferred_t *d,
      struct shader_precompile *p)
{
   d->precompile    = p;
   if (p && !d->include_cache)
      d->include_cache = glslang_include_cache_ref(p->include_cache);
}

/* Whether the step for @d's next pass should wait for the worker. */
static bool shader_precompile_pending(const shader_load_deferred_t *d)
{
   struct shader_precompile *p = (struct shader_precompile*)d->precompile;
   if (!p || d->current_pass >= p->n)
      return false;
   if (retro_atomic_load_acquire_int(&p->pass[d->current_pass].state)
         != SHADER_PRECOMPILE_PENDING)
      return false;
   /* tasks that are all through left the pass to the chain's thread */
   return retro_atomic_load_acquire_int(&p->live) > 0;
}

/* Task @ident is woken by the passes that land, none with -1 */
static void shader_precompile_wakes(shader_load_deferred_t *d, int ident)
{
   struct shader_precompile *p = (struct shader_precompile*)d->precompile;
   if (p)
      retro_atomic_store_release_int(&p->waker, ident);
}
#elif defined(HAVE_GLSL)
/* GLSL's text is the driver's to compile: nothing goes ahead of a step */
#define shader_precompile_attach(d, p)     ((void)(d))
#define shader_precompile_stop(d)          ((void)(d))
#define shader_precompile_pending(d)       ((void)(d), false)
#define shader_precompile_wakes(d, ident)  ((void)(d), (void)(ident))
#define slang_blob_table_claim()           ((void)0)
#define slang_blob_table_release()         ((void)0)
#define slang_blob_offers_release()        ((void)0)
#endif

#if defined(HAVE_SLANG) || defined(HAVE_GLSL)
#define SHADER_LOAD_STEPPER
/* The whole step on the task thread, for a driver whose step may run
 * on any thread (shader_load_deferred_t.step_any_thread: the chain it
 * builds is not on screen until the step that finalizes it, and the
 * objects a pass needs are made at device level).  One pass per
 * handler call; the task claims the blob table for the load, marks the
 * load busy around each step so the main thread's tick waits, and
 * leaves the finalizing step - the swap - to the chain's own thread.
 * The task and the load each hold a reference. */
struct shader_stepper
{
   bool                     (*step)(void *data, shader_load_deferred_t *d);
   void                      *data;
   shader_load_deferred_t    *d;
   retro_atomic_int_t         refs;
   retro_atomic_int_t         done;
   retro_atomic_int_t         stop;
   retro_atomic_int_t         hold;     /* enum shader_stepper_hold */
   bool                       claimed;
};

/* Who may touch the load and the blob table: the task while it is in its
 * handler, and nobody but the load's side for good once that let go of
 * the task between two calls, wherever it is queued */
enum shader_stepper_hold
{
   SHADER_STEPPER_IDLE = 0,
   SHADER_STEPPER_STEPS,
   SHADER_STEPPER_LET_GO
};

static void shader_stepper_unref(struct shader_stepper *st)
{
   if (st && retro_atomic_fetch_add_int(&st->refs, -1) == 1)
      free(st);
}

/* The task told to end, and let go of at once unless it is in a step:
 * it may be behind compiles that take seconds. True if it was. */
static bool shader_stepper_let_go(struct shader_stepper *st)
{
   retro_atomic_store_release_int(&st->stop, 1);
   if (!retro_atomic_cas_int(&st->hold, SHADER_STEPPER_IDLE,
            SHADER_STEPPER_LET_GO))
      return false;
   if (st->claimed)
      slang_blob_table_release();
   st->claimed = false;
   retro_atomic_store_release_int(&st->done, 1);
   return true;
}

static void shader_stepper_handle(retro_task_t *task)
{
   struct shader_stepper *st = (struct shader_stepper*)task->state;
   shader_load_deferred_t *d = st->d;

   if (     retro_atomic_load_acquire_int(&st->stop)
         || (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
         || d->current_pass >= d->total_passes)
   {
      if (st->claimed)
         slang_blob_table_release();
      st->claimed = false;
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
      return;
   }
   /* the table follows the task: a parallel task's next call may be on
    * another worker, and its calls never overlap */
   slang_blob_table_claim();
   st->claimed = true;
   /* the passes the compile tasks finished, listed for this step; one
    * still being compiled parks the stepper until it lands */
   video_driver_shader_deferred_take(d, false);
   if (shader_precompile_pending(d))
   {
      task_queue_park(task, 100000);
      return;
   }
   retro_atomic_store_release_int(&d->busy, 1);
   if (!st->step(st->data, d))
   {
      /* the pass failed: the step left FAILED, nothing more to do */
      slang_blob_table_release();
      st->claimed = false;
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
   }
   retro_atomic_store_release_int(&d->busy, 0);
}

static void shader_stepper_handler(retro_task_t *task)
{
   struct shader_stepper *st = (struct shader_stepper*)task->state;
   if (!retro_atomic_cas_int(&st->hold, SHADER_STEPPER_IDLE,
            SHADER_STEPPER_STEPS))
   {
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
      return;
   }
   shader_stepper_handle(task);
   retro_atomic_store_release_int(&st->hold, SHADER_STEPPER_IDLE);
}

static void shader_stepper_cleanup(retro_task_t *task)
{
   struct shader_stepper *st = (struct shader_stepper*)task->state;
   retro_atomic_store_release_int(&st->done, 1);
   shader_stepper_unref(st);
}

static struct shader_stepper *shader_stepper_start(shader_load_deferred_t *d)
{
   video_driver_state_t *video_st = &video_driver_st;
   struct shader_stepper *st;
   retro_task_t *task;
   bool (*step)(void *data, shader_load_deferred_t *d) = NULL;
   void *data                     = NULL;

   if (!task_queue_is_threaded())
      return NULL;
#ifdef HAVE_THREADS
   if (video_st->thread_wrapper_active)
   {
      /* the driver behind the wrapper: its step, not the wrapper's */
      const thread_video_t *thr = (const thread_video_t*)video_st->data;
      if (thr && thr->driver)
      {
         step = thr->driver->shader_load_step;
         data = thr->driver_data;
      }
   }
   else
#endif
   if (video_st->current_video)
   {
      step = video_st->current_video->shader_load_step;
      data = video_st->data;
   }
   if (!step || !data)
      return NULL;
   if (!(st = (struct shader_stepper*)calloc(1, sizeof(*st))))
      return NULL;
   st->step = step;
   st->data = data;
   st->d    = d;
   retro_atomic_int_init(&st->refs, 2);
   retro_atomic_int_init(&st->done, 0);
   retro_atomic_int_init(&st->stop, 0);
   retro_atomic_int_init(&st->hold, SHADER_STEPPER_IDLE);
   if (!(task = task_init()))
   {
      free(st);
      return NULL;
   }
   task->handler = shader_stepper_handler;
   task->cleanup = shader_stepper_cleanup;
   task->state   = st;
   /* beside the compile tasks and anything else: it builds one chain
    * that nothing on screen reads */
   task->flags  |= RETRO_TASK_FLG_MUTE | RETRO_TASK_FLG_PARALLEL;
   shader_precompile_wakes(d, (int)task->ident);
   if (!task_queue_push(task))
   {
      shader_precompile_wakes(d, -1);
      free(task);
      free(st);
      return NULL;
   }
   return st;
}

static bool shader_stepper_running(void *data)
{
   struct shader_stepper *st = (struct shader_stepper*)data;
   return !retro_atomic_load_acquire_int(&st->done);
}

/* The load's side letting go, once the task is through: a step may be
 * in flight, and the driver's cancel step must not meet it. */
static void shader_stepper_stop(shader_load_deferred_t *d)
{
   struct shader_stepper *st = (struct shader_stepper*)d->stepper;
   if (!st)
      return;
   if (shader_stepper_running(st) && !shader_stepper_let_go(st))
      task_queue_wait(shader_stepper_running, st);
   shader_stepper_unref(st);
   d->stepper = NULL;
}

/* The stepper let go once its task is through, never waited for: true
 * when @d has none left */
static bool shader_stepper_through(shader_load_deferred_t *d)
{
   struct shader_stepper *st = (struct shader_stepper*)d->stepper;
   if (st && shader_stepper_running(st))
      return false;
   shader_stepper_unref(st);
   d->stepper = NULL;
   return true;
}
#endif

#ifdef SHADER_LOAD_STEPPER
/* A preset read and parsed on a task. The load and the task each hold a
 * reference: a load dropped meanwhile does not wait for the disk. */
struct shader_reader
{
   video_shader_read_t *read;
   retro_atomic_int_t refs;
   retro_atomic_int_t done;
};

static void shader_reader_unref(struct shader_reader *rd)
{
   if (retro_atomic_fetch_add_int(&rd->refs, -1) != 1)
      return;
   video_shader_read_free(rd->read);
   free(rd);
}

static void shader_reader_handler(retro_task_t *task)
{
   struct shader_reader *rd = (struct shader_reader*)task->state;
   if (!(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED))
      video_shader_read_run(rd->read);
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void shader_reader_cleanup(retro_task_t *task)
{
   struct shader_reader *rd = (struct shader_reader*)task->state;
   retro_atomic_store_release_int(&rd->done, 1);
   shader_reader_unref(rd);
}

#endif

void *video_driver_shader_read_start(const char *path)
{
#ifdef SHADER_LOAD_STEPPER
   retro_task_t *task;
   struct shader_reader *rd;
   if (     !task_queue_is_threaded()
         || !(rd = (struct shader_reader*)calloc(1, sizeof(*rd))))
      return NULL;
   retro_atomic_int_init(&rd->refs, 2);
   retro_atomic_int_init(&rd->done, 0);
   if (     !(rd->read = video_shader_read_new(path))
         || !(task = task_init()))
   {
      video_shader_read_free(rd->read);
      free(rd);
      return NULL;
   }
   task->handler          = shader_reader_handler;
   task->cleanup          = shader_reader_cleanup;
   task->state            = rd;
   task->flags           |= RETRO_TASK_FLG_MUTE | RETRO_TASK_FLG_PARALLEL;
   /* or it waits for whatever task has the one worker */
   task->parallel_workers = 1;
   if (!task_queue_push(task))
   {
      free(task);
      video_shader_read_free(rd->read);
      free(rd);
      return NULL;
   }
   return rd;
#else
   (void)path;
   return NULL;
#endif
}

bool video_driver_shader_read_take(void **read, bool watch,
      struct video_shader **shader, struct glslang_last_pass **last_pass,
      void **files)
{
#ifdef SHADER_LOAD_STEPPER
   struct shader_reader *rd = (struct shader_reader*)*read;
   if (!retro_atomic_load_acquire_int(&rd->done))
      return false;
   *shader  = video_shader_read_adopt(rd->read, watch, last_pass, files);
   rd->read = NULL;
   video_driver_shader_read_drop(read);
   return true;
#else
   (void)read;
   (void)watch;
   (void)shader;
   (void)last_pass;
   (void)files;
   return false;
#endif
}

void video_driver_shader_read_drop(void **read)
{
#ifdef SHADER_LOAD_STEPPER
   if (*read)
      shader_reader_unref((struct shader_reader*)*read);
#endif
   *read = NULL;
}

void video_driver_shader_deferred_take(shader_load_deferred_t *d, bool end)
{
#ifdef HAVE_SLANG
   struct shader_precompile *p = (struct shader_precompile*)d->precompile;
   unsigned i;
   if (p)
   {
      for (i = 0; i < p->n; i++)
      {
         struct shader_precompile_pass *slot = &p->pass[i];
         if (slot->taken || retro_atomic_load_acquire_int(&slot->state)
               != SHADER_PRECOMPILE_READY)
            continue;
         slang_blob_offer(slot->key, slot->vs, slot->fs);
         slot->vs    = NULL;
         slot->fs    = NULL;
         slot->taken = true;
      }
   }
   if (end)
      slang_blob_offers_release();
#else
   (void)d;
   (void)end;
#endif
}

bool video_shader_deferred_notify(retro_task_callback_t cb, void *user_data)
{
   shader_load_deferred_t *d = &video_driver_st.shader_deferred;
   /* a step in flight is a load in progress whatever it writes */
   if (     !retro_atomic_load_acquire_int(&d->busy)
         && !d->next
         && d->state != SHADER_LOAD_COMPILING)
      return false;
   /* the preset itself is up */
   if ((d->views || d->preview) && !d->next)
      return false;
   task_notify_set(&d->done, cb, user_data);
   return true;
}

static bool shader_builds_running(void *data)
{
   shader_load_deferred_t *d = (shader_load_deferred_t*)data;
   return retro_atomic_load_acquire_int(&d->builds) != 0;
}

/* Whether @d has work on another thread: its stepper, or a step posted
 * to the video thread; with @yield, its stepper is asked to end after
 * the pass it is on */
static bool shader_load_away(shader_load_deferred_t *d, bool yield)
{
#ifdef SHADER_LOAD_STEPPER
   struct shader_stepper *st = (struct shader_stepper*)d->stepper;
   if (     st && shader_stepper_running(st)
         && !(yield && shader_stepper_let_go(st)))
      return true;
#else
   (void)yield;
#endif
   return retro_atomic_load_acquire_int(&d->busy) != 0;
}

/* Whether a load but @self has work on another thread. The blob table,
 * the offers it lists and the driver's steps are one load's at a time,
 * so @self's take and steps (a screen load's begin too) are put off to
 * a later tick while that holds; the main load's begin is not, nor its
 * cancel's step for a load that has not stepped since its begin. With
 * @yield, the screen presets' steppers are asked to end after their
 * pass. */
static bool video_driver_shader_loads_away(video_driver_state_t *video_st,
      const shader_load_deferred_t *self, bool yield)
{
   video_screen_shaders_t *store = &video_st->screen_shaders;
   video_screen_shaders_retired_t *retired;
   unsigned i;
   bool away = false;
   if (     self != &video_st->shader_deferred
         && shader_load_away(&video_st->shader_deferred, false))
      away = true;
   for (i = 0; i < VIDEO_SCREEN_SHADERS_SLOTS; i++)
      if (     store->slot[i].load
            && store->slot[i].load != self
            && shader_load_away(store->slot[i].load, yield))
         away = true;
   for (retired = store->retired; retired; retired = retired->next)
      if (     retired->load
            && retired->load != self
            && shader_load_away(retired->load, yield))
         away = true;
   return away;
}

void video_driver_shader_deferred_release(shader_load_deferred_t *d)
{
#ifdef SHADER_LOAD_STEPPER
   bool away = video_driver_shader_loads_away(&video_driver_st, d, true);
   if (video_driver_thread_wrapper_active())
   {
      d->offers_away = away;
      return;
   }
   video_driver_shader_release_held = away;
   if (away)
      return;
#endif
   video_driver_shader_deferred_take(d, true);
}

#ifdef SHADER_LOAD_STEPPER
static void shader_load_next_free(shader_load_deferred_t *d)
{
   if (d->next)
      video_driver_shader_read_drop(&d->next->read);
   free(d->next);
   d->next = NULL;
}

/* Whether views' chains of the preset on screen are built by loads, as
 * the thread that draws is told */
static bool video_driver_views_load_may(video_driver_state_t *video_st)
{
   int may = config_get_ptr()->bools.video_shader_deferred_loading
      && task_queue_is_threaded();
   if (may != retro_atomic_load_relaxed_int(&video_st->views_load_may))
      retro_atomic_store_relaxed_int(&video_st->views_load_may, may);
   return may != 0;
}

/* @d is dropped: the views it built for want theirs again, unless what
 * is loaded instead has them */
static void shader_load_views_left(video_driver_state_t *video_st,
      shader_load_deferred_t *d)
{
   if (d->views)
      retro_atomic_store_release_int(&video_st->views_load_wanted, 1);
   d->views = false;
}
#endif

bool video_driver_shader_deferred_replace(unsigned type, const char *path,
      bool message)
{
#ifdef SHADER_LOAD_STEPPER
   video_driver_state_t *video_st = &video_driver_st;
   shader_load_deferred_t *d      = &video_st->shader_deferred;
   const settings_t *settings     = config_get_ptr();
   struct shader_load_next *next;
   /* one the driver has not heard of is dropped there and then */
   if (     d->read || d->begin == SHADER_LOAD_BEGIN_WANTED
         || !video_st->current_video->shader_load_step
         || !(next = (struct shader_load_next*)calloc(1, sizeof(*next))))
      return false;
   strlcpy(next->preset_path, path ? path : "", sizeof(next->preset_path));
   next->type    = type;
   next->message = message;
   if (*next->preset_path && settings->bools.video_shader_deferred_loading)
      next->read = video_driver_shader_read_start(next->preset_path);
   shader_load_next_free(d);
   d->next       = next;
   /* steps between frames see it here, a stepper as well */
   retro_atomic_store_release_int(&d->cancel, 1);
   shader_load_away(d, true);
   task_notify_fire(&d->done, d->preset_path,
         "Replaced by another shader load.");
   return true;
#else
   (void)type;
   (void)path;
   (void)message;
   return false;
#endif
}

void video_driver_shader_deferred_cancel(const char *why)
{
   video_driver_state_t *video_st  = &video_driver_st;
   shader_load_deferred_t *d       = &video_st->shader_deferred;
   video_driver_t *vid             = video_st->current_video;

#ifdef SHADER_LOAD_STEPPER
   d->preview = false;
   /* waited for after all, and nothing follows it */
   shader_load_next_free(d);
   if (d->read || d->begin == SHADER_LOAD_BEGIN_WANTED)
   {
      /* The driver has not heard of it yet */
      retro_atomic_store_relaxed_int(&d->cancel, 0);
      video_driver_shader_read_drop(&d->read);
      video_shader_deferred_parsed_free(d);
      shader_precompile_stop(d);
      shader_load_views_left(video_st, d);
      d->fill  = NULL;
      d->state = SHADER_LOAD_IDLE;
      task_notify_fire(&d->done, d->preset_path, why);
      return;
   }
#endif

   /* The step the driver's thread runs is told to end the load - the
    * chain built so far goes, the one on screen stays - and this
    * returns once it has; the writes the driver reads are its own
    * thread's, so with threaded video the wrapper makes them there. */
#ifdef SHADER_LOAD_STEPPER
   shader_stepper_stop(d);
#endif
   /* nor the passes the driver's tasks are building */
   if (retro_atomic_load_acquire_int(&d->builds))
      task_queue_wait(shader_builds_running, d);
   if (vid && vid->shader_load_step && video_st->data)
   {
      bool wrapped = video_driver_thread_wrapper_active();
      if (wrapped)
      {
         video_driver_shader_deferred_release(d);
         retro_atomic_store_release_int(&d->cancel, 1);
      }
      else
      {
         d->current_pass = d->total_passes;
         d->state        = SHADER_LOAD_FAILED;
      }
      vid->shader_load_step(video_st->data, d);
      retro_atomic_store_relaxed_int(&d->cancel, 0);
      if (!wrapped)
         video_driver_shader_deferred_release(d);
   }
#ifdef SHADER_LOAD_STEPPER
   shader_precompile_stop(d);
   shader_load_views_left(video_st, d);
   video_driver_shader_stepper_held = false;
#endif
   d->state       = SHADER_LOAD_IDLE;
   d->driver_data = NULL;
#ifdef SHADER_LOAD_STEPPER
   if (d->begin)
   {
      /* its answer is not looked at */
      video_shader_deferred_parsed_free(d);
      d->fill     = NULL;
   }
#endif
   task_notify_fire(&d->done, d->preset_path, why);
}

void video_driver_shader_deferred_start(shader_load_deferred_t *d)
{
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   if (d->fill && d->preset)
   {
      video_shader_copy_for_menu(d->fill, d->preset);
      d->fill = NULL;
   }
#endif
#ifdef SHADER_LOAD_STEPPER
   /* the compile tasks first: the stepper reads what they publish */
   shader_precompile_attach(d, d->type == RARCH_SHADER_SLANG && d->preset
      ? shader_precompile_start(d->preset, d->text, d->include_cache) : NULL);
   /* the steps write it from here on */
   d->preset = NULL;
   /* the release before a begin is the video thread's behind the
    * wrapper: one held for an earlier load that never began is dropped */
   if (video_driver_thread_wrapper_active())
      video_driver_shader_release_held = false;
   /* while a screen preset's load has work on another thread, the
    * tick starts the stepper once that is through */
   video_driver_shader_stepper_held = false;
   if (d->step_any_thread)
   {
      if (     video_driver_shader_release_held
            || video_driver_shader_loads_away(&video_driver_st, d, true))
         video_driver_shader_stepper_held = true;
      else
         d->stepper = shader_stepper_start(d);
   }
#else
   (void)d;
#endif
}

#ifdef SHADER_LOAD_STEPPER
/* The main load ended for d->next, as video_driver_screen_load_drop()
 * ends a screen's: never waited for. True once nothing of it is left. */
static bool shader_load_drop_main(video_driver_state_t *video_st,
      shader_load_deferred_t *d)
{
   bool wrapped = video_driver_thread_wrapper_active();
   shader_load_away(d, true);
   if (     !shader_stepper_through(d)
         || retro_atomic_load_acquire_int(&d->busy)
         || retro_atomic_load_acquire_int(&d->builds)
         || video_driver_shader_loads_away(video_st, d, true))
      return false;
   if (d->state == SHADER_LOAD_COMPILING && video_st->data)
   {
      if (wrapped)
         d->offers_away  = false;
      else
      {
         d->current_pass = d->total_passes;
         d->state        = SHADER_LOAD_FAILED;
      }
      if (video_st->current_video->shader_load_step(video_st->data, d))
         return false;
   }
   /* or it was through before it was told */
   else if (d->state == SHADER_LOAD_DONE && !d->views && !d->preview)
      video_screen_shaders_main_changed(&video_st->screen_shaders);
   if (!wrapped)
      video_driver_shader_deferred_take(d, true);
   shader_precompile_stop(d);
   video_shader_deferred_parsed_free(d);
   video_driver_shader_release_held = false;
   video_driver_shader_stepper_held = false;
   retro_atomic_store_relaxed_int(&d->cancel, 0);
   shader_load_views_left(video_st, d);
   d->preview     = false;
   d->driver_data = NULL;
   d->state       = SHADER_LOAD_IDLE;
   return true;
}
#endif

void video_driver_shader_deferred_tick(void)
{
#ifdef HAVE_GFX_WIDGETS
   unsigned pass, passes;
#endif
   video_driver_state_t *video_st  = &video_driver_st;
   shader_load_deferred_t *d       = &video_st->shader_deferred;

   /* a step on the video thread owns the state until it is through;
    * one that ended the load leaves DONE or FAILED here to act on */
   if (retro_atomic_load_acquire_int(&d->busy))
      return;
#ifdef SHADER_LOAD_STEPPER
   if (d->next)
   {
      if (shader_load_drop_main(video_st, d))
         video_shader_load_follow(d);
      return;
   }
   /* A selection change drops work without waiting for a compiler.
    * An explicit load in d->next always takes precedence above. */
   if (d->preview && retro_atomic_load_acquire_int(&d->cancel))
   {
      if (d->read || d->begin == SHADER_LOAD_BEGIN_WANTED)
      {
         video_driver_shader_deferred_cancel("Preview ended.");
      }
      else
         shader_load_drop_main(video_st, d);
      return;
   }
   video_driver_views_load_may(video_st);
   if (     d->state == SHADER_LOAD_IDLE && video_st->data
         && retro_atomic_load_acquire_int(&video_st->views_load_wanted))
   {
      retro_atomic_store_relaxed_int(&video_st->views_load_wanted, 0);
      video_shader_load_views(d);
   }
#endif
   if (d->state == SHADER_LOAD_IDLE)
      return;

   /* Same pairing as the frame call: the handle goes away while the
    * vtable stays installed, and shader_load_step() dereferences it.
    * A compile whose driver has gone has nothing left to build
    * against, so it ends here rather than stepping into a freed
    * instance. */
   if (  !video_st->current_video
      || !video_st->current_video->shader_load_step
      || !video_st->data)
   {
#ifdef SHADER_LOAD_STEPPER
      video_driver_shader_read_drop(&d->read);
      video_shader_deferred_parsed_free(d);
      shader_precompile_stop(d);
#endif
      d->state = SHADER_LOAD_FAILED;
      task_notify_fire(&d->done, d->preset_path, "The video driver went away.");
      return;
   }

#ifdef SHADER_LOAD_STEPPER
   if (d->read)
   {
      if (!video_driver_shader_read_take(&d->read, !d->preview, &d->parsed,
               &d->last_pass, &d->include_cache))
         return;
      if (d->parsed)
         d->begin = SHADER_LOAD_BEGIN_WANTED;
      else
      {
         RARCH_ERR("[Shaders] Could not read preset \"%s\".\n",
               d->preset_path);
         d->fill  = NULL;
         d->state = SHADER_LOAD_FAILED;
      }
   }
   if (d->begin)
   {
      video_shader_deferred_begin(d);
      return;
   }
   /* the task thread is stepping the passes: nothing for this thread
    * until it is through, then the finalizing step is this thread's */
   if (d->stepper)
   {
      if (shader_stepper_running(d->stepper))
         return;
      shader_stepper_stop(d);
   }
   /* the driver's last step found more to build: a task's as well */
   else if (   d->step_any_thread
            && d->state == SHADER_LOAD_COMPILING
            && d->current_pass < d->total_passes
            && !video_driver_shader_stepper_held)
      video_driver_shader_stepper_held = true;
   /* begun while a screen preset's load had work on another thread */
   if (     !d->stepper
         && (  video_driver_shader_release_held
            || video_driver_shader_stepper_held))
   {
      if (video_driver_shader_loads_away(video_st, d, true))
         return;
      if (video_driver_shader_release_held)
         slang_blob_offers_release();
      video_driver_shader_release_held = false;
      if (video_driver_shader_stepper_held)
      {
         video_driver_shader_stepper_held = false;
         if ((d->stepper = shader_stepper_start(d)))
            return;
      }
   }
   /* the worker has the next pass: the step would only compile it
    * itself, so it waits a frame */
   if (d->state == SHADER_LOAD_COMPILING && shader_precompile_pending(d))
      return;
#endif
   /* nor while a screen preset's load has work on another thread */
   if (video_driver_shader_loads_away(video_st, d, true))
      return;
   if (!video_driver_thread_wrapper_active())
      video_driver_shader_deferred_take(d, false);
#ifdef HAVE_GFX_WIDGETS
   /* a step posted to the video thread counts there from then on */
   pass   = d->current_pass;
   passes = d->total_passes;
#endif

   if (d->state == SHADER_LOAD_COMPILING
         && video_st->current_video->shader_load_step(video_st->data, d))
   {
      /* more passes, or one in flight on the video thread */
#ifdef HAVE_GFX_WIDGETS
      if (!video_driver_thread_wrapper_active())
      {
         pass   = d->current_pass;
         passes = d->total_passes;
      }
      if (dispwidget_get_ptr()->active && passes > 0 && !d->views && !d->preview)
      {
         char label[32];
         snprintf(label, sizeof(label), "%s %u/%u",
               msg_hash_to_str(MSG_LOADING),
               pass, passes);
         gfx_widget_set_generic_message_progress(label);
      }
#endif
      return;
   }

   {
      /* no more work: the step left d->state DONE or FAILED */
      if (!video_driver_thread_wrapper_active())
         video_driver_shader_deferred_take(d, true);
#ifdef SHADER_LOAD_STEPPER
      shader_precompile_stop(d);
      shader_stepper_stop(d);
#endif
      /* Temporary chains have no menu, history or configuration commit. */
      if (d->preview)
         d->preview = false;
      else if (d->views)
         d->views = false;
      else if (d->state == SHADER_LOAD_DONE)
      {
         settings_t *settings = config_get_ptr();

         video_screen_shaders_main_changed(&video_st->screen_shaders);
         if (d->preset_path[0] != '\0')
         {
            configuration_set_bool(settings,
                  settings->bools.video_shader_enable, true);

#ifdef HAVE_MENU
            {
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
               struct video_shader *shader = menu_shader_get();
               if (shader)
               {
                  /* The driver just finished loading this preset;
                   * copy its struct instead of re-walking the
                   * preset chain from disk. Parse fallback for
                   * drivers without get_current_shader. */
                  video_shader_ctx_t live = {0};
                  video_shader_driver_get_current_shader(&live);
                  if (live.data)
                     menu_shader_manager_set_preset_from_live(
                           shader, live.data);
                  else
                  {
                     video_shader_load_preset_into_shader(
                           d->preset_path, shader);
                     menu_shader_manager_refresh();
                  }
                  shader->flags &= ~SHDR_FLAG_MODIFIED;
               }
#endif
            }
#endif
         }

#ifdef HAVE_GFX_WIDGETS
         /* Widgets keep the name and last label up */
         if (!dispwidget_get_ptr()->active)
#endif
         {
            char msg[256];
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
            const char *preset_file = video_shader_get_display_name(
                  d->preset_path, settings->paths.directory_video_shader);
#else
            const char *preset_file = path_basename_nocompression(
                  d->preset_path);
#endif
            snprintf(msg, sizeof(msg), "Shader: \"%s\"",
                  preset_file ? preset_file : "N/A");
            runloop_msg_queue_push(msg, strlen(msg),
                  1, 120, true, NULL,
                  MESSAGE_QUEUE_ICON_DEFAULT,
                  MESSAGE_QUEUE_CATEGORY_INFO);
         }

         RARCH_LOG("[Shaders] Deferred load complete: \"%s\".\n",
               d->preset_path);
         command_event(CMD_EVENT_SHADER_PRESET_LOADED, NULL);
         task_notify_fire(&d->done, d->preset_path, NULL);
      }
      else /* SHADER_LOAD_FAILED */
      {
         RARCH_ERR("[Shaders] Deferred shader load failed.\n");
#ifdef HAVE_GFX_WIDGETS
         if (dispwidget_get_ptr()->active)
            gfx_widget_set_generic_message_fixed(
                  "Shader preset failed to load.", NULL, NULL, NULL, 2000);
         else
#endif
            runloop_msg_queue_push(
                  "Shader preset failed to load.", 32,
                  1, 180, true, NULL,
                  MESSAGE_QUEUE_ICON_DEFAULT,
                  MESSAGE_QUEUE_CATEGORY_ERROR);
         command_event(CMD_EVENT_SHADER_PRESET_LOADED, NULL);
         task_notify_fire(&d->done, d->preset_path, "Shader preset failed to load.");
      }

      /* Reset to idle regardless */
      d->state = SHADER_LOAD_IDLE;
      d->driver_data = NULL;
   }
}

#ifdef SHADER_LOAD_STEPPER
/* Screen load @d's passes started compiling ahead, once its driver has
 * begun it and said what text it wants of them */
static void video_driver_screen_load_ahead(shader_load_deferred_t *d)
{
   if (d->ahead || d->state != SHADER_LOAD_COMPILING)
      return;
   d->ahead = true;
   shader_precompile_attach(d, d->type == RARCH_SHADER_SLANG
      ? shader_precompile_start(d->lent, d->text, d->include_cache) : NULL);
}
#endif

/* One frame of screen load @d, as the tick above runs the main one:
 * true once it has ended */
static bool video_driver_screen_load_step(video_driver_state_t *video_st,
      shader_load_deferred_t *d)
{
   if (retro_atomic_load_acquire_int(&d->busy))
      return false;
#ifdef SHADER_LOAD_STEPPER
   /* behind the wrapper, on the first frame with the begin's answer */
   video_driver_screen_load_ahead(d);
   if (!shader_stepper_through(d))
      return false;
#endif
   if (video_driver_shader_loads_away(video_st, d, false))
      return false;
#ifdef SHADER_LOAD_STEPPER
   /* The main load has the blob table's turn from its begin to its end;
    * a load left out is asked again next frame */
   if (     d->step_any_thread
         && d->state == SHADER_LOAD_COMPILING
         && d->current_pass < d->total_passes
         && task_queue_is_threaded())
   {
      if (     retro_atomic_load_acquire_int(&video_st->shader_deferred.busy)
            || video_st->shader_deferred.state == SHADER_LOAD_COMPILING)
         return false;
      if ((d->stepper = shader_stepper_start(d)))
         return false;
   }
   if (d->state == SHADER_LOAD_COMPILING && shader_precompile_pending(d))
      return false;
#endif
   if (!video_driver_thread_wrapper_active())
      video_driver_shader_deferred_take(d, false);
   if (     d->state == SHADER_LOAD_COMPILING
         && video_st->current_video->shader_load_step(video_st->data, d))
      return false;
   if (!video_driver_thread_wrapper_active())
      video_driver_shader_deferred_take(d, true);
#ifdef SHADER_LOAD_STEPPER
   shader_precompile_stop(d);
#endif
   return true;
}

/* Screen load @d dropped: told to end, and freed once nothing of it
 * runs (its stepper, a posted step, the driver's tasks) and a step has
 * let go of what it built. True once freed. */
static bool video_driver_screen_load_drop(video_driver_state_t *video_st,
      shader_load_deferred_t *d)
{
   retro_atomic_store_release_int(&d->cancel, 1);
   shader_load_away(d, true);
#ifdef SHADER_LOAD_STEPPER
   if (!shader_stepper_through(d))
      return false;
#endif
   if (     retro_atomic_load_acquire_int(&d->busy)
         || retro_atomic_load_acquire_int(&d->builds)
         || video_driver_shader_loads_away(video_st, d, false))
      return false;
   if (d->state == SHADER_LOAD_COMPILING)
   {
      if (!video_driver_thread_wrapper_active())
      {
         d->current_pass = d->total_passes;
         d->state        = SHADER_LOAD_FAILED;
      }
      if (video_st->current_video->shader_load_step(video_st->data, d))
         return false;
   }
   if (!video_driver_thread_wrapper_active())
      video_driver_shader_deferred_take(d, true);
#ifdef SHADER_LOAD_STEPPER
   shader_precompile_stop(d);
#endif
   free(d);
   return true;
}

/* The driver goes: screen load *@load ends inside the waits the main
 * load's cancel makes. Every load's stepper and builds first (@step
 * false), so no cancel step meets another load's step. */
static void video_driver_screen_load_end(video_driver_state_t *video_st,
      shader_load_deferred_t **load, bool step)
{
   shader_load_deferred_t *d = *load;
   video_driver_t *vid       = video_st->current_video;
   if (!d)
      return;
   if (!step)
   {
#ifdef SHADER_LOAD_STEPPER
      shader_stepper_stop(d);
#endif
      if (retro_atomic_load_acquire_int(&d->builds))
         task_queue_wait(shader_builds_running, d);
      return;
   }
   if (vid && vid->shader_load_step && video_st->data)
   {
      if (video_driver_thread_wrapper_active())
      {
         /* after any begin or step still queued */
         retro_atomic_store_release_int(&d->cancel,
               SHADER_LOAD_CANCEL_WAIT);
         vid->shader_load_step(video_st->data, d);
      }
      else
      {
         if (d->state == SHADER_LOAD_COMPILING)
         {
            d->current_pass = d->total_passes;
            d->state        = SHADER_LOAD_FAILED;
            vid->shader_load_step(video_st->data, d);
         }
         video_driver_shader_deferred_take(d, true);
      }
   }
#ifdef SHADER_LOAD_STEPPER
   shader_precompile_stop(d);
#endif
   free(d);
   *load = NULL;
}

static void video_driver_screen_loads_end(video_driver_state_t *video_st)
{
   video_screen_shaders_t *store = &video_st->screen_shaders;
   video_screen_shaders_retired_t *retired;
   unsigned i, step;
   for (step = 0; step < 2; step++)
   {
      for (i = 0; i < VIDEO_SCREEN_SHADERS_SLOTS; i++)
         video_driver_screen_load_end(video_st, &store->slot[i].load,
               step != 0);
      for (retired = store->retired; retired; retired = retired->next)
         video_driver_screen_load_end(video_st, &retired->load, step != 0);
   }
}

/* Slot @i's load from its lent preset; NULL when the driver did not
 * begin it. Behind the wrapper the begin is posted and the video
 * thread's answer is the load's state on a later tick; one there was
 * no room to post is asked again next tick, and one there is nowhere
 * to post to is failed. */
static shader_load_deferred_t *video_driver_screen_load_begin(
      video_driver_state_t *video_st, unsigned i)
{
   video_screen_shaders_slot_t *slot = &video_st->screen_shaders.slot[i];
   shader_load_deferred_t *d;
#ifdef HAVE_SLANG
   /* what is known of its last pass goes with the load, which the slot
    * may not outlast */
   if (slot->last_pass)
   {
      if (!(d = (shader_load_deferred_t*)calloc(1,
                  sizeof(*d) + sizeof(*slot->last_pass))))
         return NULL;
      d->last_pass  = (struct glslang_last_pass*)(d + 1);
      *d->last_pass = *slot->last_pass;
   }
   else
#endif
   if (!(d = (shader_load_deferred_t*)calloc(1, sizeof(*d))))
      return NULL;
   strlcpy(d->preset_path, slot->path, sizeof(d->preset_path));
   d->type        = slot->type;
   d->lent        = slot->preset;
   d->screen_slot = i;
   d->screen_gen  = slot->gen;
   /* for the first chain of it: the slot does not keep them */
   d->include_cache = slot->files;
   slot->files      = NULL;
   retro_atomic_int_init(&d->busy, 0);
   retro_atomic_int_init(&d->cancel, 0);
   retro_atomic_int_init(&d->builds, 0);
   if (!video_st->current_video->shader_load_begin(video_st->data, d))
   {
      if (     !video_driver_thread_wrapper_active()
            || d->state == SHADER_LOAD_FAILED)
         retro_atomic_store_release_int(
               &video_st->screen_shaders.report.failed[i], slot->gen);
#ifdef SHADER_LOAD_STEPPER
      shader_precompile_stop(d);
#endif
      free(d);
      return NULL;
   }
   if (!video_driver_thread_wrapper_active())
   {
      d->state = SHADER_LOAD_COMPILING;
#ifdef SHADER_LOAD_STEPPER
      video_driver_screen_load_ahead(d);
#endif
   }
   return d;
}

/* Whether the driver answered slot @i's generation @gen */
static bool video_driver_screen_answered(video_screen_shaders_t *store,
      unsigned i, int gen)
{
   return retro_atomic_load_acquire_int(&store->report.built[i])   >= gen
       || retro_atomic_load_acquire_int(&store->report.failed[i])  >= gen
       || retro_atomic_load_acquire_int(&store->report.refused[i]) >= gen;
}

/* Whether slot @i's own screens want a load of its generation: not
 * answered yet, or the driver wants another chain from it */
static bool video_driver_screen_load_wanted(video_driver_state_t *video_st,
      unsigned i)
{
   video_screen_shaders_t *store     = &video_st->screen_shaders;
   video_screen_shaders_slot_t *slot = &store->slot[i];
   const video_views_map_t *map      = &video_st->views_core;
   if (     !slot->preset
         || slot->failed
         || slot->refused
         || !map->own_preset[i]
         || map->own_gen[i] != slot->gen
         || !(slot->screens & map->own & ~(map->layer & ~map->stack.bounds)))
      return false;
   return retro_atomic_load_acquire_int(&store->report.wanted[i]) > 0
      || !video_driver_screen_answered(store, i, slot->gen);
}

void video_driver_screen_shaders_tick(void)
{
   video_driver_state_t *video_st  = &video_driver_st;
   video_screen_shaders_t *store   = &video_st->screen_shaders;
   const video_driver_t *vid       = video_st->current_video;
   video_screen_shaders_retired_t *retired;
   unsigned i;

   const settings_t *settings = config_get_ptr();
   if (settings && video_st->screen_prefs.in_use
         && strcmp(store->directory, settings->paths.directory_video_shader))
   {
      store->later = true;
      video_screen_shaders_prepare(store, video_st->screen_prefs.values,
            RETRO_VIDEO_SCREENS_MAX, settings->paths.directory_video_shader);
      store->later = false;
   }
   video_screen_shaders_read(store);
   video_driver_views_refresh_hdr(video_st, settings);
   if (!vid || !video_st->data)
      return;
#ifdef HAVE_THREADS
   /* the driver behind the wrapper: its begin, not the wrapper's */
   if (video_st->thread_wrapper_active)
      vid = ((const thread_video_t*)video_st->data)->driver;
#endif
   if (!vid || !vid->shader_load_begin || !vid->shader_load_step)
      return;

   for (retired = store->retired; retired; retired = retired->next)
      if (retired->load && video_driver_screen_load_drop(video_st,
               retired->load))
         retired->load = NULL;

   for (i = 0; i < VIDEO_SCREEN_SHADERS_SLOTS; i++)
   {
      video_screen_shaders_slot_t *slot = &store->slot[i];
      shader_load_deferred_t *d         = slot->load;
      if (d)
      {
         /* a new generation of the slot's file: this one is dropped */
         if (d->screen_gen != slot->gen)
         {
            if (video_driver_screen_load_drop(video_st, d))
               slot->load = NULL;
            continue;
         }
         if (!video_driver_screen_load_step(video_st, d))
            continue;
         /* one that failed without the driver's answer is not begun
          * again for its generation */
         if (     d->state != SHADER_LOAD_DONE
               && !video_driver_screen_answered(store, i, d->screen_gen))
            retro_atomic_store_release_int(&store->report.failed[i],
                  d->screen_gen);
         free(d);
         slot->load = NULL;
      }
      else if (   video_driver_screen_load_wanted(video_st, i)
               && !video_driver_shader_loads_away(video_st, NULL, false))
         slot->load = video_driver_screen_load_begin(video_st, i);
   }
}

#ifdef HAVE_THREADS
static void *video_thread_get_ptr(video_driver_state_t *video_st)
{
   const thread_video_t *thr;
   if (!video_st->thread_wrapper_active)
      return video_st->data;
   thr = (const thread_video_t*)video_st->data;
   if (thr)
      return thr->driver_data;
   return NULL;
}

/* Content scale is computed by the viewport maths, which runs on the
 * video thread when threading is active. Read the copy the worker
 * publishes under its lock instead of racing video_driver_st. */
static unsigned video_thread_get_scale(video_driver_state_t *video_st)
{
   thread_video_t *thr = (thread_video_t*)video_st->data;
   if (!thr)
      return video_st->scale_dims;
   return (unsigned)retro_atomic_load_acquire_int(&thr->scale_packed);
}
#endif

/**
 * video_driver_get_ptr:
 *
 * Use this if you need the real video driver
 * and driver data pointers.
 *
 * Returns: video driver's userdata.
 **/
/* What the input code needs of the video driver, as calls into here.
 * input/ used to take video_state_get_ptr() and work on the fields
 * itself: the frame count, the core's geometry, the mouse cursor
 * through the poke interface, the overlay interface and the driver's
 * data. (The output's size already had video_driver_get_output_dims().) */

uint64_t video_driver_get_frame_count(void)
{
   return video_driver_st.frame_count;
}

/* The core's picture, as it last reported it. */
const struct retro_game_geometry *video_driver_get_core_geometry(void)
{
   return &video_driver_st.av_info.geometry;
}

/* Shows or hides the mouse cursor, if the driver can. */
void video_driver_show_mouse(bool state)
{
   video_driver_state_t *video_st = &video_driver_st;
   if (video_st->poke && video_st->poke->show_mouse)
      video_st->poke->show_mouse(video_st->data, state);
}

#ifdef HAVE_OVERLAY
/* The driver's overlay interface, and the data to call it with.
 * False if the driver has none. */
bool video_driver_get_overlay_interface(
      const video_overlay_interface_t **iface, void **iface_data)
{
   video_driver_state_t *video_st = &video_driver_st;
   *iface_data                    = video_st->data;
   if (!video_st->current_video || !video_st->current_video->overlay_interface)
      return false;
   video_st->current_video->overlay_interface(video_st->data, iface);
   return true;
}

bool video_driver_overlay_has_touch_screen(void)
{
#if defined(HAVE_VIDEO_WINDOWS) && defined(VIDEO_WINDOWS_PLACED)
   /* Placement puts the overlay on a built-in touch panel's
    * Presentation (VIDEO_WINDOW_UI_OVERLAY) */
   return     config_get_ptr()->bools.video_windows_enable
           && video_driver_test_all_flags(GFX_CTX_FLAGS_VIDEO_WINDOWS);
#else
   return false;
#endif
}
#endif

void video_driver_set_overlay_on_touch_screen(bool on)
{
#ifdef HAVE_OVERLAY
   retro_atomic_store_release_int(&video_driver_st.overlay_touch_screen,
         on ? 1 : 0);
#else
   (void)on;
#endif
}

bool video_driver_overlay_on_touch_screen(void)
{
#ifdef HAVE_OVERLAY
   return retro_atomic_load_acquire_int(
         &video_driver_st.overlay_touch_screen) != 0;
#else
   return false;
#endif
}

void *video_driver_get_ptr(void)
{
   video_driver_state_t *video_st         = &video_driver_st;
#ifdef HAVE_THREADS
   /* Gate the unwrap on the wrapper's presence alone.
    *
    * VIDEO_DRIVER_IS_THREADED_INTERNAL() answers whether this session
    * should be using threaded video, which is not the same question as
    * whether the wrapper is installed right now: a core setting
    * SET_HW_RENDER turns it false while the previous session's wrapper
    * is still up, and video_st->data is the thread_video_t* for as long
    * as that is the case. Returning it raw hands callers a wrapper
    * handle to cast to the concrete driver type.
    *
    * video_thread_get_ptr() already falls back to video_st->data when
    * the wrapper is absent, so this is a no-op in every other state. */
   return video_thread_get_ptr(video_st);
#else
   return video_st->data;
#endif
}


#if defined(HAVE_D3D9) && defined(HAVE_CG)
/* Either Direct3D 9 driver lends a core its device: d3d9_cg where it is
 * the one chosen, and where it is the only one */
static bool video_driver_d3d9_is_cg(void)
{
#ifdef HAVE_HLSL
   settings_t *settings = config_get_ptr();
   return settings
      && string_is_equal(settings->arrays.video_driver, "d3d9_cg");
#else
   return true;
#endif
}
#endif

video_driver_t *hw_render_context_driver(
      enum retro_hw_context_type type, int major, int minor)
{
   switch (type)
   {
      case RETRO_HW_CONTEXT_OPENGL_CORE:
#ifdef HAVE_GLCORE_DRIVER
         return &video_gl3;
#else
         break;
#endif
      case RETRO_HW_CONTEXT_OPENGL:
#ifdef HAVE_OPENGL
         return &video_gl2;
#else
         break;
#endif
      case RETRO_HW_CONTEXT_D3D10:
#if defined(HAVE_D3D10)
         return &video_d3d10;
#else
         break;
#endif
      case RETRO_HW_CONTEXT_D3D11:
#if defined(HAVE_D3D11)
         return &video_d3d11;
#else
         break;
#endif
      case RETRO_HW_CONTEXT_D3D12:
#if defined(HAVE_D3D12)
         return &video_d3d12;
#else
         break;
#endif
      case RETRO_HW_CONTEXT_D3D9:
#if defined(HAVE_D3D9) && defined(HAVE_CG)
         if (video_driver_d3d9_is_cg())
            return &video_d3d9_cg;
#endif
#if defined(HAVE_D3D9) && defined(HAVE_HLSL)
         return &video_d3d9_hlsl;
#else
         break;
#endif
#ifdef HAVE_GCM
      case RETRO_HW_CONTEXT_RSX:
         return &video_gcm;
#endif
#ifdef HAVE_DEKO3D
      case RETRO_HW_CONTEXT_DEKO3D:
         return &video_deko3d;
#endif
#ifdef HAVE_METAL
      case RETRO_HW_CONTEXT_METAL:
         return &video_metal;
#endif
      case RETRO_HW_CONTEXT_VULKAN:
#if defined(HAVE_VULKAN)
         return &video_vulkan;
#else
         break;
#endif
      default:
      case RETRO_HW_CONTEXT_NONE:
         break;
   }

   return NULL;
}

const char *hw_render_context_name(
      enum retro_hw_context_type type, int major, int minor)
{
#ifdef HAVE_GLCORE_DRIVER
   if (type == RETRO_HW_CONTEXT_OPENGL_CORE)
      return "glcore";
#endif
#ifdef HAVE_OPENGL
   switch (type)
   {
      case RETRO_HW_CONTEXT_OPENGLES2:
      case RETRO_HW_CONTEXT_OPENGLES3:
      case RETRO_HW_CONTEXT_OPENGLES_VERSION:
      case RETRO_HW_CONTEXT_OPENGL:
#ifndef HAVE_GLCORE_DRIVER
      case RETRO_HW_CONTEXT_OPENGL_CORE:
#endif
         return "gl";
      default:
         break;
   }
#endif
#ifdef HAVE_VULKAN
   if (type == RETRO_HW_CONTEXT_VULKAN)
      return "vulkan";
#endif
#if defined(HAVE_D3D9) && defined(HAVE_CG)
   if (type == RETRO_HW_CONTEXT_D3D9 && video_driver_d3d9_is_cg())
      return "d3d9_cg";
#endif
#if defined(HAVE_D3D9) && defined(HAVE_HLSL)
   if (type == RETRO_HW_CONTEXT_D3D9)
      return "d3d9_hlsl";
#endif
#ifdef HAVE_D3D10
   if (type == RETRO_HW_CONTEXT_D3D10)
      return "d3d10";
#endif
#ifdef HAVE_D3D11
   if (type == RETRO_HW_CONTEXT_D3D11)
      return "d3d11";
#endif
#ifdef HAVE_D3D12
   if (type == RETRO_HW_CONTEXT_D3D12)
      return "d3d12";
#endif
#ifdef HAVE_GCM
   if (type == RETRO_HW_CONTEXT_RSX)
      return "rsx";
#endif
#ifdef HAVE_DEKO3D
   if (type == RETRO_HW_CONTEXT_DEKO3D)
      return "deko3d";
#endif
#ifdef HAVE_METAL
   if (type == RETRO_HW_CONTEXT_METAL)
      return "metal";
#endif
   return "N/A";
}

static enum retro_hw_context_type hw_render_context_type(const char *s)
{
   /* Every test here is an exact match against a fixed name, so
    * string_is_equal() says what is meant and carries no length of
    * its own - the driver set is decided at build time, and on a
    * build with none of them a cached length has no reader. */
#ifdef HAVE_GLCORE_DRIVER
   if (string_is_equal(s, "glcore"))
      return RETRO_HW_CONTEXT_OPENGL_CORE;
#endif
#ifdef HAVE_OPENGL
   if (string_is_equal(s, "gl"))
      return RETRO_HW_CONTEXT_OPENGL;
#endif
#ifdef HAVE_VULKAN
   if (string_is_equal(s, "vulkan"))
      return RETRO_HW_CONTEXT_VULKAN;
#endif
#if defined(HAVE_D3D9) && defined(HAVE_CG)
   if (string_is_equal(s, "d3d9_cg"))
      return RETRO_HW_CONTEXT_D3D9;
#endif
#if defined(HAVE_D3D9) && defined(HAVE_HLSL)
   if (string_is_equal(s, "d3d9_hlsl"))
      return RETRO_HW_CONTEXT_D3D9;
#endif
#ifdef HAVE_D3D10
   if (string_is_equal(s, "d3d10"))
      return RETRO_HW_CONTEXT_D3D10;
#endif
#ifdef HAVE_D3D11
   if (string_is_equal(s, "d3d11"))
      return RETRO_HW_CONTEXT_D3D11;
#endif
#ifdef HAVE_D3D12
   if (string_is_equal(s, "d3d12"))
      return RETRO_HW_CONTEXT_D3D12;
#endif
#ifdef HAVE_GCM
   if (string_is_equal(s, "rsx"))
      return RETRO_HW_CONTEXT_RSX;
#endif
#ifdef HAVE_DEKO3D
   if (string_is_equal(s, "deko3d"))
      return RETRO_HW_CONTEXT_DEKO3D;
#endif
#ifdef HAVE_METAL
   if (string_is_equal(s, "metal"))
      return RETRO_HW_CONTEXT_METAL;
#endif
   return RETRO_HW_CONTEXT_NONE;
}

void video_driver_hdr_resolve(const settings_t *settings, const char *key,
      video_hdr_values_t *out)
{
#ifdef HAVE_VIDEO_WINDOWS
   unsigned i;
#endif
   out->paper_white_nits = settings->floats.video_hdr_paper_white_nits;
   out->menu_nits        = settings->floats.video_hdr_menu_nits;
   out->mode             = settings->uints.video_hdr_mode;
#ifdef HAVE_VIDEO_WINDOWS
   if (string_is_empty(key))
      return;
   for (i = 0; i < VIDEO_HDR_DISPLAYS_MAX; i++)
   {
      float paper, menu;
      if (!string_is_equal(settings->arrays.video_hdr_display_name[i], key))
         continue;
      switch (settings->uints.video_hdr_display_mode[i])
      {
         case VIDEO_HDR_DISPLAY_MODE_HDR10:
            out->mode = 1;
            break;
         case VIDEO_HDR_DISPLAY_MODE_SCRGB:
            out->mode = 2;
            break;
         case VIDEO_HDR_DISPLAY_MODE_OFF:
            out->mode = 0;
            break;
         default:
            break;
      }
      paper = settings->floats.video_hdr_display_paper_white_nits[i];
      menu  = settings->floats.video_hdr_display_menu_nits[i];
      if (paper > 0.0f)
         out->paper_white_nits = paper;
      if (menu > 0.0f)
         out->menu_nits        = menu;
      return;
   }
#else
   (void)key;
#endif
}

#ifdef HAVE_VIDEO_WINDOWS
int video_driver_hdr_display_slot(settings_t *settings, const char *key,
      const video_window_display_t *displays, unsigned count, bool create)
{
   int i = video_windows_key_slot(settings->arrays.video_hdr_display_name[0],
         sizeof(settings->arrays.video_hdr_display_name[0]),
         VIDEO_HDR_DISPLAYS_MAX, key, displays, count, create);
   if (     i < 0
         || string_is_equal(settings->arrays.video_hdr_display_name[i], key))
      return i;
   strlcpy(settings->arrays.video_hdr_display_name[i], key,
         sizeof(settings->arrays.video_hdr_display_name[i]));
   settings->uints.video_hdr_display_mode[i]             =
      VIDEO_HDR_DISPLAY_MODE_DEFAULT;
   settings->floats.video_hdr_display_paper_white_nits[i] = 0.0f;
   settings->floats.video_hdr_display_menu_nits[i]        = 0.0f;
   return i;
}
#endif

/* The remembered display's values; reads settings only */
static void video_driver_hdr_main_wanted(video_hdr_values_t *out)
{
   settings_t *settings = config_get_ptr();
#ifdef HAVE_VIDEO_WINDOWS
   video_driver_hdr_resolve(settings,
         settings->arrays.video_hdr_main_display, out);
#else
   video_driver_hdr_resolve(settings, NULL, out);
#endif
}

/* While a driver runs, the values the app thread gave it, so a thread
 * that asks compares no settings strings */
static void video_driver_hdr_main_now(video_hdr_values_t *out)
{
   const video_driver_state_t *video_st = &video_driver_st;
   if (video_st->data && video_st->hdr_main_set)
      *out = video_st->hdr_main;
   else
      video_driver_hdr_main_wanted(out);
}

const video_hdr_values_t *video_driver_hdr_main(void)
{
   retro_atomic_store_release_int(&video_driver_st.hdr_main_read, 1);
   return &video_driver_st.hdr_main;
}

unsigned video_driver_hdr_main_mode(void)
{
   return video_driver_st.hdr_main.mode;
}

#ifdef HAVE_VIDEO_WINDOWS
/* App thread: follow and return the main window's display in @displays.
 * Without a confirmed main display, keep the remembered key and return
 * NULL. A pending list's guess is not confirmation. */
static const video_window_display_t *video_driver_main_display_follow(
      const video_window_display_t *displays, unsigned count)
{
   unsigned i;
   settings_t *settings    = config_get_ptr();
   video_hdr_poll.followed = video_hdr_poll.displays;
   if (video_driver_window_displays_pending(&video_driver_st))
      return NULL;
   for (i = 0; i < count; i++)
   {
      char key[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
      if (!displays[i].own)
         continue;
      video_windows_display_key(displays, i, key, sizeof(key));
      if (!string_is_equal(key, settings->arrays.video_hdr_main_display))
      {
         strlcpy(settings->arrays.video_hdr_main_display, key,
               sizeof(settings->arrays.video_hdr_main_display));
         settings->flags |= SETTINGS_FLG_MODIFIED;
         /* A name change invalidates the main layout slot too. */
         video_hdr_poll.gen++;
         video_hdr_poll.display_log_pending = true;
      }
      return &displays[i];
   }
   return NULL;
}

/* App thread, before anything of a frame goes by the displays: takes
 * the one list the whole frame uses. It can be newer than the poll's. */
static void video_driver_window_displays_frame(
      video_driver_state_t *video_st)
{
   unsigned count;
   const video_window_display_t *displays =
      video_driver_take_window_displays(video_st, &count);
   if (video_hdr_poll.followed != video_hdr_poll.displays)
      video_driver_main_display_follow(displays, count);
}

/* App thread, on a presented frame: two screens to lay out ask for the
 * displays, until the core is unloaded */
static void video_driver_window_displays_want(
      video_driver_state_t *video_st)
{
   unsigned roots = video_views_roots(&video_st->views_core);
   if (     (roots & (roots - 1))
         && !retro_atomic_load_relaxed_int(&video_st->window_displays_wanted))
      retro_atomic_store_release_int(&video_st->window_displays_wanted, 1);
}
#endif

/* App thread: has the remembered display follow the main window's, and
 * returns its video_hdr_display_state: the list's where it knows, else
 * what the driver found */
static unsigned video_driver_hdr_main_follow(void)
{
   unsigned state = VIDEO_HDR_DISPLAY_UNKNOWN;
#ifdef HAVE_VIDEO_WINDOWS
   unsigned count;
   const video_window_display_t *displays =
      video_driver_borrow_window_displays(&count);
   const video_window_display_t *own      =
      video_driver_main_display_follow(displays, count);
   if (video_hdr_poll.display_log_pending)
   {
      video_hdr_poll.display_log_pending = false;
      RARCH_LOG("[Video] Main window display: \"%s\".\n",
            video_driver_main_display_key());
   }
   if (own && own->hdr_known)
      state = own->hdr ? VIDEO_HDR_DISPLAY_HDR : VIDEO_HDR_DISPLAY_SDR;
#endif
   if (state == VIDEO_HDR_DISPLAY_UNKNOWN)
      state = video_driver_hdr_display();
   return state;
}

static void video_driver_hdr_outcomes_clear(void)
{
   unsigned i;
   retro_atomic_store_release_int(&video_hdr_main_outcome, 0);
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX - 1; i++)
      retro_atomic_store_release_int(&video_hdr_window_outcome[i], 0);
}

void video_driver_set_hdr_main_outcome(unsigned word)
{
   retro_atomic_store_release_int(&video_hdr_main_outcome, (int)word);
}

unsigned video_driver_hdr_main_outcome(void)
{
   return (unsigned)retro_atomic_load_acquire_int(&video_hdr_main_outcome);
}

void video_driver_set_hdr_window_outcome(unsigned window, unsigned word)
{
   if (window && window < RETRO_VIDEO_VIEWS_MAX)
      retro_atomic_store_release_int(&video_hdr_window_outcome[window - 1],
            (int)word);
}

unsigned video_driver_hdr_window_outcome(unsigned window)
{
   if (!window || window >= RETRO_VIDEO_VIEWS_MAX)
      return 0;
   return (unsigned)retro_atomic_load_acquire_int(
         &video_hdr_window_outcome[window - 1]);
}

bool video_driver_hdr_main_held(void)
{
   return retro_atomic_load_acquire_int(&video_hdr_main_held) != 0;
}

void video_driver_hdr_main_adopt(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   unsigned mode                  = video_st->hdr_main.mode;
   video_st->hdr_main_cap         = video_driver_hdr_main_follow();
   video_driver_hdr_main_wanted(&video_st->hdr_main);
   if (video_st->hdr_main_held)
      video_st->hdr_main.mode = mode;
   video_st->hdr_main_held =
         video_st->pix_fmt == RETRO_PIXEL_FORMAT_HDR10_2101010
      || video_st->pix_fmt == RETRO_PIXEL_FORMAT_SCRGB_RGBA16F;
   retro_atomic_store_release_int(&video_hdr_main_held,
         video_st->hdr_main_held ? 1 : 0);
   video_st->hdr_main_set  = true;
   video_hdr_poll.valid    = false;
   video_hdr_poll.pending  = false;
   video_hdr_poll.gen++;
}

void video_driver_set_hdr_main_serves(unsigned serves)
{
   retro_atomic_store_release_int(&video_hdr_main_serves, (int)serves);
}

static bool video_driver_hdr_main_resolve(void)
{
   video_driver_state_t *video_st     = &video_driver_st;
   const video_poke_interface_t *poke = video_st->poke;
   video_hdr_values_t wanted;
   unsigned cap;
   if (!video_st->data || !video_st->hdr_main_set)
      return false;
   cap = video_driver_hdr_main_follow();
   video_driver_hdr_main_wanted(&wanted);
   if (wanted.paper_white_nits != video_st->hdr_main.paper_white_nits)
   {
      video_st->hdr_main.paper_white_nits = wanted.paper_white_nits;
      if (poke && poke->set_hdr_paper_white_nits)
         poke->set_hdr_paper_white_nits(video_st->data,
               wanted.paper_white_nits);
   }
   if (wanted.menu_nits != video_st->hdr_main.menu_nits)
   {
      video_st->hdr_main.menu_nits = wanted.menu_nits;
      if (poke && poke->set_hdr_menu_nits)
         poke->set_hdr_menu_nits(video_st->data, wanted.menu_nits);
   }
   /* Unknown at init: the first finding is what the driver started on */
   if (video_st->hdr_main_cap == VIDEO_HDR_DISPLAY_UNKNOWN)
      video_st->hdr_main_cap = cap;
   if (     video_st->hdr_main_held
         || !retro_atomic_load_acquire_int(&video_st->hdr_main_read))
      return false;
   if (wanted.mode != video_st->hdr_main.mode)
   {
      /* One the swapchain would be made in again is taken live, by the
       * frames from here on */
      if (!(retro_atomic_load_acquire_int(&video_hdr_main_serves)
               & (1 << wanted.mode)))
         return true;
      video_st->hdr_main.mode = wanted.mode;
   }
   return wanted.mode
      && cap != VIDEO_HDR_DISPLAY_UNKNOWN
      && cap != video_st->hdr_main_cap;
}

/* Bumps video_hdr_poll.gen when an HDR setting moved since the last
 * look: a compare of a few hundred bytes, no strings built */
static void video_driver_hdr_settings_look(const settings_t *settings)
{
   video_hdr_values_t globals;
   video_driver_hdr_resolve(settings, NULL, &globals);
   if (     video_hdr_poll.globals.mode == globals.mode
         && video_hdr_poll.globals.paper_white_nits
            == globals.paper_white_nits
         && video_hdr_poll.globals.menu_nits == globals.menu_nits
#ifdef HAVE_VIDEO_WINDOWS
         && !memcmp(video_hdr_poll.modes,
            settings->uints.video_hdr_display_mode,
            sizeof(video_hdr_poll.modes))
         && !memcmp(video_hdr_poll.papers,
            settings->floats.video_hdr_display_paper_white_nits,
            sizeof(video_hdr_poll.papers))
         && !memcmp(video_hdr_poll.menus,
            settings->floats.video_hdr_display_menu_nits,
            sizeof(video_hdr_poll.menus))
         && !memcmp(video_hdr_poll.names,
            settings->arrays.video_hdr_display_name,
            sizeof(video_hdr_poll.names))
         && !memcmp(video_hdr_poll.main_display,
            settings->arrays.video_hdr_main_display,
            sizeof(video_hdr_poll.main_display))
#endif
         )
      return;
   video_hdr_poll.globals = globals;
#ifdef HAVE_VIDEO_WINDOWS
   memcpy(video_hdr_poll.modes, settings->uints.video_hdr_display_mode,
         sizeof(video_hdr_poll.modes));
   memcpy(video_hdr_poll.papers,
         settings->floats.video_hdr_display_paper_white_nits,
         sizeof(video_hdr_poll.papers));
   memcpy(video_hdr_poll.menus,
         settings->floats.video_hdr_display_menu_nits,
         sizeof(video_hdr_poll.menus));
   memcpy(video_hdr_poll.names, settings->arrays.video_hdr_display_name,
         sizeof(video_hdr_poll.names));
   memcpy(video_hdr_poll.main_display,
         settings->arrays.video_hdr_main_display,
         sizeof(video_hdr_poll.main_display));
#endif
   video_hdr_poll.gen++;
}

bool video_driver_hdr_main_update(void)
{
   /* Asked again each frame by the poll until a reinit is made */
   video_hdr_poll.pending = video_driver_hdr_main_resolve();
   return video_hdr_poll.pending;
}

bool video_driver_hdr_main_poll(void)
{
   const video_driver_state_t *video_st = &video_driver_st;
   const settings_t *settings           = config_get_ptr();
   int found, serves, read;
#ifdef HAVE_VIDEO_WINDOWS
   unsigned count;
#endif
   if (!video_st->data || !video_st->hdr_main_set)
      return false;
#ifdef HAVE_VIDEO_WINDOWS
   /* Counts a new list in */
   video_driver_take_window_displays(&video_driver_st, &count);
#endif
   video_driver_hdr_settings_look(settings);
   found  = retro_atomic_load_acquire_int(&video_hdr_display_found);
   serves = retro_atomic_load_acquire_int(&video_hdr_main_serves);
   read   = retro_atomic_load_acquire_int(&video_st->hdr_main_read);
   if (     video_hdr_poll.valid
         && !video_hdr_poll.pending
         && video_hdr_poll.main_gen      == video_hdr_poll.gen
         && video_hdr_poll.main_displays == video_hdr_poll.displays
         && video_hdr_poll.found         == found
         && video_hdr_poll.serves        == serves
         && video_hdr_poll.read          == read
         && video_hdr_poll.held          == video_st->hdr_main_held)
      return false;
   video_hdr_poll.main_gen      = video_hdr_poll.gen;
   video_hdr_poll.main_displays = video_hdr_poll.displays;
   video_hdr_poll.found         = found;
   video_hdr_poll.serves        = serves;
   video_hdr_poll.read          = read;
   video_hdr_poll.held          = video_st->hdr_main_held;
   video_hdr_poll.valid         = true;
   return video_driver_hdr_main_update();
}

void video_driver_set_window_hdr_seen(bool seen)
{
   retro_atomic_store_release_int(&video_window_hdr_seen, seen ? 1 : 0);
}

bool video_driver_hdr_menu_offered(void)
{
#ifdef HAVE_VIDEO_WINDOWS
   unsigned i, count;
   const video_window_display_t *displays;
#endif
   if (video_driver_get_disp_flags() & VIDEO_FLAG_HDR_SUPPORT)
      return true;
#ifdef HAVE_VIDEO_WINDOWS
   if (retro_atomic_load_acquire_int(&video_window_hdr_seen))
      return true;
   displays = video_driver_borrow_window_displays(&count);
   for (i = 0; i < count; i++)
      if (displays[i].hdr)
         return true;
#endif
   return false;
}

bool video_driver_hdr_any_display_on(void)
{
   video_hdr_values_t values;
#ifdef HAVE_VIDEO_WINDOWS
   unsigned i, count;
   settings_t *settings = config_get_ptr();
   const video_window_display_t *displays =
      video_driver_borrow_window_displays(&count);
   for (i = 0; i < count; i++)
   {
      char key[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
      video_windows_display_key(displays, i, key, sizeof(key));
      video_driver_hdr_resolve(settings, key, &values);
      if (values.mode > 0)
         return true;
   }
   if (count)
      return false;
#endif
   video_driver_hdr_main_wanted(&values);
   return values.mode > 0;
}

/* string list stays owned by the caller and must be available at
 * all times after the video driver is inited */
/* Written by the context (the video thread when threaded), read by
 * the menu */
static retro_atomic_int_t video_display_peak_nits;
static retro_atomic_int_t video_hdr_output_mode;
static retro_atomic_int_t video_hdr_source_10bpc;
/* Kept across video driver teardown: cores ask from retro_load_game */
static retro_atomic_int_t video_display_dims;
static retro_atomic_int_t video_display_mm;

void video_driver_set_hdr_output_mode(unsigned mode)
{
   retro_atomic_store_release_int(&video_hdr_output_mode,
         mode <= 2 ? (int)mode : 0);
}

void video_driver_set_hdr_display(unsigned state)
{
   retro_atomic_store_release_int(&video_hdr_display_found, (int)state);
}

unsigned video_driver_hdr_display(void)
{
   return (unsigned)retro_atomic_load_acquire_int(&video_hdr_display_found);
}

bool video_driver_hdr10_source_allowed(void)
{
   video_hdr_values_t wanted;
   video_driver_hdr_main_wanted(&wanted);
   return wanted.mode > 0
      && video_driver_hdr_display() != VIDEO_HDR_DISPLAY_SDR;
}

static bool video_driver_fp16_source_in(unsigned mode);

/* The driver in front came up taking the core's FP16 scRGB frames as such,
 * see video_driver_fp16_refused_fallback(). Main thread. */
static bool video_fp16_source_taken;

bool video_driver_get_display_metadata(unsigned cmd, void *data)
{
   settings_t *settings = config_get_ptr();
   video_hdr_metadata_snapshot_t snapshot;
   video_hdr_values_t values;
   int source_10bpc = retro_atomic_load_acquire_int(&video_hdr_source_10bpc);
   memset(&snapshot, 0, sizeof(snapshot));
   if (!settings)
      return false;
   if (video_driver_get_ptr())
      snapshot.output_mode = (unsigned)retro_atomic_load_acquire_int(
            &video_hdr_output_mode);
   snapshot.source_formats = (source_10bpc
         ? source_10bpc == 2 : video_driver_supports_10bit_source())
      ? RETRO_HDR_SOURCE_FORMAT_HDR10_2101010 : 0;
   /* What the running session takes, for its core or a recorder */
   video_driver_hdr_main_now(&values);
   if (     video_driver_fp16_source_in(values.mode)
         || (video_fp16_source_taken && video_driver_get_ptr()))
      snapshot.source_formats |= RETRO_HDR_SOURCE_FORMAT_SCRGB_RGBA16F;
   snapshot.paper_white_nits = values.paper_white_nits;
   snapshot.max_nits         = video_driver_get_hdr_max_nits();
   snapshot.expand_gamut     = settings->uints.video_hdr_expand_gamut;
   snapshot.display_dims     = (unsigned)retro_atomic_load_acquire_int(
         &video_display_dims);
   snapshot.display_mm       = (unsigned)retro_atomic_load_acquire_int(
         &video_display_mm);
   return video_hdr_metadata_query(cmd, data, &snapshot);
}

/* Both axes or neither; the halves stay below the sign bit */
static unsigned video_driver_display_pair(unsigned dims)
{
   if (     !VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims)
         || VIDEO_SCALE_W(dims) > 0x7fffu)
      return 0;
   return dims;
}

static void video_driver_set_display_geometry(unsigned dims, unsigned mm)
{
   retro_atomic_store_release_int(&video_display_dims,
         (int)video_driver_display_pair(dims));
   retro_atomic_store_release_int(&video_display_mm,
         (int)video_driver_display_pair(mm));
}

void video_driver_set_display_peak_nits(float nits)
{
   retro_atomic_store_release_int(&video_display_peak_nits,
         nits > 0.0f ? (int)(nits + 0.5f) : 0);
}

unsigned video_driver_get_display_peak_nits(void)
{
   int v = retro_atomic_load_acquire_int(&video_display_peak_nits);
   return v > 0 ? (unsigned)v : 0;
}

/* The display's peak, where the user asked for it and it is known */
static unsigned video_driver_display_peak_in_use(void)
{
   settings_t *settings = config_get_ptr();
   if (!settings || !settings->bools.video_hdr_use_display_peak)
      return 0;
   return video_driver_get_display_peak_nits();
}

float video_driver_get_hdr_max_nits(void)
{
   settings_t *settings = config_get_ptr();
   unsigned display     = video_driver_display_peak_in_use();
   if (display)
      return (float)display;
   return settings ? settings->floats.video_hdr_max_nits : 0.0f;
}

float video_driver_hdr_metadata_peak(float driver_value)
{
   unsigned display = video_driver_display_peak_in_use();
   return display ? (float)display : driver_value;
}

/* The setting holding the device name an API's GPU index was chosen
 * as; NULL for an API without one. */
static char *video_driver_gpu_name_setting(enum gfx_ctx_api api)
{
   settings_t *settings = config_get_ptr();
   if (!settings)
      return NULL;
   switch (api)
   {
      case GFX_CTX_VULKAN_API:
         return settings->arrays.video_gpu_name_vulkan;
      case GFX_CTX_OPENGL_API:
      case GFX_CTX_OPENGL_ES_API:
         return settings->arrays.video_gpu_name_gl;
      case GFX_CTX_DIRECT3D10_API:
         return settings->arrays.video_gpu_name_d3d10;
      case GFX_CTX_DIRECT3D11_API:
         return settings->arrays.video_gpu_name_d3d11;
      case GFX_CTX_DIRECT3D12_API:
         return settings->arrays.video_gpu_name_d3d12;
      case GFX_CTX_METAL_API:
         return settings->arrays.video_gpu_name_metal;
      default:
         break;
   }
   return NULL;
}

const char *video_driver_gpu_device_name(enum gfx_ctx_api api, int index)
{
   const struct gfx_gpu_names *devices = video_driver_get_gpu_api_devices(api);
   return devices && index >= 0 && (size_t)index < devices->size
      ? gfx_gpu_name_at(devices, index) : NULL;
}

void video_driver_gpu_index_select(enum gfx_ctx_api api, int index)
{
   char *saved = video_driver_gpu_name_setting(api);
   const struct gfx_gpu_names *list = video_driver_get_gpu_api_devices(api);

   /* Past the list names no device; the saved one is still followed */
   if (!saved || (index > 0 && (!list || (size_t)index >= list->size)))
      return;
   strlcpy(saved, index > 0 ? gfx_gpu_name_at(list, index) : "",
         NAME_MAX_LENGTH);
   config_get_ptr()->flags |= SETTINGS_FLG_MODIFIED;
}

int video_driver_gpu_index_resolve(enum gfx_ctx_api api, int index,
      const struct gfx_gpu_names *list)
{
   size_t i;
   char *saved = video_driver_gpu_name_setting(api);

   if (!list || list->size < 1)
      return index;
   /* The default device is whatever the driver puts first */
   if (index <= 0)
   {
      if (saved)
         *saved = '\0';
      return 0;
   }
   if (saved && *saved)
   {
      const char *name;
      /* Still where it was */
      if (     index < (int)list->size
            && string_is_equal(gfx_gpu_name_at(list, index), saved))
         return index;
      /* Moved: follow the device, not the position */
      name = gfx_gpu_name_at(list, 0);
      for (i = 0; i < list->size; i++, name += strlen(name) + 1)
         if (string_is_equal(name, saved))
         {
            RARCH_WARN("[Video] GPU \"%s\" is now #%u, not #%d; using it.\n",
                  saved, (unsigned)i, index);
            return (int)i;
         }
      RARCH_WARN("[Video] GPU \"%s\" is gone; using the first device found.\n",
            saved);
      *saved = '\0';
      return 0;
   }
   /* Chosen before the name was kept, or by hand: take it as it is and
    * remember what it named */
   if (index < (int)list->size)
   {
      if (saved)
         strlcpy(saved, gfx_gpu_name_at(list, index), NAME_MAX_LENGTH);
      return index;
   }
   RARCH_WARN("[Video] GPU index %d is past the %u device(s) there are; using the first.\n",
         index, (unsigned)list->size);
   return 0;
}

void video_driver_set_gpu_api_devices(
      enum gfx_ctx_api api, const struct gfx_gpu_names *list)
{
   int i;

   for (i = 0; i < (int)ARRAY_SIZE(gpu_map); i++)
   {
      if (api == gpu_map[i].api)
      {
         gpu_map[i].list = list;
         break;
      }
   }
}

const struct gfx_gpu_names *video_driver_get_gpu_api_devices(enum gfx_ctx_api api)
{
   int i;

   for (i = 0; i < (int)ARRAY_SIZE(gpu_map); i++)
   {
      if (api == gpu_map[i].api)
         return gpu_map[i].list;
   }

   return NULL;
}

const char *pixel_format_name(enum retro_pixel_format pix_fmt)
{
   switch (pix_fmt)
   {
      case RETRO_PIXEL_FORMAT_0RGB1555:
         return "0RGB1555";
      case RETRO_PIXEL_FORMAT_XRGB8888:
         return "XRGB8888";
      case RETRO_PIXEL_FORMAT_RGB565:
         return "RGB565";
      case RETRO_PIXEL_FORMAT_XRGB2101010:
         return "XRGB2101010";
      case RETRO_PIXEL_FORMAT_HDR10_2101010:
         return "HDR10_2101010";
      case RETRO_PIXEL_FORMAT_SCRGB_RGBA16F:
         return "SCRGB_RGBA16F";
      case RETRO_PIXEL_FORMAT_UNKNOWN:
      default:
         return "UNKNOWN";
   }
}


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
      int mouse_x,           int mouse_y,
      uint32_t *res_pos,     uint32_t *res_screen_pos,
      bool report_oob)
{
   int norm_vp_width         = (int)VIDEO_SCALE_W(vp->dims);
   int norm_vp_height        = (int)VIDEO_SCALE_H(vp->dims);
   int norm_full_vp_width    = (int)VIDEO_SCALE_W(vp->full_dims);
   int norm_full_vp_height   = (int)VIDEO_SCALE_H(vp->full_dims);
   int scaled_screen_x       = -0x8000; /* OOB */
   int scaled_screen_y       = -0x8000; /* OOB */
   int scaled_x              = -0x8000; /* OOB */
   int scaled_y              = -0x8000; /* OOB */
   if (   (norm_vp_width       <= 0)
       || (norm_vp_height      <= 0)
       || (norm_full_vp_width  <= 0)
       || (norm_full_vp_height <= 0))
      return false;

   /* The conditions may look a bit unnecessarily complex, *
    * but there are following edge cases to consider:      *
    * - 0 should map to -0x7fff (not -0x8000)              *
    * - edge (vp_width -1) should map to 0x7fff            *
    * This should make it possible to hit the edges on all *
    * screen resolutions, even when pointer cannot be      *
    * moved offscreen. */

   if (mouse_x > 0 && mouse_x < norm_full_vp_width)
      scaled_screen_x = (int)(((unsigned)mouse_x * 0xffffu)
            / (unsigned)(norm_full_vp_width - 1)) - 0x8000;
   else if (mouse_x == 0)
      scaled_screen_x = -0x7fff;

   if (mouse_y > 0 && mouse_y < norm_full_vp_height)
      scaled_screen_y = (int)(((unsigned)mouse_y * 0xffffu)
            / (unsigned)(norm_full_vp_height - 1)) - 0x8000;
   else if (mouse_y == 0)
      scaled_screen_y = -0x7fff;

   {
      video_driver_state_t *video_st     = &video_driver_st;
      const video_views_layout_t *layout = video_driver_get_views_layout();
      /* A window that shows no screen: off-screen, confined too */
      if (layout && !layout->num_placements)
      {
         *res_pos        = VIDEO_POS_PACK(-0x8000, -0x8000);
         *res_screen_pos = VIDEO_POS_PACK(scaled_screen_x, scaled_screen_y);
         return true;
      }
      if (layout)
      {
         int x = mouse_x, y = mouse_y;
         unsigned drawn = layout->offscreen
            ? layout->areas[0].dims : layout->canvas_dims;
         unsigned requested = video_st->views_layout_key.dims;
         /* A large window can show a stack from a smaller canvas.
          * Full side-by-side still uses both halves for input. */
         if (VIDEO_SCALE_W(drawn) < VIDEO_SCALE_W(requested))
            x = (int)floor((double)x * VIDEO_SCALE_W(drawn) / norm_full_vp_width);
         if (VIDEO_SCALE_H(drawn) < VIDEO_SCALE_H(requested))
            y = (int)floor((double)y * VIDEO_SCALE_H(drawn) / norm_full_vp_height);
         if (video_views_map_point(layout, &video_st->views_core,
                  video_st->views_frame_dims, x, y, report_oob, res_pos))
         {
            *res_screen_pos = VIDEO_POS_PACK(scaled_screen_x, scaled_screen_y);
            return true;
         }
      }
   }

   mouse_x           -= VIDEO_POS_X(vp->pos);
   mouse_y           -= VIDEO_POS_Y(vp->pos);

   if (mouse_x > 0 && mouse_x < norm_vp_width)
      scaled_x        = (int)(((unsigned)mouse_x * 0xffffu)
            / (unsigned)(norm_vp_width - 1)) - 0x8000;
   else if (mouse_x == 0)
      scaled_x        = -0x7fff;
   else if (!report_oob)
   {
      if (mouse_x < 0)
         scaled_x = -0x7fff;
      else
         scaled_x =  0x7fff;
   }

   if (mouse_y > 0 && mouse_y < norm_vp_height)
      scaled_y        = (int)(((unsigned)mouse_y * 0xffffu)
            / (unsigned)(norm_vp_height - 1)) - 0x8000;
   else if (mouse_y == 0)
      scaled_y        = -0x7fff;
   else if (!report_oob)
   {
      if (mouse_y < 0)
         scaled_y = -0x7fff;
      else
         scaled_y =  0x7fff;
   }

   /* Views fallback draws the packed frame whole in the viewport. A
    * confined point is tested where it was clamped to. */
   if (video_driver_st.views_fallback)
   {
      int px = mouse_x < 0 ? 0 : MIN(mouse_x, norm_vp_width  - 1);
      int py = mouse_y < 0 ? 0 : MIN(mouse_y, norm_vp_height - 1);
      if (     (!report_oob || (px == mouse_x && py == mouse_y))
            && video_views_point_no_input(&video_driver_st.views_core,
               (int)((unsigned)px
                  * VIDEO_SCALE_W(video_driver_st.views_frame_dims)
                  / (unsigned)norm_vp_width),
               (int)((unsigned)py
                  * VIDEO_SCALE_H(video_driver_st.views_frame_dims)
                  / (unsigned)norm_vp_height)))
      {
         scaled_x = -0x8000;
         scaled_y = -0x8000;
      }
   }

   *res_pos           = VIDEO_POS_PACK(scaled_x, scaled_y);
   *res_screen_pos    = VIDEO_POS_PACK(scaled_screen_x, scaled_screen_y);
   return true;
}

static void video_monitor_compute_fps_statistics(uint64_t
      frame_time_count)
{
   double        avg_fps       = 0.0;
   double        stddev        = 0.0;
   unsigned        samples     = 0;

   if (frame_time_count <
         (2 * MEASURE_FRAME_TIME_SAMPLES_COUNT))
   {
      RARCH_DBG(
            "[Video] Does not have enough samples for monitor refresh rate"
            " estimation. Requires to run for at least %u frames.\n",
            2 * MEASURE_FRAME_TIME_SAMPLES_COUNT);
      return;
   }

   if (video_monitor_fps_statistics(&avg_fps, &stddev, &samples))
   {
      RARCH_DBG(
            "[Video] Average monitor Hz: %.6f Hz. (%.3f %% frame time"
            " deviation, based on %u last samples).\n",
            avg_fps, 100.0f * stddev, samples);
   }
}

void video_monitor_set_refresh_rate(float hz)
{
   size_t _len;
   char msg[256];
   char rate[8];
   settings_t        *settings = config_get_ptr();

   /* Avoid message spamming if there is no change. */
   if (settings->floats.video_refresh_rate == hz)
      return;

   snprintf(rate, sizeof(rate), "%.3f", hz);
   _len = snprintf(msg, sizeof(msg),
      msg_hash_to_str(MSG_VIDEO_REFRESH_RATE_CHANGED), rate);

   /* Message is visible for twice the usual duration */
   /* as modeswitch will cause monitors to go blank for a while */
   if (settings->bools.notification_show_refresh_rate)
      runloop_msg_queue_push(msg, _len, 2, 360, false, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   RARCH_LOG("[Video] %s\n", msg);

   configuration_set_float(settings,
         settings->floats.video_refresh_rate,
         hz);
}

void video_driver_force_fallback(const char *driver)
{
   settings_t *settings        = config_get_ptr();
   ui_msg_window_t *msg_window = NULL;

   configuration_set_string(settings,
         settings->arrays.video_driver,
         driver);

   command_event(CMD_EVENT_MENU_SAVE_CURRENT_CONFIG, NULL);

   /* Desktop Windows, which __WINRT__ not being defined says. This
    * also asked that WINAPI_FAMILY not be defined, which <windows.h>
    * defines in every build: so on the desktop there was no message,
    * and a driver that fell back to another - OpenGL too old for the
    * one chosen, Direct3D 11 not there - closed RetroArch without a
    * word, to start with the other driver the next time. */
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
   /* UI companion driver is not inited yet, just call into it directly */
   msg_window = &ui_msg_window_win32;
#endif

   if (msg_window)
   {
      char text[128];
      ui_msg_window_state window_state;
      const char *title    = msg_hash_to_str(MSG_ERROR);
      text[0]              = '\0';

      snprintf(text, sizeof(text),
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_DRIVER_FALLBACK),
         driver);

      window_state.buttons = UI_MSG_WINDOW_OK;
      window_state.text    = (char*)text;
      window_state.title   = (char*)title;
      window_state.window  = NULL;

      msg_window->error(&window_state);
   }
   exit(1);
}

static bool get_metrics_null(void *data, enum display_metric_types type,
      float *value) { return false; }

static bool video_context_driver_get_metrics_null(
      void *data, enum display_metric_types type,
      float *value) { return false; }

void video_context_driver_destroy(gfx_ctx_driver_t *ctx_driver)
{
   /* A driver such as D3D12 need not install a replacement context.
    * Drop every hook, including presentable: querying a destroyed
    * swapchain would keep the runloop in its no-window sleep. */
   if (ctx_driver)
   {
      memset(ctx_driver, 0, sizeof(*ctx_driver));
      ctx_driver->get_metrics = video_context_driver_get_metrics_null;
   }
}

const gfx_ctx_driver_t *video_context_driver_init(
      bool core_set_shared_context,
      settings_t *settings,
      void *data,
      const gfx_ctx_driver_t *ctx,
      const char *ident,
      enum gfx_ctx_api api, unsigned major,
      unsigned minor, bool hw_render_ctx,
      void **ctx_data)
{
   if (!ctx->bind_api(data, api, major, minor))
   {
      RARCH_WARN("[Video] Failed to bind API (#%u, version %u.%u)"
            " on context driver \"%s\".\n",
            (unsigned)api, major, minor, ctx->ident);

      return NULL;
   }

   if (!(*ctx_data = ctx->init(data)))
      return NULL;

   if (ctx->bind_hw_render)
   {
      bool  video_shared_context  =
         settings->bools.video_shared_context || core_set_shared_context;
#ifdef HAVE_THREADS
      /* The wrapper's ring gives an OpenGL core a context of its own
       * on the main thread: that is the shared context, forced on -
       * except on a context that has none to give (one GL context per
       * process), where the ring hands the driver's own between the
       * threads and a second context must not be made. */
      if (video_driver_thread_wrapper_active() && video_thread_hw_allowed())
         video_shared_context = true;
#endif
      if (     ctx->get_flags
            && BIT32_GET(ctx->get_flags(*ctx_data), GFX_CTX_FLAGS_NO_SHARED_CONTEXT))
         video_shared_context = false;

      ctx->bind_hw_render(*ctx_data,
            video_shared_context && hw_render_ctx);
   }

   return ctx;
}

/**
 * config_get_video_driver_options:
 *
 * Get an enumerated list of all video driver names, separated by '|'.
 *
 * Returns: string listing of all video driver names, separated by '|'.
 **/
const char* config_get_video_driver_options(void)
{
   return char_list_new_special(STRING_LIST_VIDEO_DRIVERS, NULL);
}

static void video_driver_pixel_converter_free(video_pixel_scaler_t *scalr)
{
   if (!scalr)
      return;

   if (scalr->scaler)
   {
      scaler_ctx_gen_reset(scalr->scaler);
      free(scalr->scaler);
   }
   if (scalr->scaler_out)
      free(scalr->scaler_out);

   scalr->scaler     = NULL;
   scalr->scaler_out = NULL;

   free(scalr);
}

static video_pixel_scaler_t *video_driver_pixel_converter_init(
      const enum retro_pixel_format video_driver_pix_fmt,
      struct retro_hw_render_callback *hwr,
      unsigned size)
{
   void *scalr_out                      = NULL;
   video_pixel_scaler_t          *scalr = NULL;
   struct scaler_ctx        *scalr_ctx  = NULL;

   /* If pixel format is not 0RGB1555, we don't need to do
    * any internal pixel conversion. */
   if (video_driver_pix_fmt != RETRO_PIXEL_FORMAT_0RGB1555)
      return NULL;

   /* No need to perform pixel conversion for HW rendering contexts. */
   if (hwr && hwr->context_type != RETRO_HW_CONTEXT_NONE)
      return NULL;

   RARCH_WARN("[Video] 0RGB1555 pixel format is deprecated,"
         " and will be slower. For 15/16-bit, RGB565"
         " format is preferred.\n");

   if (!(scalr = (video_pixel_scaler_t*)malloc(sizeof(*scalr))))
      goto error;

   scalr->scaler                            = NULL;
   scalr->scaler_out                        = NULL;

   if (!(scalr_ctx = (struct scaler_ctx*)calloc(1, sizeof(*scalr_ctx))))
      goto error;

   scalr->scaler                            = scalr_ctx;
   scalr->scaler->scaler_type               = SCALER_TYPE_POINT;
   scalr->scaler->in_fmt                    = SCALER_FMT_0RGB1555;
   /* TODO/FIXME: Pick either ARGB8888 or RGB565 depending on driver. */
   scalr->scaler->out_fmt                   = SCALER_FMT_RGB565;

   if (!scaler_ctx_gen_filter(scalr_ctx))
      goto error;

   if (!(scalr_out = calloc(size * size, sizeof(uint16_t))))
      goto error;

   scalr->scaler_out                        = scalr_out;

   return scalr;

error:
   video_driver_pixel_converter_free(scalr);
#ifdef HAVE_VIDEO_FILTER
   video_driver_filter_free();
#endif
   return NULL;
}

/* For a viewport resized while it is recorded, main thread */
static record_fit_t recording_fit;

void video_driver_gpu_record_deinit(void)
{
   video_driver_state_t *video_st = &video_driver_st;
#ifdef HAVE_THREADS
   if (video_st->thread_wrapper_active)
      video_thread_record_stop(video_st->data);
#endif
   if (video_st->record_gpu_buffer)
      free(video_st->record_gpu_buffer);
   video_st->record_gpu_buffer = NULL;
   video_st->record_gpu_size   = 0;
   record_fit_free(&recording_fit);
}

/* Main thread GPU readback while recording, for perfcnt_enable. */
static struct retro_perf_counter record_perf_readback = {0};

/* BGR24 pixels to B,G,R,X. @dst may be @src: walked from the end, each
 * pixel is read before anything is written over it. */
VIDEO_NOINLINE static void recording_bgr24_to_bgrx(uint8_t *dst,
      const uint8_t *src, size_t area)
{
   size_t i = area;
   while (i--)
   {
      uint8_t b      = src[3 * i + 0];
      uint8_t g      = src[3 * i + 1];
      uint8_t r      = src[3 * i + 2];
      dst[4 * i + 0] = b;
      dst[4 * i + 1] = g;
      dst[4 * i + 2] = r;
      dst[4 * i + 3] = 0xff;
   }
}

/* A viewport resized since, read back and scaled to where the recorder
 * keeps its frame. The source is ready, from record_fit_source(). */
static bool recording_read_fit(void *data, uint8_t *buffer,
      bool is_idle, bool *bottom_up)
{
   if (!video_driver_st.current_video->read_viewport_bgrx(data,
            recording_fit.source, is_idle, bottom_up))
      return false;
   record_fit_scale(&recording_fit, buffer);
   return true;
}

/* Whether an XRGB2101010 core's frames go to the driver as they are */
static bool video_driver_shows_10bit(const video_driver_state_t *video_st)
{
   return video_st->source_10bit
      && (  video_st->source_10bit_sdr
         || video_driver_test_all_flags(GFX_CTX_FLAGS_SCREEN_10BPC_SOURCE));
}

/* A 10-bit frame, narrowed to where the recorder keeps it */
static bool recording_read_xrgb2101010(void *data, uint8_t *buffer,
      bool is_idle, bool *bottom_up)
{
   const struct record_video_data *vid = (const struct record_video_data*)data;
   (void)is_idle;
   *bottom_up = false;
   video_driver_convert_xrgb2101010_into(buffer, vid->data, vid->dims,
         vid->pitch, VIDEO_SCALE_W(vid->dims) * sizeof(uint32_t));
   return true;
}

/* @perf: the main thread's perfcnt_enable, read by the caller */
static void recording_dump_frame(
      const void *data, unsigned dims, size_t pitch, bool is_idle,
      bool perf)
{
   struct record_video_data ffemu_data;
   video_driver_state_t *video_st   = &video_driver_st;
   const video_driver_t *vid        = video_st->current_video;
   recording_state_t *record_st     = recording_state_get_ptr();

   ffemu_data.data     = data;
   ffemu_data.dims     = dims;
   ffemu_data.pitch    = (int)pitch;
   ffemu_data.is_dupe  = false;
   ffemu_data.rgba    = false;

   if (video_st->record_gpu_size)
   {
      const uint8_t *gpu_frame = video_st->record_gpu_buffer;
      bool bottom_up           = true;
#ifdef HAVE_THREADS
      int taken = -2;
      /* The wrapper reads back on its own thread, in the format the
       * recording was opened for. */
      if (video_st->thread_wrapper_active)
         taken = video_thread_record_take(video_st->data,
               record_st->gpu_dims, record_st->gpu_bgrx,
               record_st->driver->push_video_lend != NULL, &ffemu_data);
      if (taken == -1)
         return;
      if (!taken)
      {
         ffemu_data.is_dupe = true;
         record_st->driver->push_video(record_st->data, &ffemu_data);
         return;
      }
      if (taken == -2)
#endif
      {
         struct video_viewport vp;
         uint8_t *read_to = NULL;
         bool ok;

         vp.pos                      = VIDEO_POS_PACK(0, 0);
         vp.dims                     = 0;
         vp.full_dims                = 0;

         if (vid && vid->viewport_info && video_st->data)
            vid->viewport_info(video_st->data, &vp);

         if (!VIDEO_SCALE_W(vp.dims) || !VIDEO_SCALE_H(vp.dims))
         {
            RARCH_WARN("[Recording] %s\n",
                  msg_hash_to_str(MSG_VIEWPORT_SIZE_CALCULATION_FAILED));
            video_driver_gpu_record_deinit();
            recording_dump_frame(data, dims, pitch, is_idle, perf);
            return;
         }

         /* Resized since: scaled to what the recording was opened at */
         if (     vp.dims != record_st->gpu_dims
               && !(read_to = record_fit_source(&recording_fit, vp.dims,
                     record_st->gpu_dims, record_st->gpu_bgrx)))
         {
            const char *_msg =
               msg_hash_to_str(MSG_RECORDING_TERMINATED_DUE_TO_RESIZE);
            RARCH_WARN("[Recording] %s\n", _msg);

            runloop_msg_queue_push(_msg, strlen(_msg), 1, 180, true,
                  NULL, MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
            command_event(CMD_EVENT_RECORD_DEINIT, NULL);
            return;
         }

         /* Big bottleneck.
          * Since we might need to do read-backs asynchronously,
          * it might take 3-4 times before this returns true. */
         performance_counter_init(record_perf_readback, "record_readback");
         performance_counter_start_plus(perf, record_perf_readback);
         /* Read by the encoder where the driver has it */
         if (     !read_to && record_st->gpu_bgrx
               && record_st->driver->push_video_lend
#ifdef HAVE_THREADS
               && !video_st->thread_wrapper_active
#endif
               && video_st->poke && video_st->poke->record_acquire)
         {
            struct record_video_lease lease;
            if (video_st->poke->record_acquire(video_st->data, vp.dims, true,
                     &ffemu_data, &lease))
            {
               performance_counter_stop_plus(perf, record_perf_readback);
               if (!ffemu_data.data)
                  return;
               ffemu_data.dims = vp.dims;
               if (!record_st->driver->push_video_lend(record_st->data,
                        &ffemu_data, &lease))
               {
                  record_st->driver->push_video(record_st->data, &ffemu_data);
                  lease.done(lease.owner, lease.slot);
               }
               return;
            }
         }
         if (record_st->gpu_bgrx && vid->read_viewport_bgrx
               && record_st->driver->push_video_readback
               && record_st->driver->push_video_readback(record_st->data,
                  record_st->gpu_dims, video_st->data,
                  read_to ? recording_read_fit : vid->read_viewport_bgrx,
                  is_idle))
         {
            performance_counter_stop_plus(perf, record_perf_readback);
            return;
         }

         if (!gpu_frame)
         {
            video_st->record_gpu_buffer = (uint8_t*)malloc(video_st->record_gpu_size);
            gpu_frame = video_st->record_gpu_buffer;
            if (!gpu_frame)
            {
               performance_counter_stop_plus(perf, record_perf_readback);
               RARCH_ERR("[Recording] Failed to allocate viewport buffer.\n");
               command_event(CMD_EVENT_RECORD_DEINIT, NULL);
               return;
            }
         }
         if (!read_to)
            read_to = video_st->record_gpu_buffer;
         if (record_st->gpu_bgrx && vid->read_viewport_bgrx)
            ok = vid->read_viewport_bgrx(video_st->data, read_to, is_idle,
                  &bottom_up);
         else
         {
            /* Widen BGR24 in place for a recording opened at 32 bits. */
            ok = vid->read_viewport
               && vid->read_viewport(video_st->data, read_to, is_idle);
            if (ok && record_st->gpu_bgrx)
               recording_bgr24_to_bgrx(read_to, read_to,
                     VIDEO_SCALE_AREA(vp.dims));
         }
         if (ok && read_to != video_st->record_gpu_buffer)
            record_fit_scale(&recording_fit, video_st->record_gpu_buffer);
         performance_counter_stop_plus(perf, record_perf_readback);
         if (!ok)
            return;

         ffemu_data.dims   = record_st->gpu_dims;
         ffemu_data.pitch  = (int)(VIDEO_SCALE_W(ffemu_data.dims)
               * (record_st->gpu_bgrx ? 4 : 3));
         ffemu_data.data   = gpu_frame;
         if (bottom_up)
         {
            ffemu_data.data  = gpu_frame
               + (VIDEO_SCALE_H(ffemu_data.dims) - 1) * ffemu_data.pitch;
            ffemu_data.pitch = -ffemu_data.pitch;
         }
      }

#ifdef HAVE_THREADS
      if (taken == 1 && record_st->driver->push_video_lend)
      {
         struct record_video_lease lease;
         if (video_thread_record_lend(video_st->data, &lease))
         {
            if (!record_st->driver->push_video_lend(record_st->data,
                     &ffemu_data, &lease))
            {
               record_st->driver->push_video(record_st->data, &ffemu_data);
               lease.done(lease.owner, lease.slot);
            }
            return;
         }
      }
#endif
   }
   else
   {
      ffemu_data.is_dupe = !data;
      /* Still as the core made it where the driver shows 10 bits */
      if (     data && data != RETRO_HW_FRAME_BUFFER_VALID
            && video_st->pix_fmt == RETRO_PIXEL_FORMAT_XRGB2101010
            && video_driver_shows_10bit(video_st))
      {
         const void *narrow;
         size_t narrow_pitch = pitch;
         if (     record_st->driver->push_video_readback
               && record_st->driver->push_video_readback(record_st->data,
                  dims, &ffemu_data, recording_read_xrgb2101010, is_idle))
            return;
         if (!(narrow = video_driver_convert_xrgb2101010(video_st, data,
                     dims, pitch, &narrow_pitch)))
            return;
         ffemu_data.data  = narrow;
         ffemu_data.pitch = (int)narrow_pitch;
      }
   }

   record_st->driver->push_video(record_st->data, &ffemu_data);
}

const char *video_display_server_get_ident(void)
{
   void *data;
   const video_display_server_t *s = video_display_server_modes(&data);
   if (s)
      return s->ident;
   return FILE_PATH_UNKNOWN;
}

static unsigned video_display_server_metric_pair(
      enum display_metric_types w_type, enum display_metric_types h_type)
{
   float w = 0.0f, h = 0.0f;
   if (     !video_display_server_get_metrics(w_type, &w)
         || !video_display_server_get_metrics(h_type, &h)
         || w < 1.0f || h < 1.0f)
      return 0;
   return VIDEO_SCALE_PACK(w + 0.5f, h + 0.5f);
}

static void *video_display_server_init_internal(enum rarch_display_type type)
{
   video_driver_state_t *video_st = &video_driver_st;
#if defined(HAVE_SDL2) || defined(HAVE_SDL3)
   settings_t *settings           = config_get_ptr();
   retro_atomic_store_release_int(&video_sdl_display_server_mode,
         settings ? (int)settings->uints.video_sdl_display_server : 0);
#endif

   /* Reuse when already and still running */
   if (current_display_server && runloop_is_inited())
      return video_st->current_display_server_data;

#if defined(HAVE_WAYLAND)
   /* dispserv_wl keeps a Wayland connection of its own, whatever window
    * the video driver makes, so the one the early init set up serves the
    * driver's session as it is; making it again would only reconnect
    * and report the DRM lease a second time. */
   if (     type == RARCH_DISPLAY_WAYLAND
         && current_display_server == &dispserv_wl
         && video_st->current_display_server_data)
   {
      RARCH_LOG("[Video] Found display server: \"%s\".\n",
            dispserv_wl.ident);
      /* The early init runs before the log is on; now it is */
      if (verbosity_is_enabled())
         wl_display_server_report_lease(video_st->current_display_server_data);
      return video_st->current_display_server_data;
   }
#endif

   video_display_server_destroy();

   switch (type)
   {
      case RARCH_DISPLAY_WIN32:
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
         current_display_server = &dispserv_win32;
#elif defined(__WINRT__)
         current_display_server = &dispserv_uwp;
#endif
         break;
      case RARCH_DISPLAY_X11:
#if defined(HAVE_X11)
         current_display_server = &dispserv_x11;
#endif
         break;
      case RARCH_DISPLAY_WAYLAND:
#if defined(HAVE_WAYLAND)
         current_display_server = &dispserv_wl;
#endif
         break;
      case RARCH_DISPLAY_KMS:
#if defined(HAVE_KMS)
         current_display_server = &dispserv_kms;
#endif
         break;
      case RARCH_DISPLAY_VIDEOCORE:
#if defined(HAVE_VIDEOCORE)
         current_display_server = &dispserv_videocore;
#endif
         break;
      case RARCH_DISPLAY_OSX:
#if defined(__APPLE__)
         current_display_server = &dispserv_apple;
#endif
         break;
      default:
#if defined(ANDROID)
         current_display_server = &dispserv_android;
#elif defined(__APPLE__)
         current_display_server = &dispserv_apple;
#elif defined(GEKKO)
         current_display_server = &dispserv_gx;
#elif defined(__PS3__)
         current_display_server = &dispserv_ps3;
#else
         current_display_server = &dispserv_null;
#endif
         break;
   }

   if (current_display_server)
   {
      if (current_display_server->init)
         video_st->current_display_server_data = current_display_server->init();

      if (current_display_server->ident && *current_display_server->ident)
      {
         RARCH_LOG("[Video] Found display server: \"%s\".\n",
               current_display_server->ident);
      }
#if defined(HAVE_WAYLAND)
      /* Its DRM lease report is only a log line: made where the log
       * is on, so an init before that leaves it to the next one */
      if (     current_display_server == &dispserv_wl
            && verbosity_is_enabled())
         wl_display_server_report_lease(video_st->current_display_server_data);
#endif
   }

   video_st->initial_screen_orientation =
      video_display_server_get_screen_orientation();
   video_st->current_screen_orientation =
      video_st->initial_screen_orientation;

   return video_st->current_display_server_data;
}

void *video_display_server_init(enum rarch_display_type type)
{
   void *data    = video_display_server_init_internal(type);
   unsigned dims = video_display_server_metric_pair(
         DISPLAY_METRIC_PIXEL_WIDTH, DISPLAY_METRIC_PIXEL_HEIGHT);
   unsigned mm   = video_display_server_metric_pair(
         DISPLAY_METRIC_MM_WIDTH, DISPLAY_METRIC_MM_HEIGHT);
   /* A server that cannot say (the null one a null or headless video
    * driver brings up) leaves what the last one reported */
   if (dims)
      video_driver_set_display_geometry(dims, mm);
   return data;
}

void video_display_server_media_refresh(unsigned num, unsigned den)
{
   void *data;
   const video_display_server_t *server;
   bool changed = retro_atomic_exchange_int(&video_media_refresh_output_changed, 0) != 0;
#if defined(HAVE_X11) && defined(HAVE_XRANDR)
   int serial;
#endif
   if (!num || !den)
   {
      gfx_media_display_owner_reset(&video_media_refresh_owner);
      return;
   }
#if defined(HAVE_X11) && defined(HAVE_XRANDR)
   serial = retro_atomic_load_acquire_int(&g_x11_refresh_serial);
   if (serial != video_media_x11_serial)
   {
      video_media_x11_serial = serial;
      video_driver_st.window_refresh_known = false;
      changed = true;
   }
#endif
   server = video_display_server_modes(&data);
   gfx_media_display_owner_update(&video_media_refresh_owner,
         server, data, num, den, changed);
}

void video_display_server_destroy(void)
{
   video_driver_state_t *video_st                 = &video_driver_st;
   const enum rotation initial_screen_orientation = video_st->initial_screen_orientation;
   const enum rotation current_screen_orientation = video_st->current_screen_orientation;

   video_display_server_media_refresh(0, 0);
   if (initial_screen_orientation != current_screen_orientation)
      video_display_server_set_screen_orientation(initial_screen_orientation);

   if (current_display_server && (current_display_server != &dispserv_null))
      if (video_st->current_display_server_data)
      {
#if defined(HAVE_MODELINE)
         crt_switch_display_server_lost(&video_st->crt_switch_st,
               video_st->current_display_server_data);
#endif
         current_display_server->destroy(video_st->current_display_server_data);
      }
   /* The server's data is freed by its destroy; the pointer used to
    * outlive it, and the next destroy - retroarch_deinit_drivers() at
    * exit, after a reinit had already replaced the server - handed the
    * Win32 server a freed struct. Cleared here, a second destroy is a
    * no-op and the next init makes a new server. */
   video_st->current_display_server_data = NULL;
   current_display_server                = NULL;
#if defined(HAVE_SDL2) || defined(HAVE_SDL3)
   if (sdl_display_server_data)
   {
      dispserv_sdl.destroy(sdl_display_server_data);
      sdl_display_server_data = NULL;
   }
#endif
}

bool video_display_server_set_window_opacity(unsigned opacity)
{
   video_driver_state_t *video_st                 = &video_driver_st;
   if (current_display_server && current_display_server->set_window_opacity)
      return current_display_server->set_window_opacity(
            video_st->current_display_server_data, opacity);
   return false;
}

bool video_display_server_idle_wait(unsigned ms)
{
   video_driver_state_t *video_st                 = &video_driver_st;
   if (current_display_server && current_display_server->idle_wait)
      return current_display_server->idle_wait(
            video_st->current_display_server_data, ms);
   return false;
}

bool video_display_server_set_window_progress(int progress, bool finished)
{
   video_driver_state_t *video_st                 = &video_driver_st;
   if (current_display_server && current_display_server->set_window_progress)
      return current_display_server->set_window_progress(
            video_st->current_display_server_data, progress, finished);
   return false;
}

bool video_display_server_set_window_decorations(bool on)
{
   video_driver_state_t *video_st                 = &video_driver_st;
   if (current_display_server && current_display_server->set_window_decorations)
      return current_display_server->set_window_decorations(
            video_st->current_display_server_data, on);
   return false;
}

bool video_display_server_set_resolution(unsigned dims,
      int int_hz, float hz, int center, int monitor_index, int xoffset, int padjust)
{
   video_driver_state_t *video_st                 = &video_driver_st;
   RARCH_DBG("[Video] Display server set resolution to %ux%u %.3f Hz.\n",
         VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), hz);
   if (current_display_server && current_display_server->set_resolution)
      return current_display_server->set_resolution(
            video_st->current_display_server_data, dims, int_hz,
            hz, center, monitor_index, xoffset, padjust);
   return false;
}

bool video_display_server_get_modeline_ops(struct video_modeline_ops *ops)
{
   void *data;
   const video_display_server_t *s = video_display_server_modes(&data);
   if (!s || !s->modeline_set)
      return false;
   ops->data       = data;
   ops->caps       = s->modeline_caps;
   ops->enum_modes = s->modeline_enum;
   ops->add        = s->modeline_add;
   ops->update     = s->modeline_update;
   ops->del        = s->modeline_delete;
   ops->set        = s->modeline_set;
   ops->flush      = s->modeline_flush;
   ops->open       = s->modeline_open;
   ops->close      = s->modeline_close;
   ops->name       = s->ident;
   return true;
}

int video_display_server_list_outputs(video_output_info_t *out, int max)
{
   void *data;
   const video_display_server_t *s = video_display_server_modes(&data);
   if (!s || !s->modeline_list_outputs)
      return -1;
   return s->modeline_list_outputs(data, out, max);
}

int video_display_server_get_edid(uint8_t *out, size_t max)
{
   video_driver_state_t *video_st = &video_driver_st;
   if (!current_display_server || !current_display_server->get_edid)
      return -1;
   return current_display_server->get_edid(
         video_st->current_display_server_data, out, max);
}

bool video_display_server_has_resolution_list(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   if (     !current_display_server
         || !current_display_server->get_resolution_list)
      return false;
   if (     current_display_server->get_flags
         && BIT32_GET(current_display_server->get_flags(
               video_st->current_display_server_data),
            DISPSERV_CTX_NO_RESOLUTION_LIST))
      return false;
   return true;
}

void *video_display_server_get_resolution_list(unsigned *size)
{
   video_driver_state_t *video_st                 = &video_driver_st;
   if (video_display_server_has_resolution_list())
      return current_display_server->get_resolution_list(
            video_st->current_display_server_data, size);
   return NULL;
}

bool video_display_server_has_refresh_rate(float hz)
{
   unsigned i, size            = 0;
   bool rate_exists            = false;
   video_driver_state_t *video_st = &video_driver_st;
   unsigned output_size        = VIDEO_DRIVER_OUTPUT_DIMS(video_st);
   struct video_display_config *video_list;

   if (!video_display_server_has_resolution_list())
      return false;
   if (current_display_server->has_refresh_rate)
      return current_display_server->has_refresh_rate(
            video_st->current_display_server_data, output_size, hz);

   if ((video_list = (struct video_display_config*)
            video_display_server_get_resolution_list(&size)))
   {
      /* Actual mode selection will be done in context driver, with
       * some logic in video_switch_refresh_rate_maybe and in
       * action_cb_push_dropdown_item_resolution */
      for (i = 0; i < size && !rate_exists; i++)
         if (     video_list[i].dims == output_size
               && VIDEO_MODE_RATE_MATCHES(video_list[i].refreshrate,
                     video_list[i].refreshrate_float, hz))
            rate_exists = true;
      free(video_list);
   }

   return rate_exists;
}

void video_switch_refresh_rate_maybe(
      float *refresh_rate_suggest,
      bool *video_switch_refresh_rate)
{
   settings_t *settings               = config_get_ptr();
   video_driver_state_t *video_st     = &video_driver_st;

   float refresh_rate                 = *refresh_rate_suggest;
   float video_refresh_rate           = settings->floats.video_refresh_rate;
   float pal_threshold                = settings->floats.video_autoswitch_pal_threshold;
   unsigned crt_switch_resolution     = settings->uints.crt_switch_resolution;
   unsigned autoswitch_refresh_rate   = settings->uints.video_autoswitch_refresh_rate;
   unsigned video_swap_interval       = runloop_get_video_swap_interval(
         settings->uints.video_swap_interval);
   unsigned video_bfi                 = settings->uints.video_black_frame_insertion;
   unsigned shader_subframes          = settings->uints.video_shader_subframes;
   bool vrr_runloop_enable            = settings->bools.vrr_runloop_enable;
   bool exclusive_fullscreen          = ((uint32_t)retro_atomic_load_relaxed_int(&video_st->flags) & VIDEO_FLAG_FORCE_FULLSCREEN) || (
                                        settings->bools.video_fullscreen && !settings->bools.video_windowed_fullscreen);
   bool windowed_fullscreen           = settings->bools.video_fullscreen && settings->bools.video_windowed_fullscreen;
   bool all_fullscreen                = settings->bools.video_fullscreen || settings->bools.video_windowed_fullscreen;

   /* Roundings to PAL & NTSC standards */
   if      (refresh_rate > 49.00 && refresh_rate <= pal_threshold)
      refresh_rate       = 50.00f;
   else if (refresh_rate > 54.00 && refresh_rate < 60.00)
      refresh_rate       = 59.94f;
   else if (refresh_rate > 60.00 && refresh_rate < 61.00)
      refresh_rate       = 60.00f;

   /* Interval must be at least 1 */
   if (!video_swap_interval)
      video_swap_interval++;

   /* Black frame insertion + swap interval multiplier */
   refresh_rate          = (refresh_rate * (video_bfi + 1.0f) * video_swap_interval * shader_subframes);

   /* Fallback when target refresh rate is not exposed or when below standards */
   if (!video_display_server_has_refresh_rate(refresh_rate) || refresh_rate < 50)
      refresh_rate       = video_refresh_rate;

   /* Replace target rate */
   *refresh_rate_suggest = refresh_rate;

   /* Try to switch display rate for the desired screen mode(s) when:
    * - Not already at correct rate
    * - 'CRT SwitchRes' OFF & 'Sync to Exact Content Framerate' OFF
    * - Automatic refresh rate switching not OFF
    */
    if (   (refresh_rate != video_refresh_rate)
        && !crt_switch_resolution
        && !vrr_runloop_enable
        && (autoswitch_refresh_rate != AUTOSWITCH_REFRESH_RATE_OFF))
    {
      *video_switch_refresh_rate = (
             ((autoswitch_refresh_rate == AUTOSWITCH_REFRESH_RATE_EXCLUSIVE_FULLSCREEN) && exclusive_fullscreen)
          || ((autoswitch_refresh_rate == AUTOSWITCH_REFRESH_RATE_WINDOWED_FULLSCREEN)  && windowed_fullscreen)
          || ((autoswitch_refresh_rate == AUTOSWITCH_REFRESH_RATE_ALL_FULLSCREEN)       && all_fullscreen));

      /* Store original refresh rate on automatic change, and
       * restore it in deinit_core and main_quit, because not all
       * cores announce refresh rate via SET_SYSTEM_AV_INFO */
      if (*video_switch_refresh_rate)
      {
         /* Not over an earlier switch, unless another was picked since */
         if (     !video_st->video_refresh_rate_original
               || video_refresh_rate != video_st->video_refresh_rate_switched)
            video_st->video_refresh_rate_original = video_refresh_rate;
         video_st->video_refresh_rate_switched = refresh_rate;
      }
    }
}

bool video_display_server_set_refresh_rate(float hz)
{
   video_driver_state_t *video_st                 = &video_driver_st;
   RARCH_DBG("[Video] Display server set refresh rate to %.3f Hz.\n", hz);
   if (current_display_server && current_display_server->set_resolution)
      return current_display_server->set_resolution(
            video_st->current_display_server_data, 0, (int)hz,
            hz, 0, 0, 0, 0);
   return false;
}

void video_display_server_restore_refresh_rate(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   settings_t *settings           = config_get_ptr();
   float refresh_rate_original    = video_st->video_refresh_rate_original;
   float refresh_rate_current     = settings->floats.video_refresh_rate;

   if (!refresh_rate_original || refresh_rate_current == refresh_rate_original)
   {
      video_st->video_refresh_rate_original = 0.0f;
      return;
   }

   RARCH_DBG("[Video] Restoring original refresh rate: %.3f Hz.\n", video_st->video_refresh_rate_original);

   if (video_display_server_set_refresh_rate(refresh_rate_original))
   {
      /* Set the av_info fps also to the original refresh rate */
      /* to avoid re-initialization problems */
      struct retro_system_av_info *av_info = &video_st->av_info;
      av_info->timing.fps = video_st->video_refresh_rate_original;

      video_monitor_set_refresh_rate(refresh_rate_original);
      video_st->video_refresh_rate_original = 0.0f;
   }
}

float video_display_server_get_saved_refresh_rate(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   settings_t *settings           = config_get_ptr();
   float refresh_rate             = settings->floats.video_refresh_rate;

   if (     video_st->video_refresh_rate_original
         && refresh_rate == video_st->video_refresh_rate_switched)
      return video_st->video_refresh_rate_original;
   return refresh_rate;
}

const char *video_display_server_get_output_options(void)
{
   video_driver_state_t *video_st                 = &video_driver_st;
   if (current_display_server && current_display_server->get_output_options)
      return current_display_server->get_output_options(
            video_st->current_display_server_data);
   return NULL;
}

void video_display_server_set_screen_orientation(enum rotation rotation)
{
   video_driver_state_t *video_st             = &video_driver_st;
   if (current_display_server && current_display_server->set_screen_orientation)
   {
      RARCH_LOG("[Video] Setting screen orientation to %d.\n", rotation);
      video_st->current_screen_orientation    = rotation;
      current_display_server->set_screen_orientation(video_st->current_display_server_data, rotation);
   }
}

bool video_display_server_can_set_screen_orientation(void)
{
   return (current_display_server && current_display_server->set_screen_orientation);
}

enum rotation video_display_server_get_screen_orientation(void)
{
   video_driver_state_t *video_st                 = &video_driver_st;
   if (current_display_server && current_display_server->get_screen_orientation)
      return current_display_server->get_screen_orientation(
            video_st->current_display_server_data);
   return ORIENTATION_NORMAL;
}


int video_display_server_get_scanline(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   if (current_display_server && current_display_server->get_scanline)
      return current_display_server->get_scanline(
            video_st->current_display_server_data);
   return -1;
}

bool video_display_server_has_scanline(void)
{
   return current_display_server && current_display_server->get_scanline;
}

unsigned video_display_server_wait_vblank(unsigned seen,
      unsigned timeout_us, retro_time_t *at)
{
   video_driver_state_t *video_st = &video_driver_st;
   if (current_display_server && current_display_server->wait_vblank)
      return current_display_server->wait_vblank(
            video_st->current_display_server_data, seen, timeout_us, at);
   return 0;
}

float video_display_server_get_refresh_rate(void)
{
   void *data;
   const video_display_server_t *s = video_display_server_modes(&data);
   if (s && s->get_refresh_rate)
      return s->get_refresh_rate(data);
   return 0.0f;
}

/* The largest swap interval that can be honoured end to end, or 0 when
 * nothing in the chain has a limit. Asked of the video driver, which is
 * where a limit lives today; a server that gains one of its own answers
 * here alongside it, and the smaller of the two wins. */
unsigned video_display_server_get_swap_interval_cap(void)
{
   video_driver_state_t *video_st     = &video_driver_st;
   const video_poke_interface_t *poke = video_st->poke;
   if (poke && poke->get_swap_interval_cap)
      return poke->get_swap_interval_cap(video_st->data);
   return 0;
}

bool video_display_server_get_video_output_size(
      unsigned *dims, char *s, size_t len)
{
   void *data;
   const video_display_server_t *srv = video_display_server_modes(&data);
   if (srv && srv->get_video_output_size)
   {
      srv->get_video_output_size(data, dims, s, len);
      return true;
   }
   return false;
}

bool video_display_server_get_video_output_prev(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   if (current_display_server && current_display_server->get_video_output_prev)
   {
      current_display_server->get_video_output_prev(
            video_st->current_display_server_data);
      return true;
   }
   return false;
}

bool video_display_server_get_video_output_next(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   if (current_display_server && current_display_server->get_video_output_next)
   {
      current_display_server->get_video_output_next(
            video_st->current_display_server_data);
      return true;
   }
   return false;
}

bool video_display_server_get_metrics(
      enum display_metric_types type, float *value)
{
   video_driver_state_t *video_st = &video_driver_st;
   if (current_display_server && current_display_server->get_metrics)
      return current_display_server->get_metrics(
            video_st->current_display_server_data, type, value);
   return false;
}

bool video_display_server_get_flags(gfx_ctx_flags_t *flags)
{
   void *data;
   const video_display_server_t *s = video_display_server_modes(&data);
   if (!flags || !s || !s->get_flags)
      return false;
   flags->flags = s->get_flags(data);
   return true;
}

#ifdef HAVE_THREADS
bool video_driver_is_threaded(void)
{
   video_driver_state_t *video_st                 = &video_driver_st;
   return VIDEO_DRIVER_IS_THREADED_INTERNAL(video_st);
}

bool video_driver_thread_wrapper_active(void)
{
   video_driver_state_t *video_st                 = &video_driver_st;
   return video_st->thread_wrapper_active;
}
#endif

bool *video_driver_get_threaded(void)
{
   video_driver_state_t *video_st                 = &video_driver_st;
   return &video_st->threaded;
}

void video_driver_set_threaded(bool val)
{
   video_driver_state_t *video_st                 = &video_driver_st;
   video_st->threaded = val;
}

const char *video_driver_get_ident(void)
{
   video_driver_state_t *video_st   = &video_driver_st;
   const video_driver_t *vid        = video_st->current_video;
   if (!vid)
      return NULL;
#ifdef HAVE_THREADS
   if (video_st->thread_wrapper_active)
   {
      const thread_video_t *thr   = (const thread_video_t*)video_st->data;
      if (!thr || !thr->driver)
         return NULL;
      return thr->driver->ident;
   }
#endif
   return vid->ident;
}

void video_context_driver_reset(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   gfx_ctx_driver_t *ctx          = &video_st->current_video_context;
   if (!ctx->get_metrics)
      ctx->get_metrics = get_metrics_null;
}

bool video_context_driver_set(const gfx_ctx_driver_t *data)
{
   video_driver_state_t *video_st  = &video_driver_st;
   if (!data)
      return false;
   video_st->current_video_context = *data;
   video_context_driver_reset();
   return true;
}

static uintptr_t video_driver_get_current_framebuffer_inst(unsigned slot)
{
   video_driver_state_t *video_st     = &video_driver_st;
   const video_poke_interface_t *poke = video_st->poke;
   CORE_INSTANCE_PROBE("framebuffer", NULL, slot);
#ifdef CORE_INSTANCE_HAVE_CONSOLES
   if (video_session_hw_active())
   {
      uintptr_t target = video_session_hw_framebuffer(
            CORE_INSTANCE_SLOT_CONSOLE(slot));
      if (target)
         return target;
   }
#endif
   if (poke && poke->get_current_framebuffer)
      return poke->get_current_framebuffer(video_st->data);
   return 0;
}

uintptr_t video_driver_get_current_framebuffer(void)
{
   return video_driver_get_current_framebuffer_inst(CORE_INSTANCE_MAIN_SLOT);
}

#ifdef CORE_INSTANCE_HAVE_SHADOW
static uintptr_t video_driver_get_current_framebuffer_shadow(void)
{
   return video_driver_get_current_framebuffer_inst(
         CORE_INSTANCE_SHADOW_SLOT);
}
#endif

#ifdef CORE_INSTANCE_HAVE_CONSOLES
#define VIDEO_DRIVER_GET_CURRENT_FRAMEBUFFER_CONSOLE(k) \
static uintptr_t video_driver_get_current_framebuffer_console##k(void) \
{ \
   return video_driver_get_current_framebuffer_inst( \
         CORE_INSTANCE_CONSOLE_SLOT(k)); \
}
CORE_INSTANCE_FOR_CONSOLES(VIDEO_DRIVER_GET_CURRENT_FRAMEBUFFER_CONSOLE)
#endif

const retro_hw_get_current_framebuffer_t
video_driver_get_current_framebuffer_slot[CORE_INSTANCE_SLOTS] =
   CORE_INSTANCE_SLOT_TABLE(video_driver_get_current_framebuffer,
         video_driver_get_current_framebuffer_shadow);

retro_proc_address_t video_driver_get_proc_address(const char *sym)
{
   video_driver_state_t *video_st     = &video_driver_st;
   const video_poke_interface_t *poke = video_st->poke;
   if (poke && poke->get_proc_address)
      return poke->get_proc_address(video_st->data, sym);
   return NULL;
}

#ifdef HAVE_VIDEO_FILTER
void video_driver_filter_free(void)
{
   video_driver_state_t *video_st                 = &video_driver_st;
#ifdef HAVE_THREADS
   /* Frames staged with them may still be drawn: the video thread
    * frees them behind those */
   if (     (!video_st->state_filter && !video_st->state_buffer)
         || !video_thread_retire_filter(video_st->state_filter,
               video_st->state_buffer))
#endif
   {
      if (video_st->state_filter)
         rarch_softfilter_free(video_st->state_filter);
      if (video_st->state_buffer)
      {
#ifdef _3DS
         linearFree(video_st->state_buffer);
#else
         memalign_free(video_st->state_buffer);
#endif
      }
   }
   video_st->state_filter    = NULL;
   video_st->state_buffer    = NULL;
   video_st->state_kept      = NULL;
   video_st->state_serial++;

   video_st->state_scale     = 0;
   video_st->state_out_bpp   = 0;
   video_driver_modify_disp_flags(0, VIDEO_FLAG_STATE_OUT_RGB32);
}

/* The frames the driver gets: the loaded filter's output while it
 * filters, else the core's own; and their largest side, as the input
 * scale (the filter's while one is loaded, filtering or not, so the
 * toggle keeps the size). Both 32-bit core formats are 32-bit to the
 * driver. */
static void video_driver_frame_format(video_driver_state_t *video_st,
      settings_t *settings, bool *rgb32, unsigned *scale)
{
   struct retro_game_geometry *geom = &video_st->av_info.geometry;
   unsigned max_dim                 = MAX(geom->max_width, geom->max_height);
   unsigned s                       = next_pow2(max_dim) / RARCH_SCALE_BASE;

   if (video_st->state_filter && settings->bools.video_filter_enable)
      *rgb32 = ((uint32_t)retro_atomic_load_relaxed_int(&video_st->flags)
            & VIDEO_FLAG_STATE_OUT_RGB32) ? true : false;
   else
      *rgb32 = video_st->pix_fmt == RETRO_PIXEL_FORMAT_XRGB8888
            || video_st->pix_fmt == RETRO_PIXEL_FORMAT_XRGB2101010
            || video_st->pix_fmt == RETRO_PIXEL_FORMAT_HDR10_2101010
            || video_st->pix_fmt == RETRO_PIXEL_FORMAT_SCRGB_RGBA16F;
   if (video_st->state_filter)
      s = video_st->state_scale;
   *scale = MAX(s, 1);
}

/* Whether the driver is to be set up for a core's packed 10-bit frames.
 * The CPU filters work on 8 bits a channel, and with one on it gets what
 * they make. */
static bool video_driver_wants_10bit(video_driver_state_t *video_st,
      settings_t *settings)
{
   if (video_st->pix_fmt == RETRO_PIXEL_FORMAT_HDR10_2101010)
      return true;
   return video_st->pix_fmt == RETRO_PIXEL_FORMAT_XRGB2101010
      && !(video_st->state_filter && settings->bools.video_filter_enable)
      && video_driver_supports_10bit_source();
}

void video_driver_filter_apply(void)
{
   int reinit_flags = DRIVER_VIDEO_AND_INPUT_MASK;
   bool rgb32;
   unsigned scale;
   video_driver_state_t *video_st     = &video_driver_st;
   settings_t *settings               = config_get_ptr();
   const video_poke_interface_t *poke = video_st->poke;

   if (!video_st->data || !video_st->current_video)
      return;

   video_driver_frame_format(video_st, settings, &rgb32, &scale);
   /* A smaller frame fits what the driver holds */
   if (     rgb32 == video_st->frame_rgb32 && scale <= video_st->frame_scale
         && video_driver_wants_10bit(video_st, settings)
               == video_st->source_10bit)
      return;
   scale = MAX(scale, video_st->frame_scale);

   /* A 10-bit source is set up with the driver's own say in it */
   if (     video_st->pix_fmt != RETRO_PIXEL_FORMAT_XRGB2101010
         && video_st->pix_fmt != RETRO_PIXEL_FORMAT_HDR10_2101010
         && video_st->pix_fmt != RETRO_PIXEL_FORMAT_SCRGB_RGBA16F
         && poke && poke->set_frame_format
         && poke->set_frame_format(video_st->data, rgb32, scale))
   {
      RARCH_LOG("[Video] Frames now %s, scale %u, without setting the "
            "driver up again.\n", rgb32 ? "32-bit" : "16-bit", scale);
      video_st->frame_rgb32 = rgb32;
      video_st->frame_scale = scale;
      return;
   }
   command_event(CMD_EVENT_REINIT, &reinit_flags);
}

void video_driver_init_filter(enum retro_pixel_format colfmt_int,
      settings_t *settings)
{
   unsigned pow2_x, pow2_y, maxsize;
   void *buf                            = NULL;
   video_driver_state_t *video_st       = &video_driver_st;
   struct retro_game_geometry *geom     = &video_st->av_info.geometry;
   unsigned dims                        = VIDEO_SCALE_PACK(
         geom->max_width, geom->max_height);
   /* Neither 0RGB1555, which is deprecated, nor 10 bits a channel is
    * known to the filters. Both get pre-converted. */
   enum retro_pixel_format colfmt       =
      (colfmt_int == RETRO_PIXEL_FORMAT_0RGB1555)
      ? RETRO_PIXEL_FORMAT_RGB565
      : (colfmt_int == RETRO_PIXEL_FORMAT_XRGB2101010)
      ? RETRO_PIXEL_FORMAT_XRGB8888 : colfmt_int;

   /* Re-init (a new filter path, a new thread count) replaces the live
    * filter: release it and its output buffer rather than orphan them */
   if (video_st->state_filter)
      video_driver_filter_free();

   if (     colfmt == RETRO_PIXEL_FORMAT_SCRGB_RGBA16F
         || colfmt == RETRO_PIXEL_FORMAT_HDR10_2101010)
   {
      RARCH_WARN("[Video] Cannot use CPU filters on a core's HDR frames.\n");
      return;
   }

   if (video_driver_is_hw_context()
         || video_driver_cached_frame_is_hw_render())
   {
      RARCH_WARN("[Video] Cannot use CPU filters when hardware rendering is used.\n");
      return;
   }

   /* Cores the frame-critical threads hold, for the Automatic worker
    * count: the emulation thread, plus each pipeline that runs on a
    * thread of its own. */
   {
      unsigned reserved = 1;
#ifdef HAVE_THREADS
      if (VIDEO_DRIVER_IS_THREADED_INTERNAL(video_st))
         reserved++;
      if (settings->bools.audio_threaded_pipeline)
         reserved++;
      if (settings->bools.threaded_data_runloop_enable)
         reserved++;
#endif
      rarch_softfilter_set_auto_reserved(reserved);
   }

   if (!(video_st->state_filter = rarch_softfilter_new(
         settings->paths.path_softfilter_plugin,
         settings->uints.video_filter_threads, colfmt, dims)))
   {
      RARCH_ERR("[Video] Failed to load filter.\n");
      return;
   }

   rarch_softfilter_get_max_output_size(video_st->state_filter, &dims);

   pow2_x                              = next_pow2(VIDEO_SCALE_W(dims));
   pow2_y                              = next_pow2(VIDEO_SCALE_H(dims));
   maxsize                             = MAX(pow2_x, pow2_y);

#ifdef _3DS
   /* On 3DS, video is disabled if the output resolution
    * exceeds 2048x2048. To avoid the user being presented
    * with a black screen, we therefore have to check that
    * the filter upscaling buffer fits within this limit. */
   if (maxsize >= 2048)
   {
      RARCH_ERR("[Video] Softfilter initialization failed."
            " Upscaling buffer exceeds hardware limitations.\n");
      video_driver_filter_free();
      return;
   }
#endif

   video_st->state_scale     = maxsize / RARCH_SCALE_BASE;
   if (rarch_softfilter_get_output_format(
         video_st->state_filter) == RETRO_PIXEL_FORMAT_XRGB8888)
      video_driver_modify_disp_flags(VIDEO_FLAG_STATE_OUT_RGB32, 0);
   else
      video_driver_modify_disp_flags(0, VIDEO_FLAG_STATE_OUT_RGB32);

   video_st->state_out_bpp   = ((uint32_t)retro_atomic_load_relaxed_int(&video_st->flags) & VIDEO_FLAG_STATE_OUT_RGB32)
      ? sizeof(uint32_t) : sizeof(uint16_t);

   /* Every softfilter writes this with vector stores and the video
    * driver reads it back for upload, so start it on a cache line:
    * with the usual pitches every row then begins on one too. */
#ifdef _3DS
   buf = linearMemAlign(VIDEO_SCALE_AREA(dims)
         * video_st->state_out_bpp, 0x80);
#else
   buf = memalign_alloc(64, VIDEO_SCALE_AREA(dims)
         * video_st->state_out_bpp);
#endif
   if (!buf)
   {
      RARCH_ERR("[Video] Softfilter initialization failed.\n");
      video_driver_filter_free();
      return;
   }

   video_st->state_buffer    = buf;
}
#endif

/* The hardware render interface the core was last handed, while it can
 * still be holding it: see video_driver_hw_render_interface_kept(). */
static const struct retro_hw_render_interface *video_hw_render_iface_held;

/* See video_driver_hw_context_shared_note(): -1 until a GL driver
 * reports one, and again once the core's context is destroyed. */
static int video_hw_context_shared = -1;

void video_driver_free_hw_context(void)
{
   video_driver_state_t *video_st       = &video_driver_st;
   bool had_context                     = video_st->hw_context_live;
   video_st->hw_context_live            = false;

   /* The driver can outlive this: a staged content close keeps it up
    * and presenting dupes of the last frame until the next session's
    * drivers are built, and for a hardware core the last frame is an
    * image the core destroys in context_destroy. So the driver lets go
    * of it on both sides of the call - before, so nothing is drawing
    * from the image while the core tears it down, and after, because
    * a core may present once more on its way out (one that runs ahead
    * of the frontend drains the frame it had queued). */
   video_driver_invalidate_hw_render_cache();
   /* From here to its unload the core may wait on the device without
    * the queue lock: no frame of ours may be in flight meanwhile. */
   if (had_context)
   {
#ifdef HAVE_THREADS
      video_thread_wait_idle();
#endif
      if (     video_st->data && video_st->poke
            && video_st->poke->hw_context_destroying)
         video_st->poke->hw_context_destroying(video_st->data);
   }
   if (     (had_context && video_st->hw_render.context_destroy)
#ifdef CORE_INSTANCE_HAVE_CONSOLES
         || video_session_hw_active()
#endif
      )
   {
#ifdef HAVE_THREADS
      video_thread_core_context_take();
#endif
#ifdef CORE_INSTANCE_HAVE_CONSOLES
      if (had_context)
         video_session_hw_context_destroy();
#endif
      if (had_context && video_st->hw_render.context_destroy)
         video_st->hw_render.context_destroy();
#ifdef HAVE_THREADS
      video_thread_core_context_release();
#endif
   }
   if (     had_context
         && video_st->data && video_st->poke
         && video_st->poke->hw_context_destroyed)
      video_st->poke->hw_context_destroyed(video_st->data);
   video_driver_invalidate_hw_render_cache();
   /* the core holds no interface of ours any more */
   video_hw_render_iface_held = NULL;
   /* nor renders in a context of ours */
   video_hw_context_shared    = -1;

   memset(&video_st->hw_render, 0, sizeof(video_st->hw_render));
   /* After the memset: an acquire reader that sees NONE is
    * guaranteed the destroy and the zeroing are complete. */
   retro_atomic_store_release_int(&video_st->hw_context_type,
         RETRO_HW_CONTEXT_NONE);
   video_st->hw_render_context_negotiation = NULL;
}

void video_driver_hw_request_take(struct video_hw_request *req)
{
   video_driver_state_t *video_st = &video_driver_st;
   memcpy(&req->cb, &video_st->hw_render, sizeof(req->cb));
   req->negotiation = video_st->hw_render_context_negotiation;
   memset(&video_st->hw_render, 0, sizeof(video_st->hw_render));
   retro_atomic_store_release_int(&video_st->hw_context_type,
         RETRO_HW_CONTEXT_NONE);
   video_st->hw_render_context_negotiation = NULL;
   video_st->hw_request_taken              = (int)req->cb.context_type;
}

void video_driver_hw_request_restore(const struct video_hw_request *req)
{
   video_driver_state_t *video_st = &video_driver_st;
   memcpy(&video_st->hw_render, &req->cb, sizeof(video_st->hw_render));
   video_st->hw_render_context_negotiation = req->negotiation;
   video_st->hw_request_taken              = RETRO_HW_CONTEXT_NONE;
   retro_atomic_store_release_int(&video_st->hw_context_type,
         (int)req->cb.context_type);
}

#if defined(HAVE_VIDEO_WINDOWS) && defined(HAVE_GFX_WIDGETS)
/* The idle logo, loaded the first frame it is wanted; app thread */
static gfx_surface_t *video_driver_windows_logo = NULL;

/* The logo from the widgets' icon set: their path, or with the widgets
 * off the same path built from the assets directory. Its own frame
 * keeps the path off the frame function's stack. */
static VIDEO_NOINLINE void video_driver_windows_logo_load(void)
{
   char path[PATH_MAX_LENGTH];
   const char *dir    = dispwidget_get_ptr()->monochrome_png_path;
   const char *assets = config_get_ptr()->paths.directory_assets;
   if (!*dir && !*assets)
      return;
   video_driver_windows_logo = gfx_surface_new_still(
         gfx_display_texture_filter());
   if (!video_driver_windows_logo)
      return;
   if (*dir)
      fill_pathname_join_special(path, dir, "retroarch.png", sizeof(path));
   else
   {
      fill_pathname_join_special(path, assets, "xmb", sizeof(path));
      fill_pathname_join_special(path, path, "monochrome", sizeof(path));
      fill_pathname_join_special(path, path, "png", sizeof(path));
      fill_pathname_join_special(path, path, "retroarch.png", sizeof(path));
   }
   gfx_surface_submit_path(video_driver_windows_logo, path,
         gfx_surface_wants_rgba());
}

/* The logo's texture when @want; 0 while it loads, or without its
 * file, which is not tried again until the driver is made again */
static uintptr_t video_driver_windows_logo_texture(bool want)
{
   if (want && !video_driver_windows_logo)
      video_driver_windows_logo_load();
   return GFX_SURFACE_HANDLE(video_driver_windows_logo);
}
#endif

#ifdef HAVE_THREADS
static void video_driver_movie_blocks_free(void);
static void video_driver_views_core_publish(video_driver_state_t *video_st,
      const video_views_layout_settings_t *settings, bool windows);
#endif

/* What the driver up answered the main thread last: bit 0 whether it
 * updates in place, the others by enum texture_gpu_format. Decodes ask
 * from their own threads, where the driver itself may be going away
 * under a reinit. Written by the main thread alone. */
static retro_atomic_int_t video_driver_texture_caps;

void video_driver_free_internal(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   const video_driver_t *vid      = video_st->current_video;
   bool had_data                  = (video_st->data != NULL);
#ifdef HAVE_THREADS
   bool is_threaded               = VIDEO_DRIVER_IS_THREADED_INTERNAL(video_st);
#endif

   video_st->max_geometry_capacity = 0;
   command_event(CMD_EVENT_OVERLAY_UNLOAD, NULL);
   /* The next driver's window may be on another output */
   video_st->window_refresh_hint  = 0.0f;
   video_st->window_refresh_known = false;
#ifdef HAVE_OVERLAY
   /* The unload above parks the pack in the cache with its textures;
    * those are this driver's, which is about to go. */
   input_overlay_video_teardown();
   video_driver_set_overlay_on_touch_screen(false);
#endif

#ifdef HAVE_WEBMPLAYER
   if (runloop_state_get_ptr()->current_core_type == CORE_TYPE_WEBM)
      libretro_media_suspend_video_hw();
#endif
   if (video_st->movie_frame)
      video_driver_cached_frame_invalidate();
   video_st->movie_frame = false;
   video_st->movie_refused = false;

   if (!((uint32_t)retro_atomic_load_relaxed_int(&video_st->flags) & VIDEO_FLAG_CACHE_CONTEXT))
      video_driver_free_hw_context();

   input_driver_free_with_video(video_st->data);

   /* Cancel any in-progress deferred shader load before
    * freeing the driver — the deferred state holds pointers
    * into driver-owned GPU resources. The screen presets' loads end
    * first, beside no stepper or build of the main load. */
   {
      shader_load_deferred_t *d = &video_st->shader_deferred;
      bool live                 = retro_atomic_load_acquire_int(&d->busy)
            || d->next
            || d->state == SHADER_LOAD_COMPILING;
      if (live)
      {
#ifdef HAVE_SLANG
         shader_stepper_stop(d);
#endif
         if (retro_atomic_load_acquire_int(&d->builds))
            task_queue_wait(shader_builds_running, d);
      }
      video_driver_screen_loads_end(video_st);
      if (live)
         video_driver_shader_deferred_cancel("The video driver went away.");
#ifdef SHADER_LOAD_STEPPER
      else
      {
         /* ended, and no tick has come to act on it */
         shader_stepper_stop(d);
         shader_precompile_stop(d);
      }
#endif
   }

#ifdef HAVE_SCREENSHOTS
   task_screenshot_let_go_of_driver();
#endif

#if defined(HAVE_VIDEO_WINDOWS) && defined(HAVE_GFX_WIDGETS)
   /* Its texture is this driver's */
   gfx_surface_free(video_driver_windows_logo);
   video_driver_windows_logo = NULL;
#endif
#ifdef HAVE_GFX_WIDGETS
   /* So is the camera picture's; opened again on the next driver */
   gfx_widget_camera_pip_stop();
#endif

   /* Drop the OSD font before the driver that owns its GPU objects
    * goes away. Only for drivers that have handed the lifecycle up;
    * the rest still free it inside their own free(). Keyed on
    * ownership so that a teardown arriving after the next driver is
    * already up cannot take the live font with it. Under threaded
    * video the wrapper does this from CMD_FREE, so we don't need to
    * check HAVE_THREADS here. */
   /* Anything still waiting out its frames has to go now: the context
    * that owns its atlas is about to, and there will be no further
    * frame to age it against. */
   font_driver_free_pending(true);

   if (vid && vid->font_backend)
      font_driver_free_osd_for(video_st->data);

#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
   if (!video_driver_thread_wrapper_active()) gfx_music_gpu_lost();
#endif
   if (video_st->data && vid && vid->free)
      vid->free(video_st->data);
   video_driver_views_publish_caps(0);
#ifdef HAVE_THREADS
   video_driver_movie_blocks_free();
#endif
   /* The effect programs went with it */
   gfx_display_effects_lost();
   /* No driver follows to take what this one left up */
   if (runloop_get_flags() & RUNLOOP_FLAG_SHUTDOWN_INITIATED)
   {
      VIDEO_ANDROID_RELEASE_KEPT_WINDOWS();
      video_driver_release_kept_windows();
   }
   video_driver_set_hdr_output_mode(0);
   video_driver_set_hdr_main_serves(0);
   video_driver_hdr_outcomes_clear();
   retro_atomic_store_release_int(&video_hdr_source_10bpc, 0);

   /* The handle dies with the instance that owns it, but
    * current_video keeps pointing at a live vtable, so anything that
    * still reaches the driver through video_st->data between here and
    * the next init reads freed memory. Input drivers do exactly that:
    * a pointer or mouse event arriving while the window is being torn
    * down runs video_driver_get_viewport_info(), which calls
    * viewport_info(video_st->data, ...), and every GL, Vulkan and D3D
    * implementation dereferences that argument on entry. */
   video_st->data               = NULL;
#ifdef HAVE_OVERLAY
   /* The wrapper handed on every queued page before it went: what
    * waited for them goes now */
   input_overlay_reap();
#endif
   video_st->views_driver_count = 0;
   retro_atomic_store_relaxed_int(&video_st->views_load_wanted, 0);
   /* Image screens' textures went with it */
   memset(video_st->views_core.image_tex, 0,
         sizeof(video_st->views_core.image_tex));
   memset(video_st->views_frame.image_tex, 0,
         sizeof(video_st->views_frame.image_tex));
   memset(video_st->views_core.image_gen, 0,
         sizeof(video_st->views_core.image_gen));
   memset(video_st->views_frame.image_gen, 0,
         sizeof(video_st->views_frame.image_gen));
   video_st->views_core.image_argb  = 0;
   video_st->views_frame.image_argb = 0;
   /* So did its chains: no map names a preset the table frees here */
   video_screen_shaders_driver_gone(&video_st->screen_shaders);
   video_st->views_core.own  = 0;
   video_st->views_frame.own = 0;
   memset((void*)video_st->views_core.own_preset, 0,
         sizeof(video_st->views_core.own_preset));
   memset((void*)video_st->views_frame.own_preset, 0,
         sizeof(video_st->views_frame.own_preset));
   memset(video_st->views_core.own_gen, 0,
         sizeof(video_st->views_core.own_gen));
   memset(video_st->views_frame.own_gen, 0,
         sizeof(video_st->views_frame.own_gen));
   /* The windows' copies of views_core follow its generation */
   video_st->views_core_gen++;
#ifdef HAVE_THREADS
   video_driver_views_core_publish(video_st, NULL, false);
#endif
#ifdef HAVE_VIDEO_WINDOWS
   video_driver_window_layouts_clear(video_st);
#endif
   /* The next driver's headset, if any, is measured afresh. */
   video_st->headset_hz         = 0.0f;
   video_st->headset_runloop_hz = 0.0f;
   video_st->headset_interval   = 0;
#ifdef HAVE_OPENXR
   /* A context kept for the next driver registers again from its init. */
   video_driver_set_xr_host(NULL);
#endif

   /* The poke interface is a pointer into the driver's static vtable, so
    * unlike video_st->data it survives free "working" - and
    * video_context_driver_get_flags() consults poke->get_flags, so a
    * stale poke lets a torn-down instance keep answering capability
    * queries during an in-process core switch. That was harmless while
    * every get_flags ignored its data argument; gl3's scRGB-gated
    * 10-bit-source flag is instance state, and answering from a freed
    * instance reported the capability absent, which is how HDR10
    * negotiation broke on core switch. Dead instances answer nothing. */
   video_st->poke = NULL;
   retro_atomic_store_release_int(&video_driver_texture_caps, 0);

#ifdef HAVE_THREADS
   /* The threaded video worker may be converting a frame with them */
   video_thread_wait_idle();
#endif
   if (video_st->scaler_ptr)
      video_driver_pixel_converter_free(video_st->scaler_ptr);
   video_st->scaler_ptr = NULL;

   if (video_st->pix10_convert_buf)
      free(video_st->pix10_convert_buf);
   video_st->pix10_convert_buf = NULL;
   video_st->pix10_convert_cap = 0;
#ifdef HAVE_VIDEO_FILTER
   video_driver_filter_free();
#endif
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   video_shader_dir_free_shader(
         (struct rarch_dir_shader_list*)&video_st->dir_shader_list,
         config_get_ptr()->bools.video_shader_remember_last_dir);
#endif
#ifdef HAVE_THREADS
   if (is_threaded)
      return;
#endif

   if (had_data)
      video_monitor_compute_fps_statistics(video_st->frame_time_count);
}

static void video_driver_set_viewport_config(
      struct retro_game_geometry *geom,
      float video_aspect_ratio,
      bool video_aspect_ratio_auto)
{
   if (video_aspect_ratio < 0.0f)
   {
      if (geom->aspect_ratio > 0.0f && video_aspect_ratio_auto)
         aspectratio_lut[ASPECT_RATIO_CONFIG].value = geom->aspect_ratio;
      else
      {
         unsigned base_width  = geom->base_width;
         unsigned base_height = geom->base_height;

         /* Get around division by zero errors */
         if (base_width == 0)
            base_width        = 1;
         if (base_height == 0)
            base_height       = 1;
         aspectratio_lut[ASPECT_RATIO_CONFIG].value =
            (float)base_width / base_height; /* 1:1 PAR. */
      }
   }
   else
      aspectratio_lut[ASPECT_RATIO_CONFIG].value = video_aspect_ratio;
}

static void video_driver_set_viewport_square_pixel(
   struct retro_game_geometry *geom,
   unsigned int rotation)
{
   unsigned aspect_x, aspect_y;
   unsigned width                    = geom->base_width;
   unsigned height                   = geom->base_height;
   unsigned divisor                  = width;
   unsigned remainder                = height;

   if (width == 0 || height == 0)
      return;

   while (remainder)
   {
      unsigned next = divisor % remainder;
      divisor       = remainder;
      remainder     = next;
   }

   if (rotation % 2)
   {
      aspect_x = height / divisor;
      aspect_y = width  / divisor;
   }
   else
   {
      aspect_x = width  / divisor;
      aspect_y = height / divisor;
   }

   snprintf(aspectratio_lut[ASPECT_RATIO_SQUARE].name,
         sizeof(aspectratio_lut[ASPECT_RATIO_SQUARE].name),
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_ASPECT_RATIO_SQUARE_PIXEL),
         aspect_x, aspect_y);

   aspectratio_lut[ASPECT_RATIO_SQUARE].value = (float)aspect_x / aspect_y;
}

/* The first switch can happen mid-game, after init seeded only the
 * regular viewport. Start from that size until the user edits it. */
static float video_custom_aspect(settings_t *settings)
{
   video_viewport_settings_t *vp = VIDEO_ACTIVE_CUSTOM_VIEWPORT(settings);
   if (!vp->dims && settings->bools.video_custom_viewport_vertical)
      vp->dims = vp == &settings->video_vp_custom_vertical
         ? settings->video_vp_custom.dims : settings->video_vp_custom_vertical.dims;

   return VIDEO_SCALE_W(vp->dims) && VIDEO_SCALE_H(vp->dims)
      ? (float)VIDEO_SCALE_W(vp->dims) / VIDEO_SCALE_H(vp->dims)
      : aspectratio_lut[ASPECT_RATIO_CORE].value;
}

void video_driver_publish_rotation(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   settings_t *settings           = config_get_ptr();
   if (settings->bools.video_custom_viewport_vertical
         && settings->uints.video_aspect_ratio_idx == ASPECT_RATIO_CUSTOM)
   {
      aspectratio_lut[ASPECT_RATIO_CUSTOM].value = video_custom_aspect(settings);
      video_driver_aspect_ratio_put(&video_st->aspect_ratio_bits,
            aspectratio_lut[ASPECT_RATIO_CUSTOM].value);
   }
   video_driver_publish_vp_params();
}

bool video_driver_set_rotation(unsigned rotation)
{
   video_driver_state_t *video_st   = &video_driver_st;
   const video_driver_t *vid        = video_st->current_video;
   /* Publish before the driver call: under the wrapper the call is a
    * blocking command, so the video thread observes the new snapshot
    * before it can act on the new rotation. */
   video_driver_publish_rotation();
   if (!vid || !vid->set_rotation)
      return false;
   /* No instance yet (a core's SET_ROTATION from retro_load_game):
    * video_driver_init_internal() applies retroarch_get_rotation(). */
   if (video_st->data)
      vid->set_rotation(video_st->data, rotation);
   return true;
}

bool video_driver_set_video_mode(unsigned dims, bool fullscreen)
{
   video_driver_state_t *video_st     = &video_driver_st;
   const video_poke_interface_t *poke = video_st->poke;
   if (poke && poke->set_video_mode)
   {
      poke->set_video_mode(video_st->data,
            dims, fullscreen);
      if (video_driver_get_disp_flags() & VIDEO_FLAG_DRIVER_REINIT)
      {
         video_driver_modify_disp_flags(0, VIDEO_FLAG_DRIVER_REINIT);
         return false;
      }
      return true;
   }
   return false;
}

bool video_driver_get_video_output_size(unsigned *dims, char *s, size_t len)
{
   video_driver_state_t *video_st     = &video_driver_st;
   const video_poke_interface_t *poke = video_st->poke;
   if (video_display_server_get_video_output_size(dims, s, len))
      return true;
   if (!poke || !poke->get_video_output_size)
      return false;
   poke->get_video_output_size(video_st->data, dims, s, len);
   return true;
}

void video_driver_set_filtering(unsigned index,
      bool smooth, bool ctx_scaling)
{
   video_driver_state_t *video_st     = &video_driver_st;
   const video_poke_interface_t *poke = video_st->poke;
   if (poke && poke->set_filtering)
      poke->set_filtering(video_st->data,
            index, smooth, ctx_scaling);
}

unsigned video_driver_get_output_dims(void)
{
   return VIDEO_DRIVER_OUTPUT_DIMS(&video_driver_st);
}

void video_driver_set_output_dims(unsigned dims)
{
   retro_atomic_store_release_int(&video_driver_st.output_dims, (int)dims);
}

#ifdef HAVE_OPENXR
/* While the headset tracks, a TRACKED map's eyes become its projection
 * and any other map clears it. The core is given one eye's recommended
 * size while the headset tracks, 0 otherwise. */
static void video_driver_views_to_headset(struct retro_video_views *views,
      bool tracking)
{
   video_vr_content_info_t info;
   unsigned w   = 0;
   unsigned h   = 0;
   bool tracked = tracking && views->num_views
      && (views->flags & RETRO_VIDEO_VIEWS_FLAG_TRACKED);

   if (!tracked)
   {
      if (vr_saved_valid)
         video_driver_set_vr_content_info(NULL);
      if (     tracking && video_xr_host.eye_size
            && !video_xr_host.eye_size(video_xr_host.user, &w, &h))
      {
         w = 0;
         h = 0;
      }
   }
   /* Cores send their map every frame: the same one is answered from
    * the last, without recreating the space or waiting on the video
    * thread. */
   else if (vr_saved_valid && views->reference_space == vr_asked_space)
   {
      w = vr_saved_info.recommended_eye_width;
      h = vr_saved_info.recommended_eye_height;
   }
   else if (video_xr_host.set_space)
   {
      memset(&info, 0, sizeof(info));
      info.stereo_native   = true;
      info.reference_space = views->reference_space;
      /* Remembered only once accepted: a refusal is asked again. */
      if (video_driver_set_vr_content_info(&info))
      {
         vr_asked_space = views->reference_space;
         w = info.recommended_eye_width;
         h = info.recommended_eye_height;
      }
   }
   views->recommended_view_width  = w;
   views->recommended_view_height = h;
   /* What the core was just given is no news to it. No size, while the
    * headset does not track, is not one: a resize stays due. */
   if (w && h)
   {
      vr_given_w = w;
      vr_given_h = h;
      vr_resized = false;
   }
}
#endif

/* Main thread: the names as other threads read them */
static void video_driver_views_publish_names(video_driver_state_t *video_st)
{
   unsigned i;
   video_views_names_t names;
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
      memcpy(names.name[i], video_st->views_screens.screens[i].name,
            sizeof(names.name[i]));
   video_views_names_publish(&video_st->views_names, &names);
}

/* Main thread: keeps @screens. True when they describe something new;
 * live state alone is not. The names go out only when one changed. */
static bool video_driver_views_take_screens(video_driver_state_t *video_st,
      const video_views_screens_t *screens)
{
   unsigned i;
   video_views_screens_t *kept = &video_st->views_screens;
   bool described              = screens->count != kept->count;
   bool named                  = false;
   if (!memcmp(screens, kept, sizeof(*screens)))
      return false;
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
   {
      video_views_screen_t s = screens->screens[i];
      s.state                = kept->screens[i].state;
      if (memcmp(&s, &kept->screens[i], sizeof(s)))
         described = true;
      if (strcmp(s.name, kept->screens[i].name))
         named = true;
   }
   *kept = *screens;
   if (named)
      video_driver_views_publish_names(video_st);
   return described;
}

/* The views test core's e2e reads these lines. */
static void video_driver_views_log_screens(
      const video_views_screens_t *screens)
{
   unsigned i;
   for (i = 0; i < screens->count; i++)
   {
      const video_views_screen_t *s = &screens->screens[i];
      RARCH_LOG("[Video] Screen %u: \"%s\", flags 0x%x, state %u, "
            "show %u, base %u, size %.3f, anchor %u, opacity %.3f, "
            "order %u, owners 0x%x, swap with %u, group %u.\n",
            i + 1, s->name, s->flags, s->state, s->show, s->base, s->size,
            s->anchor, s->opacity, s->order, s->owners, s->swap_with,
            s->group);
      if (s->show == RETRO_VIDEO_SCREEN_SHOW_LAYER)
         RARCH_LOG("[Video] Screen %u layer: blend %u, z %u, "
               "rect %.3f %.3f %.3f %.3f.\n",
               i + 1, s->blend, s->z, s->x, s->y, s->width, s->height);
   }
}

/* A blend's status flag is BLEND_ALPHA shifted by the blend. */
typedef char video_driver_views_blend_flags_fit[
   (RETRO_VIDEO_VIEWS_STATUS_BLEND_NONE
      == (RETRO_VIDEO_VIEWS_STATUS_BLEND_ALPHA
         << RETRO_VIDEO_SCREEN_BLEND_NONE)) ? 1 : -1];

static void video_driver_screens_resolve(video_driver_state_t *video_st,
      const settings_t *settings, const video_views_screens_t *screens);
static unsigned video_driver_screens_insets(
      const video_driver_state_t *video_st);
static void video_driver_screens_publish(video_driver_state_t *video_st,
      unsigned insets);
static unsigned video_driver_views_screens_status(
      const video_driver_state_t *video_st, uint32_t flags);
static unsigned video_driver_views_screen_caps(
      const video_driver_state_t *video_st, uint32_t flags, bool hdr_restricted);
static unsigned video_driver_views_configured_hdr(
      const video_driver_state_t *video_st, const settings_t *settings,
      const video_views_map_t *map, const video_views_screens_t *screens,
      bool described, unsigned *held, uint32_t *bases);

bool video_driver_set_views(struct retro_video_views *views)
{
   bool described;
   bool in_use;
   unsigned skip = 0;
   video_views_map_t map;
   video_views_screens_t screens;
   video_driver_state_t *video_st = &video_driver_st;
   const settings_t *settings = config_get_ptr();
   unsigned held = video_st->views_hdr_layers;
   uint32_t bases = video_st->views_hdr_bases;
   unsigned hdr;
#ifdef HAVE_OPENXR
   int eyes[2];
   bool tracking = (video_driver_xr_headset()
         & VIDEO_XR_HEADSET_TRACKING) != 0;
#endif
   if (!views || !video_views_validate_map(views, &map, &screens))
      return false;
#ifdef HAVE_OPENXR
   /* What a headset follows is one pair of eyes. */
   if (     tracking && views->num_views
         && (views->flags & RETRO_VIDEO_VIEWS_FLAG_TRACKED)
         && !video_views_eye_pair(&map, eyes))
      return false;
#endif
   hdr = video_driver_views_configured_hdr(video_st, settings,
         &map, &screens, true, &held, &bases);
   if (map.image | map.layer | map.upright)
   {
      gfx_ctx_flags_t flags;
      unsigned s;
      unsigned status;
      flags.flags = 0;
      video_context_driver_get_flags(&flags);
      status = video_driver_views_screen_caps(video_st, flags.flags, hdr != 0);
      if (!(status & RETRO_VIDEO_VIEWS_STATUS_IMAGES))
         skip |= map.image;
      skip |= video_screen_prefs_upright_out(&map, &screens, status,
            runloop_state_get_ptr()->system.rotation != 0);
      for (s = 0; s < screens.count; s++)
      {
         unsigned blend = screens.screens[s].blend;
         if (     (map.layer & (1u << s))
               && blend <= RETRO_VIDEO_SCREEN_BLEND_NONE
               && !(status & (RETRO_VIDEO_VIEWS_STATUS_BLEND_ALPHA << blend)))
            skip |= 1u << s;
      }
   }
   if (!video_screen_images_set(views, &map, skip, &map.rules_out))
      return false;
   video_st->views_hdr_layers    = held;
   video_st->views_hdr_bases     = bases;
   video_st->views_hdr_described = true;
   retro_atomic_store_release_int(&video_st->views_hdr_restricted, hdr != 0);
   if (     (views->flags & RETRO_VIDEO_VIEWS_FLAG_SCREENS)
         && views->screens_left_out)
      *views->screens_left_out = map.rules_out | skip;
   in_use    = video_st->screen_prefs.in_use;
   if (map.num_views && video_st->screen_prefs.core_loaded && !in_use)
   {
      video_st->screen_prefs.in_use = true;
      video_screen_prefs_layouts_moved(&video_st->screen_prefs);
   }
   described = video_driver_views_take_screens(video_st, &screens);
   /* The rows' values as they now resolve, before the next frame */
   if (described || in_use != video_st->screen_prefs.in_use)
   {
      if (settings)
      {
         video_driver_screens_resolve(video_st, settings, &video_st->views_screens);
         video_driver_screens_publish(video_st,
               video_driver_screens_insets(video_st));
      }
   }
   if (described || memcmp(&map, &video_st->views, sizeof(map)))
   {
      video_st->views = map;
      video_st->views_gen++;
      RARCH_LOG("[Video] View map: %u views, %u screens.\n",
            map.num_views, map.num_screens);
      if (described)
         video_driver_views_log_screens(&screens);
   }
#ifdef HAVE_OPENXR
   video_driver_views_to_headset(views, tracking);
#endif
   return true;
}

bool video_driver_vr_content_active(void)
{
#ifdef HAVE_OPENXR
   return vr_saved_valid;
#else
   return false;
#endif
}

#ifdef SHADER_LOAD_STEPPER
/* More views while the game runs: their filter chains are built beside
 * the frames where the driver and the settings have presets load so */
static bool video_driver_views_grow(video_driver_state_t *video_st,
      unsigned count)
{
   return count > video_st->views_driver_count
      && video_st->data
      && video_st->poke
      && video_st->poke->grow_view_count
      && video_driver_views_load_may(video_st)
      && video_st->poke->grow_view_count(video_st->data, count);
}
#endif

/* Main thread only: a driver parses its shader preset for the view
 * chains inside set_view_count. */
static void video_driver_views_set_count(video_driver_state_t *video_st,
      unsigned count)
{
   if (count == video_st->views_driver_count)
      return;
#ifdef SHADER_LOAD_STEPPER
   if (video_driver_views_grow(video_st, count))
   {
      video_st->views_driver_count = count;
      return;
   }
#endif
   if (video_st->data && video_st->poke && video_st->poke->set_view_count)
      video_st->poke->set_view_count(video_st->data, count);
   video_st->views_driver_count = count;
}

void video_driver_clear_views(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   settings_t *settings           = config_get_ptr();
   video_driver_views_set_count(video_st, 0);
   memset(&video_st->views,        0, sizeof(video_st->views));
   memset(&video_st->views_split,  0, sizeof(video_st->views_split));
   memset(&video_st->views_core,   0, sizeof(video_st->views_core));
   memset(&video_st->views_core_screens, 0, sizeof(video_st->views_core_screens));
   memset(&video_st->views_frame,  0, sizeof(video_st->views_frame));
   memset(&video_st->views_skipped, 0, sizeof(video_st->views_skipped));
   memset(&video_st->views_skipped_screens, 0, sizeof(video_st->views_skipped_screens));
   memset(&video_st->views_layout, 0, sizeof(video_st->views_layout));
   memset(&video_st->views_screens, 0, sizeof(video_st->views_screens));
   video_driver_views_publish_names(video_st);
   video_st->views_frame_dims   = 0;
   video_st->views_gen++;
   video_st->views_core_gen++;
   video_st->views_snap_valid   = false;
   video_st->views_split_valid  = false;
   video_st->views_layout_valid = false;
   video_st->views_presented    = false;
   video_st->views_fallback     = false;
   video_st->views_images_arranged = false;
   video_st->views_hdr_layers      = 0;
   video_st->views_hdr_bases       = 0;
   video_st->views_hdr_described   = false;
#ifdef HAVE_VIDEO_WINDOWS
   retro_atomic_store_release_int(&video_st->window_displays_wanted, 0);
#endif
   video_driver_views_refresh_hdr(video_st, settings);
   /* Without the core's defaults or its arrangement */
   if (settings)
   {
      video_driver_screens_resolve(video_st, settings, &video_st->views_screens);
      video_driver_screens_publish(video_st,
            video_driver_screens_insets(video_st));
   }
#ifdef HAVE_THREADS
   /* Withdraw the redraw's texture references before retiring them. */
   video_driver_views_core_publish(video_st, NULL, false);
#endif
   video_screen_images_clear();
   video_st->headset_view     = VIDEO_HEADSET_VIEW_IMMERSIVE;
#ifdef HAVE_VIDEO_WINDOWS
   /* The next content starts with no closes */
   video_driver_restore_windows();
#endif
#if defined(ANDROID) && defined(HAVE_VIDEO_WINDOWS)
   video_st->windows_blank.flags     = 0;
   video_st->windows_blank.flip_mode = 0;
   retro_atomic_store_release_int(&video_st->windows_blank_resend, 1);
#endif
}

size_t video_driver_screen_label(unsigned screen, const char *fmt,
      char *s, size_t len)
{
   video_views_names_t names;
   if (screen < RETRO_VIDEO_SCREENS_MAX)
   {
      video_driver_get_screen_names(&names);
      if (*names.name[screen])
         return strlcpy(s, names.name[screen], len);
   }
   return (size_t)snprintf(s, len, fmt, screen + 1);
}

/* @screen's global values: the settings as loaded */
static void video_driver_screen_global(const settings_t *settings,
      unsigned screen, video_screen_values_t *out)
{
   memset(out, 0, sizeof(*out));
#ifdef HAVE_VIDEO_WINDOWS
   out->window_pos        = settings->uints.video_screen_window_pos[screen];
   out->window_dims       = settings->uints.video_screen_window_dims[screen];
   out->window_fullscreen = settings->bools.video_screen_window_fullscreen[screen];
   out->window_pos_set    = settings->bools.video_screen_window_pos_set[screen];
#endif
   out->xr.x              = settings->floats.video_screen_xr_x[screen];
   out->xr.y              = settings->floats.video_screen_xr_y[screen];
   out->xr.z              = settings->floats.video_screen_xr_z[screen];
   out->xr.yaw            = settings->floats.video_screen_xr_yaw[screen];
   out->xr.pitch          = settings->floats.video_screen_xr_pitch[screen];
   out->xr.roll           = settings->floats.video_screen_xr_roll[screen];
   out->xr.scale          = settings->floats.video_screen_xr_scale[screen];
   out->xr.visible        = settings->bools.video_screen_xr_visible[screen];
   out->corner            = settings->uints.video_screen_corner[screen];
   out->size              = settings->uints.video_screen_size[screen];
   out->opacity           = settings->uints.video_screen_opacity[screen];
   strlcpy(out->display, settings->arrays.video_screen_display[screen],
         sizeof(out->display));
   out->shader            = VIDEO_SCREEN_SHADER_GAME;
   out->filter            = settings->bools.video_smooth
      ? VIDEO_SCREEN_FILTER_SMOOTH : VIDEO_SCREEN_FILTER_SHARP;
   out->integer           = settings->bools.video_scale_integer
      ? VIDEO_SCREEN_INTEGER_ON : VIDEO_SCREEN_INTEGER_OFF;
}

/* The global settings' built-in defaults */
static void video_driver_screen_defaults(video_screen_values_t *out)
{
   memset(out, 0, sizeof(*out));
   video_views_xr_reset(&out->xr, 1);
}

static unsigned video_driver_screen_resolve(
      const video_driver_state_t *video_st, const settings_t *settings,
      const video_views_screens_t *screens, unsigned screen,
      video_screen_values_t *out)
{
   video_driver_screen_global(settings, screen, out);
   return video_screen_prefs_resolve(
         video_st->screen_prefs.in_use ? &video_st->screen_prefs : NULL,
         screens, out, screen, out);
}

/* Only the main thread can resolve preferences or inspect the Slang
 * slots. A layer withheld for its encoding may vanish from the next map;
 * remember its base while that selection can still participate. */
static unsigned video_driver_views_configured_hdr(
      const video_driver_state_t *video_st, const settings_t *settings,
      const video_views_map_t *map, const video_views_screens_t *screens,
      bool described, unsigned *held, uint32_t *bases)
{
   unsigned hdr = 0;
#ifdef HAVE_SLANG
   unsigned s, configured = 0, off = 0;
   unsigned declared = (1u << map->num_screens) - 1u;
   const video_screen_prefs_t *prefs = video_st->screen_prefs.core_loaded
      || video_st->screen_prefs.in_use ? &video_st->screen_prefs : NULL;
   if (     !settings || !settings->bools.video_shader_enable
         || !(video_st->screen_presets & (1u << RARCH_SHADER_SLANG)))
      return 0;
#ifdef HAVE_MENU
   if (video_st->menu_driver_shader
         && (video_st->menu_driver_shader->flags & SHDR_FLAG_DISABLED))
      return 0;
#endif
   for (s = 0; s < VIDEO_SCREEN_SHADERS_SLOTS; s++)
   {
      const video_screen_shaders_slot_t *slot = &video_st->screen_shaders.slot[s];
      if (slot->screens && slot->preset && slot->type == RARCH_SHADER_SLANG)
      {
         int mode = video_shader_get_hdr_mode(slot->preset);
         if (mode > 0 || (mode < 0 && slot->preset->slang_final_hdr))
            configured |= slot->screens;
      }
   }
   *held &= configured;
   if (!configured)
      return 0;
   for (s = 0; s < RETRO_VIDEO_SCREENS_MAX; s++)
   {
      video_screen_values_t values;
      unsigned bit = 1u << s;
      if (!((declared | configured) & bit))
         continue;
      video_driver_screen_global(settings, s, &values);
      video_screen_prefs_resolve(prefs, screens, &values, s, &values);
      if (string_is_equal(values.display, VIDEO_WINDOW_DISPLAY_OFF))
         off |= bit;
   }
   /* Until the first SET there is no topology to rule out a slot. */
   if (!described)
      return configured & ~off;
   for (s = 0; s < RETRO_VIDEO_SCREENS_MAX; s++)
   {
      unsigned bit = 1u << s;
      unsigned root;
      if (!(configured & bit) || (off & bit))
         continue;
      if (declared & bit)
      {
         if (!(map->layer & bit))
         {
            *held &= ~bit;
            hdr   |= bit & ~(map->viewless | map->rules_out);
            continue;
         }
         if (     s >= screens->count
               || screens->screens[s].blend > RETRO_VIDEO_SCREEN_BLEND_NONE
               || ((map->viewless & bit) && !(*held & bit)))
         {
            *held &= ~bit;
            continue;
         }
         root = screens->screens[s].base;
      }
      else if (*held & bit)
         root = VIDEO_VIEWS_NIBBLE(*bases, s);
      else
         continue;
      if (!(declared & ~(map->viewless | map->rules_out | map->layer | off)
               & (1u << root)))
         continue;
      *bases = (*bases & ~(0xfu << (4 * s))) | (root << (4 * s));
      *held |= bit;
      hdr   |= bit;
   }
#else
   (void)video_st;
   (void)settings;
   (void)map;
   (void)screens;
   (void)described;
   (void)held;
   (void)bases;
#endif
   return hdr;
}

void video_driver_views_refresh_hdr(video_driver_state_t *video_st,
      const settings_t *settings)
{
   unsigned hdr = video_driver_views_configured_hdr(video_st, settings,
         &video_st->views, &video_st->views_screens, video_st->views_hdr_described,
         &video_st->views_hdr_layers, &video_st->views_hdr_bases);
   retro_atomic_store_release_int(&video_st->views_hdr_restricted, hdr != 0);
}

/* Main thread: each screen's values for this frame */
static void video_driver_screens_resolve(video_driver_state_t *video_st,
      const settings_t *settings, const video_views_screens_t *screens)
{
   unsigned s;
   for (s = 0; s < RETRO_VIDEO_VIEWS_MAX; s++)
      video_st->screens_defaults[s] = video_driver_screen_resolve(video_st,
            settings, screens, s, &video_st->screens_resolved[s]);
}

/* Main thread: the screens drawn over another as the next frame
 * arranges them, so a Display choice made since the last frame counts;
 * with no map, those whose Display is an Over value */
static VIDEO_NOINLINE unsigned video_driver_screens_insets(
      const video_driver_state_t *video_st)
{
   unsigned s;
   unsigned insets = 0;
   if (video_st->views_presented)
   {
      video_views_map_t map;
      memset(&map, 0, sizeof(map));
      map.num_screens = video_st->views_core.num_screens;
      map.viewless    = video_st->views_core.viewless;
      map.image       = video_st->views_core.image;
      map.rules_out   = video_st->views_core.rules_out;
      map.layer       = video_st->views_core.layer;
      map.upright     = video_st->views_core.upright;
      map.stack.caps  = video_st->views_core.stack.caps;
      video_screen_prefs_arrange(video_st->screens_resolved,
            video_st->screens_defaults, &video_st->views_screens,
            video_st->views_images_arranged,
            runloop_state_get_ptr()->system.rotation != 0, &map);
      return map.over;
   }
   for (s = 0; s < RETRO_VIDEO_VIEWS_MAX; s++)
      if (video_screen_prefs_over_base(
               video_st->screens_resolved[s].display) >= 0)
         insets |= 1u << s;
   return insets;
}

/* Main thread: publishes each screen whose resolved values, defaults,
 * own file and its state or bit in @insets differ from those last
 * published */
static void video_driver_screens_publish(video_driver_state_t *video_st,
      unsigned insets)
{
   unsigned s;
   /* A pick published before the next frame reads the driver's types,
    * not the last frame's */
   video_st->screen_shaders.types = video_st->screen_presets;
   for (s = 0; s < RETRO_VIDEO_VIEWS_MAX; s++)
   {
      video_screen_shown_t *shown   = &video_st->screens_shown[s];
      video_screen_shown_box_t *box = &video_st->screens_shown_box[s];
      bool inset                    = ((insets >> s) & 1u) != 0;
      const char *name              = s < RETRO_VIDEO_SCREENS_MAX
         ? path_basename(video_st->screen_shaders.path[s]) : "";
      bool failed                   = video_screen_shaders_state(
            &video_st->screen_shaders, s)
         == VIDEO_SCREEN_SHADER_STATE_FAILED;
      if (     shown->inset    == inset
            && shown->failed   == failed
            && shown->defaults == video_st->screens_defaults[s]
            && string_is_equal(shown->name, name)
            && !memcmp(&shown->values, &video_st->screens_resolved[s],
               sizeof(shown->values)))
         continue;
      memcpy(&shown->values, &video_st->screens_resolved[s],
            sizeof(shown->values));
      strlcpy(shown->name, name, sizeof(shown->name));
      shown->defaults = video_st->screens_defaults[s];
      shown->inset    = inset;
      shown->failed   = failed;
      retro_seqlatch_publish(&box->seq, box->words, shown, sizeof(*shown));
   }
   video_st->screens_insets = insets;
}

unsigned video_driver_screen_get(unsigned screen, video_screen_values_t *out)
{
   settings_t *settings = config_get_ptr();
   if (screen >= RETRO_VIDEO_VIEWS_MAX || !settings)
   {
      video_driver_screen_defaults(out);
      return 0;
   }
   return video_driver_screen_resolve(&video_driver_st, settings,
         &video_driver_st.views_screens, screen, out);
}

void video_driver_screen_set(unsigned screen, unsigned bits,
      const video_screen_values_t *values)
{
   video_screen_values_t defaults;
   video_driver_state_t *video_st = &video_driver_st;
   settings_t *settings           = config_get_ptr();
   if (screen >= RETRO_VIDEO_VIEWS_MAX || !settings)
      return;
   if (video_st->screen_prefs.in_use)
   {
      /* Default clears the entry: the core's value or the global one
       * shows through */
      unsigned cleared = 0;
      if (values)
      {
         if (!values->corner)
            cleared |= VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_CORNER);
         if (!values->size)
            cleared |= VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SIZE);
         if (!values->opacity)
            cleared |= VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_OPACITY);
         cleared &= bits;
         video_screen_prefs_set(&video_st->screen_prefs, screen, cleared,
               NULL);
      }
      video_screen_prefs_set(&video_st->screen_prefs, screen,
            bits & ~cleared, values);
   }
   else
   {
      /* Kept per core only */
      bits &= ~(  VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SHADER)
                | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_FILTER)
                | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_INTEGER));
      if (!bits)
         return;
      if (!values)
      {
         video_driver_screen_defaults(&defaults);
         values = &defaults;
      }
      if (bits & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY))
         strlcpy(settings->arrays.video_screen_display[screen],
               values->display,
               sizeof(settings->arrays.video_screen_display[screen]));
      if (bits & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_CORNER))
         settings->uints.video_screen_corner[screen]  = values->corner;
      if (bits & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SIZE))
         settings->uints.video_screen_size[screen]    = values->size;
      if (bits & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_OPACITY))
         settings->uints.video_screen_opacity[screen] = values->opacity;
#ifdef HAVE_VIDEO_WINDOWS
      {
         unsigned *pos  = &settings->uints.video_screen_window_pos[screen];
         unsigned *dims = &settings->uints.video_screen_window_dims[screen];
         if (bits & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_FULLSCREEN))
            settings->bools.video_screen_window_fullscreen[screen] =
               values->window_fullscreen;
         if (bits & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_X))
            *pos  = VIDEO_POS_PACK(VIDEO_POS_X(values->window_pos),
                  VIDEO_POS_Y(*pos));
         if (bits & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_Y))
            *pos  = VIDEO_POS_PACK(VIDEO_POS_X(*pos),
                  VIDEO_POS_Y(values->window_pos));
         if (bits & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_WIDTH))
            *dims = VIDEO_SCALE_PACK(VIDEO_SCALE_W(values->window_dims),
                  VIDEO_SCALE_H(*dims));
         if (bits & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_HEIGHT))
            *dims = VIDEO_SCALE_PACK(VIDEO_SCALE_W(*dims),
                  VIDEO_SCALE_H(values->window_dims));
         if (bits & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_POS_SET))
            settings->bools.video_screen_window_pos_set[screen] =
               values->window_pos_set;
      }
#endif
      if (bits & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_XR_X))
         settings->floats.video_screen_xr_x[screen]     = values->xr.x;
      if (bits & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_XR_Y))
         settings->floats.video_screen_xr_y[screen]     = values->xr.y;
      if (bits & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_XR_Z))
         settings->floats.video_screen_xr_z[screen]     = values->xr.z;
      if (bits & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_XR_YAW))
         settings->floats.video_screen_xr_yaw[screen]   = values->xr.yaw;
      if (bits & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_XR_PITCH))
         settings->floats.video_screen_xr_pitch[screen] = values->xr.pitch;
      if (bits & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_XR_ROLL))
         settings->floats.video_screen_xr_roll[screen]  = values->xr.roll;
      if (bits & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_XR_SCALE))
         settings->floats.video_screen_xr_scale[screen] = values->xr.scale;
      if (bits & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_XR_VISIBLE))
         settings->bools.video_screen_xr_visible[screen] = values->xr.visible;
      settings->flags |= SETTINGS_FLG_MODIFIED;
   }
   if (bits & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SHADER))
   {
      video_st->screen_shaders.later = true;
      video_screen_shaders_prepare(&video_st->screen_shaders,
            video_st->screen_prefs.values, RETRO_VIDEO_SCREENS_MAX,
            settings->paths.directory_video_shader);
      video_st->screen_shaders.later = false;
   }
   video_driver_views_refresh_hdr(video_st, settings);
   /* A write within a frame, as a bounds take is, reaches its windows */
   video_st->screens_defaults[screen] = video_driver_screen_resolve(
         video_st, settings, &video_st->views_screens, screen,
         &video_st->screens_resolved[screen]);
   /* Only a Display can make or end an inset */
   video_driver_screens_publish(video_st,
         (bits & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY))
         ? video_driver_screens_insets(video_st) : video_st->screens_insets);
}

static void video_driver_screen_layout_defaults(video_layout_values_t *out)
{
   memset(out, 0, sizeof(*out));
   out->ratio          = VIDEO_SCREEN_RATIO_DEFAULT;
   out->small_position = VIDEO_SMALL_POSITION_RIGHT;
   out->small_size     = VIDEO_SMALL_SIZE_MAX;
}

/* The layout set in use: the game's own, or the core's */
static video_layout_set_t *video_driver_layouts(video_driver_state_t *video_st)
{
   video_screen_prefs_t *prefs = &video_st->screen_prefs;
   return prefs->game_in_use ? &prefs->game : &prefs->layouts;
}

/* The same, NULL while the global settings hold the layout */
static video_layout_set_t *video_driver_layouts_stored(
      video_driver_state_t *video_st)
{
   return video_screen_prefs_layouts_used(&video_st->screen_prefs)
      ? video_driver_layouts(video_st) : NULL;
}

/* The global settings' layout, one out of its range its default */
static void video_driver_layout_global(video_layout_values_t *out)
{
   video_layout_values_t defaults;
   const settings_t *settings = config_get_ptr();
   video_driver_screen_layout_defaults(&defaults);
   if (!settings)
   {
      *out = defaults;
      return;
   }
   out->layout         = settings->uints.video_screen_layout;
   out->swap           = settings->bools.video_screen_swap;
   out->ratio          = settings->floats.video_screen_ratio;
   out->gap            = settings->uints.video_screen_gap;
   out->small_position = settings->uints.video_screen_small_position;
   out->small_size     = settings->uints.video_screen_small_size;
   out->rotation       = settings->uints.video_screen_rotation;
   video_layout_prefs_check(out, &defaults);
}

/* The layout with @slot's values, -1 for the default */
static void video_driver_layout_resolve(int slot, video_layout_values_t *out)
{
   video_driver_layout_global(out);
   video_layout_set_resolve(video_driver_layouts_stored(&video_driver_st),
         slot, out, out);
}

/* @display's slot in @set; -1 for none, which no edit may take for the
 * default's */
static int video_driver_layout_slot(const video_layout_set_t *set,
      const char *display)
{
#ifdef HAVE_VIDEO_WINDOWS
   if (set)
      return video_windows_key_slot(set->display[0].name,
            sizeof(set->display[0]), VIDEO_LAYOUT_DISPLAYS_MAX, display,
            NULL, 0, false);
#else
   (void)set;
   (void)display;
#endif
   return -1;
}

#ifdef HAVE_VIDEO_WINDOWS
/* The same for an edit: a display without one gets one with the default's
 * values, unless every slot is a listed display's */
static int video_driver_layout_slot_make(video_layout_set_t *set,
      const char *display)
{
   unsigned count;
   video_layout_values_t values;
   const video_window_display_t *displays =
      video_driver_borrow_window_displays(&count);
   int slot = video_windows_key_slot(set->display[0].name,
         sizeof(set->display[0]), VIDEO_LAYOUT_DISPLAYS_MAX, display,
         displays, count, true);
   if (slot < 0 || string_is_equal(set->display[slot].name, display))
      return slot;
   /* It can hold the layout of a display that is not connected */
   video_layout_set_free(set, slot);
   strlcpy(set->display[slot].name, display,
         sizeof(set->display[slot].name));
   video_driver_layout_resolve(-1, &values);
   video_layout_set_put(set, slot, VIDEO_LAYOUT_DISPLAY_PREFS, &values);
   return slot;
}
#endif

/* A headset draws the screens itself, whatever the window does */
static bool video_driver_headset_visible(void)
{
#ifdef HAVE_OPENXR
   return (video_driver_xr_headset() & VIDEO_XR_HEADSET_VISIBLE) != 0;
#else
   return false;
#endif
}

#ifdef HAVE_VIDEO_WINDOWS
/* Whether @w's key and slot are to be found again, for @from: names are
 * compared only once something they go by moved */
static bool video_driver_layout_window_moved(video_driver_state_t *video_st,
      video_layout_window_t *w, unsigned from)
{
   unsigned gen      = video_st->screen_prefs.layouts_gen;
   unsigned displays = video_driver_window_displays_taken();
   if (w->gen == gen && w->displays == displays && w->from == from)
      return false;
   w->gen      = gen;
   w->displays = displays;
   w->from     = from;
   return true;
}

/* The slot of RetroArch's display, -1 for none */
static int video_driver_layout_slot_main(video_driver_state_t *video_st)
{
   video_layout_window_t *w = &video_st->layout_main;
   if (video_driver_layout_window_moved(video_st, w, video_hdr_poll.gen))
   {
      strlcpy(w->key, video_driver_main_display_key(), sizeof(w->key));
      w->slot = video_driver_layout_slot(video_driver_layouts(video_st),
            w->key);
   }
   return w->slot;
}

/* The same for @list's display @ordinal, which has the placed window */
static int video_driver_layout_slot_placed(video_driver_state_t *video_st,
      const video_window_display_t *list, unsigned count, unsigned ordinal)
{
   video_layout_window_t *w = &video_st->layout_placed;
   if (video_driver_layout_window_moved(video_st, w, ordinal))
   {
      unsigned i;
      w->key[0] = '\0';
      for (i = 0; i < count; i++)
         if (list[i].ordinal == ordinal)
         {
            video_windows_display_key(list, i, w->key, sizeof(w->key));
            break;
         }
      w->slot = video_driver_layout_slot(video_driver_layouts(video_st),
            w->key);
   }
   return w->slot;
}

/* The slot @w's display has in the layouts as they are now: they can move
 * after its frame */
static int video_driver_layout_slot_now(video_driver_state_t *video_st,
      const video_layout_window_t *w)
{
   if (w->gen == video_st->screen_prefs.layouts_gen)
      return w->slot;
   return video_driver_layout_slot(video_driver_layouts(video_st), w->key);
}

/* The window whose display has the most of @f's screens; RetroArch's wins a
 * tie, and NULL: every display has the default. @f: a frame's windows,
 * before or after the swap (it trades root screens only); NULL without
 * any. */
static const video_layout_window_t *video_driver_layout_window_most(
      video_driver_state_t *video_st, const video_windows_frame_t *f)
{
   if (video_st->layout_default_only || !video_driver_layouts_stored(video_st))
      return NULL;
   /* Only a placed window shows more than one, or has another layout */
   if (f && f->display)
   {
      unsigned roots = video_views_roots(&f->core);
      unsigned here  = f->plan.main_mask & roots;
      unsigned there = f->window_screens[VIDEO_WINDOWS_PRESENTATION] & roots;
      for (; here && there; here &= here - 1)
         there &= there - 1;
      if (there)
         return &video_st->layout_placed;
   }
   return &video_st->layout_main;
}
#endif

/* The main window's layout this frame. The default is resolved here once
 * for all of the frame's windows: this goes before the placed one's. */
static void video_driver_layout_main(video_driver_state_t *video_st,
      video_layout_values_t *out)
{
   video_driver_layout_resolve(-1, out);
#ifdef HAVE_VIDEO_WINDOWS
   video_st->layout_default      = *out;
   /* Every window of a session has it, as a headset does */
   video_st->layout_default_only = video_st->views_core.num_units >= 2
      || video_driver_headset_visible();
   if (!video_st->layout_default_only)
      video_layout_set_own(video_driver_layouts_stored(video_st),
            video_driver_layout_slot_main(video_st), out);
#else
   (void)video_st;
#endif
}

const char *video_driver_main_display_key(void)
{
#ifdef HAVE_VIDEO_WINDOWS
   const settings_t *settings = config_get_ptr();
   if (settings)
      return settings->arrays.video_hdr_main_display;
#endif
   return "";
}

bool video_driver_screen_layout_get(const char *display,
      video_layout_values_t *out)
{
   int slot = video_driver_layout_slot(
         video_driver_layouts_stored(&video_driver_st), display);
   video_driver_layout_resolve(slot, out);
   return slot >= 0;
}

void video_driver_screen_layout_clear(const char *display)
{
   video_driver_state_t *video_st = &video_driver_st;
   video_layout_set_t *set        = video_driver_layouts_stored(video_st);
   int slot                       = video_driver_layout_slot(set, display);
   if (slot < 0)
      return;
   video_layout_set_free(set, slot);
   video_screen_prefs_layouts_moved(&video_st->screen_prefs);
}

void video_driver_screen_layout_set(const char *display, unsigned bits,
      const video_layout_values_t *values)
{
   video_layout_values_t defaults;
   video_driver_state_t *video_st = &video_driver_st;
   settings_t *settings           = config_get_ptr();
   video_layout_set_t *set        = video_driver_layouts_stored(video_st);
   int slot                       = -1;
#ifdef HAVE_VIDEO_WINDOWS
   if (!string_is_empty(display))
   {
      bits &= VIDEO_LAYOUT_DISPLAY_PREFS;
      if (!set || !bits)
         return;
      slot  = values ? video_driver_layout_slot_make(set, display)
         : video_driver_layout_slot(set, display);
      if (slot < 0)
         return;
      if (!values)
      {
         video_driver_layout_resolve(-1, &defaults);
         values = &defaults;
      }
   }
#else
   (void)display;
#endif
   if (set)
   {
      /* A game keeps the layouts it has until Remove */
      if (!values && video_st->screen_prefs.game_in_use)
      {
         video_driver_layout_global(&defaults);
         values = &defaults;
      }
      video_layout_set_put(set, slot, bits, values);
      video_screen_prefs_layouts_moved(&video_st->screen_prefs);
      return;
   }
   if (!settings)
      return;
   if (!values)
   {
      video_driver_screen_layout_defaults(&defaults);
      values = &defaults;
   }
   if (bits & VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_LAYOUT))
      settings->uints.video_screen_layout         = values->layout;
   if (bits & VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_SWAP))
      settings->bools.video_screen_swap           = values->swap;
   if (bits & VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_RATIO))
      settings->floats.video_screen_ratio         = values->ratio;
   if (bits & VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_GAP))
      settings->uints.video_screen_gap            = values->gap;
   if (bits & VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_SMALL_POSITION))
      settings->uints.video_screen_small_position = values->small_position;
   if (bits & VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_SMALL_SIZE))
      settings->uints.video_screen_small_size     = values->small_size;
   if (bits & VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_ROTATION))
      settings->uints.video_screen_rotation       = values->rotation;
   settings->flags |= SETTINGS_FLG_MODIFIED;
}

unsigned video_driver_game_layouts(void)
{
   const video_screen_prefs_t *prefs = &video_driver_st.screen_prefs;
   if (!*prefs->game_name || !video_screen_prefs_layouts_used(prefs))
      return VIDEO_GAME_LAYOUTS_NONE;
   return prefs->game_in_use
      ? VIDEO_GAME_LAYOUTS_IN_USE : VIDEO_GAME_LAYOUTS_CAN_SAVE;
}

bool video_driver_game_layouts_save(void)
{
#ifdef HAVE_CONFIGFILE
   video_layout_values_t values;
   video_screen_prefs_t *prefs = &video_driver_st.screen_prefs;
   if (video_driver_game_layouts() != VIDEO_GAME_LAYOUTS_CAN_SAVE)
      return false;
   /* Those of the global settings too: the game keeps what is shown */
   video_driver_layout_resolve(-1, &values);
   prefs->game       = prefs->layouts;
   video_layout_set_put(&prefs->game, -1,
         VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_COUNT) - 1, &values);
   prefs->game.dirty = true;
   if (config_save_video_game_layouts(prefs->library_name,
            prefs->game_name, &prefs->game))
   {
      prefs->game_in_use = true;
      video_screen_prefs_layouts_moved(prefs);
      return true;
   }
   memset(&prefs->game, 0, sizeof(prefs->game));
#endif
   return false;
}

bool video_driver_game_layouts_remove(void)
{
#ifdef HAVE_CONFIGFILE
   video_layout_set_t none;
   video_screen_prefs_t *prefs = &video_driver_st.screen_prefs;
   if (video_driver_game_layouts() != VIDEO_GAME_LAYOUTS_IN_USE)
      return false;
   /* An empty set deletes the file */
   memset(&none, 0, sizeof(none));
   none.dirty = true;
   if (config_save_video_game_layouts(prefs->library_name,
            prefs->game_name, &none))
   {
      prefs->game        = none;
      prefs->game_in_use = false;
      video_screen_prefs_layouts_moved(prefs);
      return true;
   }
#endif
   return false;
}

/* What limits the last frame's layout, an enum video_layout_result */
static unsigned video_driver_layout_limit(
      const video_driver_state_t *video_st)
{
   bool headset   = video_driver_headset_visible();
   unsigned roots = video_st->views_presented
      ? video_views_roots(&video_st->views_core) : 0;
   if (!(roots & (roots - 1)) || (video_st->views_fallback && !headset))
      return VIDEO_LAYOUT_ONE_SCREEN;
   if (video_st->views_core.num_units >= 2)
      return VIDEO_LAYOUT_SESSION;
   return headset ? VIDEO_LAYOUT_HEADSET : VIDEO_LAYOUT_DONE;
}

static bool video_driver_layout_default_only_now(
      const video_driver_state_t *video_st)
{
#ifdef HAVE_VIDEO_WINDOWS
   return video_st->layout_default_only;
#else
   return video_st->views_core.num_units >= 2
      || video_driver_headset_visible();
#endif
}

#ifdef HAVE_VIDEO_WINDOWS
static unsigned video_driver_layout_window_roots(
      const video_driver_state_t *video_st, unsigned w)
{
   unsigned screens = (video_st->views_presented && !video_st->views_fallback)
      ? video_views_roots(&video_st->views_core) : 0;
   if (video_st->windows_wanted)
      screens &= w ? video_st->windows.window_screens[w]
         : video_st->windows.plan.main_mask;
   else if (w)
      return 0;
   return screens;
}

/* Whether window @w of the last frame, 0 the main one, has two screens to
 * lay out: one alone looks the same in every layout */
static bool video_driver_layout_window_shows(
      const video_driver_state_t *video_st, unsigned w)
{
   unsigned screens = video_driver_layout_window_roots(video_st, w);
   return (screens & (screens - 1)) != 0;
}
#endif

/* Whether any window of the last frame does */
static bool video_driver_layout_shows(const video_driver_state_t *video_st)
{
#ifdef HAVE_VIDEO_WINDOWS
   unsigned w;
   for (w = 0; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (video_driver_layout_window_shows(video_st, w))
         return true;
   return false;
#else
   return true;
#endif
}

#ifdef HAVE_VIDEO_WINDOWS
/* video_driver_layout_window_most() of the last frame */
static const video_layout_window_t *video_driver_layout_window_last(
      video_driver_state_t *video_st)
{
   return video_driver_layout_window_most(video_st,
         video_st->windows_wanted ? &video_st->windows : NULL);
}

unsigned video_driver_layouts_shown(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   const video_layout_window_t *w = video_driver_layout_window_last(video_st);
   unsigned most   = w ? (unsigned)(w->slot + 1) : 0;
   unsigned placed     = video_driver_layout_window_shows(video_st,
         VIDEO_WINDOWS_PRESENTATION) ? video_st->windows.display : 0;
   unsigned placed_one = video_driver_layout_window_roots(video_st,
         VIDEO_WINDOWS_PRESENTATION) ? video_st->windows.display : 0;
   /* Both only count up: the sum moves when either does, and with it a
    * window's display can have */
   unsigned keys       = video_st->layout_main.displays
      + video_st->layout_main.from;
   /* An ordinal and a slot are 8 at most */
   return (video_st->layout_default_only ? 1u : 0)
      | (video_driver_layout_window_shows(video_st, 0) ? 2u : 0)
      | (placed << 2) | (most << 6)
      | (video_driver_screen_layouts_idle() ? 1u << 10 : 0)
      | (video_driver_layout_window_roots(video_st, 0) ? 1u << 11 : 0)
      | (placed_one << 12) | (keys << 16);
}

unsigned video_driver_screen_layout_unseen(const char *display)
{
   const video_driver_state_t *video_st = &video_driver_st;
   if (video_st->layout_default_only)
      return VIDEO_LAYOUT_UNSEEN_DEFAULT;
   if (     string_is_equal(display, video_st->layout_main.key)
         && video_driver_layout_window_shows(video_st, 0))
      return VIDEO_LAYOUT_SEEN;
   if (     video_st->windows.display
         && string_is_equal(display, video_st->layout_placed.key)
         && video_driver_layout_window_shows(video_st,
            VIDEO_WINDOWS_PRESENTATION))
      return VIDEO_LAYOUT_SEEN;
   return VIDEO_LAYOUT_UNSEEN_SCREENS;
}
#endif

unsigned video_driver_screen_rotation_unseen(const char *display)
{
   const video_driver_state_t *video_st = &video_driver_st;
   if (video_driver_layout_default_only_now(video_st))
      return VIDEO_ROTATION_UNSEEN_IGNORED;
#ifdef HAVE_VIDEO_WINDOWS
   if (     !string_is_empty(display)
         && string_is_equal(display, video_st->layout_main.key)
         && video_driver_layout_window_roots(video_st, 0) != 0)
      return VIDEO_ROTATION_UNSEEN_NONE;
   if (     video_st->windows.display
         && !string_is_empty(display)
         && string_is_equal(display, video_st->layout_placed.key)
         && video_driver_layout_window_roots(video_st,
            VIDEO_WINDOWS_PRESENTATION) != 0)
      return VIDEO_ROTATION_UNSEEN_NONE;
   return VIDEO_ROTATION_UNSEEN_IDLE;
#else
   (void)display;
   return (video_st->views_presented && !video_st->views_fallback
         && video_views_roots(&video_st->views_core) != 0)
      ? VIDEO_ROTATION_UNSEEN_NONE : VIDEO_ROTATION_UNSEEN_IDLE;
#endif
}

/* The key of the display Next Screen Layout is for: the one with the most
 * screens in the last frame, "" where that has the default */
static const char *video_driver_layout_next_display(
      video_driver_state_t *video_st)
{
#ifdef HAVE_VIDEO_WINDOWS
   const video_layout_window_t *w = video_driver_layout_window_last(video_st);
   if (w && video_driver_layout_slot_now(video_st, w) >= 0)
      return w->key;
#else
   (void)video_st;
#endif
   return "";
}

#ifdef HAVE_VIDEO_WINDOWS
static const char *video_driver_screen_pref_instead(unsigned pref,
      bool single_ok)
{
   const unsigned bit             = VIDEO_LAYOUT_PREF_BIT(pref);
   video_driver_state_t *video_st = &video_driver_st;
   const video_layout_set_t *set  = video_driver_layouts_stored(video_st);
   const char *main_display       = video_st->layout_main.key;
   const video_layout_window_t *w;
   int slot;
   if (!set || video_st->layout_default_only)
      return "";
   slot = video_driver_layout_slot(set, main_display);
   if (slot >= 0 && (set->display[slot].set & bit))
      return main_display;
   if (single_ok
         ? video_driver_layout_window_roots(video_st, 0) != 0
         : video_driver_layout_window_shows(video_st, 0))
      return "";
   /* One written since shows with the next frame */
   w = video_driver_layout_window_last(video_st);
   if (w && w->slot >= 0)
   {
      slot = video_driver_layout_slot_now(video_st, w);
      if (slot >= 0 && (set->display[slot].set & bit))
         return w->key;
   }
   return "";
}

const char *video_driver_screen_layout_instead(void)
{
   return video_driver_screen_pref_instead(VIDEO_LAYOUT_PREF_LAYOUT, false);
}

const char *video_driver_screen_rotation_instead(void)
{
   return video_driver_screen_pref_instead(VIDEO_LAYOUT_PREF_ROTATION, true);
}

bool video_driver_screen_layouts_idle(void)
{
   const video_driver_state_t *video_st = &video_driver_st;
   const video_views_map_t *core        = &video_st->views_core;
   const video_views_screens_t *screens = &video_st->views_screens;
   unsigned s;
   unsigned count = 0;
   if (     !video_st->views_presented || video_st->views_fallback
         || video_st->layout_default_only
         || video_driver_layout_shows(video_st))
      return false;
   /* One that is Off, or over another, can be given a place */
   for (s = 0; s < core->num_screens; s++)
      if (     !((core->viewless | core->layer) & (1u << s))
            && (s >= screens->count || screens->screens[s].state
               != RETRO_VIDEO_SCREEN_STATE_ABSENT))
         count++;
   return count >= 2;
}
#endif

unsigned video_driver_screens_swap(void)
{
   video_layout_values_t values;
   unsigned limit = video_driver_layout_limit(&video_driver_st);
   if (limit != VIDEO_LAYOUT_DONE)
      return limit;
   video_driver_screen_layout_get(NULL, &values);
   values.swap = !values.swap;
   video_driver_screen_layout_set(NULL,
         VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_SWAP), &values);
   return VIDEO_LAYOUT_DONE;
}

unsigned video_driver_screen_layout_next(unsigned ticked,
      unsigned *layout)
{
   video_layout_values_t values;
   const char *display = "";
   unsigned limit      = video_driver_layout_limit(&video_driver_st);
   if (limit == VIDEO_LAYOUT_ONE_SCREEN)
      return limit;
   /* Neither a session nor a headset draws the others */
   if (limit != VIDEO_LAYOUT_DONE)
      ticked &= (1u << VIDEO_SCREEN_LAYOUT_LARGE_SMALL) - 1u;
   else if (!video_driver_layout_shows(&video_driver_st))
      return VIDEO_LAYOUT_ONE_EACH;
   else
      display = video_driver_layout_next_display(&video_driver_st);
   if (!ticked)
      return VIDEO_LAYOUT_NONE_TICKED;
   video_driver_screen_layout_get(display, &values);
   *layout = video_views_next_layout(values.layout, ticked);
   if (*layout != values.layout)
   {
      values.layout = *layout;
      video_driver_screen_layout_set(display,
            VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_LAYOUT), &values);
   }
   return VIDEO_LAYOUT_DONE;
}

void video_driver_screen_set_shader(unsigned screen, const char *path)
{
   video_screen_values_t values;
   video_driver_state_t *video_st = &video_driver_st;
   char *kept;
   if (     screen >= RETRO_VIDEO_SCREENS_MAX
         || !video_st->screen_prefs.in_use
         || string_is_empty(path)
         || strlen(path) >= sizeof(video_st->screen_shaders.path[screen]))
      return;
   kept = video_st->screen_shaders.path[screen];
   if (!string_is_equal(kept, path))
   {
      strlcpy(kept, path, sizeof(video_st->screen_shaders.path[screen]));
      video_st->screen_prefs.dirty = true;
   }
   memset(&values, 0, sizeof(values));
   values.shader = VIDEO_SCREEN_SHADER_FILE;
   video_driver_screen_set(screen,
         VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SHADER), &values);
}

int video_driver_get_screen_names(video_views_names_t *out)
{
   return video_views_names_read(&video_driver_st.views_names, out);
}

int video_driver_screen_names_stamp(void)
{
   return retro_atomic_load_acquire_int(&video_driver_st.views_names.seq);
}

int video_driver_screen_shown_read(unsigned screen, video_screen_shown_t *out)
{
   video_screen_shown_box_t *box;
   if (screen >= RETRO_VIDEO_VIEWS_MAX)
   {
      memset(out, 0, sizeof(*out));
      return 0;
   }
   box = &video_driver_st.screens_shown_box[screen];
   return retro_seqlatch_read(&box->seq, box->words, out, sizeof(*out));
}

int video_driver_screen_shown_stamp(unsigned screen)
{
   if (screen >= RETRO_VIDEO_VIEWS_MAX)
      return 0;
   return retro_atomic_load_acquire_int(
         &video_driver_st.screens_shown_box[screen].seq);
}

void video_driver_views_publish_caps(unsigned caps)
{
   retro_atomic_store_release_int(&video_driver_st.views_caps,
         (int)(caps & (VIDEO_VIEWS_CAP_BLENDS | VIDEO_VIEWS_CAP_UPRIGHT
               | VIDEO_VIEWS_CAP_ROTATION)));
}

bool video_driver_views_has_rotation(void)
{
   gfx_ctx_flags_t flags;
   flags.flags = 0;
   video_context_driver_get_flags(&flags);
   if (     !BIT32_GET(flags.flags, GFX_CTX_FLAGS_VIDEO_VIEWS)
         || BIT32_GET(flags.flags, GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK))
      return false;
   return ((unsigned)retro_atomic_load_acquire_int(&video_driver_st.views_caps)
         & VIDEO_VIEWS_CAP_ROTATION) != 0;
}

/* Screen support, including the arranger's internal turn capability. */
static unsigned video_driver_views_screen_caps(
      const video_driver_state_t *video_st, uint32_t flags, bool hdr_restricted)
{
   unsigned caps;
   if (     !BIT32_GET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS)
         || BIT32_GET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK))
      return 0;
   if (!video_st->views_images)
      return RETRO_VIDEO_VIEWS_STATUS_SCREENS;
   caps = (unsigned)retro_atomic_load_acquire_int(&video_st->views_caps);
   if (hdr_restricted)
      caps &= ~VIDEO_VIEWS_CAP_BLENDS;
   return RETRO_VIDEO_VIEWS_STATUS_SCREENS | RETRO_VIDEO_VIEWS_STATUS_IMAGES
      | caps;
}

static unsigned video_driver_views_screens_status(
      const video_driver_state_t *video_st, uint32_t flags)
{
   return video_driver_views_screen_caps(video_st, flags,
         retro_atomic_load_acquire_int(&video_st->views_hdr_restricted) != 0);
}

unsigned video_driver_views_status(void)
{
   gfx_ctx_flags_t flags;
   settings_t *settings = config_get_ptr();
   unsigned status      = 0;
   bool headset         = false;
#ifdef HAVE_OPENXR
   unsigned bits        = video_driver_xr_headset();
   headset              = (bits & VIDEO_XR_HEADSET_PRESENTING) != 0;
   /* HMD only with both eyes shown on a headset that presents. */
   if (bits & VIDEO_XR_HEADSET_TRACKING)
      status |= RETRO_VIDEO_VIEWS_STATUS_HMD
              | RETRO_VIDEO_VIEWS_STATUS_PRESENTS
              | RETRO_VIDEO_VIEWS_STATUS_STEREO;
#endif
   flags.flags = 0;
   video_context_driver_get_flags(&flags);
   if (BIT32_GET(flags.flags, GFX_CTX_FLAGS_VIDEO_VIEWS))
   {
      status |= RETRO_VIDEO_VIEWS_STATUS_PRESENTS
         | (video_driver_views_screens_status(&video_driver_st, flags.flags)
               & ~(VIDEO_VIEWS_CAP_UPRIGHT | VIDEO_VIEWS_CAP_ROTATION));
      /* A display of the driver's own per eye shows both while the
       * driver says so (the 3DS's 3D slider); a headset whatever the
       * window's mode. */
      if (BIT32_GET(flags.flags, GFX_CTX_FLAGS_VIDEO_VIEWS_OWN_EYES))
      {
         if (BIT32_GET(flags.flags, GFX_CTX_FLAGS_VIDEO_VIEWS_STEREO))
            status |= RETRO_VIDEO_VIEWS_STATUS_STEREO;
      }
      else if (settings->uints.video_stereo_mode != VIDEO_STEREO_MODE_2D
            || headset)
         status |= RETRO_VIDEO_VIEWS_STATUS_STEREO;
   }
   /* The Headset View hotkey narrows only what a headset shows. */
   if (headset)
   {
      if (video_driver_st.headset_view == VIDEO_HEADSET_VIEW_FLAT)
         status &= ~(unsigned)(RETRO_VIDEO_VIEWS_STATUS_HMD
                             | RETRO_VIDEO_VIEWS_STATUS_STEREO);
      else if (video_driver_st.headset_view
            == VIDEO_HEADSET_VIEW_STEREOSCOPIC)
         status &= ~(unsigned)RETRO_VIDEO_VIEWS_STATUS_HMD;
   }
   return status;
}

bool video_driver_views_status_changed(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   unsigned status                = video_driver_views_status();
   if (status == video_st->views_status_seen)
      return false;
   video_st->views_status_seen = status;
   return true;
}

unsigned video_driver_get_ui_dims(void)
{
   return video_views_ui_dims(video_driver_get_views_layout(),
         video_driver_get_output_dims());
}

unsigned video_frame_ui_layer_dims(const video_frame_info_t *video_info,
      unsigned layer)
{
   const video_windows_frame_t *f = video_info->windows;
   if (     f && layer < VIDEO_WINDOW_UI_LAYERS
         && f->ui[layer].window && f->ui[layer].dims)
      return f->ui[layer].dims;
   return video_views_ui_dims(&video_info->views_layout, video_info->dims);
}

unsigned video_driver_get_ui_layer_window(unsigned layer)
{
#ifdef HAVE_VIDEO_WINDOWS
   if (layer < VIDEO_WINDOW_UI_LAYERS)
      return video_driver_st.windows_ui[layer].window;
#endif
   return 0;
}

unsigned video_driver_get_ui_layer_dims(unsigned layer)
{
#ifdef HAVE_VIDEO_WINDOWS
   if (     layer < VIDEO_WINDOW_UI_LAYERS
         && video_driver_st.windows_ui[layer].window
         && video_driver_st.windows_ui[layer].dims)
      return video_driver_st.windows_ui[layer].dims;
#endif
   return video_driver_get_ui_dims();
}

float video_driver_ui_display_aspect(void)
{
#ifdef HAVE_MODELINE
   video_driver_state_t *video_st = &video_driver_st;
   if (     retro_atomic_load_acquire_int(&video_st->crt_switching_active)
         && video_st->crt_switch_st.gen
         && strcmp(video_st->crt_switch_st.gen->monitor, "lcd"))
      return (float)video_st->crt_switch_st.gen->monitor_aspect;
#endif
   return 0.0f;
}

const video_views_layout_t *video_driver_get_views_layout(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   return (video_st->views_presented && !video_st->views_fallback)
      ? &video_st->views_layout : NULL;
}

#ifdef HAVE_OPENXR
bool video_driver_get_views_core(const video_views_map_t **map,
      unsigned *frame_dims)
{
   video_driver_state_t *video_st = &video_driver_st;
   if (video_st->views_presented)
   {
      *map        = &video_st->views_core;
      *frame_dims = video_st->views_frame_dims;
      return true;
   }
   *map = NULL;
   return video_driver_cached_frame_info(frame_dims, NULL, NULL);
}
#endif

void video_driver_headset_recenter(void)
{
   video_driver_st.headset_recenter++;
   RARCH_LOG("[Video] Headset recenter requested.\n");
}

unsigned video_driver_headset_view_toggle(void)
{
#ifdef HAVE_OPENXR
   video_driver_state_t *video_st = &video_driver_st;
   if (video_driver_xr_headset() & VIDEO_XR_HEADSET_PRESENTING)
   {
      video_st->headset_view = (video_st->headset_view + 1)
         % VIDEO_HEADSET_VIEW_LAST;
      return video_st->headset_view;
   }
#endif
   return VIDEO_HEADSET_VIEW_LAST;
}

bool video_driver_blank_unused_toggle(bool *blanked, unsigned *covered)
{
#if defined(ANDROID) && defined(HAVE_VIDEO_WINDOWS)
   unsigned count;
   const video_window_display_t *list;
   video_driver_state_t *video_st = &video_driver_st;
   runloop_state_t *runloop_st    = runloop_state_get_ptr();
   if (     !(runloop_st->flags & RUNLOOP_FLAG_CORE_RUNNING)
         || runloop_st->current_core_type == CORE_TYPE_DUMMY
         || runloop_st->content_switching)
      return false;
   *blanked = video_windows_blank_flip(&video_st->windows_blank,
         config_get_ptr()->uints.video_blank_unused_screens);
   list     = video_driver_take_window_displays(video_st, &count);
   *covered = *blanked ? video_windows_blank_ids(list, count,
         video_st->windows_blank.placed, NULL) : 0;
   return true;
#else
   (void)blanked;
   (void)covered;
   return false;
#endif
}

#if defined(ANDROID) && defined(HAVE_VIDEO_WINDOWS)
void video_driver_blank_unused_resend(void)
{
   retro_atomic_store_release_int(&video_driver_st.windows_blank_resend, 1);
}
#endif

void video_driver_headset_edit(bool editing, unsigned seq)
{
   video_driver_st.headset_editing  = editing;
   video_driver_st.headset_edit_seq = seq;
}

void video_driver_headset_exit_request(void)
{
   retro_atomic_store_release_int(&video_driver_st.headset_exit, 1);
}

unsigned video_driver_headset_rate_choices(unsigned *values, unsigned cap)
{
   static const unsigned fixed[] = { 72, 90, 120, 144 };
   float rates[VIDEO_HEADSET_MAX_RATES];
   unsigned i, j;
   unsigned count                 = 0;
   unsigned n                     = 0;
   video_driver_state_t *video_st = &video_driver_st;

   if (cap < 2)
      return 0;
   if (     video_st->data && video_st->poke
         && video_st->poke->get_headset_refresh)
      video_st->poke->get_headset_refresh(video_st->data, rates,
            VIDEO_HEADSET_MAX_RATES, &count);
   if (count > VIDEO_HEADSET_MAX_RATES)
      count = VIDEO_HEADSET_MAX_RATES;
   values[n++] = VIDEO_OPENXR_REFRESH_AUTO;
   values[n++] = VIDEO_OPENXR_REFRESH_HEADSET;
   if (!count)
   {
      for (i = 0; i < sizeof(fixed) / sizeof(fixed[0]) && n < cap; i++)
         values[n++] = fixed[i];
      return n;
   }
   for (i = 0; i < count && n < cap; i++)
   {
      unsigned hz = (unsigned)(rates[i] + 0.5f);
      bool seen   = (hz <= VIDEO_OPENXR_REFRESH_HEADSET);
      for (j = 2; j < n && !seen; j++)
         seen = (values[j] == hz);
      if (seen)
         continue;
      for (j = n++; j > 2 && values[j - 1] > hz; j--)
         values[j] = values[j - 1];
      values[j] = hz;
   }
   return n;
}

#ifdef HAVE_OPENXR
void video_driver_headset_poll(void)
{
   float rates[VIDEO_HEADSET_MAX_RATES];
   unsigned count                 = 0;
   float hz                       = 0.0f;
   video_driver_state_t *video_st = &video_driver_st;
   settings_t *settings           = config_get_ptr();

   if (retro_atomic_load_acquire_int(&video_st->headset_exit))
   {
      retro_atomic_store_release_int(&video_st->headset_exit, 0);
      /* Steam's Exit Game kills a game that keeps running: quit first,
       * saving what a quit saves. */
      if (!string_is_empty(getenv("SteamAppId")))
      {
         RARCH_LOG("[Video] The headset asked to exit; quitting for Steam.\n");
         command_event(CMD_EVENT_QUIT, NULL);
         return;
      }
      RARCH_LOG("[Video] The headset asked to exit; the window keeps running.\n");
   }

   if (     video_st->data && video_st->poke
         && video_st->poke->get_headset_refresh)
      hz = video_st->poke->get_headset_refresh(video_st->data, rates,
            VIDEO_HEADSET_MAX_RATES, &count);
   video_st->headset_request_hz = video_xr_request_rate(
         settings->uints.video_openxr_refresh_rate, rates, count,
         (float)video_st->av_info.timing.fps, MAXIMUM_SWAP_INTERVAL);
   video_xr_set_perf_boost(settings->bools.video_openxr_perf_boost);
   if (     hz == video_st->headset_hz
         && (!hz || settings->bools.video_vsync == video_st->headset_vsync))
      return;
   video_st->headset_hz = hz;
   /* The configured rate again, so nothing is saved: the rates are
    * adjusted with the headset's standing in. */
   driver_ctl(RARCH_DRIVER_CTL_SET_REFRESH_RATE,
         &settings->floats.video_refresh_rate);
}
#endif

/* What the settings give every layout */
static void video_driver_views_params(const settings_t *settings,
      video_views_layout_settings_t *out)
{
   video_layout_values_t layout;
   unsigned aspect_idx = settings->uints.video_aspect_ratio_idx;

   video_driver_layout_main(&video_driver_st, &layout);
   /* The redraw compares and publishes the whole value. */
   memset(out, 0, sizeof(*out));
   video_driver_layout_params(&layout, out);
   /* The driver's flags are asked for only with a turn to check */
   if (     out->layout_rotation
         && (   video_driver_layout_default_only_now(&video_driver_st)
             || !video_driver_views_has_rotation()))
      out->layout_rotation = 0;
   out->stereo_mode    = settings->uints.video_stereo_mode;
   out->rotation       = retroarch_get_rotation() % 4;
   out->core_rotation  = (out->rotation - settings->uints.video_rotation) & 3u;
   out->stretch        = !settings->bools.video_force_aspect;
   out->swap_eyes      = settings->bools.video_stereo_swap_eyes;
   out->swap_screens   = layout.swap;
   out->scale_integer  = settings->bools.video_scale_integer;

   if (aspect_idx == ASPECT_RATIO_CUSTOM)
   {
      const video_viewport_settings_t *custom = VIDEO_ACTIVE_CUSTOM_VIEWPORT(settings);
      if (     VIDEO_SCALE_W(custom->dims)
            && VIDEO_SCALE_H(custom->dims))
      {
         out->custom_vp.pos  = custom->pos;
         out->custom_vp.dims = custom->dims;
      }
   }
   /* The core's geometry covers the whole packed frame, so "core
    * provided" and square pixels mean each view's own aspect. */
   else if (aspect_idx != ASPECT_RATIO_CORE
         && aspect_idx != ASPECT_RATIO_SQUARE)
      out->single_aspect = video_driver_get_aspect_ratio();
}

/* @custom_vp: the custom viewport, in the window's pixels, applies to
 * a one-screen map laid out in the window. */
static void video_driver_views_layout_params(
      const video_views_layout_settings_t *settings,
      const video_views_map_t *map, unsigned dims, unsigned stereo_mode,
      bool custom_vp, unsigned exclude, video_views_layout_params_t *params)
{
   params->map             = map;
   params->custom_vp       = (custom_vp && settings->custom_vp.dims)
      ? &settings->custom_vp : NULL;
   params->single_aspect   = settings->single_aspect;
   params->ratio           = settings->ratio;
   params->gap             = settings->gap;
   params->small_position  = settings->small_position;
   params->small_size      = settings->small_size;
   params->stretch         = settings->stretch;
   params->dims            = dims;
   params->stereo_mode     = stereo_mode;
   params->screen_layout   = settings->screen_layout;
   params->exclude_screens = exclude;
   params->rotation        = settings->rotation;
   params->core_rotation   = settings->core_rotation;
   params->layout_rotation = settings->layout_rotation;
   params->swap_eyes       = settings->swap_eyes;
   params->scale_integer   = settings->scale_integer;
}

static void video_driver_views_layout(
      const video_views_layout_settings_t *settings,
      const video_views_map_t *map, unsigned dims, unsigned stereo_mode,
      bool custom_vp, unsigned exclude, video_views_layout_t *out)
{
   video_views_layout_params_t params;
   video_driver_views_layout_params(settings, map, dims, stereo_mode,
         custom_vp, exclude, &params);
   video_views_layout(&params, out);
}

void video_driver_views_without_blends(video_frame_info_t *info, unsigned dims)
{
   unsigned exclude = 0;
#ifdef HAVE_VIDEO_WINDOWS
   if (info->windows)
      exclude = (info->windows->plan.separate_mask
               & ~info->windows->plan.main_mask)
         | info->windows->plan.hidden_mask;
#endif
   video_views_stack_restrict(&info->views,
         info->views.stack.caps & ~VIDEO_VIEWS_CAP_BLENDS,
         info->views_settings.core_rotation != 0);
   video_driver_views_layout(&info->views_settings, &info->views, dims,
         info->views_layout.stereo_mode, true, exclude, &info->views_layout);
}

/* Whether @a and @b lay out the same: the custom viewport by value. */
static bool video_driver_views_params_same(
      const video_views_layout_params_t *a,
      const video_views_layout_params_t *b)
{
   if (     a->map             != b->map
         || a->single_aspect   != b->single_aspect
         || a->ratio           != b->ratio
         || a->gap             != b->gap
         || a->small_position  != b->small_position
         || a->small_size      != b->small_size
         || a->stretch         != b->stretch
         || a->dims            != b->dims
         || a->stereo_mode     != b->stereo_mode
         || a->screen_layout   != b->screen_layout
         || a->exclude_screens != b->exclude_screens
         || a->rotation        != b->rotation
         || a->core_rotation   != b->core_rotation
         || a->layout_rotation != b->layout_rotation
         || a->swap_eyes       != b->swap_eyes
         || a->scale_integer   != b->scale_integer)
      return false;
   if (!a->custom_vp || !b->custom_vp)
      return a->custom_vp == b->custom_vp;
   return     a->custom_vp->pos  == b->custom_vp->pos
           && a->custom_vp->dims == b->custom_vp->dims;
}

/* App thread: the frame's layout of views_core into @out. Laid out
 * again only when its parameters or views_core changed since
 * views_layout was, which then takes the new one. */
static VIDEO_NOINLINE void video_driver_views_layout_frame(
      video_driver_state_t *video_st,
      const video_views_layout_settings_t *settings,
      unsigned dims, unsigned stereo_mode, unsigned exclude,
      video_views_layout_t *out)
{
   video_views_layout_params_t params;
   video_driver_views_layout_params(settings, &video_st->views_core, dims,
         stereo_mode, true, exclude, &params);
   if (     video_st->views_layout_valid
         && video_st->views_layout_gen == video_st->views_core_gen
         && video_driver_views_params_same(&params,
            &video_st->views_layout_key))
   {
      video_views_layout_copy(out, &video_st->views_layout);
      return;
   }
   video_views_layout(&params, out);
   video_views_layout_copy(&video_st->views_layout, out);
   video_st->views_layout_key = params;
   if (params.custom_vp)
   {
      video_st->views_layout_custom        = *params.custom_vp;
      video_st->views_layout_key.custom_vp = &video_st->views_layout_custom;
   }
   video_st->views_layout_gen   = video_st->views_core_gen;
   video_st->views_layout_valid = true;
}

void video_driver_views_layout_flat(const video_views_map_t *map,
      const video_views_layout_settings_t *settings, unsigned dims,
      bool window, video_views_layout_t *out)
{
   video_driver_views_layout(settings, map, dims, VIDEO_STEREO_MODE_2D,
         window, 0, out);
}

#ifdef HAVE_VIDEO_WINDOWS
void video_driver_window_layout_screens(const video_windows_frame_t *frame,
      const video_views_layout_settings_t *settings, unsigned screens,
      unsigned dims, video_views_layout_t *out)
{
   video_views_layout_settings_t own;
   settings = video_driver_window_layout_settings(frame, settings, &own);
   video_driver_views_layout(settings, &frame->core, dims,
         settings->stereo_mode, false, ~screens, out);
}

#ifdef ANDROID
/* Why the main window is on its display, for the log */
static const char *video_driver_windows_reason_text(unsigned reason)
{
   switch (reason)
   {
      case VIDEO_WINDOWS_REASON_MAPLESS:
         return "a game without a view map shows on Game Screen 1's display";
      case VIDEO_WINDOWS_REASON_SCREEN_REFUSED:
         return "a screen's display takes no Presentation";
      case VIDEO_WINDOWS_REASON_MENU_REFUSED:
         return "the menu's display takes no Presentation";
      case VIDEO_WINDOWS_REASON_SCREEN:
         return "the first shown screen's display";
      case VIDEO_WINDOWS_REASON_MENU:
         return "the menu's display";
      case VIDEO_WINDOWS_REASON_UNABLE:
         return "the display wanted could not take RetroArch";
      case VIDEO_WINDOWS_REASON_LISTED:
         return "the display list changed; nothing moves until the next "
            "game start, close or setting change";
      default:
         break;
   }
   return "undecided";
}

/* App thread, on an event: the move Android could not start (@failed,
 * a move number), the displays given up on (@unable, a bit an ordinal)
 * and the move asked (@move, an ordinal, numbered @move_seq) */
static VIDEO_NOINLINE void video_driver_windows_log_move(
      const video_window_display_t *list, unsigned count,
      unsigned failed, unsigned unable, unsigned move, unsigned move_seq)
{
   unsigned i;
   char key[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
   if (failed)
      RARCH_WARN("[Video] Android could not start move %u.\n", failed);
   for (i = 0; i < count; i++)
      if (unable & VIDEO_WINDOWS_ORDINAL_BIT(i + 1))
      {
         video_windows_display_key(list, i, key, sizeof(key));
         RARCH_WARN("[Video] Gave up moving RetroArch to display \"%s\".\n",
               key);
      }
   if (move && move <= count)
   {
      video_windows_display_key(list, move - 1, key, sizeof(key));
      RARCH_LOG("[Video] Moving RetroArch to display \"%s\" (move %u).\n",
            key, move_seq);
   }
}

/* App thread, on a route change: where the main window, the
 * Presentation and the menu go and why, when that differs from what the
 * log last showed. The UI layers and the logo are left out, so opening
 * the menu logs nothing unless a display changes. */
static VIDEO_NOINLINE void video_driver_windows_log_route(
      video_driver_state_t *video_st,
      const video_window_display_t *list, unsigned count,
      unsigned num_screens, const video_windows_route_t *route)
{
   static const char *const part[3] =
      { "RetroArch on ", ", Presentation on ", ", menu on " };
   unsigned i, s;
   unsigned on[3];
   unsigned with[3];
   char key[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
   char line[256];
   uint32_t h = 2166136261u;
   if (num_screens > RETRO_VIDEO_VIEWS_MAX)
      num_screens = RETRO_VIDEO_VIEWS_MAX;
   on[0]   = route->own;
   /* Left out with only the menu or the overlay in it: it comes and
    * goes with them */
   on[1]   = route->screens ? route->display : 0;
   /* Where the menu shows, not the display it is aimed at */
   on[2]   = (route->ui & VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU))
      ? route->menu : route->own;
   with[0] = route->main_screens;
   with[1] = route->screens;
   with[2] = 0;
   for (i = 0; i < 3; i++)
      h = (h ^ on[i]) * 16777619u;
   h = (h ^ route->main_screens) * 16777619u;
   h = (h ^ route->screens) * 16777619u;
   h = (h ^ route->reason) * 16777619u;
   for (s = 0; s < num_screens; s++)
      h = (h ^ route->target[s]) * 16777619u;
   if (!h)
      h = 1;
   if (h == video_st->windows_route_logged)
      return;
   video_st->windows_route_logged = h;
   line[0] = '\0';
   for (i = 0; i < 3; i++)
   {
      unsigned n    = 0;
      unsigned left = 0;
      /* No Presentation, no part */
      if (i == 1 && !on[i])
         continue;
      strlcat(line, part[i], sizeof(line));
      if (on[i] && on[i] <= count)
      {
         video_windows_display_key(list, on[i] - 1, key, sizeof(key));
         strlcat(line, "\"", sizeof(line));
         strlcat(line, key, sizeof(line));
         strlcat(line, "\"", sizeof(line));
      }
      else
         strlcat(line, "none", sizeof(line));
      for (s = 0; s < RETRO_VIDEO_VIEWS_MAX; s++)
         if (with[i] & (1u << s))
            left++;
      for (s = 0; s < RETRO_VIDEO_VIEWS_MAX; s++)
      {
         size_t len = strlen(line);
         if (!(with[i] & (1u << s)))
            continue;
         snprintf(line + len, sizeof(line) - len,
                 n        ? (left == 1 ? " and %u" : ", %u")
               : left > 1 ? " with Game Screens %u" : " with Game Screen %u",
               s + 1);
         n++;
         left--;
      }
   }
   RARCH_LOG("[Video] Placement: %s (%s).\n", line,
         video_driver_windows_reason_text(route->reason));
}
#endif

/* App thread: placement's inputs from the settings, the content and the
 * menu, and RetroArch's move asked for. @in has the frame's shown, now
 * and menu_open. */
/* Follow over and layer links to the screen whose window hosts @s. */
static unsigned video_driver_screen_host(const video_views_map_t *core,
      unsigned s)
{
   unsigned seen = 0;
   while (s < RETRO_VIDEO_VIEWS_MAX)
   {
      unsigned bit = 1u << s;
      if (seen & bit)
         break;
      seen |= bit;
      if (core->layer & bit)
         s = core->stack.layers[s].root;
      else if (core->over & bit)
         s = VIDEO_VIEWS_NIBBLE(core->base, s);
      else
         break;
   }
   return s < RETRO_VIDEO_VIEWS_MAX ? s : 0;
}

static bool video_driver_windows_place(video_driver_state_t *video_st,
      settings_t *settings, const video_window_display_t *list,
      unsigned count, video_windows_place_in_t *in,
      video_windows_route_t *route)
{
   bool placed;
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   bool running                =
         (runloop_st->flags & RUNLOOP_FLAG_CORE_RUNNING)
      && runloop_st->current_core_type != CORE_TYPE_DUMMY;
#ifdef ANDROID
   /* Those given up on before this frame */
   unsigned unable             = video_st->windows_host.unable;
#endif
   in->displays       = list;
   in->count          = count;
   in->screen_display = (const char (*)[VIDEO_WINDOW_DISPLAY_NAME_SIZE])
      video_st->screens_routed;
   in->menu_display   = settings->arrays.video_menu_display;
   in->menu_follows   = settings->uints.video_menu_follows;
   in->notifications  = settings->uints.video_notifications_window;
   in->num_screens    = !running ? 0
      : video_st->views.num_views ? video_st->views.num_screens
      : video_st->views_split.num_views ? video_st->views_split.num_screens
      : 1;
   in->mapless        = running && !video_st->views.num_views
      && !video_st->views_split.num_views;
#ifdef HAVE_OVERLAY
   in->overlay = input_driver_overlay_target_secondary(
         settings->bools.input_overlay_touch_screen, &in->overlay_any_display);
#else
   in->overlay_any_display = false;
   in->overlay        = false;
#endif
#ifdef _3DS
   /* RetroArch's own is the top screen, for good */
   in->fixed          = true;
#else
   in->fixed          = false;
#endif
   in->over           = video_st->screens_routed_over;
   in->base           = video_st->views_core.base;
   if (in->over && video_st->views_core.layer)
   {
      unsigned s;
      for (s = 0; s < RETRO_VIDEO_VIEWS_MAX; s++)
         if (in->over & (1u << s))
         {
            unsigned b = VIDEO_VIEWS_NIBBLE(in->base, s);
            if (b < RETRO_VIDEO_VIEWS_MAX
                  && (video_st->views_core.layer & (1u << b)))
            {
               unsigned root = video_driver_screen_host(&video_st->views_core, b);
               in->base = (in->base & ~(0xfu << (s * 4)))
                  | ((uint32_t)(root & 0xfu) << (s * 4));
            }
         }
   }
   in->switching      = runloop_st->content_switching;
   in->failed_move    = 0;
#ifdef ANDROID
   {
      unsigned i;
      bool routed = false;
      for (i = 0; i < count && !routed; i++)
         routed = list[i].own;
      /* Reading clears it; placement hears it only with an own display */
      if (routed)
         in->failed_move = android_activity_move_failed();
   }
#endif
   if (!(placed = video_windows_place(&video_st->windows_host, in, route)))
      return false;
#ifdef ANDROID
   unable = video_st->windows_host.unable & ~unable;
   if (in->failed_move || unable || route->move)
      video_driver_windows_log_move(list, count, in->failed_move, unable,
            route->move, route->move_seq);
   /* An ordinal is its display's place in the list, from 1 */
   if (route->move)
      android_activity_move_request(
            route->move <= count ? list[route->move - 1].id : -1,
            route->move_seq);
#endif
   /* A redraw reuses the stored route; it must not ask again */
   route->move     = 0;
   route->move_seq = 0;
   return placed;
}

/* App thread: the snapshot's UI targets are those this frame was laid
 * out with; then the next frame's, from @route. @in has the frame's
 * shown, now and menu_open; @client is the shown window's size. */
static void video_driver_windows_ui(video_driver_state_t *video_st,
      const video_window_display_t *list, unsigned count,
      const video_windows_route_t *route,
      const video_windows_place_in_t *in, unsigned client,
      video_windows_frame_t *out)
{
   unsigned i, layer;
   unsigned planned = 0;
   unsigned use     = 0;
   unsigned ui_dims = video_driver_get_ui_dims();
   unsigned on      = route->display ? route->display : route->menu;
   /* A desktop screen window's, else the Presentation's, which a
    * closed menu lays out for with none up */
   unsigned ui_w    = route->ui_window ? route->ui_window
      : route->display ? VIDEO_WINDOWS_PRESENTATION : 0;
   /* Its wait's: the Presentation's display, or past any ordinal the
    * desktop window's id */
   unsigned key     = route->display ? route->display
      : route->ui_window ? VIDEO_WINDOWS_UI_WINDOW_KEY(route->ui_window)
      : 0;
   retro_time_t now = in->now;
   bool shown       = route->display && in->shown == route->display;
   bool waiting;
   memcpy(out->ui, video_st->windows_ui, sizeof(out->ui));
   /* The menu while open; notifications while the window is up for
    * something else */
   if (route->display)
   {
      if (in->menu_open)
         use |= route->ui & VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU);
      use |= route->ui & VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_OVERLAY);
      if (use || route->screens)
         use |= route->ui
            & VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_NOTIFICATIONS);
   }
   else if (ui_w)
   {
      /* The overlay alone: a desktop window's size is its own, once it
       * has drawn */
      const video_window_layout_t *slot = video_driver_window_drawn(ui_w);
      use    = route->ui & VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_OVERLAY);
      on     = 0;
      shown  = slot != NULL;
      client = slot ? slot->window_dims : 0;
   }
   if (ui_w)
      out->window_ui[ui_w] = use;
   /* A UI window elsewhere gets its own wait */
   if (key != video_st->windows_ui_display)
   {
      video_st->windows_ui_display = key;
      video_st->windows_ui_asked   = 0;
   }
   /* 1 once shown, so a later loss falls back at once */
   if (!use)
      video_st->windows_ui_asked = 0;
   else if (shown)
      video_st->windows_ui_asked = 1;
   else if (!video_st->windows_ui_asked)
      video_st->windows_ui_asked = now;
   waiting = use && !shown
      && now - video_st->windows_ui_asked < VIDEO_WINDOWS_UI_WAIT_USEC;
   /* The display's size until the window has its own */
   for (i = 0; i < count; i++)
      if (list[i].ordinal == on)
         planned = list[i].dims;
   if (shown && client)
      planned = client;
   if (!planned)
      planned = ui_dims;
   for (layer = 0; layer < VIDEO_WINDOW_UI_LAYERS; layer++)
   {
      video_window_ui_target_t *t = &video_st->windows_ui[layer];
      unsigned bit                = VIDEO_WINDOW_UI_BIT(layer);
      t->window = 0;
      t->dims   = ui_dims;
      t->wait   = false;
      if (!(route->ui & bit))
         continue;
      if (use & bit)
      {
         if (!shown && !waiting)
            continue;
      }
      /* A closed menu keeps laying out for its window, waiting for it
       * on the frame it opens */
      else if (layer != VIDEO_WINDOW_UI_MENU)
         continue;
      t->window = route->ui_window ? route->ui_window
         : VIDEO_WINDOWS_PRESENTATION;
      t->dims   = planned;
      t->wait   = !shown;
   }
   /* Its touches the overlay's once the window shows it */
   video_driver_set_overlay_on_touch_screen(
            video_st->windows_ui[VIDEO_WINDOW_UI_OVERLAY].window
         && !video_st->windows_ui[VIDEO_WINDOW_UI_OVERLAY].wait);
}

/* App thread: a window @out asks for differently from the last
 * snapshot, or on another display, counts as shown only from a layout
 * drawn from @out, as the threaded wrapper draws behind */
static void video_driver_windows_asked(video_driver_state_t *video_st,
      const video_windows_frame_t *out, unsigned display_was)
{
   unsigned w;
   unsigned wanted  = video_windows_wanted(out);
   unsigned changed = wanted ^ video_st->windows_wanted;
   unsigned gone    = video_st->windows_wanted & ~wanted;
   if (out->display != display_was)
      changed |= wanted;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
   {
      if (changed & (1u << w))
         video_st->window_layouts[w - 1].from = out->serial;
      if (gone & (1u << w))
         input_driver_release_window(w);
   }
   video_st->windows_wanted = wanted;
}

/* App thread: hands its route to a redraw */
static void video_driver_windows_route_publish(video_driver_state_t *video_st)
{
   video_windows_routes_t *box = &video_st->windows_routes;
   const video_windows_route_t *route = &video_st->windows_route;
#ifdef HAVE_THREADS
   if (     !box->last
         || memcmp(route, &box->slot[box->last - 1],
            VIDEO_WINDOWS_ROUTE_FRAME_BYTES))
      box->frame_gen++;
#endif
   box->slot[box->next] = *route;
   video_window_slot_publish(&box->published, &box->next, &box->last);
}

/* App thread: the bounds the user left the screens' windows at, into
 * their settings */
static void video_driver_windows_bounds_take(video_driver_state_t *video_st,
      settings_t *settings)
{
   unsigned w;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
   {
      video_window_layouts_t *box = &video_st->window_layouts[w - 1];
      const video_window_bounds_t *b;
      video_screen_values_t now;
      unsigned s    = 0;
      unsigned bits =
           VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_WIDTH)
         | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_HEIGHT);
      bool changed;
      video_window_slot_take(&box->published, &box->held);
      if (!box->held)
         continue;
      b = &box->slot[box->held - 1].bounds;
      if (!b->screens || b->sizes == box->bounds_sizes)
         continue;
      while (!(b->screens & (1u << s)))
         s++;
      /* Saved before the screen's last edit: the edit wins, and the
       * window follows it */
      if (b->edit != video_st->windows_edit[s])
      {
         box->bounds_moves = b->moves;
         box->bounds_sizes = b->sizes;
         continue;
      }
      video_driver_screen_resolve(video_st, settings, &video_st->views_screens,
            s, &now);
      changed = now.window_dims != b->dims;
#ifdef HAVE_MENU
      if (!now.window_dims)
         video_st->windows_rows_sized |= 1u << s;
#endif
      now.window_dims = b->dims;
      if (b->moves != box->bounds_moves && b->pos_edit == b->edit)
      {
         changed = changed
            || now.window_pos != b->pos
            || !now.window_pos_set;
         now.window_pos     = b->pos;
         now.window_pos_set = true;
         bits              |=
              VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_X)
            | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_Y)
            | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_POS_SET);
      }
      box->bounds_moves = b->moves;
      box->bounds_sizes = b->sizes;
      if (changed)
      {
         video_driver_screen_set(s, bits, &now);
#ifdef HAVE_MENU
         video_st->windows_rows_moved |= 1u << s;
#endif
      }
   }
}

void video_driver_take_window_bounds(void)
{
   settings_t *settings = config_get_ptr();
   if (settings)
      video_driver_windows_bounds_take(&video_driver_st, settings);
}

#ifdef HAVE_MENU
unsigned video_driver_window_rows_changed(unsigned *sized)
{
   video_driver_state_t *video_st = &video_driver_st;
   unsigned moved                 = video_st->windows_rows_moved;
   *sized                         = video_st->windows_rows_sized;
   video_st->windows_rows_moved   = 0;
   video_st->windows_rows_sized   = 0;
   return moved;
}
#endif

#ifdef ANDROID
/* App thread: sends Java the panels to cover when the set changed, or a
 * new controller asked for it */
static VIDEO_NOINLINE void video_driver_blank_unused(
      video_driver_state_t *video_st, settings_t *settings,
      const video_window_display_t *list, unsigned count)
{
   video_windows_blank_t *blank = &video_st->windows_blank;
   runloop_state_t *runloop_st  = runloop_state_get_ptr();
   bool game                    =
         (   (runloop_st->flags & RUNLOOP_FLAG_CORE_RUNNING)
          && runloop_st->current_core_type != CORE_TYPE_DUMMY)
      || runloop_st->content_switching;
   bool resend                  =
         retro_atomic_load_acquire_int(&video_st->windows_blank_resend)
      && retro_atomic_exchange_int(&video_st->windows_blank_resend, 0);
   if (video_windows_blank_update(blank,
            settings->uints.video_blank_unused_screens, game, resend,
            list, count))
      android_blank_displays_request(blank->ids, blank->count);
}
#endif

/* Each listed display's values into zeroed @hdr, by ordinal */
static void video_driver_windows_hdr(const settings_t *settings,
      const video_window_display_t *list, unsigned count,
      video_windows_hdr_t *hdr)
{
   unsigned i;
   for (i = 0; i < count && i < VIDEO_WINDOW_DISPLAYS_MAX; i++)
   {
      char key[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
      unsigned n = list[i].ordinal;
      if (!n || n > VIDEO_WINDOW_DISPLAYS_MAX)
         continue;
      video_windows_display_key(list, i, key, sizeof(key));
      video_driver_hdr_resolve(settings, key, &hdr->display[n - 1]);
      hdr->listed |= VIDEO_WINDOWS_ORDINAL_BIT(n);
   }
}

/* App thread: the layout of the display @route places a window on into
 * @route, all zero for none; whether it changed. After
 * video_driver_layout_main(), whose default it starts from. */
static bool video_driver_windows_layout(video_driver_state_t *video_st,
      const video_window_display_t *list, unsigned count,
      video_windows_route_t *route)
{
   video_layout_values_t layout;
   memset(&layout, 0, sizeof(layout));
   if (route->display)
   {
      /* Field by field, without Swap: the padding stays 0 */
      video_layout_prefs_copy(&layout, &video_st->layout_default,
            VIDEO_LAYOUT_DISPLAY_PREFS);
      if (!video_st->layout_default_only)
         video_layout_set_own(video_driver_layouts_stored(video_st),
               video_driver_layout_slot_placed(video_st, list, count,
                  route->display), &layout);
      if (     layout.rotation
            && (   video_st->layout_default_only
                || !video_driver_views_has_rotation()))
         layout.rotation = 0;
   }
   if (!memcmp(&layout, &route->layout, sizeof(layout)))
      return false;
   route->layout = layout;
   return true;
}

/* Borrow the display from the same snapshot as the inset's base. */
static const char *video_driver_screen_route(const video_views_map_t *core,
      const video_screen_values_t *resolved, bool presented, unsigned s)
{
   if (presented)
   {
      if ((core->left_out | core->layer) & (1u << s))
         return VIDEO_WINDOW_DISPLAY_OFF;
      if (core->over & (1u << s))
         s = video_driver_screen_host(core, s);
   }
   return resolved[s].display;
}

/* This frame's windows, with or without content views, or NULL while
 * they are off or the driver has none; @now is the frame's clock
 * sample. Goes by the display list taken last and the screens' own
 * places: video_windows_swap() is still to come. Not inlined: the
 * frame's stack has no room to spare. */
static VIDEO_NOINLINE video_windows_frame_t *video_driver_windows_frame(
      video_driver_state_t *video_st, settings_t *settings,
      uint32_t flags, bool enabled, bool redraw, const video_views_map_t *core,
      retro_time_t now, const video_views_redraw_t *rd, bool *suppressed)
{
   static const video_windows_route_t route_none = {0};
   const video_windows_route_t *route = &video_st->windows_route;
   const video_windows_route_t *live  = route;
   unsigned i;
   video_windows_frame_t *out = &video_st->windows;
   *suppressed                = false;
   if (     !enabled
         || !BIT32_GET(flags, GFX_CTX_FLAGS_VIDEO_WINDOWS)
         || (!redraw && video_driver_window_displays_pending(video_st)))
   {
      /* Off, or waiting for the list: the driver lets every window go */
      if (!redraw)
      {
         for (i = 1; i < RETRO_VIDEO_VIEWS_MAX; i++)
            if (video_st->windows_wanted & (1u << i))
               input_driver_release_window(i);
         video_st->windows_wanted = 0;
      }
      /* The UI in the main window; placement starts afresh when they
       * are back */
      if (!redraw && video_st->windows_host.names)
      {
         const size_t tail = offsetof(video_windows_route_t, menu);
         int ordinal_gen   = video_st->windows_route.ordinal_gen;
#ifdef HAVE_THREADS
         const video_window_displays_t *displays = &video_st->window_displays;
         if (displays->held)
            ordinal_gen = displays->ordinal_gen[displays->held - 1];
#endif
         memset(video_st->windows_ui, 0, sizeof(video_st->windows_ui));
         memset(&video_st->windows_route, 0, VIDEO_WINDOWS_ROUTE_FRAME_BYTES);
         memset((unsigned char*)&video_st->windows_route + tail, 0,
               sizeof(video_st->windows_route) - tail);
         video_st->windows_route.ordinal_gen = ordinal_gen;
         video_driver_windows_route_publish(video_st);
         video_st->windows_ui_asked = 0;
         video_windows_host_reset(&video_st->windows_host);
#ifdef ANDROID
         video_st->windows_route_logged = 0;
#endif
      }
#ifdef ANDROID
      if (!redraw)
      {
         video_st->windows_blank.placed = 0;
         if (video_windows_blank_active(&video_st->windows_blank,
                  settings->uints.video_blank_unused_screens))
         {
            unsigned count;
            const video_window_display_t *list =
               video_driver_held_window_displays(video_st, &count);
            video_driver_blank_unused(video_st, settings, list, count);
         }
      }
#endif
      return NULL;
   }
   if (redraw)
   {
      video_windows_routes_t *box = &video_st->windows_routes;
      video_window_slot_take(&box->published, &box->held);
      live = box->held ? &box->slot[box->held - 1] : &route_none;
      route = live;
#ifdef HAVE_THREADS
      /* Both the held route and the live HDR table must use the
       * platform's current ordinal mapping. */
      if (live->ordinal_gen != retro_atomic_load_acquire_int(
               &video_st->window_displays.latest_ordinal_gen))
      {
         *suppressed = true;
         return NULL;
      }
      if (rd->threaded)
      {
         route = &rd->window_route;
         if (route->ordinal_gen != live->ordinal_gen)
         {
            *suppressed = true;
            return NULL;
         }
      }
      out = &video_st->windows_redraw;
#endif
   }
   else
      video_driver_windows_bounds_take(video_st, settings);
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      const char *display            = rd
         ? video_driver_screen_route(core, rd->resolved, rd->presented, i)
         : video_st->screens_routed[i];
      const video_screen_values_t *v = rd ? &rd->resolved[i]
         : &video_st->screens_resolved[i];
      video_window_settings_t *w     = &out->settings[i];
      w->pos        = v->window_pos;
      w->dims       = v->window_dims;
      w->monitor    = 0;
      w->mode       = string_is_equal(display, VIDEO_WINDOW_DISPLAY_OFF)
         ? VIDEO_WINDOW_HIDDEN
         : (!i || string_is_equal(display, VIDEO_WINDOW_DISPLAY_MAIN))
         ? VIDEO_WINDOW_ATTACHED : VIDEO_WINDOW_SEPARATE;
      w->fullscreen = v->window_fullscreen;
      w->pos_set    = v->window_pos_set;
      w->both       = string_is_equal(display, VIDEO_WINDOW_DISPLAY_BOTH);
      w->edit       = 0;
      if (!redraw)
      {
         w->edit             = video_st->windows_edit[i];
         out->screen_edit[i] = w->edit;
         if (retro_atomic_load_relaxed_int(&video_st->windows_close_edit[i]) & 1)
         {
            /* Only the app thread changes the tag or clears a close. */
            retro_atomic_store_relaxed_int(&video_st->windows_close_edit[i],
                  VIDEO_WINDOWS_CLOSE_TAG(w->edit));
            video_st->windows_closed_attached |= 1u << i;
         }
      }
   }
   out->screen_edits = true;
   /* Taken again only when it changed; a redraw's from the copy its
    * views came from */
   if (     out->core_gen != (rd ? rd->core_gen : video_st->views_core_gen)
         || !video_window_core_restriction_same(&out->core, core))
   {
      out->core       = *core;
      out->core_gen   = rd ? rd->core_gen : video_st->views_core_gen;
      out->core_serial++;
   }
   out->core_dims     = rd ? rd->core_dims : video_st->views_frame_dims;
   /* Only the app thread takes display lists and lays out the UI; a
    * redraw keeps the last route */
   memset(out->window_ui, 0, sizeof(out->window_ui));
   if (redraw)
   {
      /* An edit waits for the frame laid out with it */
      for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      {
         out->settings[i].edit = route->edit[i];
         out->screen_edit[i]   = route->edit[i];
      }
      out->serial = video_st->windows_drawn;
      memset(out->ui, 0, sizeof(out->ui));
      if (route->display)
         out->window_ui[VIDEO_WINDOWS_PRESENTATION] = route->ui;
      else if (route->ui_window)
         out->window_ui[route->ui_window] = route->ui;
   }
   else
   {
      video_windows_place_in_t in;
      unsigned count;
      unsigned client = 0;
      const video_window_display_t *list;
      video_windows_routes_t *box = &video_st->windows_routes;
      /* Placed in place: a frame placed from what the last was keeps it
       * with no copy; a new one is copied once into the slot it is
       * published in */
      video_windows_route_t *placed = &video_st->windows_route;
      bool changed                  = true;
      out->serial++;
      /* Read once, so placement and the UI agree */
      in.shown     = video_driver_window_shown(VIDEO_WINDOWS_PRESENTATION,
            &client);
      in.now       = now;
      in.menu_open = false;
#ifdef HAVE_MENU
      in.menu_open =
         (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE) != 0;
#endif
      video_st->windows_forced_attached |= 0xffu
         & (unsigned)retro_atomic_exchange_int(&video_st->windows_failed,
               VIDEO_WINDOWS_FAILED_TAG(video_st->windows_retry));
      list   = video_driver_held_window_displays(video_st, &count);
      if (list && !list[0].monitor)
         changed = video_driver_windows_place(video_st, settings, list,
               count, &in, placed);
      else
      {
         /* Not placement's route any more: placed again from scratch */
         video_st->windows_host.placed.valid = false;
#ifndef VIDEO_WINDOWS_PLACED
         video_windows_resolve(list, count,
               (const char (*)[VIDEO_WINDOW_DISPLAY_NAME_SIZE])
               video_st->screens_routed, out->settings, placed);
#ifdef HAVE_OVERLAY
         /* The overlay across a screen's own window on another touch
          * monitor, whose touches are then the overlay's */
         if (input_driver_overlay_target_secondary(
                  settings->bools.input_overlay_touch_screen, &in.overlay_any_display))
            placed->ui_window = video_windows_overlay_window(list, count,
                  out->settings, placed, out->core.num_screens, in.overlay_any_display);
         if (placed->ui_window)
            placed->ui |= VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_OVERLAY);
#endif
#else
         memset(placed, 0, sizeof(*placed));
#endif
      }
      video_driver_windows_ui(video_st, list, count, placed, &in, client,
            out);
#ifdef ANDROID
      video_st->windows_blank.placed = placed->display;
      if (video_windows_blank_active(&video_st->windows_blank,
               settings->uints.video_blank_unused_screens))
         video_driver_blank_unused(video_st, settings, list, count);
#endif
      for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
         if (placed->edit[i] != video_st->windows_edit[i])
         {
            placed->edit[i] = video_st->windows_edit[i];
            changed         = true;
         }
      {
         int ordinal_gen = 0;
         unsigned forced = video_st->windows_forced_attached
                         | video_st->windows_closed_attached;
#ifdef HAVE_THREADS
         const video_window_displays_t *displays = &video_st->window_displays;
         if (displays->held)
            ordinal_gen = displays->ordinal_gen[displays->held - 1];
#endif
         if (     placed->retry != video_st->windows_retry
               || placed->restore != video_st->windows_restore
               || placed->forced != forced || placed->ordinal_gen != ordinal_gen)
         {
            placed->retry       = video_st->windows_retry;
            placed->restore     = video_st->windows_restore;
            placed->forced      = forced;
            placed->ordinal_gen = ordinal_gen;
            changed             = true;
         }
      }
      /* Resolved again only for a new list or an HDR setting moved */
      video_driver_hdr_settings_look(settings);
      if (     video_hdr_poll.windows_gen      != video_hdr_poll.gen
            || video_hdr_poll.windows_displays != video_hdr_poll.displays)
      {
         memset(&video_hdr_poll.windows, 0, sizeof(video_hdr_poll.windows));
         video_driver_windows_hdr(settings, list, count,
               &video_hdr_poll.windows);
         video_hdr_poll.windows_gen      = video_hdr_poll.gen;
         video_hdr_poll.windows_displays = video_hdr_poll.displays;
      }
      if (memcmp(&video_hdr_poll.windows, &placed->hdr,
               sizeof(placed->hdr)))
      {
         placed->hdr = video_hdr_poll.windows;
         changed     = true;
      }
      if (video_driver_windows_layout(video_st, list, count, placed))
         changed     = true;
      /* Published when it differs from the last published */
      if (     changed
            && (  !box->last
               || memcmp(placed, &box->slot[box->last - 1],
                  sizeof(*placed))))
      {
         video_driver_windows_route_publish(video_st);
#ifdef ANDROID
         /* Not while a display's Presentation is kept or a move is
          * pending, nor with no own display, when the route is empty */
         if (     list && !list[0].monitor && placed->own && !placed->keep
               && !video_st->windows_host.moving
               && !video_st->windows_host.make)
            video_driver_windows_log_route(video_st, list, count,
                  in.num_screens, placed);
#endif
      }
   }
   out->restore     = route->restore;
   out->retry       = route->retry;
   video_windows_plan(&out->core, out->settings, true, true,
         route->forced, (route->own || route->monitors) ? route : NULL,
         &out->plan);
   /* Each own window on its monitor */
   if (route->monitors)
      for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
         if (out->plan.separate_mask & (1u << i))
         {
            out->settings[i].mode    = VIDEO_WINDOW_SEPARATE;
            out->settings[i].monitor = route->target[i];
         }
   out->display     = route->display;
   if (route->display)
      out->layout   = route->layout;
   out->monitors    = route->monitors;
   out->monitors_present = live->present;
   out->window_keep = route->keep ? 1u << VIDEO_WINDOWS_PRESENTATION : 0;
   out->logo        = route->logo;
   out->hdr         = live->hdr;
   /* Read as the screens' settings are, above */
   video_driver_hdr_resolve(settings, NULL, &out->hdr_unlisted);
#ifdef HAVE_GFX_WIDGETS
   /* Only the app thread loads it; a redraw shows what it has */
   out->logo_texture = redraw ? video_st->windows.logo_texture
      : video_driver_windows_logo_texture(out->logo);
#endif
   memset(out->window_screens, 0, sizeof(out->window_screens));
   /* With a display, its one window, whatever it shows; each window
    * with its screens' insets */
   if (out->display)
      out->window_screens[VIDEO_WINDOWS_PRESENTATION] =
         video_views_with_insets(&out->core, out->plan.separate_mask);
   else
      for (i = 1; i < RETRO_VIDEO_VIEWS_MAX; i++)
         if (out->plan.separate_mask & (1u << i))
            out->window_screens[i] =
               video_views_with_insets(&out->core, 1u << i);
   /* Game Screen 1's own window takes an id no screen's window has */
   if (route->monitors && (out->plan.separate_mask & 1u))
   {
      unsigned w = video_windows_spare_window(out->plan.separate_mask,
            out->core.num_screens);
      if (w)
      {
         out->window_screens[w] = video_views_with_insets(&out->core, 1u);
         out->settings[w]       = out->settings[0];
      }
      else
      {
         out->plan.separate_mask &= ~1u;
         out->plan.main_mask     |= 1u;
      }
   }
   out->window_named = 0;
   for (i = 1; i < RETRO_VIDEO_VIEWS_MAX; i++)
      if (out->window_screens[i] & route->named)
         out->window_named |= 1u << i;
   return out;
}

/* Main thread: what routing reads, an inset taking its base's. Left out
 * or an inset only by a map presented: a cleared one hides nothing. Not
 * inlined: the frame's stack has no room to spare. */
static VIDEO_NOINLINE void video_driver_screens_route(
      video_driver_state_t *video_st, bool presented)
{
   unsigned s;
   const video_views_map_t *core = &video_st->views_core;
   video_st->screens_routed_over = presented ? core->over : 0;
   for (s = 0; s < RETRO_VIDEO_VIEWS_MAX; s++)
      strlcpy(video_st->screens_routed[s], video_driver_screen_route(core,
               video_st->screens_resolved, presented, s),
            sizeof(video_st->screens_routed[s]));
}
#endif

/* For a core without a map: the one Split Frame Into Screens cuts its
 * frames into, empty when the setting is Off or the frame too small.
 * Worked out again for a @fresh frame whose @core_dims, settings or
 * pixel aspect differ from the last, else kept. */
static VIDEO_NOINLINE const video_views_map_t *video_driver_views_split(
      video_driver_state_t *video_st, const settings_t *settings,
      unsigned core_dims, bool fresh)
{
   const struct retro_game_geometry *g = &video_st->av_info.geometry;
   float pixel_aspect                  = 0.0f;
   if (!fresh)
      return &video_st->views_split;
   if (g->aspect_ratio > 0.0f && g->base_width && g->base_height)
      pixel_aspect = g->aspect_ratio * (float)g->base_height
         / (float)g->base_width;
   if (     video_st->views_split_valid
         && video_st->views_split_mode   == settings->uints.video_split_screens
         && video_st->views_split_gap    == settings->uints.video_split_gap
         && video_st->views_split_core   == core_dims
         && video_st->views_split_aspect == pixel_aspect)
      return &video_st->views_split;
   /* Empties it when Off, or the frame leaves no screen */
   video_views_split(settings->uints.video_split_screens,
         settings->uints.video_split_gap, core_dims, pixel_aspect,
         &video_st->views_split);
   /* Layouts alone: its screens keep the global settings */
   if (     video_st->views_split.num_views
         && video_st->screen_prefs.core_loaded
         && !video_st->screen_prefs.layouts_in_use)
   {
      video_st->screen_prefs.layouts_in_use = true;
      video_screen_prefs_layouts_moved(&video_st->screen_prefs);
   }
   video_st->views_split_mode   = settings->uints.video_split_screens;
   video_st->views_split_gap    = settings->uints.video_split_gap;
   video_st->views_split_core   = core_dims;
   video_st->views_split_aspect = pixel_aspect;
   video_st->views_split_valid  = true;
   video_st->views_gen++;
   return &video_st->views_split;
}

#ifdef HAVE_THREADS
/* Main thread: what the redraw reads, when it changes */
static VIDEO_NOINLINE void video_driver_views_core_publish(
      video_driver_state_t *video_st,
      const video_views_layout_settings_t *settings, bool windows)
{
   video_views_redraw_t *pub = &video_st->views_published;
   bool changed = false;
   /* Snapshots, arrangement changes and driver teardown all advance
    * core_gen for both maps. Screen settings can change independently. */
   if (pub->core_gen != video_st->views_core_gen)
   {
      pub->core     = video_st->views_core;
      memcpy(pub->scaled, video_st->views_frame.views, sizeof(pub->scaled));
      pub->core_dims = video_st->views_frame_dims;
      pub->core_gen = video_st->views_core_gen;
      changed       = true;
   }
   if (settings && memcmp(&pub->settings, settings, sizeof(*settings)))
   {
      memcpy(&pub->settings, settings, sizeof(*settings));
      changed = true;
   }
#ifdef HAVE_VIDEO_WINDOWS
   {
      bool active = settings && windows && video_st->thread_wrapper_active;
      if (active != pub->windows_active)
      {
         pub->windows_active = active;
         changed = true;
      }
      if (active)
      {
         video_windows_routes_t *box = &video_st->windows_routes;
         if (box->frame_gen != box->frame_published)
         {
            memcpy(&pub->window_route, &video_st->windows_route,
                  VIDEO_WINDOWS_ROUTE_FRAME_BYTES);
            box->frame_published = box->frame_gen;
            changed = true;
         }
      }
   }
   if (memcmp(pub->resolved, video_st->screens_resolved, sizeof(pub->resolved)))
   {
      memcpy(pub->resolved, video_st->screens_resolved, sizeof(pub->resolved));
      changed = true;
   }
#else
   (void)windows;
   /* Without window routing only headset placement survives layout. */
   {
      unsigned s;
      for (s = 0; s < RETRO_VIDEO_VIEWS_MAX; s++)
      {
         const video_screen_xr_t *xr = &video_st->screens_resolved[s].xr;
         if (memcmp(&pub->xr[s], xr, sizeof(*xr)))
         {
            memcpy(&pub->xr[s], xr, sizeof(*xr));
            changed = true;
         }
      }
   }
#endif
   if (pub->presented != video_st->views_presented)
   {
      pub->presented = video_st->views_presented;
      changed = true;
   }
   if (pub->fallback != video_st->views_fallback)
   {
      pub->fallback = video_st->views_fallback;
      changed = true;
   }
   if (pub->threaded != video_st->thread_wrapper_active)
   {
      pub->threaded = video_st->thread_wrapper_active;
      changed = true;
   }
   if (!changed)
      return;
   pub->serial++;
   video_views_redraw_publish(&video_st->views_redraw_box, pub);
   retro_atomic_store_release_int(&video_st->views_redraw_pending, 1);
}

/* Video thread: the redraw's copy, which the main thread may be
 * arranging */
static VIDEO_NOINLINE const video_views_redraw_t *video_driver_views_redraw(
      video_driver_state_t *video_st)
{
   /* Clear before reading so a concurrent publication stays pending.
    * Only the video thread consumes this snapshot. */
   if (!retro_atomic_load_acquire_int(&video_st->views_redraw_pending))
      return &video_st->views_redraw;
   retro_atomic_exchange_int(&video_st->views_redraw_pending, 0);
   video_views_redraw_read(&video_st->views_redraw_box,
         &video_st->views_redraw);
   return &video_st->views_redraw;
}

static const video_views_redraw_t *video_driver_worker_views(
      video_driver_state_t *video_st, unsigned *dims)
{
   static const video_views_redraw_t empty = {0};
   const video_views_redraw_t *rd = video_thread_retained_views(dims);
   if (rd)
      return rd;
   /* A serial driver can hand its retained frame over to a redraw.
    * A publication headed to the ring still needs a worker receipt. */
   rd = video_driver_views_redraw(video_st);
   return rd->threaded ? &empty : rd;
}
#endif

/* One notification a screen whose own preset cannot run */
static VIDEO_NOINLINE void video_driver_screen_shaders_failed(
      unsigned screens)
{
   char msg[NAME_MAX_LENGTH];
   unsigned s;
   for (s = 0; s < RETRO_VIDEO_SCREENS_MAX; s++)
   {
      if (!(screens & (1u << s)))
         continue;
      snprintf(msg, sizeof(msg),
            msg_hash_to_str(MSG_VIDEO_SCREEN_SHADER_FAILED), s + 1);
      runloop_msg_queue_push(msg, strlen(msg), 1, 180, false, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
   }
}

/* Main thread: views_core's masks and arrangement for a frame that
 * @arranged, which the screens' settings can move on any frame, its
 * images on a frame drawn (@upload), and views_frame's copy;
 * views_core_gen moves when they do. Its place, swap and emphasis stay
 * for video_driver_views_place(). On a @repeat of the last frame,
 * @map's NO_INPUT, viewless and image masks are taken, and a screen
 * with views that frame did not draw is drawn black. Not in views,
 * which set_views compares each map with. Not inlined: the frame's
 * stack has no room to spare. */
static VIDEO_NOINLINE void video_driver_views_arrange(
      video_driver_state_t *video_st, const settings_t *settings,
      const video_views_layout_settings_t *layout,
      const video_views_map_t *map, const video_views_screens_t *screens,
      unsigned screen_status, bool arranged, bool repeat,
      bool upload, bool presented, bool shader_active)
{
   unsigned drawn;
   /* Scaling changes only the views. The frame still holds the previous
    * arrangement until the new one is published below. */
   const size_t offset = offsetof(video_views_map_t, no_input);
   const size_t bytes  = sizeof(video_views_map_t) - offset;
   unsigned char *frame = (unsigned char*)&video_st->views_frame + offset;
   video_views_map_t *core = &video_st->views_core;
   if (!arranged && !upload)
      return;
   if (arranged)
   {
      if (repeat && map != core)
      {
         core->no_input = map->no_input;
         core->viewless = map->viewless;
         core->image    = map->image;
         core->rules_out = map->rules_out;
         core->layer    = map->layer;
         core->upright  = map->upright;
         core->stack.argb = map->stack.argb;
         memcpy(core->image_dims, map->image_dims,
               sizeof(core->image_dims));
         memcpy(core->image_aspect, map->image_aspect,
               sizeof(core->image_aspect));
      }
      core->stack.caps = screen_status
         & (VIDEO_VIEWS_CAP_BLENDS | VIDEO_VIEWS_CAP_UPRIGHT);
      video_st->views_images_arranged =
         (screen_status & RETRO_VIDEO_VIEWS_STATUS_IMAGES) != 0;
      video_screen_prefs_arrange(video_st->screens_resolved,
            video_st->screens_defaults, screens,
            video_st->views_images_arranged, layout->core_rotation != 0,
            core);
      if (!repeat)
      {
         unsigned s;
         unsigned emphasis = 0;
         for (s = 0; s < screens->count; s++)
            if (screens->screens[s].flags & RETRO_VIDEO_SCREEN_FLAG_EMPHASIS)
               emphasis |= 1u << s;
         video_views_emphasis_take(&video_st->views_emphasis, emphasis);
      }
      drawn = ((1u << core->num_screens) - 1u)
            & ~(core->viewless | core->left_out | core->blank | core->image);
      /* The frame repeated has no pixels for a screen it did not draw */
      if (repeat)
         core->blank          |= drawn & ~video_st->views_drawn;
      else
         video_st->views_drawn = drawn;
   }
   /* Arranged or not: a texture the store let go is named by no frame
    * drawn after it, nor by the redraw's box */
   if (upload)
   {
      unsigned images   = presented
         ? core->image & ~(core->left_out | core->blank) : 0;
      unsigned nearest  = 0;
      unsigned failed;
      unsigned s;
      /* Without screen information every screen takes Bilinear
       * Filtering */
      if (!screens->count && !settings->bools.video_smooth)
         nearest = (1u << core->num_screens) - 1u;
      for (s = 0; s < screens->count; s++)
         if (video_st->screens_resolved[s].filter == VIDEO_SCREEN_FILTER_SHARP)
            nearest |= 1u << s;
      failed = video_screen_shaders_frame(&video_st->screen_shaders,
            video_st->screens_resolved, screens->count,
            video_st->screen_presets,
            settings->bools.video_shader_enable && shader_active,
            core);
      if (failed)
         video_driver_screen_shaders_failed(failed);
      if (repeat && map == core)
         video_screen_images_repeat(core, images, nearest);
      else
         video_screen_images_frame(core, images, nearest);
   }
   if (memcmp(frame, (const unsigned char*)core + offset, bytes))
   {
      memcpy(frame, (const unsigned char*)core + offset, bytes);
      video_st->views_core_gen++;
   }
}

/* Main thread: views_core's place, swap and emphasis for an arranged
 * frame, and views_frame's and @f's copies; views_core_gen moves when
 * they do. There is one pair for all windows, by the layout of the
 * display with the most screens: that is known only once the screens are
 * routed. @f: the frame's windows, NULL without. Not inlined: the
 * frame's stack has no room to spare. */
static VIDEO_NOINLINE void video_driver_views_place(
      video_driver_state_t *video_st,
      const video_views_layout_settings_t *settings,
      const video_views_screens_t *screens, video_windows_frame_t *f)
{
   video_views_map_t *core  = &video_st->views_core;
   video_views_map_t *frame = &video_st->views_frame;
   uint32_t place           = core->place;
   uint32_t swap            = core->swap;
   unsigned emphasis        = core->emphasis;
   unsigned layout          = settings->screen_layout;
#ifdef HAVE_VIDEO_WINDOWS
   if (video_driver_layout_window_most(video_st, f)
         == &video_st->layout_placed)
      layout = f->layout.layout;
#endif
   video_views_places(core, screens, layout, settings->swap_screens,
         video_st->views_emphasis.held);
   if (     core->place    == place
         && core->swap     == swap
         && core->emphasis == emphasis)
      return;
   frame->place    = core->place;
   frame->swap     = core->swap;
   frame->emphasis = core->emphasis;
   video_st->views_core_gen++;
   if (f)
   {
      f->core.place    = core->place;
      f->core.swap     = core->swap;
      f->core.emphasis = core->emphasis;
      f->core_gen      = video_st->views_core_gen;
      f->core_serial++;
   }
}

/* Fills the frame's views and layout. While the driver's pixels are
 * retained, only a map with matching packed views can rearrange them.
 * @now is the frame's clock sample. Not inlined: the caller's stack
 * is budgeted. */
static VIDEO_NOINLINE void video_driver_views_frame(
      video_driver_state_t *video_st,
      settings_t *settings, const void *data, bool render_frame,
      unsigned core_dims, unsigned dims, retro_time_t now,
      video_frame_info_t *video_info, const video_views_redraw_t *rd)
{
   gfx_ctx_flags_t flags;
   const video_views_map_t *map;
   const video_views_screens_t *screens = &video_st->views_screens;
   bool allowed;
   bool new_pixels;
   bool presented;
   bool arranged = false;
   bool repeat = false;
   bool redraw = false;
   bool windows = false;
   video_windows_frame_t *f = NULL;
   video_views_map_t *core = &video_st->views_core;
   const video_views_map_t *laid = core;
   bool was_presented;
   unsigned screen, map_gen, screen_status;
#ifdef HAVE_VIDEO_WINDOWS
   unsigned display_was = 0;
#endif
#ifdef HAVE_THREADS
   /* A Win32 window drag has the video thread redraw the cached frame
    * beside the main thread, whose state this is: it lays out what was
    * last presented and writes none of it. */
   if (!rd && video_thread_is_video_thread())
      rd = video_driver_worker_views(video_st, NULL);
   redraw = rd != NULL;
   if (redraw)
   {
      laid     = &rd->core;
      was_presented = rd->presented;
      video_info->views_settings = rd->settings;
   }
#endif
#ifdef HAVE_VIDEO_WINDOWS
   windows =
#ifdef HAVE_THREADS
      rd && rd->threaded ? rd->windows_active :
#endif
      settings->bools.video_windows_enable;
#endif
   /* A skipped refresh can replace the software cache without
    * advancing the driver's texture or its accepted map. */
   map = laid;
   map_gen = 0;
   if (!redraw)
   {
      bool software = data && data != RETRO_HW_FRAME_BUFFER_VALID;
      unsigned replay = frame_cache_state() & FRAME_CACHE_REPLAY_MASK;
      was_presented = video_st->views_presented;
      if (software && video_info->frame_repeat && render_frame && replay
#ifdef HAVE_THREADS
            && !video_thread_cached_replay_consumed(replay)
#endif
            )
      {
         map     = &video_st->views_skipped;
         map_gen = video_st->views_skipped_gen;
         screens = &video_st->views_skipped_screens;
         /* Upload even if the core wrote into the same buffer. */
         video_info->frame_repeat = false;
#ifdef HAVE_THREADS
         video_info->cached_replay = replay;
#endif
      }
      else
      {
         map = &video_st->views;
         if (!map->num_views)
            map = video_driver_views_split(video_st, settings, core_dims,
                  data && (render_frame || software) && !video_info->frame_repeat);
         map_gen = video_st->views_gen;
         if (software && !render_frame && !video_info->frame_repeat)
         {
            if (memcmp(&video_st->views_skipped, map, sizeof(*map)))
            {
               video_st->views_skipped = *map;
               video_st->views_skipped_gen++;
            }
            if (memcmp(&video_st->views_skipped_screens, screens, sizeof(*screens)))
               video_st->views_skipped_screens = *screens;
         }
      }
   }
   flags.flags = 0;
   if (map->num_views || was_presented || windows)
      video_context_driver_get_flags(&flags);
   allowed     = BIT32_GET(flags.flags, GFX_CTX_FLAGS_VIDEO_VIEWS);
   screen_status = video_driver_views_screens_status(video_st, flags.flags);
   new_pixels  = data && render_frame && !redraw && !video_info->frame_repeat;
   video_info->windows            = NULL;
   video_info->windows_suppressed = false;
   presented   = allowed && was_presented && !new_pixels;
   /* Snapshotted again only when the map or a size changed */
   if (allowed && new_pixels && map->num_views)
   {
      if (     !video_st->views_snap_valid
            || video_st->views_snap_map  != map
            || video_st->views_snap_gen  != map_gen
            || video_st->views_snap_core != core_dims
            || video_st->views_snap_dims != dims)
      {
         video_st->views_snap_ok    = video_views_snapshot(map,
               core_dims, dims, &video_st->views_frame);
         if (video_st->views_snap_ok)
         {
            video_st->views_core       = *map;
            video_st->views_frame_dims = core_dims;
         }
         /* A failed snapshot clears the frame's arrangement too. */
         video_st->views_core_gen++;
         video_st->views_snap_map   = map;
         video_st->views_snap_gen   = map_gen;
         video_st->views_snap_core  = core_dims;
         video_st->views_snap_dims  = dims;
         video_st->views_snap_valid = true;
      }
      presented = video_st->views_snap_ok;
      arranged  = presented;
   }
   else if (presented && !redraw
         && core->num_views   == map->num_views
         && core->num_screens == map->num_screens
         && !memcmp(core->views, map->views,
               core->num_views * sizeof(core->views[0])))
   {
      repeat   = true;
      arranged = true;
   }
   if (presented && !redraw && !arranged)
   {
      /* The accepted map describes different pixels. Keep the retained
       * frame's screens while applying current output support and prefs. */
      map = core;
      screens = &video_st->views_core_screens;
      repeat   = true;
      arranged = true;
   }
   else if (arranged
         && memcmp(&video_st->views_core_screens, screens, sizeof(*screens)))
      video_st->views_core_screens = *screens;
   if (!redraw)
   {
#ifdef HAVE_VIDEO_WINDOWS
      video_driver_window_displays_frame(video_st);
#endif
      /* Once views_core is this frame's: a session has the default */
      video_driver_views_params(settings, &video_info->views_settings);
      video_driver_screens_resolve(video_st, settings, screens);
   }
   for (screen = 0; screen < RETRO_VIDEO_VIEWS_MAX; screen++)
   {
      video_info->headset_screens[screen] =
#ifdef HAVE_THREADS
#ifdef HAVE_VIDEO_WINDOWS
         rd ? rd->resolved[screen].xr :
#else
         rd ? rd->xr[screen] :
#endif
#endif
         video_st->screens_resolved[screen].xr;
      video_views_xr_normalize(&video_info->headset_screens[screen]);
   }
   video_driver_views_arrange(video_st, settings,
         &video_info->views_settings, map, screens, screen_status,
         arranged, repeat,
         render_frame && !redraw, presented, video_info->shader_active);
#ifdef HAVE_THREADS
   if (redraw && was_presented && (laid->stack.caps & ~screen_status))
   {
      /* A preset change can withdraw support before the next publication.
       * Refit from the retained packing, using only still-supported members. */
      video_info->views = *laid;
      video_views_stack_restrict(&video_info->views,
            laid->stack.caps & screen_status,
            video_info->views_settings.core_rotation != 0);
      laid = &video_info->views;
   }
#endif
#ifdef HAVE_VIDEO_WINDOWS
   if (!redraw)
   {
      video_driver_screens_route(video_st, presented);
      display_was = video_st->windows.display;
   }
   /* With or without views: it also places the menu and decides the
    * idle logo */
   f = video_driver_windows_frame(video_st, settings, flags.flags, windows,
         redraw, laid, now, rd, &video_info->windows_suppressed);
   /* With no screen windows the overlay is in the main window */
   if (!f && !redraw)
      video_driver_set_overlay_on_touch_screen(false);
   video_info->windows = f;
#else
   (void)now;
#endif
   /* Never a redraw: its map has the pairs already */
   if (arranged)
      video_driver_views_place(video_st, &video_info->views_settings,
            screens, f);
#ifdef HAVE_VIDEO_WINDOWS
   if (f)
   {
      video_windows_swap(f);
      if (!redraw)
         video_driver_windows_asked(video_st, f, display_was);
   }
#endif
   if (presented)
   {
      /* Without the screens that have windows of their own, but for
       * those shown in both (Both) */
      unsigned stereo  = BIT32_GET(flags.flags,
            GFX_CTX_FLAGS_VIDEO_VIEWS_OWN_EYES)
         ? VIDEO_STEREO_MODE_2D : video_info->views_settings.stereo_mode;
      unsigned exclude = video_info->windows
         ? ((video_info->windows->plan.separate_mask
               & ~video_info->windows->plan.main_mask)
            | video_info->windows->plan.hidden_mask) : 0;
      /* Laid out from the core's own map: a CPU filter's scaling must
       * not change a view's shape. The indices match the scaled map. */
#ifdef HAVE_THREADS
      if (redraw)
      {
         unsigned slot;
         if (laid != &video_info->views)
         {
            const size_t offset = offsetof(video_views_map_t, num_views);
            memcpy((unsigned char*)&video_info->views + offset,
                  (const unsigned char*)laid + offset, sizeof(*laid) - offset);
         }
         /* A chain may have released its preset even while its pixels
          * were retained (for example after a shader switch). */
         for (slot = 0; laid->own_report && slot < VIDEO_SCREEN_SHADERS_SLOTS; slot++)
            if (laid->own_preset[slot] && retro_atomic_load_acquire_int(
                     &laid->own_report->released[slot]) >= laid->own_gen[slot])
            {
               unsigned s;
               video_info->views.own_preset[slot] = NULL;
               video_info->views.own_gen[slot] = 0;
               for (s = 0; s < laid->num_screens; s++)
                  if (VIDEO_VIEWS_NIBBLE(laid->own_slot, s) == slot
                        && (laid->own & (1u << s)))
                  {
                     video_info->views.own &= ~(1u << s);
                     video_info->views.unshaded |= 1u << s;
                  }
            }
      }
      else
#endif
         video_info->views = video_st->views_frame;
#ifdef HAVE_OPENXR
      /* An accepted tracked map's eyes, while the headset tracks. */
      if (     !redraw && vr_saved_valid
            && (video_driver_xr_headset() & VIDEO_XR_HEADSET_TRACKING))
         video_views_eye_pair(&video_info->views, video_info->headset_eye);
#endif
      /* A redraw leaves views_layout as the app thread last wrote it */
      if (redraw)
      {
         video_driver_views_layout(&video_info->views_settings,
               laid, video_info->dims, stereo, true, exclude,
               &video_info->views_layout);
#ifdef HAVE_THREADS
         memcpy(video_info->views.views, rd->scaled,
               sizeof(video_info->views.views));
#endif
      }
      else
         video_driver_views_layout_frame(video_st,
               &video_info->views_settings, video_info->dims, stereo,
               exclude, &video_info->views_layout);
      /* The menu was laid out whole for this frame. */
      if (
#ifdef HAVE_THREADS
            rd ? rd->fallback :
#endif
            video_st->views_fallback)
         video_info->views_layout.ui_per_eye = false;
   }
   else
   {
      memset(&video_info->views, 0, sizeof(video_info->views));
      video_views_layout_clear(&video_info->views_layout);
   }
   if (redraw)
      return;
   video_st->views_presented = presented;
#ifdef HAVE_VIDEO_WINDOWS
   if (presented)
      video_driver_window_displays_want(video_st);
#endif
   /* For the frames after this one. The driver still gets the map, and
    * clears the flag once it draws views again. */
   video_st->views_fallback = presented
      && BIT32_GET(flags.flags, GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK);
#ifdef HAVE_THREADS
   video_driver_views_core_publish(video_st, &video_info->views_settings,
         f != NULL);
#endif
   /* The menu's rows: this frame's arrangement; a kept map's as last
    * published, until a frame arranges again; with no map, the values'
    * own */
   video_driver_screens_publish(video_st, arranged
         ? video_st->views_core.over : presented
         ? video_st->screens_insets : video_driver_screens_insets(video_st));
   /* From the accepted map, not this frame: a frame that doesn't fit
    * it would otherwise free every chain, and the next rebuild them.
    * A map set during a staged content load is for the driver the load
    * is about to build, not the one presenting until then. */
   if (render_frame && !runloop_is_content_switching())
      video_driver_views_set_count(video_st,
            presented ? core->num_views : allowed ? map->num_views : 0);
}

#ifdef HAVE_THREADS
void video_driver_redraw_views(video_frame_info_t *info, unsigned dims,
      const video_views_redraw_t *retained)
{
   video_driver_views_frame(&video_driver_st, config_get_ptr(), NULL, true,
         dims, dims, info->frame_time, info, retained);
}
#endif

#ifdef HAVE_OVERLAY
void video_driver_set_overlay_viewport(const struct overlay *active)
{
   /* The overlay whose override was last logged: compared, never read
    * through, so logged once per overlay shown, not per publish */
   static const struct overlay *logged = NULL;
   video_driver_state_t *video_st      = &video_driver_st;
   int flags                           = 0;
   if (active && (active->flags & OVERLAY_HAS_VIEWPORT))
      flags = active->flags & (OVERLAY_HAS_VIEWPORT | OVERLAY_VIEWPORT_FILL);
   if (flags)
   {
      int seq0 = retro_atomic_load_relaxed_int(&video_st->overlay_vp_seq);
      retro_atomic_store_release_int(&video_st->overlay_vp_seq, seq0 + 1);
      /* Keeps the field stores below from being hoisted above the odd
       * stamp, which is what tells a reader the rectangle is in flux.
       * A store-release orders what comes before it, not what comes
       * after, so the stamp alone does not hold them down. */
      retro_atomic_thread_fence_release();
      retro_atomic_store_relaxed_int(&video_st->overlay_vp_bits[0],
            video_float_bits(active->viewport.x));
      retro_atomic_store_relaxed_int(&video_st->overlay_vp_bits[1],
            video_float_bits(active->viewport.y));
      retro_atomic_store_relaxed_int(&video_st->overlay_vp_bits[2],
            video_float_bits(active->viewport.w));
      retro_atomic_store_relaxed_int(&video_st->overlay_vp_bits[3],
            video_float_bits(active->viewport.h));
      retro_atomic_store_release_int(&video_st->overlay_vp_seq, seq0 + 2);
   }
   retro_atomic_store_release_int(&video_st->overlay_vp_flags, flags);
   if (flags && active != logged)
   {
      RARCH_LOG("[Overlay] Applying viewport override!\n");
      logged = active;
   }
}
#endif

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
      double *deviation, unsigned *sample_points)
{
   unsigned i;
   retro_time_t accum             = 0;
   retro_time_t avg               = 0;
   uint64_t accum_var             = 0;
   unsigned samples               = 0;
   video_driver_state_t *video_st = &video_driver_st;

#ifdef HAVE_THREADS
   if (VIDEO_DRIVER_IS_THREADED_INTERNAL(video_st))
      return false;
#endif

   if ((samples = MIN(MEASURE_FRAME_TIME_SAMPLES_COUNT,
         (unsigned)video_st->frame_time_count)) < 2)
      return false;

   /* Measure statistics on frame time (microsecs), *not* FPS. */
   for (i = 0; i < samples; i++)
   {
      retro_time_t interval = video_st->frame_time_samples[i];
      accum     += interval;
      accum_var += (uint64_t)interval * (uint64_t)interval;
   }

   avg = accum / samples;

   /* Expand sum((interval - avg)^2) to avoid a second ring scan.
    * Keep the integer mean's remainder in the cross term. Unsigned
    * arithmetic lets intermediate products wrap and cancel exactly. */
   accum_var -= (uint64_t)avg * (2 * (uint64_t)accum
         - (uint64_t)samples * (uint64_t)avg);

   *deviation            = sqrt((double)accum_var / (samples - 1)) / avg;

   if (refresh_rate)
      *refresh_rate      = 1000000.0 / avg;

   if (sample_points)
      *sample_points     = samples;

   return true;
}

float video_driver_get_aspect_ratio(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   return VIDEO_DRIVER_ASPECT_RATIO(video_st);
}

void video_driver_lock_new(void)
{
#ifdef HAVE_THREADS
   video_driver_state_t *video_st = &video_driver_st;
#ifndef RETRO_ATOMIC_HAS_PTR
   /* The volatile-backend title fallback's lock; see the field. */
   slock_free(video_st->display_lock);
   video_st->display_lock = NULL;
   video_st->display_lock = slock_new();
   video_st->window_title_lent[0] = '\0';
#endif
#ifdef VIDEO_TITLE_MAILBOX
   /* Runs before the video thread exists; drop anything stale from a
    * previous driver's life and start empty. Nothing to free - the
    * slots are inline storage. next/last start distinct so the
    * third-slot arithmetic is valid from the first publish. */
   retro_atomic_store_release_int(&video_st->window_title_slot, 0);
   video_st->window_title_next_slot = 0;
   video_st->window_title_last_slot = 1;
   video_st->window_title_held      = 0;
#endif
#endif
}

void video_driver_set_stub_frame(void)
{
   video_driver_st.main_flags |= VIDEO_FLAG_STUB_FRAME;
}

void video_driver_unset_stub_frame(void)
{
   video_driver_st.main_flags &= ~VIDEO_FLAG_STUB_FRAME;
}

/* Time between the last two frames in usec (microseconds), as the
 * shader chains' FrameTimeDelta. One value for the whole chain: a
 * multi-pass preset asks per pass, and every pass of one frame is the
 * same frame. Published by video_driver_frame(). */
retro_time_t video_driver_get_frame_time_delta_usec(void)
{
   return (retro_time_t)(unsigned)retro_atomic_load_relaxed_int(
         &video_driver_st.frame_time_delta_us);
}

/* Get original FPS (core FPS) */
float video_driver_get_original_fps(void)
{
   video_driver_state_t *video_st       = &video_driver_st;
   return (float)video_st->av_info.timing.fps;
}

/* Get aspect ratio (DAR) requested by the core */
float video_driver_get_core_aspect(void)
{
   video_driver_state_t *video_st   = &video_driver_st;
   struct retro_game_geometry *geom = &video_st->av_info.geometry;
   float out_aspect                 = 0;

   if (!geom || geom->base_width <= 0.0f || geom->base_height <= 0.0f)
      return 0.0f;

   /* Fallback to 1:1 pixel ratio if none provided */
   if (geom->aspect_ratio > 0.0f)
      out_aspect = geom->aspect_ratio;
   else
      out_aspect = (float)geom->base_width / geom->base_height;

   /* Flip rotated aspect - rotations from the seqlock'd snapshot,
    * this runs on the video thread inside the frame closures. */
   if (video_driver_read_vp_rotation(true) % 2)
      return (1.0f / out_aspect);
   return out_aspect;
}

void video_driver_set_viewport_core(void)
{
   float core_aspect = video_driver_get_core_aspect();
   if (core_aspect != 0)
      aspectratio_lut[ASPECT_RATIO_CORE].value = core_aspect;
}

/* Set and/or clear bits of video_driver_st.flags in one atomic step:
 * a fetch_and followed by a fetch_or would straddle two RMWs, with a
 * window where the cleared bits are gone and the set bits not yet
 * there. The CAS loop keeps the combined edit indivisible; the one
 * backend without CAS is the volatile fallback for single-core
 * platforms, where the two-step cannot be observed mid-flight. */
void video_driver_modify_disp_flags(uint32_t set_bits, uint32_t clear_bits)
{
   video_driver_state_t *video_st = &video_driver_st;
#ifdef RETRO_ATOMIC_HAS_CAS
   {
      int old_flags;
      do
      {
         old_flags = retro_atomic_load_relaxed_int(&video_st->flags);
      } while (!retro_atomic_cas_int(&video_st->flags, old_flags,
            (int)((((uint32_t)old_flags) & ~clear_bits) | set_bits)));
   }
#else
   retro_atomic_fetch_and_int(&video_st->flags, (int)~clear_bits);
   retro_atomic_fetch_or_int(&video_st->flags, (int)set_bits);
#endif
}

static retro_atomic_int_t video_cache_context_ack
   = RETRO_ATOMIC_INT_INITIALIZER(0);

void video_driver_hw_render_interface_note(const struct retro_hw_render_interface *iface)
{
   video_hw_render_iface_held = iface;
}

bool video_driver_hw_render_interface_kept(void)
{
   video_driver_state_t *video_st                 = &video_driver_st;
   const struct retro_hw_render_interface *iface  = NULL;

   if (!video_hw_render_iface_held)
      return true;
   if (     !video_st->poke
         || !video_st->poke->get_hw_render_interface
         || !video_st->poke->get_hw_render_interface(video_st->data, &iface))
      return false;
   return iface == video_hw_render_iface_held;
}

/* RETRO_ENVIRONMENT_GET_HW_SHARED_CONTEXT_INTERFACE: the context driver's
 * contexts in the window context's share group, which the core's context
 * is in too, handed to the core for threads of its own. Made at most a few
 * times a session (one per thread of the core's), so each its own block. */
struct retro_hw_shared_context
{
   gfx_ctx_shared_context_t shared;
};

static struct retro_hw_shared_context *RETRO_CALLCONV
      video_hw_shared_context_create(void)
{
   video_driver_state_t *video_st  = &video_driver_st;
   const gfx_ctx_driver_t *ctx     = &video_st->current_video_context;
   struct retro_hw_shared_context *out;

   if (     !ctx->shared_context_new
         || !video_st->context_data
         || !(out = (struct retro_hw_shared_context*)calloc(1, sizeof(*out))))
      return NULL;
   if (!ctx->shared_context_new((void*)video_st->context_data, &out->shared))
   {
      free(out);
      return NULL;
   }
   return out;
}

static bool RETRO_CALLCONV video_hw_shared_context_make_current(
      struct retro_hw_shared_context *ctx, bool current)
{
   const gfx_ctx_driver_t *drv = &video_driver_st.current_video_context;
   if (!ctx || !drv->shared_context_bind)
      return false;
   return drv->shared_context_bind(&ctx->shared, current);
}

static void RETRO_CALLCONV video_hw_shared_context_destroy(
      struct retro_hw_shared_context *ctx)
{
   const gfx_ctx_driver_t *drv = &video_driver_st.current_video_context;
   if (!ctx)
      return;
   if (drv->shared_context_free)
      drv->shared_context_free(&ctx->shared);
   free(ctx);
}

static const struct retro_hw_shared_context_interface
      video_hw_shared_context_iface = {
   RETRO_HW_SHARED_CONTEXT_INTERFACE_VERSION,
   video_hw_shared_context_create,
   video_hw_shared_context_make_current,
   video_hw_shared_context_destroy
};

const struct retro_hw_shared_context_interface
      *video_driver_hw_shared_context_interface(void)
{
   video_driver_state_t *video_st  = &video_driver_st;
   const gfx_ctx_driver_t *ctx     = &video_st->current_video_context;

   switch (video_st->hw_render.context_type)
   {
      case RETRO_HW_CONTEXT_OPENGL:
      case RETRO_HW_CONTEXT_OPENGL_CORE:
      case RETRO_HW_CONTEXT_OPENGLES2:
      case RETRO_HW_CONTEXT_OPENGLES3:
      case RETRO_HW_CONTEXT_OPENGLES_VERSION:
         break;
      default:
         return NULL;
   }
   if (     !video_st->context_data
         || !ctx->shared_context_new
         || !ctx->shared_context_bind
         || !ctx->shared_context_free)
      return NULL;
   return &video_hw_shared_context_iface;
}

bool video_driver_hw_context_moved(int before, bool shared)
{
   return before != -1 && before != (shared ? 1 : 0);
}

void video_driver_hw_context_shared_note(bool shared)
{
   if (video_driver_hw_context_moved(video_hw_context_shared, shared))
      video_driver_cache_context_ack_clear();
   video_hw_context_shared = shared ? 1 : 0;
}

void video_driver_cache_context_ack_set(void)
{
   retro_atomic_fetch_or_int(&video_cache_context_ack, 1);
}

bool video_driver_cache_context_ack_test(void)
{
   return retro_atomic_load_acquire_int(&video_cache_context_ack) != 0;
}

void video_driver_cache_context_ack_clear(void)
{
   retro_atomic_fetch_and_int(&video_cache_context_ack, 0);
}

uint32_t video_driver_get_disp_flags(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   return (uint32_t)retro_atomic_load_acquire_int(&video_st->flags);
}

unsigned video_driver_hdr_max_mode(void)
{
   uint32_t flags = video_driver_get_disp_flags();
   /* 0 = Off, 1 = HDR10, 2 = scRGB */
   if (flags & VIDEO_FLAG_SCRGB_SUPPORT)
      return 2;
   if (flags & VIDEO_FLAG_HDR10_SUPPORT)
      return 1;
   return 0;
}

bool video_driver_get_next_video_out(void)
{
   video_driver_state_t *video_st     = &video_driver_st;
   const video_poke_interface_t *poke = video_st->poke;
   if (video_display_server_get_video_output_next())
      return true;
   if (!poke || !poke->get_video_output_next)
      return false;
   poke->get_video_output_next(video_st->data);
   return true;
}

bool video_driver_get_prev_video_out(void)
{
   video_driver_state_t *video_st     = &video_driver_st;
   const video_poke_interface_t *poke = video_st->poke;
   if (video_display_server_get_video_output_prev())
      return true;
   if (!poke || !poke->get_video_output_prev)
      return false;
   poke->get_video_output_prev(video_st->data);
   return true;
}

void video_driver_monitor_reset(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   video_st->frame_time_count = 0;
}

void video_driver_set_aspect_ratio(void)
{
   settings_t  *settings              = config_get_ptr();
   video_driver_state_t *video_st     = &video_driver_st;
   const video_poke_interface_t *poke = video_st->poke;
   unsigned  aspect_ratio_idx         = settings->uints.video_aspect_ratio_idx;
   unsigned int rotation              = retroarch_get_rotation();

   switch (aspect_ratio_idx)
   {
      case ASPECT_RATIO_SQUARE:
         video_driver_set_viewport_square_pixel(&video_st->av_info.geometry,
         rotation);
         break;

      case ASPECT_RATIO_CORE:
         video_driver_set_viewport_core();
         break;

      case ASPECT_RATIO_CUSTOM:
         aspectratio_lut[ASPECT_RATIO_CUSTOM].value = video_custom_aspect(settings);
         break;

      case ASPECT_RATIO_CONFIG:
         video_driver_set_viewport_config(
               &video_st->av_info.geometry,
               settings->floats.video_aspect_ratio,
               settings->bools.video_aspect_ratio_auto);
         break;

      case ASPECT_RATIO_FULL:
         {
            unsigned output_size = VIDEO_DRIVER_OUTPUT_DIMS(video_st);
            unsigned width       = VIDEO_SCALE_W(output_size);
            unsigned height      = VIDEO_SCALE_H(output_size);

            if (width != 0 && height != 0)
               aspectratio_lut[ASPECT_RATIO_FULL].value = (float)width / (float)height;
         }
         break;

      default:
         break;
   }

   video_driver_aspect_ratio_put(&video_st->aspect_ratio_bits,
         aspectratio_lut[aspect_ratio_idx].value);

   /* Publish before the video thread can take the resize request. */
   video_driver_publish_vp_params();

   if (poke && poke->set_aspect_ratio)
      poke->set_aspect_ratio(video_st->data, aspect_ratio_idx);
}

/* Borrows the caller's snapshot until scaling returns. */
static void video_viewport_get_scaled_aspect(
      const struct video_vp_param_snap *ps, struct video_viewport *vp,
      unsigned dims, bool y_down,
      float device_aspect, float desired_aspect)
{
   video_driver_state_t
      *video_st         = &video_driver_st;
   int x                = 0;
   int y                = 0;
   unsigned vp_width    = VIDEO_SCALE_W(dims);
   unsigned vp_height   = VIDEO_SCALE_H(dims);
   float vp_bias_x;
   float vp_bias_y;
   unsigned video_aspect_ratio_idx;
   vp_bias_x            = ps->bias_x;
   vp_bias_y            = ps->bias_y;
   video_aspect_ratio_idx = ps->aspect_ratio_idx;
#if defined(RARCH_MOBILE)
   if (vp_width < vp_height)
   {
      vp_bias_x         = ps->bias_portrait_x;
      vp_bias_y         = ps->bias_portrait_y;
   }
#endif
   if (!y_down)
      vp_bias_y         = 1.0 - vp_bias_y;

   if (video_aspect_ratio_idx == ASPECT_RATIO_CUSTOM)
   {
      {
         int padding_x     = 0;
         int padding_y     = 0;

         x                 = VIDEO_POS_X(ps->custom_pos);
         y                 = VIDEO_POS_Y(ps->custom_pos);

         if (!y_down)
            y = -y;

         padding_x         = vp_width - (int)VIDEO_SCALE_W(ps->custom_dims);
         padding_y         = vp_height - (int)VIDEO_SCALE_H(ps->custom_dims);

         if (padding_x < 0)
         {
            x -= padding_x * vp_bias_x;
            padding_x *= 2;
         }
         if (padding_y < 0)
         {
            y -= padding_y * vp_bias_y;
            padding_y *= 2;
         }

         vp_width          = VIDEO_SCALE_W(ps->custom_dims);
         vp_height         = VIDEO_SCALE_H(ps->custom_dims);
         x                += padding_x * vp_bias_x;
         y                += padding_y * vp_bias_y;
      }
   }
   else
   {
      float delta;

      if (fabsf(device_aspect - desired_aspect) < 0.0001f)
      {
         /* If the aspect ratios of screen and desired aspect
          * ratio are sufficiently equal (floating point stuff),
          * assume they are actually equal.
          */
      }
      else if (device_aspect > desired_aspect)
      {
         delta      = (desired_aspect / device_aspect - 1.0f) / 2.0f + 0.5f;
         x         += (int)roundf(vp_width * ((0.5f - delta) * (vp_bias_x * 2.0f)));
         vp_width   = (unsigned)roundf(2.0f * vp_width * delta);
      }
      else
      {
         delta      = (device_aspect / desired_aspect - 1.0f) / 2.0f + 0.5f;
         y         += (int)roundf(vp_height * ((0.5f - delta) * (vp_bias_y * 2.0f)));
         vp_height  = (unsigned)roundf(2.0f * vp_height * delta);
      }
   }

   vp->pos    = VIDEO_POS_PACK(x, y);
   vp->dims   = VIDEO_SCALE_PACK(vp_width, vp_height);

   /* Statistics */
   video_st->scale_dims = vp->dims;
}

/* External callers capture their own frame-fresh parameters. */
void video_viewport_get_scaled_aspect2(struct video_viewport *vp,
      unsigned dims, bool y_down,
      float device_aspect, float desired_aspect)
{
   struct video_vp_param_snap ps;
   video_driver_read_vp_params(&ps);
   video_viewport_get_scaled_aspect(&ps, vp, dims,
         y_down, device_aspect, desired_aspect);
}

/**
 * video_viewport_get_scaled_integer:
 * @vp            : Viewport handle
 * @dims          : Viewport size, packed with VIDEO_SCALE_PACK.
 * @aspect_ratio  : Aspect ratio (in float).
 * @keep_aspect   : Preserve aspect ratio?
 * @y_down        : Positive y points down?
 *
 * Gets viewport scaling dimensions based on
 * scaled integer aspect ratio.
 **/
static void video_viewport_get_scaled_integer(
      video_driver_state_t *video_st,
      const struct video_vp_param_snap *ps,
      struct video_viewport *vp,
      unsigned dims,
      float aspect_ratio, bool keep_aspect,
      bool y_down,
      unsigned int rotation)
{
   int x                           = 0;
   int y                           = 0;
   unsigned width                  = VIDEO_SCALE_W(dims);
   unsigned height                 = VIDEO_SCALE_H(dims);
   unsigned video_aspect_ratio_idx = ps->aspect_ratio_idx;
   unsigned scaling                = ps->si_scaling;
   unsigned axis                   = ps->si_axis;
   int padding_x                   = 0;
   int padding_y                   = 0;
   float vp_bias_x                 = ps->bias_x;
   float vp_bias_y                 = ps->bias_y;
   const void *cache_data          = NULL;
   unsigned cache_dims             = 0;
   unsigned content_width          = 0;
   unsigned content_height         = 0;
   /* The frame's own size, before rotation and the aspect correction
    * below overwrite content_width/height. The X axis of Y+X and the
    * X-only modes multiply this, not the aspect-corrected width. */
   unsigned frame_width            = 0;
   unsigned frame_height           = 0;
   size_t   cache_pitch            = 0;
   frame_cache_peek(&cache_data, &cache_dims, &cache_pitch);
   frame_width                     = VIDEO_SCALE_W(cache_dims);
   frame_height                    = VIDEO_SCALE_H(cache_dims);
#if defined(RARCH_MOBILE)
   if (width < height)
   {
      vp_bias_x                    = ps->bias_portrait_x;
      vp_bias_y                    = ps->bias_portrait_y;
   }
#endif

   frame_width    = (frame_width  <= 4) ? video_st->av_info.geometry.base_width  : frame_width;
   frame_height   = (frame_height <= 4) ? video_st->av_info.geometry.base_height : frame_height;
   content_width  = frame_width;
   content_height = frame_height;

   if (!y_down)
      vp_bias_y = 1.0 - vp_bias_y;

   if (rotation % 2)
      content_height  = content_width;

   /* Account for non-square pixels.
    * This is sort of contradictory with the goal of integer scale,
    * but it is desirable in some cases.
    *
    * If square pixels are used, base_height will be equal to
    * system->av_info.base_height. */
   content_width = (unsigned)roundf(content_height * aspect_ratio);

   if (content_width < 2 || content_height < 2)
      return;

   /* Use regular scaling if there is no room for 1x */
   if (content_width > width || content_height > height)
   {
      float device_aspect      = (float)width / height;
      video_viewport_get_scaled_aspect(ps, vp, dims,
            y_down, device_aspect, aspect_ratio);
      return;
   }

   content_width  = (content_width  > width)  ? width  : content_width;
   content_height = (content_height > height) ? height : content_height;

   if (video_aspect_ratio_idx == ASPECT_RATIO_CUSTOM)
   {
      {
         x         = VIDEO_POS_X(ps->custom_pos);
         y         = VIDEO_POS_Y(ps->custom_pos);

         if (!y_down)
            y = -y;

         padding_x = width - (int)VIDEO_SCALE_W(ps->custom_dims);
         padding_y = height - (int)VIDEO_SCALE_H(ps->custom_dims);

         if (padding_x < 0)
         {
            x -= padding_x * vp_bias_x;
            padding_x *= 2;
         }
         if (padding_y < 0)
         {
            y -= padding_y * vp_bias_y;
            padding_y *= 2;
         }

         width     = VIDEO_SCALE_W(ps->custom_dims);
         height    = VIDEO_SCALE_H(ps->custom_dims);
      }
   }
   /* Make sure that we don't get 0x scale ... */
   else if (width >= content_width && height >= content_height)
   {
      if (keep_aspect)
      {
         int8_t half_w       = 0;
         int8_t half_h       = 0;
         uint8_t max_scale   = 1;
         uint8_t max_scale_w = 1;
         uint8_t max_scale_h = 1;

         /* Overscale if only overscan or a small number of rows get cropped.
          * Otherwise, underscale if the smallest margin doesn't exceed 12%.
          * Otherwise, fall back to non-integer scaling. */
         if (scaling == VIDEO_SCALE_INTEGER_SCALING_SMART)
         {
            unsigned max_scale_w  = width / content_width;
            unsigned underscale_h = height / content_height;
            /* Always check if the next integer factor results in a usable
             * overscale even if the underscale factor already fills the screen.
             * This is particularly relevant when scaling 240p content to 4k -
             * a x9 scale will fill the height, but a x10 overscale will only
             * crop overscan and fills more of the screen. */
            unsigned overscale_h  = underscale_h + 1;
            unsigned max_scale_h  = underscale_h;
            /* This is the minimum amount content that must be shown in order
             * for overscan to be used.
             *
             * Handhelds don't have overscan, but there are noteworthy cases
             * where overscaling crops so few pixels that it's worth allowing:
             * - Atari Lynx @ 800p
             * - GBA @ 1080p or 4k
             * - PSP @ 800p, 1080p or 4k
             * 6 pixels has no special significance, it's simply the smallest
             * value that covers all of the above cases. */
            unsigned overscale_min_height = content_height - 6;
            /* Overscale 240p content if only the overscan area gets cropped.
             * The core may have applied some cropping, or the emulated console
             * may not use all 240 lines, so the content height may be lower.
             * 192 is 80% of 240, and is the title safe area used by Nintendo
             * for NES development. See https://www.nesdev.org/wiki/Overscan */
            if (192 <= content_height && content_height <= 240)
               overscale_min_height = 192;
            /* Use the 240p thresholds for 480p, just doubled. */
            else if (192 * 2 <= content_height && content_height <= 480)
               overscale_min_height = 192 * 2;
            /* Allow PAL & interlaced to overscale 1080p without rotation */
            else if (240 < content_height && content_height <= 288 && !(rotation % 2))
               overscale_min_height = 288 - 18;
            else if (480 < content_height && content_height <= 576 && !(rotation % 2))
               overscale_min_height = 576 - 36;

            if (height / overscale_h >= overscale_min_height)
               max_scale_h = overscale_h;
            max_scale = MIN(max_scale_w, max_scale_h);
         }
         else if (scaling == VIDEO_SCALE_INTEGER_SCALING_OVERSCALE)
            max_scale = MIN((width / content_width) + !!(width % content_width),
                            (height / content_height) + !!(height % content_height));
         else
            max_scale = MIN(width / content_width,
                            height / content_height);

         /* Reset both scales */
         max_scale_w = max_scale_h = max_scale;

         /* Pick the nearest width multiplier for preserving aspect ratio */
         if (axis >= VIDEO_SCALE_INTEGER_AXIS_Y_X)
         {
            float target_ratio        = (float)content_width / (float)content_height;
            float underscale_ratio    = 0;
            float overscale_ratio     = 0;
            uint16_t height_threshold = height * 1.12f;
            uint8_t overscale_w       = 0;
            uint8_t overscale_h       = 0;
            uint8_t i                 = 0;
            bool hires_w              = false;
            bool hires_h              = false;

            /* Reset width to the frame's exact width. By now
             * content_width has been replaced by the aspect-corrected
             * width and content_height by the rotated height, so they
             * cannot be used here: a 256 wide frame at 8:7 would be
             * multiplied as 293, giving 1172 instead of a 4x or 5x
             * multiple of 256. */
            content_width = (rotation % 2) ? frame_height : frame_width;

            overscale_w   = (width / content_width) + !!(width % content_width);

            /* Maintain aspect ratio when only touching X */
            if (axis >= VIDEO_SCALE_INTEGER_AXIS_X)
            {
               content_height = (unsigned)roundf(content_width / aspect_ratio);
               overscale_h    = (height / content_height) + !!(height % content_height);

               /* Use regular scaling if there is no room for 1x */
               if (content_width > width || content_height > height)
               {
                  float device_aspect      = (float)width / height;
                  video_viewport_get_scaled_aspect(ps, vp, dims,
                        y_down, device_aspect, aspect_ratio);
                  return;
               }

               if (scaling == VIDEO_SCALE_INTEGER_SCALING_SMART)
                  max_scale_h = ((content_height * overscale_h) > height_threshold)
                     ? overscale_h - 1
                     : overscale_h;
               else if (scaling == VIDEO_SCALE_INTEGER_SCALING_OVERSCALE)
                  max_scale_h = overscale_h;
               else
                  max_scale_h = overscale_h - 1;
            }

            /* Populate the ratios */
            for (i = 1; i < overscale_w + 1; i++)
            {
               float scale_w_ratio = (float)(content_width * i) / (float)(content_height * max_scale_h);

               if (scale_w_ratio > target_ratio)
               {
                  overscale_ratio = scale_w_ratio;
                  break;
               }
               underscale_ratio = scale_w_ratio;
            }

            /* Pick the nearest ratio */
            if (overscale_ratio > 0 && overscale_ratio - target_ratio <= target_ratio - underscale_ratio)
               max_scale_w = i;
            else if (i > 1)
               max_scale_w = i - 1;

            /* Decide hi-res source */
            hires_w = content_width  / 512;
            hires_h = content_height / ((rotation % 2) ? 288 : 300);

            /* Special half height scale for hi-res */
            if (     (hires_h)
                  && (axis == VIDEO_SCALE_INTEGER_AXIS_YHALF_XHALF)
                  && (scaling != VIDEO_SCALE_INTEGER_SCALING_UNDERSCALE))
            {
               if (     max_scale_h == (height / content_height)
                     && content_height * max_scale_h < height * 0.90f
                     && content_height * (max_scale_h + 0.5f) < height_threshold
                  )
                  half_h = 1;
            }

            /* Special half width scale for hi-res */
            if (     (hires_w || hires_h)
                  && (  axis == VIDEO_SCALE_INTEGER_AXIS_Y_XHALF
                     || axis == VIDEO_SCALE_INTEGER_AXIS_YHALF_XHALF
                     || axis == VIDEO_SCALE_INTEGER_AXIS_XHALF))
            {
               float diff   = 1.0f;
               uint8_t mode = 0;

               /* Reset current target ratio for stable width matching */
               if (!hires_w && half_h)
                  target_ratio = (float)(content_width * max_scale_w) / (float)(content_height * max_scale_h);

               /* Find the nearest ratio */
               for (i = 0; i < 4; i++)
               {
                  float diff_mode = content_width;

                  /* Skip half scales with lo-res width without rotation */
                  if (!hires_w && !(i % 2) && !(rotation % 2))
                     continue;

                  switch (i)
                  {
                     case 0: diff_mode *= (max_scale_w - 0.5f); break;
                     case 1: diff_mode *= (max_scale_w);        break;
                     case 2: diff_mode *= (max_scale_w + 0.5f); break;
                     case 3: diff_mode *= (max_scale_w + 1.0f); break;
                  }

                  diff_mode /= (content_height * (max_scale_h + (half_h * 0.5f)));
                  diff_mode  = fabsf(diff_mode - target_ratio);

                  if (diff_mode <= diff)
                  {
                     diff = diff_mode;
                     mode = i;
                  }
               }

               switch (mode)
               {
                  case 0: half_w = -1; break;
                  case 1: half_w = 0;  break;
                  case 2: half_w = 1;  break;
                  case 3: half_w = 2;  break;
               }
            }
         }

         padding_x = width  - content_width  * (max_scale_w + (half_w * 0.5f));
         padding_y = height - content_height * (max_scale_h + (half_h * 0.5f));

         if (scaling == VIDEO_SCALE_INTEGER_SCALING_SMART)
         {
            /* Final step: check if the underscaling margins are too large.
             *
             * Sometimes there's no reasonable integer scale that can be used,
             * such as when scaling 480p to 720p. Overscaling would crop 25% of
             * the content height, but underscaling would only use 2/3 of the
             * display's height.
             *
             * A threshold of 88% utilization (i.e. 12% margin) captures the
             * majority of underscaling scenarios for HD resolutions while
             * keeping the margins relatively small. Noteworthy use cases that
             * straddle this cutoff include: GBA scaled to 720p; Nintendo DS
             * scaled to 1080p; and 480p content scaled to 1080p. Past this,
             * noticeable jumps in margin size would be needed to capture a
             * relatively small number of additional use cases.
             * TODO: Make this threshold configurable. */
            float width_utilization  = (float)(width  - padding_x) / width;
            float height_utilization = (float)(height - padding_y) / height;
            if (MAX(height_utilization, width_utilization) < 0.88)
            {
               float device_aspect      = (float)width / height;
               video_viewport_get_scaled_aspect(ps, vp, dims,
                     y_down, device_aspect, aspect_ratio);
               return;
            }
         }

         /* Use regular scaling if overscale is unreasonable */
         if (     padding_x <= (int)-video_st->av_info.geometry.base_width
               || padding_y <= (int)-video_st->av_info.geometry.base_height)
         {
            float device_aspect      = (float)width / height;
            video_viewport_get_scaled_aspect(ps, vp, dims,
                  y_down, device_aspect, aspect_ratio);
            return;
         }
      }
      else
      {
         /* X/Y can be independent, each scaled as much as possible. */
         padding_x = width  % content_width;
         padding_y = height % content_height;
      }

      width  -= padding_x;
      height -= padding_y;
   }

   x          += padding_x * vp_bias_x;
   y          += padding_y * vp_bias_y;

   vp->dims    = VIDEO_SCALE_PACK(width, height);
   vp->pos     = VIDEO_POS_PACK(x, y);

   /* Statistics */
   video_st->scale_dims = vp->dims;
}


/* Main-thread publisher of the seqlock'd viewport parameters; see
 * the field comment in video_driver.h for the publish points and
 * why each is ordered before its video-thread consumer. */
void video_driver_publish_vp_params(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   settings_t *settings           = config_get_ptr();
   retro_atomic_int_t *b          = video_st->vp_params_bits;
   const video_viewport_settings_t *custom;
   int v[VIDEO_VP_PARAM_SLOTS];
   int i;
   int seq;

   v[0]  = (settings->bools.video_scale_integer
               ? (1 << VIDEO_VP_FLAG_SI_BIT) : 0)
         | VIDEO_VP_FIELD(settings->uints.video_aspect_ratio_idx,
               VIDEO_VP_ASPECT_IDX_SHIFT, VIDEO_VP_ASPECT_IDX_BITS)
         | VIDEO_VP_FIELD(settings->uints.video_scale_integer_scaling,
               VIDEO_VP_SI_SCALING_SHIFT, VIDEO_VP_SI_SCALING_BITS)
         | VIDEO_VP_FIELD(settings->uints.video_scale_integer_axis,
               VIDEO_VP_SI_AXIS_SHIFT, VIDEO_VP_SI_AXIS_BITS);
   v[1]  = (int)retroarch_get_rotation();
   v[2]  = (int)retroarch_get_core_requested_rotation();
   v[3]  = video_float_bits(VIDEO_DRIVER_ASPECT_RATIO(video_st));
   v[4]  = video_float_bits(settings->floats.video_vp_bias_x);
   v[5]  = video_float_bits(settings->floats.video_vp_bias_y);
   /* The custom viewport's own setting rows bound it to -9999..9999
    * on each axis of the origin and 1..9999 on each of the size, so
    * neither pack can reach its clamp. */
   custom = VIDEO_CUSTOM_VIEWPORT(settings, v[2]);
   v[6]  = (int)custom->pos;
   v[7]  = (int)custom->dims;
#if defined(RARCH_MOBILE)
   v[VIDEO_VP_SLOT_BIAS_PORTRAIT_X] =
         video_float_bits(settings->floats.video_vp_bias_portrait_x);
   v[VIDEO_VP_SLOT_BIAS_PORTRAIT_Y] =
         video_float_bits(settings->floats.video_vp_bias_portrait_y);
   v[VIDEO_VP_SLOT_FOLD]            = (int)video_st->display_fold;
#endif

   /* Compare before writing. This runs once per frame as the catch-all,
    * and what it publishes changes on a settings toggle, a rotation or
    * an aspect change - never during play. A store pulls the line away
    * from the video thread, which reads these every frame, so an
    * unconditional publish spends a line transfer a frame to say
    * nothing; the loads below leave the line where it is. */
   for (i = 0; i < VIDEO_VP_PARAM_SLOTS; i++)
      if (retro_atomic_load_relaxed_int(&b[i]) != v[i])
         break;
   if (i == VIDEO_VP_PARAM_SLOTS)
      return;

   seq = retro_atomic_load_relaxed_int(&video_st->vp_params_seq);
   retro_atomic_store_relaxed_int(&video_st->vp_params_seq, seq + 1);
   retro_atomic_thread_fence_release();
   for (i = 0; i < VIDEO_VP_PARAM_SLOTS; i++)
      retro_atomic_store_relaxed_int(&b[i], v[i]);
   retro_atomic_thread_fence_release();
   retro_atomic_store_release_int(&video_st->vp_params_seq, seq + 2);
}

/* Keep the rotation fields coherent without copying the full viewport. */
static unsigned video_driver_read_vp_rotation(bool include_core_request)
{
   video_driver_state_t *video_st = &video_driver_st;
   for (;;)
   {
      unsigned rotation;
      int seq = retro_atomic_load_acquire_int(&video_st->vp_params_seq);
      if (seq & 1)
         continue;
      rotation = (unsigned)retro_atomic_load_relaxed_int(
            &video_st->vp_params_bits[1]);
      if (include_core_request)
         rotation += (unsigned)retro_atomic_load_relaxed_int(
               &video_st->vp_params_bits[2]);
      retro_atomic_thread_fence_acquire();
      if (retro_atomic_load_relaxed_int(&video_st->vp_params_seq) == seq)
         return rotation;
   }
}

/* Seqlock read of the published parameters; converges immediately on
 * the main thread (same thread as the writer) and retries across a
 * concurrent publish on the video thread. */
static void video_driver_read_vp_params(struct video_vp_param_snap *ps)
{
   video_driver_state_t *video_st = &video_driver_st;
   retro_atomic_int_t *b          = video_st->vp_params_bits;
   for (;;)
   {
      int v[VIDEO_VP_PARAM_SLOTS];
      int i;
      int s1 = retro_atomic_load_acquire_int(&video_st->vp_params_seq);
      if (s1 & 1)
         continue;
      for (i = 0; i < VIDEO_VP_PARAM_SLOTS; i++)
         v[i] = retro_atomic_load_relaxed_int(&b[i]);
      retro_atomic_thread_fence_acquire();
      if (retro_atomic_load_relaxed_int(&video_st->vp_params_seq) == s1)
      {
         ps->scale_integer     =
               (v[0] & (1 << VIDEO_VP_FLAG_SI_BIT)) != 0;
         ps->aspect_ratio_idx  = VIDEO_VP_GET(v[0],
               VIDEO_VP_ASPECT_IDX_SHIFT, VIDEO_VP_ASPECT_IDX_BITS);
         ps->si_scaling        = VIDEO_VP_GET(v[0],
               VIDEO_VP_SI_SCALING_SHIFT, VIDEO_VP_SI_SCALING_BITS);
         ps->si_axis           = VIDEO_VP_GET(v[0],
               VIDEO_VP_SI_AXIS_SHIFT, VIDEO_VP_SI_AXIS_BITS);
         ps->rotation          = (unsigned)v[1];
         ps->core_req_rotation = (unsigned)v[2];
         ps->aspect            = video_bits_float(v[3]);
         ps->bias_x            = video_bits_float(v[4]);
         ps->bias_y            = video_bits_float(v[5]);
         ps->custom_pos        = (unsigned)v[6];
         ps->custom_dims       = (unsigned)v[7];
#if defined(RARCH_MOBILE)
         ps->bias_portrait_x   =
               video_bits_float(v[VIDEO_VP_SLOT_BIAS_PORTRAIT_X]);
         ps->bias_portrait_y   =
               video_bits_float(v[VIDEO_VP_SLOT_BIAS_PORTRAIT_Y]);
         ps->fold              = (unsigned)v[VIDEO_VP_SLOT_FOLD];
#endif
         return;
      }
   }
}

/* The composed rotation (config + core request, 0-3) from the
 * seqlock'd viewport-parameter snapshot: for uniform uploads and
 * other consumers on the video thread, where retroarch_get_rotation()
 * would read live runloop and config state the main thread owns.
 * Same value, same freshness as the rest of the snapshot - exact
 * across set_rotation's ordered publish, within a frame otherwise. */
unsigned video_driver_get_rotation_snapshot(void)
{
   return video_driver_read_vp_rotation(false);
}

#if defined(RARCH_MOBILE)
/* The area a picture keeps to: above the fold while the display is half
 * folded, unless it is taller than wide (screens stacked), which stays
 * whole and centred, its seam on the fold. */
static unsigned video_viewport_fold_area(unsigned full_dims, unsigned fold,
      unsigned aspect_ratio_idx, float aspect)
{
   if (     fold
         && VIDEO_SCALE_W(fold) < VIDEO_SCALE_H(full_dims)
         && aspect_ratio_idx != ASPECT_RATIO_CUSTOM
         && aspect >= 1.0f)
      return VIDEO_SCALE_PACK(VIDEO_SCALE_W(full_dims), VIDEO_SCALE_W(fold));
   return full_dims;
}
#endif

void video_driver_update_viewport(
      struct video_viewport* vp, bool force_full, bool keep_aspect, bool y_down)
{
   struct video_vp_param_snap ps;
   bool video_scale_integer;
   unsigned int rotation;
   float video_driver_aspect_ratio;
   video_driver_state_t *video_st  = &video_driver_st;
   const gfx_ctx_driver_t *ctx     = &video_st->current_video_context;
   void *ctx_data                  = (void*)video_st->context_data;
   unsigned dims                   = vp->full_dims;
#if defined(HAVE_MENU) && defined(HAVE_OZONE) && defined(HAVE_GFX_WIDGETS)
   bool media_first;
#endif

   vp->pos  = VIDEO_POS_PACK(0, 0);
   vp->dims = vp->full_dims;
   if (force_full)
      return;

   video_driver_read_vp_params(&ps);
   video_scale_integer             = ps.scale_integer;
   rotation                        = ps.rotation;
   video_driver_aspect_ratio       = ps.aspect;

#if defined(HAVE_MENU) && defined(HAVE_OZONE) && defined(HAVE_GFX_WIDGETS)
   /* Fit inside the game pane even with integer scaling, a custom
    * viewport or a bezel that would otherwise overlap the player.
    * Full-window UI passes already returned above. */
   dims = ozone_game_media_area(vp->full_dims, &media_first);
   if (dims != vp->full_dims)
   {
      unsigned w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
      unsigned sw = w, sh = h;
      unsigned left = media_first ? VIDEO_SCALE_W(vp->full_dims) - w : 0;
      unsigned top = y_down == media_first ? VIDEO_SCALE_H(vp->full_dims) - h : 0;
      if (video_driver_aspect_ratio > 0.0f)
      {
         if (video_driver_aspect_ratio > (float)w / h)
            sh = (unsigned)(w / video_driver_aspect_ratio);
         else
            sw = (unsigned)(h * video_driver_aspect_ratio);
      }
      vp->dims = VIDEO_SCALE_PACK(MAX(1, sw), MAX(1, sh));
      vp->pos  = VIDEO_POS_PACK(left + (w - sw) / 2, top + (h - sh) / 2);
      return;
   }
#endif

#ifdef HAVE_OVERLAY
   /* The active overlay's viewport override, if it has one: from the
    * copy the main thread publishes, never the overlay, which it frees
    * and replaces (video_driver_set_overlay_viewport()). Only applied
    * to the game viewport, not UI elements (force_full=true) */
   if (     !force_full
         && retro_atomic_load_acquire_int(&video_st->overlay_vp_flags))
   {
      int flags;
      float ol_vp[4];
      flags    = retro_atomic_load_acquire_int(&video_st->overlay_vp_flags);
      /* Seqlock read: retry while a rewrite is in flight (odd) or
       * landed across the copy (changed). Rewrites happen at overlay
       * load, so the loop converges immediately. Shaped so no
       * comparison ever sees an unset counter. */
      for (;;)
      {
         int s1 = retro_atomic_load_acquire_int(&video_st->overlay_vp_seq);
         if (s1 & 1)
            continue;
         ol_vp[0] = video_bits_float(retro_atomic_load_relaxed_int(
               &video_st->overlay_vp_bits[0]));
         ol_vp[1] = video_bits_float(retro_atomic_load_relaxed_int(
               &video_st->overlay_vp_bits[1]));
         ol_vp[2] = video_bits_float(retro_atomic_load_relaxed_int(
               &video_st->overlay_vp_bits[2]));
         ol_vp[3] = video_bits_float(retro_atomic_load_relaxed_int(
               &video_st->overlay_vp_bits[3]));
         retro_atomic_thread_fence_acquire();
         if (retro_atomic_load_relaxed_int(&video_st->overlay_vp_seq) == s1)
            break;
      }
      if (flags & OVERLAY_HAS_VIEWPORT)
      {
         /* Calculate overlay's viewport bounds in pixels */
         int ol_x      = (int)(ol_vp[0] * VIDEO_SCALE_W(vp->full_dims));
         int ol_y      = (int)(ol_vp[1] * VIDEO_SCALE_H(vp->full_dims));
         unsigned ol_w = (unsigned)(ol_vp[2] * VIDEO_SCALE_W(vp->full_dims));
         unsigned ol_h = (unsigned)(ol_vp[3] * VIDEO_SCALE_H(vp->full_dims));

         if (flags & OVERLAY_VIEWPORT_FILL)
         {
            /* Fill mode: stretch to fill overlay viewport exactly */
            vp->pos    = VIDEO_POS_PACK(ol_x, ol_y);
            vp->dims   = VIDEO_SCALE_PACK(ol_w, ol_h);
         }
         else
         {
            /* Fit mode: preserve aspect ratio within overlay viewport.
             * From the snapshot; this runs on the video thread. */
            float game_aspect = video_driver_aspect_ratio;
            float ol_aspect   = (float)ol_w / (float)ol_h;

            if (game_aspect > ol_aspect)
            {
               /* Game is wider - pillarbox (bars top/bottom) */
               vp->dims   = VIDEO_SCALE_PACK(ol_w,
                     (unsigned)(ol_w / game_aspect));
               vp->pos    = VIDEO_POS_PACK(ol_x,
                     ol_y + (int)(ol_h - VIDEO_SCALE_H(vp->dims)) / 2);
            }
            else
            {
               /* Game is taller - letterbox (bars left/right) */
               vp->dims   = VIDEO_SCALE_PACK((unsigned)(ol_h * game_aspect),
                     ol_h);
               vp->pos    = VIDEO_POS_PACK(ol_x + (int)(ol_w - VIDEO_SCALE_W(vp->dims)) / 2,
                     ol_y);
            }
         }
         return;  /* Skip all other viewport calculations */
      }
   }
#endif

#if defined(RARCH_MOBILE)
   dims     = video_viewport_fold_area(vp->full_dims, ps.fold,
         ps.aspect_ratio_idx, video_driver_aspect_ratio);
   vp->dims = dims;
#endif

   if (video_scale_integer && !force_full)
      video_viewport_get_scaled_integer(video_st,
            &ps,
            vp,
            dims,
            video_driver_aspect_ratio, keep_aspect, y_down, rotation);
   else if (keep_aspect && !force_full)
   {
      /* Calculate device_aspect, using translate_aspect if available
       * (e.g. for SD TV detection on Raspberry Pi) */
      float device_aspect = (float)VIDEO_SCALE_W(dims) / VIDEO_SCALE_H(dims);
      if (ctx->translate_aspect)
         device_aspect = ctx->translate_aspect(ctx_data,
            VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims));
      video_viewport_get_scaled_aspect(&ps, vp, dims,
            y_down, device_aspect, video_driver_aspect_ratio);
   }

#if defined(RARCH_MOBILE)
   /* Bottom-up origin: the area above the fold is the top of the window */
   if (dims != vp->full_dims && !y_down)
      vp->pos = VIDEO_POS_PACK(VIDEO_POS_X(vp->pos), VIDEO_POS_Y(vp->pos)
            + (int)VIDEO_SCALE_H(vp->full_dims) - (int)VIDEO_SCALE_H(dims));
#endif
}

#if defined(RARCH_MOBILE)
void video_driver_set_display_fold(unsigned top, unsigned bottom)
{
   video_driver_state_t *video_st = &video_driver_st;
   unsigned fold                  = VIDEO_SCALE_PACK(top, bottom);
   if (fold == video_st->display_fold)
      return;
   video_st->display_fold = fold;
   /* Published before the poke, so the resize it asks for reads it */
   if (config_get_ptr())
      video_driver_publish_vp_params();
   video_driver_apply_state_changes();
}
#endif

void video_driver_restore_cached(void *settings_data)
{
   settings_t *settings           = (settings_t*)settings_data;
   video_driver_state_t *video_st = &video_driver_st;
   if (video_st->cached_driver_id[0])
   {
      configuration_set_string(settings,
            settings->arrays.video_driver, video_st->cached_driver_id);

      video_st->cached_driver_id[0] = 0;
      RARCH_LOG("[Video] Restored video driver to \"%s\".\n",
            settings->arrays.video_driver);
   }
}

bool video_driver_find_driver(
      void *settings_data,
      const char *prefix, bool verbosity_enabled)
{
   int i;
   settings_t *settings                    = (settings_t*)settings_data;
   video_driver_state_t *video_st          = &video_driver_st;

   if (video_driver_is_hw_context())
   {
      struct retro_hw_render_callback *hwr =
         VIDEO_DRIVER_GET_HW_CONTEXT_INTERNAL(video_st);
      int rdr_major                        = hwr->version_major;
      int rdr_minor                        = hwr->version_minor;
      const char *rdr_context_name         = hw_render_context_name(hwr->context_type, rdr_major, rdr_minor);
      enum retro_hw_context_type rdr_type  = hw_render_context_type(rdr_context_name);

      video_st->current_video              = NULL;

      if (hwr)
      {
         switch (rdr_type)
         {
#ifdef HAVE_GCM
            case RETRO_HW_CONTEXT_RSX:
#endif
#ifdef HAVE_DEKO3D
            case RETRO_HW_CONTEXT_DEKO3D:
#endif
#ifdef HAVE_METAL
            case RETRO_HW_CONTEXT_METAL:
#endif
            case RETRO_HW_CONTEXT_OPENGL_CORE:
            case RETRO_HW_CONTEXT_VULKAN:
            case RETRO_HW_CONTEXT_D3D9:
            case RETRO_HW_CONTEXT_D3D10:
            case RETRO_HW_CONTEXT_D3D11:
            case RETRO_HW_CONTEXT_D3D12:
#if defined(HAVE_VULKAN) || defined(HAVE_D3D9) || defined(HAVE_D3D10) || defined(HAVE_D3D11) || defined(HAVE_D3D12) || defined(HAVE_GLCORE_DRIVER) || defined(HAVE_GCM) || defined(HAVE_DEKO3D) || defined(HAVE_METAL)
               RARCH_LOG("[Video] Using HW render, %s driver forced.\n",
                     rdr_context_name);

               if (!string_is_equal(settings->arrays.video_driver,
                        rdr_context_name))
               {
                  strlcpy(video_st->cached_driver_id,
                        settings->arrays.video_driver,
                        sizeof(video_st->cached_driver_id));
                  configuration_set_string(settings,
                        settings->arrays.video_driver,
                        rdr_context_name);
                  RARCH_LOG("[Video] \"%s\" saved as cached driver.\n",
                        settings->arrays.video_driver);
               }

               video_st->current_video = hw_render_context_driver(rdr_type, rdr_major, rdr_minor);
               return true;
#else
               break;
#endif
            case RETRO_HW_CONTEXT_OPENGL:
#if defined(HAVE_OPENGL)
               RARCH_LOG("[Video] Using HW render, OpenGL driver forced.\n");

               /* If we have configured one of the HW render
                * capable GL drivers, go with that. */
#if defined(HAVE_GLCORE_DRIVER)
               if (     memcmp(settings->arrays.video_driver, "gl", 3) != 0
                     && memcmp(settings->arrays.video_driver, "glcore", 7) != 0)
               {
                  strlcpy(video_st->cached_driver_id,
                        settings->arrays.video_driver,
                        sizeof(video_st->cached_driver_id));
                  configuration_set_string(settings,
                        settings->arrays.video_driver,
                        "glcore");
                  RARCH_LOG("[Video] \"%s\" saved as cached driver.\n",
                        settings->arrays.video_driver);
                  video_st->current_video = &video_gl3;
                  return true;
               }
#else
               if (memcmp(settings->arrays.video_driver, "gl", 3) != 0)
               {
                  strlcpy(video_st->cached_driver_id,
                        settings->arrays.video_driver,
                        sizeof(video_st->cached_driver_id));
                  configuration_set_string(settings,
                        settings->arrays.video_driver,
                        "gl");
                  RARCH_LOG("[Video] \"%s\" saved as cached driver.\n",
                        settings->arrays.video_driver);
                  video_st->current_video = &video_gl2;
                  return true;
               }
#endif

               RARCH_LOG("[Video] Using configured \"%s\""
                     " driver for GL HW render.\n",
                     settings->arrays.video_driver);
               break;
#endif
            default:
            case RETRO_HW_CONTEXT_NONE:
               break;
         }
      }
   }

   if (frontend_driver_has_get_video_driver_func())
   {
      if ((video_st->current_video = (video_driver_t*)
               frontend_driver_get_video_driver()))
         return true;

      RARCH_WARN("[Video] Frontend supports get_video_driver() but did not specify one.\n");
   }

   i                   = (int)driver_find_index(
         "video_driver",
         settings->arrays.video_driver);

   if (i >= 0)
      video_st->current_video = (video_driver_t*)video_drivers[i];
   else
   {
      if (verbosity_enabled)
      {
         unsigned d;
         RARCH_ERR("Couldn't find any %s named \"%s\"\n", prefix,
               settings->arrays.video_driver);
         RARCH_LOG_OUTPUT("Available %ss are:\n", prefix);
         for (d = 0; video_drivers[d]; d++)
            RARCH_LOG_OUTPUT("\t%s\n", video_drivers[d]->ident);
         RARCH_WARN("Going to default to first %s...\n", prefix);
      }

      if (!(video_st->current_video = (video_driver_t*)video_drivers[0]))
         return false;
   }
   return true;
}

void video_driver_apply_state_changes(void)
{
   video_driver_state_t *video_st     = &video_driver_st;
   const video_poke_interface_t *poke = video_st->poke;
   if (poke && poke->apply_state_changes)
      poke->apply_state_changes(video_st->data);
}

bool video_driver_is_hw_context(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   return retro_atomic_load_acquire_int(&video_st->hw_context_type)
         != RETRO_HW_CONTEXT_NONE;
}

bool video_driver_render_context_is_main_thread_only(void)
{
#ifdef HAVE_GCM
   if (video_driver_st.hw_render.context_type == RETRO_HW_CONTEXT_RSX)
      return true;
#endif
#if TARGET_OS_IPHONE
   /* The iOS Cocoa GL/GLES backends ("gl", "glcore") render through a
    * GLKView, whose drawable and backing CAEAGLLayer may only be touched
    * on the main thread.  With threaded video, swap_buffers and the
    * per-frame bindDrawable run on the video worker thread, which trips
    * UIKit's "modifying properties of a view's layer off the main thread"
    * assertion (the GLKView drawable is realized/resized from the layer
    * lazily on whichever thread first binds it).  Veto threaded video for
    * these drivers so all GL and UIKit work stays on the main thread, the
    * way GLKit is designed to be driven.  Metal and Vulkan (CAMetalLayer
    * via MoltenVK) do not use GLKView and are unaffected. */
   video_driver_state_t *video_st = &video_driver_st;
   const video_driver_t *vid      = video_st->current_video;
   const char           *ident    = NULL;
   if (!vid)
      return false;
   /* Read the underlying driver ident directly.  Mirror
    * video_driver_get_ident() but key off thread_wrapper_active
    * rather than VIDEO_DRIVER_IS_THREADED_INTERNAL, since that macro calls
    * back into this predicate and would recurse. */
#ifdef HAVE_THREADS
   if (video_st->thread_wrapper_active)
   {
      const thread_video_t *thr = (const thread_video_t*)video_st->data;
      ident = (thr && thr->driver) ? thr->driver->ident : NULL;
   }
   else
#endif
      ident = vid->ident;
   if (ident && (string_is_equal(ident, "gl")
              || string_is_equal(ident, "glcore")))
      return true;
#endif /* TARGET_OS_IPHONE */
   return false;
}

/* Drops cached, core-owned GPU resource references from the active
 * video driver. Safe to call unconditionally; cheap when no HW context
 * is active or when the driver does not implement the hook. */
void video_driver_invalidate_hw_render_cache(void)
{
   video_driver_state_t *video_st = &video_driver_st;

   if (!video_st->current_video || !video_st->data)
      return;
   if (video_st->hw_render.context_type == RETRO_HW_CONTEXT_NONE)
      return;
   if (!video_st->current_video->invalidate_hw_render_cache)
      return;

   video_st->current_video->invalidate_hw_render_cache(video_st->data);
}

bool video_driver_get_viewport_info(struct video_viewport *viewport)
{
   video_driver_state_t *video_st  = &video_driver_st;
   const video_driver_t *vid       = video_st->current_video;
   if (!viewport)
      return false;
   if (!vid || !vid->viewport_info || !video_st->data)
   {
      /* Some video drivers don't implement viewport_info (gdi,
       * caca, sixel, network, fpga, vg, ps2, xenon360, xshm at
       * the time of writing).  The contract was previously: we
       * silently returned false and left the caller's struct
       * untouched.  Several callers in menu_setting.c and
       * elsewhere ignored the return value and proceeded to
       * read fields off the struct anyway — and since callers
       * declare it as a stack local, the reads landed on
       * uninitialised memory.  In the menu's "Custom Aspect
       * Ratio" handlers that uninitialised value flowed
       * straight into settings->video_vp_custom and got
       * persisted to retroarch.cfg, producing stuff like
       * custom_viewport_width=57874 / custom_viewport_x=
       * 972119847 on shutdown.  Zero the struct here so the
       * worst a misbehaving caller can do is read all zeros. */
      memset(viewport, 0, sizeof(*viewport));
      return false;
   }
   vid->viewport_info(video_st->data, viewport);
   return true;
}

void video_driver_display_type_set(enum rarch_display_type type)
{
   video_driver_state_t *video_st = &video_driver_st;
   video_st->display_type         = type;
}

uintptr_t video_driver_display_get(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   return video_st->display;
}

uintptr_t video_driver_display_userdata_get(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   return video_st->display_userdata;
}

void video_driver_display_userdata_set(uintptr_t idx)
{
   video_driver_state_t *video_st = &video_driver_st;
   video_st->display_userdata     = idx;
}

void video_driver_display_set(uintptr_t idx)
{
   video_driver_state_t *video_st = &video_driver_st;
   video_st->display              = idx;
}

enum rarch_display_type video_driver_display_type_get(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   return video_st->display_type;
}

void video_driver_window_set(uintptr_t idx)
{
   video_driver_state_t *video_st = &video_driver_st;
   video_st->window               = idx;
}

uintptr_t video_driver_window_get(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   return video_st->window;
}

bool video_driver_texture_fit(struct texture_image *ti)
{
   if (ti->planar)
      return video_driver_supports_texture_format(TEXTURE_GPU_FORMAT_YUV420);
   /* The texture path's own answer, not GFX_CTX_FLAGS_SCREEN_10BPC_SOURCE,
    * which says whether a context presents 10-bit core frames */
   if (     ti->pix10
         && !video_driver_supports_texture_format(TEXTURE_GPU_FORMAT_RGB10A2))
      image_texture_narrow_10bit(ti);
   /* Half floats have no 8-bit form to fall back to */
   return !ti->fp16
      || video_driver_supports_texture_format(TEXTURE_GPU_FORMAT_RGBA16F);
}

bool video_driver_texture_load(void *data,
      enum texture_filter_type  filter_type,
      uintptr_t *id)
{
   video_driver_state_t *video_st     = &video_driver_st;
   const video_poke_interface_t *poke = video_st->poke;
   struct texture_image *ti           = (struct texture_image*)data;
   bool threaded;
   if (!id || !poke || !poke->load_texture)
      return false;
   /* Only use the threaded path when the thread wrapper is
    * installed. Whether the session should be running threaded
    * video is a different question, and answers false from
    * SET_HW_RENDER until the video driver is reinitialised - a
    * window in which video_st->data is still thread_video_t* and
    * the wrapper's thread still owns the render context. */
   threaded = video_driver_thread_wrapper_active();

   /* GPU-native fast path: upload BCn blocks directly when the driver can
    * sample the format. This works under threading too -- the threaded flag
    * is forwarded, and each driver's load_texture_compressed either marshals
    * the upload onto the video thread or declines (returning 0), in which
    * case the CPU decode fallback below takes over. */
   if (     ti
         && ti->compressed
         && poke->supports_texture_format
         && poke->load_texture_compressed
         && poke->supports_texture_format(video_st->data,
               ti->compressed->format))
   {
      *id = poke->load_texture_compressed(video_st->data,
            ti->compressed, threaded, filter_type);
      if (*id)
         return true;
      /* upload failed or declined: fall through to CPU decode */
   }

   /* Fallback: realize RGBA8 for drivers that can't sample the format
    * (or that declined the threaded upload), then take the normal upload. */
   if (ti && ti->compressed && !ti->pixels)
      image_texture_realize_rgba(ti);

   if (ti && !video_driver_texture_fit(ti))
      return false;

   GFX_INSTR_INC(GFX_INSTR_TEX_LOAD);
   *id = poke->load_texture(video_st->data, data, threaded, filter_type);
   return true;
}

enum video_texture_update video_driver_texture_update(uintptr_t id,
      void *data)
{
   video_driver_state_t *video_st     = &video_driver_st;
   const video_poke_interface_t *poke = video_st->poke;
   enum video_texture_update r;
   if (!id || !data || !poke || !poke->update_texture)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   r = poke->update_texture(video_st->data, id,
         (const struct texture_image*)data,
         video_driver_thread_wrapper_active());
   GFX_INSTR_INC(r == VIDEO_TEXTURE_UPDATE_DONE ? GFX_INSTR_TEX_UPDATE
         : r == VIDEO_TEXTURE_UPDATE_DROPPED ? GFX_INSTR_TEX_UPDATE_DROPPED
         : GFX_INSTR_TEX_UPDATE_REFUSED);
   return r;
}

static bool video_driver_texture_cap_publish(unsigned bit, bool on)
{
   int caps = retro_atomic_load_acquire_int(&video_driver_texture_caps);
   int now  = on ? (caps | (1 << bit)) : (caps & ~(1 << bit));
   if (now != caps)
      retro_atomic_store_release_int(&video_driver_texture_caps, now);
   return on;
}

static bool video_driver_texture_format_ask(enum texture_gpu_format fmt)
{
   video_driver_state_t *video_st     = &video_driver_st;
   const video_poke_interface_t *poke = video_st->poke;
   return video_driver_texture_cap_publish((unsigned)fmt,
            poke && poke->supports_texture_format
         && poke->supports_texture_format(video_st->data, fmt));
}

static bool video_driver_texture_update_ask(void);

/* A driver came up: its answers, before any decode asks. */
static void video_driver_texture_caps_ask(void)
{
   unsigned fmt;
   for (fmt = TEXTURE_GPU_FORMAT_NONE + 1;
         fmt <= TEXTURE_GPU_FORMAT_YUV420_STRIDED; fmt++)
      video_driver_texture_format_ask((enum texture_gpu_format)fmt);
   video_driver_texture_update_ask();
}

bool video_driver_supports_texture_format(enum texture_gpu_format fmt)
{
   if (!task_is_on_main_thread())
      return (retro_atomic_load_acquire_int(&video_driver_texture_caps)
            & (1 << (unsigned)fmt)) != 0;
   return video_driver_texture_format_ask(fmt);
}

bool video_driver_texture_can_update(void)
{
   if (!task_is_on_main_thread())
      return (retro_atomic_load_acquire_int(&video_driver_texture_caps)
            & 1) != 0;
   return video_driver_texture_update_ask();
}

static bool video_driver_texture_update_ask(void)
{
   video_driver_state_t *video_st     = &video_driver_st;
   const video_poke_interface_t *poke = video_st->poke;
#ifdef HAVE_THREADS
   /* The wrapper's poke forwards the call whether or not the driver
    * beneath it has one; ask about that driver. */
   if (video_driver_thread_wrapper_active())
      return video_driver_texture_cap_publish(0,
            video_thread_texture_can_update());
#endif
   return video_driver_texture_cap_publish(0,
         poke && poke->update_texture);
}

bool video_driver_texture_lend_needs_refresh(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   return video_st->poke && video_st->poke->texture_lend_per_write;
}

void *video_driver_texture_lend(uintptr_t id, unsigned slot,
      size_t pitch, size_t *out_pitch)
{
   video_driver_state_t *video_st     = &video_driver_st;
   const video_poke_interface_t *poke = video_st->poke;
#ifdef HAVE_THREADS
   if (video_driver_thread_wrapper_active())
      return NULL;
#endif
   if (!id || !poke || !poke->texture_lend || !video_st->data)
      return NULL;
   return poke->texture_lend(video_st->data, id, slot, pitch, out_pitch);
}

void *video_driver_get_menu_framebuffer(unsigned dims, bool rgb32,
      size_t *pitch)
{
   video_driver_state_t *video_st     = &video_driver_st;
   const video_poke_interface_t *poke = video_st->poke;
   if (!pitch || !VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims))
      return NULL;
   *pitch = (size_t)VIDEO_SCALE_W(dims) * (rgb32 ? 4 : 2);
#ifdef HAVE_THREADS
   if (video_driver_thread_wrapper_active())
      return video_thread_get_menu_framebuffer(dims, rgb32, pitch);
#endif
   if (!video_st->data || !poke || !poke->get_menu_framebuffer)
      return NULL;
   return poke->get_menu_framebuffer(video_st->data, rgb32, dims, pitch);
}

bool video_driver_get_device(video_device_info_t *info)
{
   video_driver_state_t *video_st     = &video_driver_st;
   const video_poke_interface_t *poke = video_st->poke;
   if (!info)
      return false;
   memset(info, 0, sizeof(*info));
   return poke && poke->get_device && video_st->data
      && poke->get_device(video_st->data, info);
}

bool video_driver_hw_decode_offered(unsigned backend)
{
   video_device_info_t info;
   if (backend == VIDEO_HW_DECODE_AUTO || backend == VIDEO_HW_DECODE_OFF)
      return true;
   return backend < VIDEO_HW_DECODE_LAST && video_driver_get_device(&info)
      && (info.decode_backends & (1u << backend)) != 0;
}

#ifdef HAVE_GFX_WIDGETS
bool video_driver_widgets_supported(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   gfx_display_t *p_disp          = disp_get_ptr();
   return video_st->data && video_st->current_video
      && video_st->current_video->gfx_widgets_enabled
      && video_st->current_video->gfx_widgets_enabled(video_st->data)
      && p_disp && p_disp->dispctx;
}
#endif

/* Whether a movie frame of @pixfmt can be shown in the core frame's
 * place now: the driver imports it and nothing needs the frame's
 * pixels on the CPU. */
static bool video_driver_movie_ready(uint32_t pixfmt)
{
   video_driver_state_t *video_st = &video_driver_st;
   video_device_info_t info;
   if (     !video_st->data || !video_st->poke
         || !video_st->poke->import_movie_frame || video_st->movie_refused)
      return false;
#ifdef HAVE_THREADS
   if (video_driver_thread_wrapper_active() && !video_thread_movie_supported())
      return false;
#endif
#ifdef HAVE_VIDEO_FILTER
   if (video_st->state_filter)
      return false;
#endif
   return video_driver_get_device(&info) && (info.import_formats & pixfmt)
      && ((!recording_state_get_ptr()->enable
            && !recording_state_get_ptr()->streaming_enable)
         || video_st->record_gpu_size);
}

#ifdef HAVE_THREADS
/* Frames in memory for the threaded wrapper. The producer lends its
 * planes only for the call, and the video thread uploads them later,
 * so they are copied into a block it gives back once its upload has
 * read them. A block's word: 0 free, 1 lent, 2 lent with the pool gone,
 * in which case the release frees it. */
#define VIDEO_MOVIE_BLOCKS 3

typedef struct video_movie_block
{
   retro_atomic_int_t state;
   size_t size;
} video_movie_block_t;

static video_movie_block_t *video_movie_blocks[VIDEO_MOVIE_BLOCKS];

static void video_driver_movie_block_release(void *owner, uint64_t done,
      uint64_t done_value)
{
   video_movie_block_t *b = (video_movie_block_t*)owner;
   (void)done;
   (void)done_value;
   if (!retro_atomic_cas_int(&b->state, 1, 0))
      free(b);
}

/* A free block of at least @size bytes, lent to the caller; NULL while
 * every block is still being read. Main thread. */
static video_movie_block_t *video_driver_movie_block(size_t size)
{
   unsigned i;
   for (i = 0; i < VIDEO_MOVIE_BLOCKS; i++)
   {
      video_movie_block_t *b = video_movie_blocks[i];
      if (b && !retro_atomic_cas_int(&b->state, 0, 1))
         continue;
      if (!b || b->size < size)
      {
         free(b);
         video_movie_blocks[i] = NULL;
         if (size > SIZE_MAX - sizeof(*b)
               || !(b = (video_movie_block_t*)malloc(sizeof(*b) + size)))
            return NULL;
         retro_atomic_int_init(&b->state, 1);
         b->size = size;
         video_movie_blocks[i] = b;
      }
      return b;
   }
   return NULL;
}

/* With the driver gone: a block still lent is the release's to free. */
static void video_driver_movie_blocks_free(void)
{
   unsigned i;
   for (i = 0; i < VIDEO_MOVIE_BLOCKS; i++)
   {
      video_movie_block_t *b = video_movie_blocks[i];
      video_movie_blocks[i]  = NULL;
      while (b)
      {
         if (retro_atomic_cas_int(&b->state, 0, 2))
         {
            free(b);
            break;
         }
         if (retro_atomic_cas_int(&b->state, 1, 2))
            break;
      }
   }
}
#endif

bool video_driver_movie_planes(void *user, const video_hw_frame_t *hw)
{
   if (!hw)
      return video_driver_movie_ready(IMAGE_PIXFMT_I420);
   if (!hw->planes[0] || !hw->planes[1] || !hw->planes[2]
         || hw->chroma_step != 1)
      return false;
#ifdef HAVE_THREADS
   if (video_driver_thread_wrapper_active())
   {
      video_hw_frame_t copy  = *hw;
      unsigned w             = hw->width, h = hw->height;
      unsigned cw            = (w + 1) / 2;
      video_movie_block_t *b = video_driver_movie_block(
            IMAGE_PIXFMT_FRAME_SIZE(IMAGE_PIXFMT_I420, w, h));
      uint8_t *planes;
      bool taken;
      if (!b)
         return false;
      planes = (uint8_t*)(b + 1);
      image_yuv_420_pack(planes, w, h, hw->planes[0], hw->strides[0],
            hw->planes[1], hw->planes[2], hw->strides[1], w, h);
      copy.planes[0]  = planes;
      copy.planes[1]  = planes + (size_t)w * h;
      copy.planes[2]  = copy.planes[1] + (size_t)cw * ((h + 1) / 2);
      copy.strides[0] = w;
      copy.strides[1] = copy.strides[2] = cw;
      copy.abandon    = video_driver_movie_block_release;
      copy.owner      = b;
      /* Not taken (DROPPED) leaves the block lent to us */
      if (!(taken = video_driver_movie_refresh(user, &copy)))
         video_driver_movie_block_release(b, 0, 0);
      return taken;
   }
#endif
   return video_driver_movie_refresh(user, hw);
}

bool video_driver_movie_refresh(void *user, const video_hw_frame_t *hw)
{
   video_driver_state_t *video_st = &video_driver_st;
   const video_poke_interface_t *poke = video_st->poke;
   video_frame_import_t f;
   enum video_texture_update result;
   (void)user;
   if (!hw)
      return video_driver_movie_ready(IMAGE_PIXFMT_NV12 | IMAGE_PIXFMT_P010
            | IMAGE_PIXFMT_YUV8_FP16 | IMAGE_PIXFMT_YUV10_FP16);
   if (!video_st->data || !poke || !poke->import_movie_frame)
      return false;
   memset(&f, 0, sizeof(f));
   f.image = hw->image;
   f.plane_views[0] = hw->plane_views[0];
   f.plane_views[1] = hw->plane_views[1];
   f.wait = hw->wait;
   f.wait_value = hw->wait_value;
   f.done = hw->done;
   f.done_value = hw->done_value;
   f.pixfmt = hw->pixfmt ? hw->pixfmt : IMAGE_PIXFMT_NV12;
   f.dims = VIDEO_SCALE_PACK(hw->width, hw->height);
   f.layout = hw->layout;
   f.yuv = hw->yuv;
   f.color = hw->color;
   f.array_slice = hw->array_slice;
   f.crop_x = hw->crop_x;
   f.crop_y = hw->crop_y;
   f.abandon = hw->abandon;
   f.owner = hw->owner;
   if (hw->planes[0])
   {
      unsigned i;
      for (i = 0; i < 3; i++)
      {
         f.planar.planes[i]  = hw->planes[i];
         f.planar.strides[i] = hw->strides[i];
      }
      f.planar.chroma_step = hw->chroma_step;
      f.planar.yuv         = hw->yuv;
      f.pixfmt             = IMAGE_PIXFMT_I420;
   }
   result = video_st->movie_refused ? VIDEO_TEXTURE_UPDATE_REFUSED
      : poke->import_movie_frame(video_st->data, &f);
   if (result == VIDEO_TEXTURE_UPDATE_DROPPED)
      return false;
   if (result == VIDEO_TEXTURE_UPDATE_REFUSED)
   {
      video_st->movie_refused = true;
      video_hw_frame_abandon(hw);
   }
   else
      video_st->movie_frame = true;
   return true;
}

void video_driver_movie_clear(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   if (video_st->movie_frame)
      video_driver_cached_frame_invalidate();
   video_st->movie_frame = false;
   video_st->movie_refused = false;
   if (video_st->data && video_st->poke && video_st->poke->import_movie_frame)
      video_st->poke->import_movie_frame(video_st->data, NULL);
}

enum video_texture_update video_driver_texture_import(uintptr_t *id,
      const video_frame_import_t *frame, enum texture_filter_type filter)
{
   video_driver_state_t *video_st     = &video_driver_st;
   const video_poke_interface_t *poke = video_st->poke;
#ifdef HAVE_THREADS
   if (video_driver_thread_wrapper_active())
      return VIDEO_TEXTURE_UPDATE_REFUSED;
#endif
   if (!id || !frame || !poke || !poke->import_texture || !video_st->data)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   if (*id && poke->prepare_import_texture)
   {
      enum video_texture_update result = poke->prepare_import_texture(
            video_st->data, *id, frame);
      if (result != VIDEO_TEXTURE_UPDATE_DONE)
         return result;
   }
   return poke->import_texture(video_st->data, id, frame, filter);
}

bool video_driver_texture_lend_ready(uintptr_t id, unsigned slot)
{
   video_driver_state_t *video_st     = &video_driver_st;
   const video_poke_interface_t *poke = video_st->poke;
#ifdef HAVE_THREADS
   if (video_driver_thread_wrapper_active())
      return true;
#endif
   if (!id || !poke || !poke->texture_lend_ready || !video_st->data)
      return true;
   return poke->texture_lend_ready(video_st->data, id, slot);
}

bool video_driver_texture_unload(uintptr_t *id)
{
   video_driver_state_t *video_st     = &video_driver_st;
   const video_poke_interface_t *poke = video_st->poke;
   if (!poke || !poke->unload_texture)
      return false;
   GFX_INSTR_INC(GFX_INSTR_TEX_UNLOAD);
   poke->unload_texture(video_st->data,
         video_driver_thread_wrapper_active(),
         *id);
   *id = 0;
   return true;
}

static bool video_driver_frame_present(const void *data, unsigned width,
      unsigned height, size_t pitch, unsigned repeat);
#ifdef HAVE_THREADS
static void video_driver_cached_frame_worker(void);
#endif

/**
 * video_driver_cached_frame:
 *
 * Renders the current video frame.
 **/
void video_driver_cached_frame(void)
{
   runloop_state_t *runloop_st    = runloop_state_get_ptr();
   recording_state_t *recording_st= recording_state_get_ptr();
   void             *recording    = recording_st->data;
   bool native                   = recording_is_native_gpu(recording_st->driver);
   struct retro_callbacks *cbs    = &runloop_st->retro_ctx;

   /* Cannot allow recording when pushing duped frames. */
   if (!native) recording_st->data = NULL;

   /* A staged content load has no core between its close and the
    * next core's init, and the drivers it left up present the last
    * frame they were handed - a dupe - under the menu, as they do
    * on the first frame after a core comes up. */
   if (     (runloop_st->current_core.flags & RETRO_CORE_FLAG_INITED)
         || runloop_st->content_switching)
   {
      const void *data;
      unsigned    dims;
      unsigned    state;
      size_t      pitch;
#ifdef HAVE_THREADS
      if (video_thread_is_video_thread())
      {
         video_driver_cached_frame_worker();
         if (!native) recording_st->data = recording;
         return;
      }
#endif

      /* The tuple has to arrive whole: a pointer paired with another
       * frame's dimensions has the driver read height * pitch bytes
       * out of a buffer that holds fewer. */
      frame_cache_snapshot(&data, &dims, &pitch, &state);
      if (data == RETRO_HW_FRAME_BUFFER_VALID)
         data = NULL;

      {
#ifdef HAVE_THREADS
         frame_cache_repeat_ticket = state & FRAME_CACHE_REPLAY_MASK;
#endif
         video_driver_st.frame_repeat = true;
#ifdef CORE_INSTANCE_HAVE_CONSOLES
         /* frame_cb would stage it */
         if (video_driver_st.session_consoles >= 2)
            video_driver_frame_present(data, VIDEO_SCALE_W(dims),
                  VIDEO_SCALE_H(dims), pitch, true);
         else
#endif
            cbs->frame_cb(data, VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), pitch);
         video_driver_st.frame_repeat = false;
#ifdef HAVE_THREADS
         frame_cache_repeat_ticket = 0;
#endif
      }
   }

   if (!native) recording_st->data = recording;
}

/* ---------------------------------------------------------------
 * Cached-frame lifetime
 *
 * frame_cache_data is a borrowed pointer.  Three kinds of owner:
 *
 *   - the core's own framebuffer (the common case),
 *   - memory the video driver lent the core through
 *     GET_CURRENT_SOFTWARE_FRAMEBUFFER (vulkan swapchain texture
 *     maps, d3d12's persistent map, oga's RGA surface).  Note this
 *     only happens on the non-threaded path: the threaded wrapper
 *     lends one of its own slot buffers and never forwards the hook
 *     to the driver,
 *   - the RETRO_HW_FRAME_BUFFER_VALID sentinel, which is not a
 *     pointer at all.
 *
 * Only the first two can be freed underneath a reader, and only at
 * lifecycle transitions: driver teardown / unmap, core unload,
 * driver reinit.  Steady-state frame publishing never frees
 * anything.
 *
 * So readers are protected with hazard pointers rather than a lock.
 * A reader arms a slot with the pointer it is about to touch and
 * re-validates; a teardown path bumps the generation and then spins
 * until no slot still names memory it is about to release.  The
 * waiting is entirely on the teardown side, which already does
 * vkDeviceWaitIdle-class work and runs once per lifecycle event.
 * video_driver_frame()'s publish never blocks on a reader.
 *
 * The protocol needs StoreLoad ordering on both sides: the reader
 * arms then re-reads the generation, the retiring side bumps the
 * generation then reads the slots.  Both use acq_rel read-modify-
 * write ops, which every backend retro_atomic.h currently selects
 * implements with a full barrier (lock-prefixed on x86/MSVC,
 * ldaxr/stlxr on ARM, __sync_* full barriers, OSAtomic barriers).
 * If a seq_cst primitive is ever added to retro_atomic.h this is
 * the call site that should adopt it.
 * --------------------------------------------------------------- */

#ifdef FRAME_CACHE_HAZARDS
/* Bounded by the number of consumers that can be inside a read at
 * once: screenshot, translation, GameAI and the reinit snapshot.
 * Eight leaves headroom; a reader without a slot reports no frame. */
#define FRAME_CACHE_HAZARD_SLOTS 8

static retro_atomic_ptr_t frame_cache_hazard[FRAME_CACHE_HAZARD_SLOTS];

/* Bumped by every retire.  A reader that sees it move between
 * arming and re-validating knows a teardown raced it and drops
 * the read. */
static retro_atomic_int_t frame_cache_generation;

/* Arm a hazard slot with @ptr.  Returns the slot index, or -1 when
 * every slot is taken. */
static int frame_cache_hazard_acquire(const void *ptr)
{
   int i;
   for (i = 0; i < FRAME_CACHE_HAZARD_SLOTS; i++)
      if (retro_atomic_cas_ptr(&frame_cache_hazard[i], NULL, (void*)ptr))
         return i;
   return -1;
}

static INLINE void frame_cache_hazard_release(int slot)
{
   if (slot >= 0)
      retro_atomic_store_release_ptr(&frame_cache_hazard[slot], NULL);
}

/* Spin until no hazard slot names @ptr.  @ptr == NULL means "any
 * pointer", used by the unconditional teardown paths.  The
 * callbacks readers run under a hazard are bounded (a framebuffer
 * memcpy at worst), so this is a short spin on a path that is
 * already slow; there is deliberately no yield, because the PS2
 * backend is excluded from this whole codepath and every target
 * that reaches here is preemptively scheduled. */
static void frame_cache_hazard_drain(const void *ptr)
{
   int i;
   for (i = 0; i < FRAME_CACHE_HAZARD_SLOTS; i++)
   {
      const void *held;
      while ((held = (const void*)
               retro_atomic_load_acquire_ptr(&frame_cache_hazard[i])))
      {
         if (ptr && held != ptr)
            break;
         retro_cpu_relax();
      }
   }
}
#else
#define frame_cache_hazard_acquire(ptr) (0)
#define frame_cache_hazard_release(slot) ((void)0)
#define frame_cache_hazard_drain(ptr)    ((void)0)
#endif

/* Tuple publication.
 *
 * The (data, dims, pitch, undrawn) tuple is published under a
 * seqlock: the producer stamps an odd sequence, writes the fields,
 * then stamps the next even one, and a reader that sees the stamp
 * move across its read starts over.  Readers hold nothing a publish
 * waits for, so video_driver_frame() pays two release stores and a
 * fence. A replay reads the cache without republishing its pointer.
 *
 * The fields are relaxed-access atomics.  The stamp and the fences
 * carry the ordering; the accesses themselves need only be
 * indivisible, and spelling them that way keeps the pattern free of
 * formal data races so a real one in this file still stands out
 * under ThreadSanitizer.
 *
 * Lifetime is the hazard array's job above; this only keeps the
 * frame metadata coherent. Where the hazard path is compiled out, a
 * plain lock serves both jobs, as the single-threaded and
 * non-lock-free targets need.
 */
#ifdef FRAME_CACHE_HAZARDS
static retro_atomic_size_t frame_cache_seq;

/* A publish is four relaxed stores, so a reader that lands mid-write
 * is one relax away from a clean sample.  The bound keeps a reader
 * from spinning behind a producer descheduled mid-publish; on expiry
 * the caller is told there is no frame, which is what an invalidated
 * cache would have told it. */
#define FRAME_CACHE_SEQ_TRIES 64

static bool frame_cache_snapshot(const void **data,
      unsigned *dims, size_t *pitch, unsigned *state)
{
   unsigned tries;

   for (tries = 0; tries < FRAME_CACHE_SEQ_TRIES; tries++)
   {
      size_t s2;
      size_t s1 = retro_atomic_load_acquire_size(&frame_cache_seq);

      if (s1 & 1)
      {
         retro_cpu_relax();
         continue;
      }

      *data   = (const void*)retro_atomic_load_relaxed_ptr(&frame_cache_data);
      *dims   = (unsigned)retro_atomic_load_relaxed_int(&frame_cache_dims);
      *pitch  = (size_t)retro_atomic_load_relaxed_size(&frame_cache_pitch);
      if (state)
         *state = (unsigned)retro_atomic_load_acquire_int(&frame_cache_undrawn);

      retro_atomic_thread_fence_acquire();
      s2      = retro_atomic_load_acquire_size(&frame_cache_seq);
      if (s1 == s2)
         return true;
   }

   *data   = NULL;
   *dims   = 0;
   *pitch  = 0;
   if (state)
      *state = 0;
   return false;
}

/* Producer-side read: the runloop thread reading fields only it
 * writes, so there is no stamp to lose a race against. */
static void frame_cache_peek(const void **data,
      unsigned *dims, size_t *pitch)
{
   *data   = (const void*)retro_atomic_load_relaxed_ptr(&frame_cache_data);
   *dims   = (unsigned)retro_atomic_load_relaxed_int(&frame_cache_dims);
   *pitch  = (size_t)retro_atomic_load_relaxed_size(&frame_cache_pitch);
}

/* Single producer: every caller runs on the runloop thread. */
static void frame_cache_store(const void *data,
      unsigned dims, size_t pitch, unsigned state)
{
   size_t s = retro_atomic_load_relaxed_size(&frame_cache_seq);

   retro_atomic_store_release_size(&frame_cache_seq, s + 1);
   /* Keeps the field stores below from being hoisted above the odd
    * stamp, which is what tells a reader the tuple is in flux. */
   retro_atomic_thread_fence_release();

   retro_atomic_store_relaxed_ptr(&frame_cache_data,   (void*)data);
   retro_atomic_store_relaxed_int(&frame_cache_dims,   (int)dims);
   retro_atomic_store_relaxed_size(&frame_cache_pitch, pitch);
   retro_atomic_store_relaxed_int(&frame_cache_undrawn, (int)state);

   retro_atomic_store_release_size(&frame_cache_seq, s + 2);
}
#else
/* A build without threads has no second thread to serialise against,
 * so the lock degenerates to nothing, same as the rest of this file. */
#ifdef HAVE_THREADS
static slock_t *cached_frame_lock = NULL;

static INLINE void cached_frame_lock_acquire(void)
{
   if (cached_frame_lock)
      slock_lock(cached_frame_lock);
}
static INLINE void cached_frame_lock_release(void)
{
   if (cached_frame_lock)
      slock_unlock(cached_frame_lock);
}
#else
#define cached_frame_lock_acquire() ((void)0)
#define cached_frame_lock_release() ((void)0)
#endif

static bool frame_cache_snapshot(const void **data,
      unsigned *dims, size_t *pitch, unsigned *state)
{
   cached_frame_lock_acquire();
   *data   = frame_cache_data;
   *dims   = frame_cache_dims;
   *pitch  = frame_cache_pitch;
   if (state)
      *state = frame_cache_undrawn;
   cached_frame_lock_release();
   return true;
}

static void frame_cache_peek(const void **data,
      unsigned *dims, size_t *pitch)
{
   frame_cache_snapshot(data, dims, pitch, NULL);
}

static void frame_cache_store(const void *data,
      unsigned dims, size_t pitch, unsigned state)
{
   cached_frame_lock_acquire();
   frame_cache_data   = data;
   frame_cache_dims   = dims;
   frame_cache_pitch  = pitch;
   frame_cache_undrawn = state;
   cached_frame_lock_release();
}
#endif

bool video_driver_cached_frame_info(
      unsigned *dims, size_t *pitch,
      bool *has_cpu_pixels)
{
   const void *data;
   unsigned    d;
   size_t      p;

   /* A driver that took back the memory it lent the core leaves the
    * size with no pixels: still a frame, which it alone has */
   if (     frame_cache_snapshot(&data, &d, &p, NULL)
         && (data || (VIDEO_SCALE_W(d) && VIDEO_SCALE_H(d))))
   {
      if (dims)           *dims           = d;
      if (pitch)          *pitch          = p;
      if (has_cpu_pixels) *has_cpu_pixels =
         (data && data != RETRO_HW_FRAME_BUFFER_VALID);
      return true;
   }

   /* No cached frame yet, or it was invalidated.  Zero outputs
    * and report not-available so the caller can branch. */
   if (dims)           *dims           = 0;
   if (pitch)          *pitch          = 0;
   if (has_cpu_pixels) *has_cpu_pixels = false;
   return false;
}

void video_driver_cached_frame_read(
      void *userdata,
      void (*cb)(void *userdata,
                 const void *data,
                 unsigned dims, size_t pitch))
{
   const void *data;
   unsigned    dims   = 0;
   size_t      pitch  = 0;
#ifdef FRAME_CACHE_HAZARDS
   int         hazard = -1;
   int         gen;
#endif

   if (!cb)
      return;

#ifdef FRAME_CACHE_HAZARDS
   /* Sample the generation BEFORE the tuple.  Every retire from
    * this point on is then caught by the re-validate below.
    * Sampling it after the snapshot leaves a window in which a
    * whole retire fits: it frees the buffer and bumps the
    * generation, the re-validate compares equal, and the callback
    * runs on freed memory.  samples/gfx/cached_frame_hazard
    * guards this ordering. */
   gen = retro_atomic_load_acquire_int(&frame_cache_generation);
#endif
   frame_cache_snapshot(&data, &dims, &pitch, NULL);

   /* Nothing to guard: the sentinel is not a pointer and an
    * empty cache has nothing to free.  Hand the callback NULL so
    * the consumer doesn't have to special-case either, matching
    * cached_frame_info()'s has_cpu_pixels == false. */
   if (!data || data == RETRO_HW_FRAME_BUFFER_VALID)
   {
      cb(userdata, NULL, 0, 0);
      return;
   }

#ifdef FRAME_CACHE_HAZARDS
   hazard = frame_cache_hazard_acquire(data);
   if (hazard < 0)
   {
      /* Every slot busy.  Report no pixels rather than spin: the
       * caller gets the same answer an invalidated cache would
       * give it, and nothing upstream of here is allowed to block
       * on a reader. */
      cb(userdata, NULL, 0, 0);
      return;
   }

   /* A changed generation can name freed memory. Drop the read
    * rather than retry behind repeated retirement. */
   if (retro_atomic_load_acquire_int(&frame_cache_generation) != gen)
   {
      frame_cache_hazard_release(hazard);
      cb(userdata, NULL, 0, 0);
      return;
   }
#else
   /* No hazard support on this target (no threads, or no
    * lock-free atomics): hold the tuple lock across the callback
    * instead.  Correct, at the cost of stalling a concurrent
    * publish for the callback's duration.  Single-threaded builds
    * degenerate to no-op locking and pay nothing. */
   cached_frame_lock_acquire();
   data   = frame_cache_data;
   dims   = frame_cache_dims;
   pitch  = frame_cache_pitch;
   if (!data || data == RETRO_HW_FRAME_BUFFER_VALID)
   {
      data   = NULL;
      dims   = 0;
      pitch  = 0;
   }
   cb(userdata, data, dims, pitch);
   cached_frame_lock_release();
   return;
#endif

   cb(userdata, data, dims, pitch);
   frame_cache_hazard_release(hazard);
}

bool video_driver_cached_frame_is_hw_render(void)
{
   const void *data;
   unsigned    dims;
   size_t      pitch;

   frame_cache_snapshot(&data, &dims, &pitch, NULL);
   return (data == RETRO_HW_FRAME_BUFFER_VALID);
}

/* Producer-side publish: install a new cached frame metadata
 * tuple.  Called from video_driver_frame, from the
 * command_event_reinit replay path.
 *
 * Never waits on a reader: readers hold a hazard slot, and the tuple
 * itself is published with a seqlock the reader retries against.
 *
 * A publish that would change nothing returns without stamping the
 * sequence. A core can reuse its framebuffer across both a drawn and
 * skipped refresh, so the undrawn bit participates in that comparison. */
static void video_driver_cached_frame_publish_state(
      const void *data, unsigned dims, size_t pitch, bool undrawn,
      bool mapped)
{
   static unsigned replay;
   const void *cur;
   const void *next;
   unsigned    cur_dims;
   size_t      cur_pitch;
   unsigned    cur_state = frame_cache_state();
   unsigned    state     = mapped ? FRAME_CACHE_MAPPED : 0;

   frame_cache_peek(&cur, &cur_dims, &cur_pitch);

   if (data)
   {
      next = data;
      if (undrawn)
      {
         /* The core may write new pixels at the same address. A
          * worker's receipt for an older upload must not cover them. */
         replay += 2;
         if (!replay)
            replay = 2;
         state |= replay;
      }
   }
   else if (   dims  != cur_dims
            || pitch != cur_pitch)
      /* A duped frame carries no pixels, so the pointer retained above
       * still describes the buffer the *previous* frame arrived in.
       * Publishing new dimensions alongside it would leave a tuple that
       * describes more pixels than that buffer holds, and a later replay
       * reads height * pitch bytes straight off the end of it. Drop the
       * pointer instead: the dimensions stay live for the viewport and
       * aspect-ratio consumers, and a replay with no data re-presents
       * the frame the driver already has. */
      next = NULL;
   else
   {
      next = cur;
      state = next ? cur_state : 0;
   }

   if (     next  == cur
         && dims  == cur_dims
         && pitch == cur_pitch
         && state == cur_state)
      return;

   frame_cache_store(next, dims, pitch, state);
}

void video_driver_cached_frame_publish(
      const void *data, unsigned dims, size_t pitch)
{
   video_driver_cached_frame_publish_state(data, dims, pitch, false, false);
}

static void video_driver_cached_frame_mark_drawn(void)
{
   /* Clear only the ticket: retirement may have withdrawn the pixel
    * pointer while the serial driver used it. */
#ifdef FRAME_CACHE_HAZARDS
   retro_atomic_store_release_int(&frame_cache_undrawn,
         (int)(frame_cache_state() & FRAME_CACHE_MAPPED));
#else
   cached_frame_lock_acquire();
   frame_cache_undrawn &= FRAME_CACHE_MAPPED;
   cached_frame_lock_release();
#endif
}

#ifdef HAVE_THREADS
static VIDEO_NOINLINE void video_driver_cached_frame_worker(void)
{
   const void *cached;
   const void *data = NULL;
   bool consumed;
   unsigned dims, state, retained_dims = 0;
   size_t pitch;
   const video_views_redraw_t *rd = video_driver_worker_views(
         &video_driver_st, &retained_dims);

   frame_cache_snapshot(&cached, &dims, &pitch, &state);
   /* Only a wrapper-owned stock loan can outlive an inline redraw.
    * The core's cached pointer can be rewritten or retired at any time. */
   if (cached && cached != RETRO_HW_FRAME_BUFFER_VALID && !rd->presented
         && !(state & FRAME_CACHE_MAPPED) && (state & FRAME_CACHE_REPLAY_MASK))
      data = video_thread_stock_take(dims, pitch, state);
   if (!data && retained_dims && (rd->presented || cached != RETRO_HW_FRAME_BUFFER_VALID))
      dims = retained_dims;
   consumed = video_driver_frame_present(data, VIDEO_SCALE_W(dims),
         VIDEO_SCALE_H(dims), pitch,
         data ? VIDEO_REPLAY_WORKER_UPLOAD : VIDEO_REPLAY_WORKER_REPEAT);
   if (data)
      video_thread_stock_release(consumed);
}
#endif

/* Producer-side invalidate: forget the cached frame.
 *
 * This does NOT wait for readers, and must not be used when the
 * buffer the cache points at is about to be freed -- a reader may
 * still be inside it.  Use it for lifecycle points where the cached
 * frame merely stops being meaningful (content unload, core deinit,
 * a driver reinit that leaves core memory alone).  For anything
 * that releases memory, call video_driver_cached_frame_retire(). */
void video_driver_cached_frame_invalidate(void)
{
   frame_cache_store(NULL, 0, 0, false);
}

/* Producer-side retire: forget the cached frame and guarantee no
 * reader is still inside it.
 *
 * Call immediately before freeing or unmapping memory the cache may
 * point into -- driver teardown, a swapchain texture being
 * recreated, a core being closed.  On return the memory is safe to
 * release.
 *
 * Cheap enough to call unconditionally on a teardown path, and
 * correct whoever owns the buffer, so a driver never has to prove
 * the cached pointer is one of its own allocations. */
void video_driver_cached_frame_retire(void)
{
   {
      size_t keeper = retro_atomic_load_acquire_size(
            &video_driver_st.frame_cache_keeper);
      if (keeper && keeper == VIDEO_CACHE_KEEPER)
         return;
   }
   video_driver_cached_frame_invalidate();
#ifdef FRAME_CACHE_HAZARDS
   /* Bump first, then scan: a reader that armed before the bump is
    * visible to the scan below, and one that arms after it sees the
    * new generation and retries. */
   retro_atomic_fetch_add_int(&frame_cache_generation, 1);
#endif
   frame_cache_hazard_drain(NULL);
}

bool video_driver_cached_frame_try_retire(const void *data, size_t size)
{
#if defined(HAVE_THREADS) && !defined(FRAME_CACHE_HAZARDS)
   /* No lock-free reader registry on this target. */
   return false;
#else
   uintptr_t base = (uintptr_t)data;
   uintptr_t held;
   const void *cached;
#ifdef FRAME_CACHE_HAZARDS
   unsigned i;
#endif
   if (!data || !size)
      return false;
   held = retro_atomic_load_acquire_size(&video_driver_st.frame_cache_keeper);
   if (held != VIDEO_CACHE_KEEPER && held >= base && held - base < size)
      return false;
   cached = (const void*)retro_atomic_load_acquire_ptr(&frame_cache_data);
   if ((uintptr_t)cached >= base && (uintptr_t)cached - base < size)
   {
      if (held == VIDEO_CACHE_KEEPER)
         return false;
#ifdef HAVE_THREADS
      if (!retro_atomic_cas_ptr(&frame_cache_data, (void*)cached, NULL))
         return false;
#else
      frame_cache_data = NULL;
#endif
   }
#ifdef FRAME_CACHE_HAZARDS
   retro_atomic_fetch_add_int(&frame_cache_generation, 1);
   for (i = 0; i < FRAME_CACHE_HAZARD_SLOTS; i++)
   {
      held = (uintptr_t)retro_atomic_load_acquire_ptr(&frame_cache_hazard[i]);
      if (held >= base && held - base < size)
         return false;
   }
#endif
   return true;
#endif
}

bool video_driver_has_focus(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   return VIDEO_HAS_FOCUS(video_st);
}

bool video_driver_headset_focused(void)
{
#ifdef HAVE_OPENXR
   return (video_driver_xr_headset() & VIDEO_XR_HEADSET_FOCUSED) != 0;
#else
   return false;
#endif
}

/* The window title crosses from the main thread, which builds it, to
 * the thread that draws, which applies it. Where the atomics have an
 * exchange it is assembled in a free slot of the three-slot mailbox
 * and lent from there (see video_driver.h): no lock, no copy, and no
 * possible torn read, since nothing writes a slot while it is
 * published or lent. On the one backend without the exchange it is
 * assembled under display_lock, with window_title_update as the
 * pending bit; without threads there is no second thread. */
#if defined(HAVE_THREADS) && !defined(VIDEO_TITLE_MAILBOX)
#define VIDEO_TITLE_LOCK(st)   do { if ((st)->display_lock) slock_lock((st)->display_lock); } while (0)
#define VIDEO_TITLE_UNLOCK(st) do { if ((st)->display_lock) slock_unlock((st)->display_lock); } while (0)
#else
#define VIDEO_TITLE_LOCK(st)   ((void)0)
#define VIDEO_TITLE_UNLOCK(st) ((void)0)
#endif

/* Where the main thread assembles the next title */
#ifdef VIDEO_TITLE_MAILBOX
#define VIDEO_TITLE_SCRATCH(st) \
   ((st)->window_title_slot_buf[(st)->window_title_next_slot])
#else
#define VIDEO_TITLE_SCRATCH(st) ((st)->window_title)
#endif

/* Publishes the title assembled in VIDEO_TITLE_SCRATCH(), @len bytes
 * long (clamped to what fits). Under the mailbox, latest wins: a
 * publish the consumer never took comes back from the exchange and
 * is the next slot filled. */
static void video_title_publish(video_driver_state_t *video_st, size_t len)
{
#ifdef VIDEO_TITLE_MAILBOX
   unsigned pub = video_st->window_title_next_slot;
   int prev;

   video_st->window_title_slot_len[pub] = (len < VIDEO_WINDOW_TITLE_LEN)
      ? len : VIDEO_WINDOW_TITLE_LEN - 1;
   prev = retro_atomic_exchange_int(&video_st->window_title_slot,
         (int)(pub + 1u));

   if (prev != 0)
      /* The previous publish was never taken: it cannot be the slot
       * the consumer holds, so it is the next one to fill. */
      video_st->window_title_next_slot = (unsigned)(prev - 1);
   else
      /* The consumer took the previous publish and holds that slot:
       * write the slot that is neither it nor the one just
       * published. */
      video_st->window_title_next_slot =
            3u - pub - video_st->window_title_last_slot;
   video_st->window_title_last_slot = pub;
#else
   video_st->window_title_len = (len < VIDEO_WINDOW_TITLE_LEN)
      ? len : VIDEO_WINDOW_TITLE_LEN - 1;
   retro_atomic_store_release_int(&video_st->window_title_update, 1);
#endif
}

const char *video_driver_lend_window_title(size_t *len, bool held)
{
   video_driver_state_t *video_st = &video_driver_st;
#ifdef VIDEO_TITLE_MAILBOX
   int published = 0;
   /* Nearly every frame has no new title */
   if (retro_atomic_load_acquire_int(&video_st->window_title_slot))
      published = retro_atomic_exchange_int(
            &video_st->window_title_slot, 0);
   if (published)
      video_st->window_title_held = published;
   else if (!held || !video_st->window_title_held)
      return NULL;
   if (len)
      *len = video_st->window_title_slot_len[
            video_st->window_title_held - 1];
   return video_st->window_title_slot_buf[video_st->window_title_held - 1];
#elif defined(HAVE_THREADS)
   bool fresh = false;
   /* Nearly every frame has no new title */
   if (retro_atomic_load_acquire_int(&video_st->window_title_update))
   {
      VIDEO_TITLE_LOCK(video_st);
      if (retro_atomic_load_acquire_int(&video_st->window_title_update))
      {
         memcpy(video_st->window_title_lent, video_st->window_title,
               video_st->window_title_len);
         video_st->window_title_lent[video_st->window_title_len] = '\0';
         video_st->window_title_lent_len = video_st->window_title_len;
         retro_atomic_store_release_int(&video_st->window_title_update, 0);
         fresh = true;
      }
      VIDEO_TITLE_UNLOCK(video_st);
   }
   if (!fresh && (!held || !video_st->window_title_lent[0]))
      return NULL;
   if (len)
      *len = video_st->window_title_lent_len;
   return video_st->window_title_lent;
#else
   if (retro_atomic_load_acquire_int(&video_st->window_title_update))
      retro_atomic_store_release_int(&video_st->window_title_update, 0);
   else if (!held || !video_st->window_title[0])
      return NULL;
   if (len)
      *len = video_st->window_title_len;
   return video_st->window_title;
#endif
}

void video_driver_update_title(void *data)
{
#ifndef _XBOX
   size_t _len;
   const char *title;
   const ui_window_t *window      = ui_companion_driver_get_window_ptr();
   video_driver_state_t *video_st = &video_driver_st;
   if (     window
         && (title = video_driver_lend_window_title(&_len, false))
         && !string_is_equal(title, video_st->window_title_prev))
   {
      window->set_title((void*)video_st->display_userdata, title);
      memcpy(video_st->window_title_prev, title, _len + 1);
   }
#endif
}

/* The frame period the fast-forward frameskip paces presents to */
static uint16_t video_driver_frame_time_target(settings_t *settings,
      bool fullscreen)
{
   float target = 1000000.0f / settings->floats.video_refresh_rate;
#if defined(_WIN32) && defined(HAVE_VULKAN)
   /* Vulkan in Windows does mailbox emulation
    * in fullscreen with vsync, effectively
    * already discarding frames, therefore compensate
    * frameskip target to make it smoother and faster. */
   if (     fullscreen
         && settings->bools.video_vsync
         && (memcmp(video_driver_get_ident(), "vulkan", 6) == 0))
      target /= 2.0f;
#endif
   return (uint16_t)target;
}

void video_driver_ff_frameskip_decide(retro_time_t now)
{
   video_driver_state_t *video_st = &video_driver_st;
   settings_t *settings           = config_get_ptr();
   bool menu_is_alive             = false;
#ifdef HAVE_MENU
   menu_is_alive = (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE) != 0;
#endif

   /* Count the last frame if the core skipped it,
    * so the FPS counter still sees it */
   if (     video_st->frame_count
         && (video_st->main_flags & VIDEO_FLAG_FF_DECIDED)
         && runloop_ff_skips_render(
            (video_st->main_flags & VIDEO_FLAG_FF_SKIP_FRAME) != 0,
            (video_st->main_flags & VIDEO_FLAG_FF_FRAME_OWED) != 0))
      video_st->frame_count++;

   video_st->main_flags &= ~VIDEO_FLAG_FF_SKIP_FRAME;
   video_st->main_flags |=  VIDEO_FLAG_FF_DECIDED;

   /* If fast forward is active and fast forward
    * frame skipping is enabled, drop any frames
    * that occur at a rate higher than the core-set
    * refresh rate. However: We must always render
    * the current frame when:
    * - The menu is open
    * - The last frame was NULL and the
    *   current frame is not (i.e. if core was
    *   previously sending duped frames, ensure
    *   that the next frame update is captured) -
    *   video_driver_frame() applies that one, as
    *   only it sees the frame. */
   if (     (input_driver_get_flags() & INP_FLAG_NONBLOCKING)
         && settings->bools.fastforward_frameskip
         && !menu_is_alive)
   {
      if (!runloop_ff_frameskip_step(&video_st->ff_accumulator,
               &video_st->ff_nonblock_active,
               (uint16_t)(now - video_st->ff_last_time),
               video_driver_frame_time_target(settings,
                  settings->bools.video_fullscreen
                  || ((uint32_t)retro_atomic_load_relaxed_int(&video_st->flags)
                     & VIDEO_FLAG_FORCE_FULLSCREEN))))
         video_st->main_flags |= VIDEO_FLAG_FF_SKIP_FRAME;
   }
   else
   {
      video_st->ff_nonblock_active = 0;
      video_st->ff_accumulator     = 0;
      video_st->main_flags        &= ~VIDEO_FLAG_FF_FRAME_OWED;
   }

   video_st->ff_last_time = now;
}

/* Standalone callers have no views pass to supply the screen settings. */
static void video_driver_headset_screens(
      video_driver_state_t *video_st, const settings_t *settings,
      video_screen_xr_t *screens)
{
   unsigned i;
#ifdef HAVE_THREADS
   if (video_thread_is_video_thread())
      return;
#endif
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      video_screen_values_t values;
      video_driver_screen_resolve(video_st, settings, &video_st->views_screens,
            i, &values);
      screens[i] = values.xr;
      video_views_xr_normalize(&screens[i]);
   }
}

static void video_driver_headset_menu(const settings_t *settings,
      video_screen_xr_t *menu)
{
   menu->x       = settings->floats.video_openxr_menu_xr_x;
   menu->y       = settings->floats.video_openxr_menu_xr_y;
   menu->z       = settings->floats.video_openxr_menu_xr_z;
   menu->yaw     = settings->floats.video_openxr_menu_xr_yaw;
   menu->pitch   = settings->floats.video_openxr_menu_xr_pitch;
   menu->roll    = settings->floats.video_openxr_menu_xr_roll;
   menu->scale   = settings->floats.video_openxr_menu_xr_scale;
   menu->visible = true;
   video_views_xr_normalize(menu);
}

static void video_driver_build_info_base(video_frame_info_t *video_info)
{
   video_viewport_settings_t *custom_vp             = NULL;
   runloop_state_t *runloop_st             = runloop_state_get_ptr();
   settings_t *settings                    = config_get_ptr();
   video_driver_state_t *video_st          = &video_driver_st;
   uint32_t input_flags                    = input_driver_get_flags();
#ifdef HAVE_MENU
   struct menu_state *menu_st              = menu_state_get_ptr();
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   struct video_shader *menu_shader        = menu_shader_get();
#else
   struct video_shader *menu_shader        = NULL;
#endif
#else
   struct video_shader *menu_shader        = NULL;
#endif /* HAVE_MENU */
   uint8_t menu_shdr_flags                 = (menu_shader) ? menu_shader->flags : 0;
#ifdef HAVE_GFX_WIDGETS
   dispgfx_widget_t *p_dispwidget          = dispwidget_get_ptr();
#endif
   uint32_t disp_flags;
   unsigned output_size;
#ifdef HAVE_THREADS
   bool is_threaded                        =
         video_driver_thread_wrapper_active();
   video_info->cached_replay               = 0;
#endif
   video_info->frame_pixels_id             = 0;
   /* The video thread's drivers edit their bits of 'flags' through
    * the atomic funnel; one acquire read sees them whole. */
   disp_flags                              =
         (uint32_t)retro_atomic_load_acquire_int(&video_st->flags);

   custom_vp                               = VIDEO_ACTIVE_CUSTOM_VIEWPORT(settings);
#ifdef HAVE_GFX_WIDGETS
   video_info->widgets_active              = p_dispwidget->active;
   /* With the widgets off, their pass still draws the camera's picture */
   video_info->camera_pip_only             = !video_info->widgets_active
      && (gfx_widget_camera_pip_showing()
#if defined(HAVE_MENU) && defined(HAVE_OZONE)
            || ozone_game_media_showing()
#endif
         );
   if (video_info->camera_pip_only)
      video_info->widgets_active           = true;
#else
   video_info->widgets_active              = false;
#endif
   /* Answered at the frame call, by whichever thread draws it */
   video_info->remote_pad_bar = 0;
#if defined(HAVE_REMOTE_RETROPAD) && defined(HAVE_GFX_WIDGETS) && defined(HAVE_OVERLAY)
   if (input_remote_pad_active() && p_dispwidget->active)
      video_info->remote_pad_bar = input_remote_pad_bar();
#endif
   video_info->widgets_visible             = false;
   video_info->frame_not_consumed          = false;
   video_info->windows                     = NULL;
   video_info->windows_suppressed          = false;
#ifdef HAVE_MENU
   video_info->notifications_hidden        = settings->bools.notification_show_when_menu_is_alive
         && !(menu_st->flags & MENU_ST_FLAG_ALIVE);
#else
   video_info->notifications_hidden        = false;
#endif
   video_info->refresh_rate                = settings->floats.video_refresh_rate;
   video_info->crt_switch_resolution       = settings->uints.crt_switch_resolution;
   video_info->crt_switch_resolution_super = settings->uints.crt_switch_resolution_super;
   video_info->crt_switch_center_adjust    = settings->ints.crt_switch_center_adjust;
   video_info->crt_switch_porch_adjust     = settings->ints.crt_switch_porch_adjust;
   video_info->crt_switch_vert_adjust      = settings->ints.crt_switch_vertical_adjust;
   video_info->crt_switch_hires_menu       = settings->bools.crt_switch_hires_menu;
   video_info->black_frame_insertion       = video_st->headset_interval
      ? 0 : settings->uints.video_black_frame_insertion;
   video_info->bfi_dark_frames             = settings->uints.video_bfi_dark_frames;
   video_info->shader_subframes            = video_st->headset_interval
      ? 1 : settings->uints.video_shader_subframes;
   video_driver_headset_menu(settings, &video_info->headset_menu);
   video_info->headset_menu_placed         = settings->bools.video_openxr_menu_placed;
   video_info->headset_menu_follow         = settings->bools.video_openxr_menu_follow;
   video_info->headset_distance            = settings->floats.video_openxr_distance;
   video_info->headset_width               = settings->floats.video_openxr_width;
   video_info->headset_placement           = settings->uints.video_openxr_placement;
   video_info->headset_recenter            = video_st->headset_recenter;
   video_info->headset_edit_seq            = video_st->headset_edit_seq;
   video_info->headset_editing             = video_st->headset_editing;
   video_info->headset_interval            = video_st->headset_interval;
   video_info->headset_request_hz          = video_st->headset_request_hz;
   video_info->stereo_swap_eyes            = settings->bools.video_stereo_swap_eyes;
   video_info->headset_eye[0]              = -1;
   video_info->headset_eye[1]              = -1;
   video_info->current_subframe            = 0;
#ifdef HAVE_THREADS
   /* The video thread owns and stamps this under the wrapper. */
   if (video_st->thread_wrapper_active)
      video_info->swap_count               = 0;
   else
#endif
      video_info->swap_count               = video_st->swap_count;
   video_info->driver_pacing_id            = video_st->driver_pacing_id;
   video_info->driver_pacing_interval_us   = video_st->driver_pacing_interval_us;
   video_info->retain_output               = false;
   video_info->threaded_present_repeat     = settings->bools.video_threaded_present_repeat;
   /* Set only while the threaded presenter is there to do the pacing,
    * so a driver can tell its pushes are being timed to the display */
#ifdef HAVE_THREADS
   video_info->threaded_display_pacing     = settings->bools.video_threaded_display_pacing
         && video_st->thread_wrapper_active;
   video_info->threaded_pacing_vblank      = video_info->threaded_display_pacing
         && settings->bools.video_threaded_pacing_vblank
         && !settings->bools.vrr_runloop_enable;
#else
   video_info->threaded_display_pacing     = false;
   video_info->threaded_pacing_vblank      = false;
#endif
   video_info->present_timing_from_display = settings->bools.video_present_timing_from_display;
   video_info->scan_subframes              = settings->bools.video_scan_subframes;
   video_info->hard_sync                   = settings->bools.video_hard_sync;
   video_info->hard_sync_frames            = settings->uints.video_hard_sync_frames;
   video_info->scanline_sync               = settings->bools.video_scanline_sync
         && !(runloop_st->flags & RUNLOOP_FLAG_FORCE_NONBLOCK);
   video_info->runahead                    = settings->bools.run_ahead_enabled;
   video_info->runahead_second_instance    = settings->bools.run_ahead_secondary_instance;
   video_info->preemptive_frames           = settings->bools.preemptive_frames_enable;
   video_info->runahead_frames             = settings->uints.run_ahead_frames;
   video_info->fps_show                    = settings->bools.video_fps_show;
   video_info->filter_enable               = settings->bools.video_filter_enable;
   video_info->memory_show                 = settings->bools.video_memory_show;
   video_info->statistics_show             = settings->bools.video_statistics_show;
   video_info->statistics_hide_in_menu     = settings->bools.video_statistics_hide_in_menu;
   /* Empty until the statistics block below fills it, so a driver that
    * tests the text finds nothing rather than the last frame's */
   video_info->stat_text                   = "";
   video_info->stat_text_len               = 0;
   video_info->framecount_show             = settings->bools.video_framecount_show;
   video_info->time_show                   = settings->uints.video_time_show;
   video_info->core_status_msg_show        = runloop_st->core_status_msg.len != 0;
   video_info->aspect_ratio_idx            = settings->uints.video_aspect_ratio_idx;
   video_info->post_filter_record          = settings->bools.video_post_filter_record;
   video_info->input_menu_swap_ok_cancel_buttons
                                           = settings->bools.input_menu_swap_ok_cancel_buttons;
   video_info->max_swapchain_images        = settings->uints.video_max_swapchain_images;
   video_info->windowed_fullscreen         = settings->bools.video_windowed_fullscreen;
   video_info->vsync                       = settings->bools.video_vsync;
   video_info->adaptive_vsync              = settings->bools.video_adaptive_vsync;
   video_info->fse_negotiation             = settings->uints.video_fse_negotiation;
   video_info->fullscreen                  = settings->bools.video_fullscreen
         || (disp_flags & VIDEO_FLAG_FORCE_FULLSCREEN);
   /* A present tears past a compositor only fullscreen; KMS has no
    * other way to show */
   if (     !video_info->fullscreen
         && video_st->display_type != RARCH_DISPLAY_KMS)
      video_info->threaded_pacing_vblank   = false;
   video_info->menu_mouse_enable           = settings->bools.menu_mouse_enable;
   video_info->monitor_index               = settings->uints.video_monitor_index;

   video_info->font_enable                 = settings->bools.video_font_enable;
   video_info->font_size                   = settings->floats.video_font_size;
   video_info->font_msg_pos_x              = settings->floats.video_msg_pos_x;
   video_info->font_msg_pos_y              = settings->floats.video_msg_pos_y;
   video_info->font_msg_color_r            = settings->floats.video_msg_color_r;
   video_info->font_msg_color_g            = settings->floats.video_msg_color_g;
   video_info->font_msg_color_b            = settings->floats.video_msg_color_b;
   video_info->custom_vp_x                 = VIDEO_POS_X(custom_vp->pos);
   video_info->custom_vp_y                 = VIDEO_POS_Y(custom_vp->pos);
   video_info->custom_vp_dims              = custom_vp->dims;

   video_info->video_st_flags              = disp_flags
                                           | video_st->main_flags;
#if defined(HAVE_GFX_WIDGETS)
   video_info->widgets_userdata            = p_dispwidget;
#else
   video_info->widgets_userdata            = NULL;
#endif

   output_size                             = VIDEO_DRIVER_OUTPUT_DIMS(video_st);
   video_info->dims                        = output_size;
#ifdef HAVE_THREADS
   if (is_threaded)
      video_info->scale_dims               = video_thread_get_scale(video_st);
   else
#endif
      video_info->scale_dims               = video_st->scale_dims;

   video_info->shader_active               = !(menu_shdr_flags & SHDR_FLAG_DISABLED) ? true : false;
   video_info->media_shader_active         = menu_shader && menu_shader->passes && video_info->shader_active;
   video_info->hdr_mode                    = video_st->hdr_main.mode;
   video_info->hdr_menu_nits                = video_st->hdr_main.menu_nits;
   video_info->hdr_paper_white_nits         = video_st->hdr_main.paper_white_nits;
   video_info->hdr_expand_gamut             = settings->uints.video_hdr_expand_gamut;
   video_info->hdr_display_peak             = (float)video_driver_display_peak_in_use();
   video_info->hdr_max_nits                 = video_info->hdr_display_peak > 0.0f
      ? video_info->hdr_display_peak : settings->floats.video_hdr_max_nits;
   video_info->hdr_use_display_peak         = settings->bools.video_hdr_use_display_peak;
#if defined(HAVE_SDL2) || defined(HAVE_SDL3)
   retro_atomic_store_release_int(&video_sdl_display_server_mode,
         (int)settings->uints.video_sdl_display_server);
#endif
   video_info->menu_linear_filter           = settings->bools.menu_linear_filter;
   video_info->ctx_scaling                  = settings->bools.video_ctx_scaling;
   video_info->menu_ticker_speed            = settings->floats.menu_ticker_speed;
   video_info->widget_dir_assets            = settings->paths.directory_assets;
   video_info->widget_path_font             = settings->paths.path_font;
   video_info->dingux_ipu_keep_aspect       = settings->bools.video_dingux_ipu_keep_aspect;
   video_info->dingux_ipu_filter_type       = settings->uints.video_dingux_ipu_filter_type;
   video_info->dingux_rs90_softfilter_type  = settings->uints.video_dingux_rs90_softfilter_type;
   video_info->scale_integer                = settings->bools.video_scale_integer;
   video_info->video_smooth                 = settings->bools.video_smooth;
#ifdef WIIU
   video_info->video_wiiu_prefer_drc         = settings->bools.video_wiiu_prefer_drc;
#endif
   video_info->swapchain_bit_depth          = settings->uints.video_swapchain_bit_depth;
#ifdef GEKKO
   video_info->overscan_correction_top      = settings->uints.video_overscan_correction_top;
   video_info->overscan_correction_bottom   = settings->uints.video_overscan_correction_bottom;
   video_info->video_gamma                  = settings->uints.video_gamma;
   video_info->video_soft_filter            = settings->bools.video_soft_filter;
#endif

   video_info->libretro_running            = false;
   video_info->msg_bgcolor_enable          = settings->bools.video_msg_bgcolor_enable;

   video_info->fps_update_interval         = settings->uints.fps_update_interval;
   video_info->memory_update_interval      = settings->uints.memory_update_interval;

#ifdef HAVE_MENU
   video_info->menu_st_flags               = menu_st->flags;
   if (input_remote_pad_active())
      video_info->menu_st_flags &= ~MENU_ST_FLAG_ALIVE;
   /* Suppress hidden statistics before sampling and formatting them.
    * The video worker then has no statistics text to copy either. */
   if (     (video_info->menu_st_flags & MENU_ST_FLAG_ALIVE)
         && video_info->statistics_hide_in_menu)
      video_info->statistics_show = false;
   video_info->overlay_behind_menu         = settings->bools.input_overlay_behind_menu;
   video_info->libretro_running            = (runloop_st->current_core.flags & RETRO_CORE_FLAG_GAME_LOADED) ? true : false;
   if (menu_st->flags & MENU_ST_FLAG_ALIVE)
   {
      /* Menu theming: the only readers are the menu drivers' frame()
       * callbacks, which menu_driver_frame() invokes solely under this
       * same flag -- so with the menu closed these copies were seven
       * scattered settings cachelines loaded per frame for values
       * nothing would look at.  Zeroed below when the menu is closed
       * so the struct stays deterministic. */
      video_info->materialui_color_theme   = settings->uints.menu_materialui_color_theme;
      video_info->menu_shader_pipeline     = settings->uints.menu_xmb_shader_pipeline;
      video_info->xmb_color_theme          = settings->uints.menu_xmb_color_theme;
      video_info->timedate_enable          = settings->bools.menu_timedate_enable;
      video_info->battery_level_enable     = settings->bools.menu_battery_level_enable;
      video_info->xmb_shadows_enable       = settings->bools.menu_xmb_shadows_enable;
      video_info->xmb_alpha_factor         = settings->uints.menu_xmb_alpha_factor;
      video_info->xmb_ribbon_opacity       = MIN(settings->uints.menu_xmb_ribbon_opacity, 100) * 0.01f;
      video_info->menu_wallpaper_opacity   = settings->floats.menu_wallpaper_opacity;
      video_info->menu_framebuffer_opacity = settings->floats.menu_framebuffer_opacity;
      /* And what the menu drivers' frame() reads, for the same reason */
      video_info->menu.rgui_theme_preset                      = settings->paths.path_rgui_theme_preset;
      video_info->menu.dynamic_wallpapers_dir                 = settings->paths.directory_dynamic_wallpapers;
      video_info->menu.ozone_color_theme                      = settings->arrays.menu_ozone_color_theme;
      video_info->menu.msgbox                                 = NULL;
      if (     menu_st->driver_data
            && BIT64_GET(menu_st->driver_data->state,
               MENU_STATE_RENDER_MESSAGEBOX)
            && *MENU_STATE_TEXT(menu_st->driver_data))
         video_info->menu.msgbox = MENU_STATE_TEXT(menu_st->driver_data);
      video_info->menu.rgui_color_theme                       = settings->uints.menu_rgui_color_theme;
      video_info->menu.rgui_aspect_ratio                      = settings->uints.menu_rgui_aspect_ratio;
      video_info->menu.rgui_aspect_ratio_lock                 = settings->uints.menu_rgui_aspect_ratio_lock;
      video_info->menu.rgui_particle_effect                   = settings->uints.menu_rgui_particle_effect;
      video_info->menu.rgui_thumbnail_delay                   = settings->uints.menu_rgui_thumbnail_delay;
      video_info->menu.xmb_current_menu_icon                  = settings->uints.menu_xmb_current_menu_icon;
      video_info->menu.icon_thumbnails                        = settings->uints.menu_icon_thumbnails;
      video_info->menu.xmb_thumbnail_scale_factor             = settings->uints.menu_xmb_thumbnail_scale_factor;
      video_info->menu.xmb_vertical_fade_factor               = settings->uints.menu_xmb_vertical_fade_factor;
      video_info->menu.timedate_style                         = MENU_TIMEDATE_RESOLVE_STYLE(
            settings->uints.menu_timedate_mode,
            settings->uints.menu_timedate_style,
            settings->bools.menu_timedate_12hour,
            menu_st->timedate_zone_order);
      video_info->menu.timedate_date_separator                = settings->uints.menu_timedate_date_separator;
      video_info->menu.ticker_type                            = settings->uints.menu_ticker_type;
      video_info->menu.font_color_red                         = settings->uints.menu_font_color_red;
      video_info->menu.font_color_green                       = settings->uints.menu_font_color_green;
      video_info->menu.font_color_blue                        = settings->uints.menu_font_color_blue;
      video_info->menu.changed_setting_color                  = settings->uints.menu_changed_setting_color;
      video_info->menu.playlist_show_history_icons            = settings->uints.playlist_show_history_icons;
      video_info->menu.right_thumbnails                       = settings->uints.gfx_thumbnails;
      video_info->menu.left_thumbnails                        = settings->uints.menu_left_thumbnails;
      video_info->menu.ozone_header_icon                      = settings->uints.menu_ozone_header_icon;
      video_info->menu.ozone_header_separator                 = settings->uints.menu_ozone_header_separator;
      video_info->menu.input_turbo_button                     = settings->uints.input_turbo_button;
      video_info->menu.input_turbo_bind                       = settings->ints.input_turbo_bind;
      video_info->menu.startup_page                           = settings->uints.menu_startup_page;
#ifdef HAVE_XMB
      video_info->menu.xmb_title_margin                       = settings->ints.menu_xmb_title_margin;
      video_info->menu.xmb_title_margin_horizontal_offset     = settings->ints.menu_xmb_title_margin_horizontal_offset;
#endif
      video_info->menu.backdrop_blur                          = settings->bools.menu_backdrop_blur;
      video_info->menu.disable_search_button                  = settings->bools.menu_disable_search_button;
      video_info->menu.xmb_hide_submenu_background_icons       = !settings->bools.menu_xmb_submenu_background_icons;
      video_info->menu.xmb_hide_selection_glow                 = !settings->bools.menu_xmb_selection_glow;
      video_info->menu.flags = 0;
      if (settings->bools.menu_rgui_shadows)
         video_info->menu.flags |= VIDEO_MENU_FLAG_RGUI_SHADOWS;
      if (settings->bools.menu_rgui_extended_ascii)
         video_info->menu.flags |= VIDEO_MENU_FLAG_RGUI_EXTENDED_ASCII;
      if (settings->bools.menu_rgui_transparency)
         video_info->menu.flags |= VIDEO_MENU_FLAG_RGUI_TRANSPARENCY;
      if (settings->bools.menu_rgui_background_filler_thickness_enable)
         video_info->menu.flags |= VIDEO_MENU_FLAG_RGUI_BACKGROUND_FILLER_THICKNESS_ENABLE;
      if (settings->bools.menu_rgui_border_filler_thickness_enable)
         video_info->menu.flags |= VIDEO_MENU_FLAG_RGUI_BORDER_FILLER_THICKNESS_ENABLE;
      if (settings->bools.menu_rgui_border_filler_enable)
         video_info->menu.flags |= VIDEO_MENU_FLAG_RGUI_BORDER_FILLER_ENABLE;
      if (settings->bools.menu_rgui_particle_effect_screensaver)
         video_info->menu.flags |= VIDEO_MENU_FLAG_RGUI_PARTICLE_EFFECT_SCREENSAVER;
      if (settings->bools.network_on_demand_thumbnails)
         video_info->menu.flags |= VIDEO_MENU_FLAG_NETWORK_ON_DEMAND_THUMBNAILS;
      if (settings->bools.menu_mouse_enable)
         video_info->menu.flags |= VIDEO_MENU_FLAG_MOUSE_ENABLE;
      if (settings->bools.menu_pointer_enable)
         video_info->menu.flags |= VIDEO_MENU_FLAG_POINTER_ENABLE;
      if (settings->bools.menu_thumbnail_background_enable)
         video_info->menu.flags |= VIDEO_MENU_FLAG_THUMBNAIL_BACKGROUND_ENABLE;
      if (settings->bools.menu_core_enable)
         video_info->menu.flags |= VIDEO_MENU_FLAG_CORE_ENABLE;
      if (settings->bools.menu_xmb_show_title_header)
         video_info->menu.flags |= VIDEO_MENU_FLAG_XMB_SHOW_TITLE_HEADER;
      if (settings->bools.menu_xmb_vertical_thumbnails)
         video_info->menu.flags |= VIDEO_MENU_FLAG_XMB_VERTICAL_THUMBNAILS;
      if (settings->bools.menu_ticker_smooth)
         video_info->menu.flags |= VIDEO_MENU_FLAG_TICKER_SMOOTH;
      if (settings->bools.menu_xmb_title_icons)
         video_info->menu.flags |= VIDEO_MENU_FLAG_XMB_TITLE_ICONS;
      if (settings->bools.menu_xmb_entry_icons)
         video_info->menu.flags |= VIDEO_MENU_FLAG_XMB_ENTRY_ICONS;
      if (settings->bools.menu_xmb_switch_icons)
         video_info->menu.flags |= VIDEO_MENU_FLAG_XMB_SWITCH_ICONS;
      if (settings->bools.ozone_sort_after_truncate_playlist_name)
         video_info->menu.flags |= VIDEO_MENU_FLAG_OZONE_SORT_AFTER_TRUNCATE_PLAYLIST_NAME;
      if (settings->bools.ozone_scroll_content_metadata)
         video_info->menu.flags |= VIDEO_MENU_FLAG_OZONE_SCROLL_CONTENT_METADATA;
      if (settings->bools.menu_show_sublabels_current_selection_only)
         video_info->menu.flags |= VIDEO_MENU_FLAG_SHOW_SUBLABELS_CURRENT_SELECTION_ONLY;
      if (settings->bools.playlist_show_entry_idx)
         video_info->menu.flags |= VIDEO_MENU_FLAG_PLAYLIST_SHOW_ENTRY_IDX;
      if (settings->bools.kiosk_mode_enable)
         video_info->menu.flags |= VIDEO_MENU_FLAG_KIOSK_MODE_ENABLE;
      if (settings->bools.content_runtime_log)
         video_info->menu.flags |= VIDEO_MENU_FLAG_CONTENT_RUNTIME_LOG;
      if (settings->bools.content_runtime_log_aggregate)
         video_info->menu.flags |= VIDEO_MENU_FLAG_CONTENT_RUNTIME_LOG_AGGREGATE;
      if (string_is_equal(settings->paths.path_menu_xmb_font,
               FILE_PATH_UNKNOWN))
         video_info->menu.flags |= VIDEO_MENU_FLAG_XMB_FONT_IS_DEFAULT;
      if (settings->bools.menu_use_preferred_system_color_theme)
         video_info->menu.flags |= VIDEO_MENU_FLAG_USE_PREFERRED_SYSTEM_COLOR_THEME;
      if (settings->bools.savestate_thumbnail_enable)
         video_info->menu.flags |= VIDEO_MENU_FLAG_SAVESTATE_THUMBNAIL_ENABLE;
      if (settings->bools.menu_show_sublabels)
         video_info->menu.flags |= VIDEO_MENU_FLAG_SHOW_SUBLABELS;
      if (settings->bools.menu_xmb_plastic_effect_enable)
         video_info->menu.flags |= VIDEO_MENU_FLAG_XMB_PLASTIC_EFFECT_ENABLE;
      if (settings->bools.menu_xmb_ribbon_bloom_enable)
         video_info->menu.flags |= VIDEO_MENU_FLAG_XMB_RIBBON_BLOOM_ENABLE;
      if (settings->bools.menu_xmb_ribbon_particles_enable)
         video_info->menu.flags |= VIDEO_MENU_FLAG_XMB_RIBBON_PARTICLES_ENABLE;
   }
   else
#endif
   {
      video_info->materialui_color_theme   = 0;
      video_info->menu_shader_pipeline     = 0;
      video_info->xmb_color_theme          = 0;
      video_info->timedate_enable          = false;
      video_info->battery_level_enable     = false;
      memset(&video_info->menu, 0, sizeof(video_info->menu));
      video_info->xmb_shadows_enable       = false;
      video_info->xmb_alpha_factor         = 0.0f;
      video_info->xmb_ribbon_opacity       = 0.0f;
      video_info->menu_framebuffer_opacity = 0.0f;
      video_info->menu_wallpaper_opacity   = 0.0f;
   }
#ifndef HAVE_MENU
   video_info->menu_st_flags               = 0;
   video_info->overlay_behind_menu         = false;
#endif

   video_info->msg_queue_delay             = runloop_st->msg_queue_delay;
   video_info->runloop_is_paused           = (runloop_st->flags & RUNLOOP_FLAG_PAUSED) ? true : false;
   /* Not one of the core's own frames, or of sound alone: a driver told
    * so reads back every frame, and answers a screenshot from those */
   video_info->gpu_recording               = recording_state_get_ptr()->enable
      && video_st->record_gpu_size
      && !recording_is_native_gpu(recording_state_get_ptr()->driver);
   recording_gpu_frame_info(video_info, false);
   video_info->record_game_only            = video_info->gpu_recording
      && settings->bools.video_record_game_only;
   video_info->core_running                = !(runloop_st->flags & RUNLOOP_FLAG_PAUSED);
   video_info->menu_content_rate           = false;
#ifdef HAVE_MENU
   video_info->menu_content_rate           = runloop_menu_content_rate();
   /* At Menu Frame Rate 'Display Rate' a core running behind the menu
    * is on a clock of its own and the presents are the menu's, so the
    * display-pacing hold paces them as the menu's too. */
   if (     (menu_st->flags & MENU_ST_FLAG_ALIVE)
         && (   settings->bools.menu_pause_libretro
             || runloop_menu_display_rate()))
      video_info->core_running             = false;
#endif
   video_info->runloop_is_slowmotion       = (runloop_st->flags & RUNLOOP_FLAG_SLOWMOTION) ? true : false;
   video_info->fastforward_frameskip       = settings->bools.fastforward_frameskip;
   video_info->frame_time_target           = video_driver_frame_time_target(
         settings, video_info->fullscreen);

   video_info->input_driver_nonblock_state   = (input_flags & INP_FLAG_NONBLOCKING)      ? true : false;
   video_info->input_driver_grab_mouse_state = (input_flags & INP_FLAG_GRAB_MOUSE_STATE) ? true : false;
   video_info->input_poll_time               = input_driver_get_poll_time();
   video_info->disp_userdata                 = disp_get_ptr();
   video_info->widget_display_aspect         = video_driver_ui_display_aspect();
#ifdef HAVE_GFX_WIDGETS
   video_info->widget_volume_preview = false;
   video_info->widget_volume_placing = false;
   video_info->widget_playback_placing = false;
   video_info->widget_status_placing = false;
   video_info->widget_stats_placing = false;
   video_info->widget_tracker_preview = false;
#ifdef HAVE_CHEEVOS
   video_info->widget_tracker_position = settings->uints.widget_tracker_position < 6
         ? (uint8_t)settings->uints.widget_tracker_position : 5;
   video_info->widget_tracker_score_color = settings->uints.widget_tracker_score_color;
   video_info->widget_tracker_progress_color = settings->uints.widget_tracker_progress_color;
#endif
   video_info->widget_unlock_preview = 0;
   video_info->widget_shot_placing = false;
   video_info->widget_shot_position = settings->uints.widget_shot_position <= 3
         ? (uint8_t)settings->uints.widget_shot_position : 1;
   video_info->widget_shot_title_color = settings->uints.widget_shot_title_color & 0xffffff;
   video_info->widget_shot_name_color = settings->uints.widget_shot_name_color & 0xffffff;
   video_info->widget_load_placing = false;
   video_info->widget_notification_placing = false;
   video_info->widget_core_message_placing = false;
   if (video_info->widgets_active)
   {
      unsigned anchor = settings->uints.widget_core_message_position;
      unsigned stack_pos = settings->uints.widget_notification_position;
      unsigned load_pos = settings->uints.widget_load_position;
      unsigned status = settings->uints.widget_status_position;
      unsigned corner = settings->uints.widget_playback_position;
      video_info->widget_playback_position = (uint8_t)(corner == 1 || corner == 6 || corner == 8 ? corner : 3);
      video_info->widget_playback_color = settings->uints.widget_playback_color & 0xffffff;
      video_info->widget_status_position = (uint8_t)(status >= 1 && status <= 8 ? status : 3);
      video_info->widget_status_color = settings->uints.widget_status_color & 0xffffff;
      video_info->widget_load_position = (uint8_t)(load_pos >= 1 && load_pos <= 3 ? load_pos : 2);
      video_info->widget_notification_position = (uint8_t)(stack_pos >= 6 && stack_pos <= 8
            ? stack_pos : RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_LEFT);
      video_info->widget_load_title_color = settings->uints.widget_load_title_color & 0xffffff;
      video_info->widget_load_system_color = settings->uints.widget_load_system_color & 0xffffff;
      video_info->widget_notification_color = settings->uints.widget_notification_color & 0xffffff;
      video_info->widget_core_message_color = settings->uints.widget_core_message_color & 0xffffff;
      video_info->widget_core_message_position = (uint8_t)(anchor >= 1 && anchor <= 8
            ? anchor : RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_LEFT);
      video_info->widget_volume_position        = settings->uints.widget_volume_position
            <= RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT
            ? (uint8_t)settings->uints.widget_volume_position : 0;
      video_info->widget_volume_height         = (uint8_t)MAX(50u, MIN(settings->uints.widget_volume_height, 150u));
      video_info->widget_volume_rounding       = (uint8_t)MIN(settings->uints.widget_volume_rounding, 100u);
      video_info->widget_volume_color          = ((settings->uints.widget_volume_red & 255) << 16)
            | ((settings->uints.widget_volume_green & 255) << 8)
            | (settings->uints.widget_volume_blue & 255);
#ifdef HAVE_MENU
      if (menu_st->flags & MENU_ST_FLAG_ALIVE)
         video_info->widget_volume_preview =
               menu_volume_preview(video_info);
#endif
   }
#endif
#if defined(HAVE_GFX_WIDGETS) && defined(HAVE_THREADS)
   /* The worker lays the widgets out at this, with the dims and the
    * fullscreen state the main thread would have */
   video_info->widget_scale_factor           =
         (     video_info->widgets_active
            && retro_atomic_load_relaxed_int(&p_dispwidget->worker))
      ? gfx_widgets_scale_factor(video_info->disp_userdata, settings,
            gfx_widgets_layout_dims(
               video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_NOTIFICATIONS),
               video_info->widget_display_aspect),
            video_info->fullscreen)
      : 0.0f;
#endif

#ifdef HAVE_THREADS
   /* Keyed off the wrapper alone: this hands the menu and widget frame
    * callbacks the pointer they cast to the concrete driver type, and
    * video_st->data is a thread_video_t* for as long as the wrapper is
    * installed - including after SET_HW_RENDER has already turned the
    * session's threading mode false. */
   video_info->userdata                      = video_thread_get_ptr(video_st);
#else
   video_info->userdata                      = video_st->data;
#endif

}

void video_driver_build_info(video_frame_info_t *video_info)
{
   video_driver_build_info_base(video_info);
   video_info->frame_repeat = video_driver_st.frame_repeat;
#ifdef HAVE_THREADS
   if (video_thread_is_video_thread())
      video_info->views_settings = video_driver_views_redraw(&video_driver_st)->settings;
   else
#endif
      video_driver_views_params(config_get_ptr(), &video_info->views_settings);
   video_driver_headset_screens(&video_driver_st, config_get_ptr(),
         video_info->headset_screens);
}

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
const gfx_ctx_driver_t *video_context_driver_init_first(void *data,
      const char *ident, enum gfx_ctx_api api, unsigned major,
      unsigned minor, bool hw_render_ctx, void **ctx_data)
{
   unsigned j;
   int i = -1;
   uint32_t runloop_flags         = runloop_get_flags();
   settings_t *settings           = config_get_ptr();
   video_driver_state_t *video_st = &video_driver_st;

   for (j = 0; gfx_ctx_gl_drivers[j]; j++)
   {
      if (string_is_equal_noncase(ident, gfx_ctx_gl_drivers[j]->ident))
      {
         i = j;
         break;
      }
   }

   if (i >= 0)
   {
      const gfx_ctx_driver_t *ctx = video_context_driver_init(
            (runloop_flags & RUNLOOP_FLAG_CORE_SET_SHARED_CONTEXT) ? true : false,
            settings,
            data,
            gfx_ctx_gl_drivers[i], ident,
            api, major, minor, hw_render_ctx, ctx_data);
      if (ctx)
      {
         video_st->context_data = *ctx_data;
         return ctx;
      }
   }

   for (i = 0; gfx_ctx_gl_drivers[i]; i++)
   {
      const gfx_ctx_driver_t *ctx =
         video_context_driver_init(
               (runloop_flags & RUNLOOP_FLAG_CORE_SET_SHARED_CONTEXT) ? true : false,
               settings,
               data,
               gfx_ctx_gl_drivers[i], ident,
               api, major, minor, hw_render_ctx, ctx_data);

      if (ctx)
      {
         video_st->context_data = *ctx_data;
         return ctx;
      }
   }

   return NULL;
}

void video_context_driver_free(void)
{
   video_driver_state_t *video_st  = &video_driver_st;
   video_context_driver_destroy(&video_st->current_video_context);
   video_st->context_data    = NULL;
}

/* Asks the context itself. MUST be called on the thread that owns it -
 * the video thread when the threaded wrapper is active, the main
 * thread otherwise - because a context answers by reading its own
 * state, a Vulkan swapchain handle among it. Callers that are not sure
 * which thread they are on want video_context_driver_presentable(). */
bool video_context_driver_presentable_direct(void)
{
   video_driver_state_t *video_st  = &video_driver_st;
   const gfx_ctx_driver_t *ctx     = &video_st->current_video_context;
   if (ctx && ctx->presentable)
      return ctx->presentable((void*)video_st->context_data);
   return true;
}

bool video_context_driver_present_immediate_direct(void)
{
   video_driver_state_t *video_st  = &video_driver_st;
   const gfx_ctx_driver_t *ctx     = &video_st->current_video_context;
   return ctx->present_immediate
      && ctx->present_immediate((void*)video_st->context_data);
}

/* The threaded wrapper's single-context ring: the driver's one context
 * is made current on the calling thread - the core's thread off the
 * window surface (true), the video thread with it (false) - and given
 * up with release. Through the context driver gl2 registered, from
 * either thread; the ring serialises the two with its token. */
void video_context_driver_bind_hw_render(bool enable)
{
   video_driver_state_t *video_st  = &video_driver_st;
   const gfx_ctx_driver_t *ctx     = &video_st->current_video_context;
   if (ctx && ctx->bind_hw_render && video_st->context_data)
      ctx->bind_hw_render((void*)video_st->context_data, enable);
}

void video_context_driver_release_current(void)
{
   video_driver_state_t *video_st  = &video_driver_st;
   const gfx_ctx_driver_t *ctx     = &video_st->current_video_context;
   if (ctx && ctx->release_current && video_st->context_data)
      ctx->release_current((void*)video_st->context_data);
}

/* False only while the context has told us it has nothing to present
 * to - a minimised or zero-sized window, a suspended surface, a
 * swapchain that could not be created. Drivers that do not implement
 * the hook are always presentable, which is how it was before.
 *
 * With threaded video the context belongs to the video thread, which
 * polls it after each frame beside alive and focus and publishes the
 * answer in an atomic word; that published value is what the runloop
 * gets, and while it says false the video thread is asked to poll again
 * without waiting for a frame. Asking the context from the runloop
 * thread would read its state while the video thread rebuilds it.
 *
 * "Busy" is not "nothing to present to": a presenter whose next target
 * the GPU has not finished with is a window that is there. The runloop
 * sleeps a whole content frame on false, so a context that said false
 * for that turned every GPU-bound frame into two. */
bool video_context_driver_presentable(void)
{
#ifdef HAVE_THREADS
   if (video_driver_thread_wrapper_active())
      return video_thread_presentable();
#endif
   return video_context_driver_presentable_direct();
}

bool video_context_driver_get_metrics(gfx_ctx_metrics_t *metrics)
{
   video_driver_state_t *video_st  = &video_driver_st;
   const gfx_ctx_driver_t *ctx     = &video_st->current_video_context;
   void *ctx_data                  = (void*)video_st->context_data;
   if (video_display_server_get_metrics(metrics->type, metrics->value))
      return true;
   if (ctx->get_metrics)
      return ctx->get_metrics(ctx_data, metrics->type, metrics->value);
   return false;
}

bool video_context_driver_get_refresh_rate(float *refresh_rate)
{
   video_driver_state_t *video_st  = &video_driver_st;
   const gfx_ctx_driver_t *ctx     = &video_st->current_video_context;
   void *ctx_data                  = (void*)video_st->context_data;
   if (!ctx->get_refresh_rate || !refresh_rate)
      return false;
   if (!ctx_data)
      return false;

   if (retro_atomic_load_acquire_int(&video_st->crt_switching_active))
   {
      float refresh_holder = 0;
      if (refresh_rate)
         refresh_holder    = ctx->get_refresh_rate(ctx_data);

      /* Fix for incorrect interlacing detection --
       * HARD SET VSYNC TO REQUIRED REFRESH FOR CRT*/
      if (refresh_holder != video_st->core_hz)
         *refresh_rate          = video_st->core_hz;
   }
   else
   {
      if (refresh_rate)
         *refresh_rate = ctx->get_refresh_rate(ctx_data);
   }

   return true;
}

bool video_context_driver_is(const char *ident)
{
   video_driver_state_t *video_st = &video_driver_st;
   return   ident
         && video_st->current_video_context.ident
         && string_is_equal(video_st->current_video_context.ident, ident);
}

#ifdef HAVE_OPENXR
bool video_context_driver_headset_inline(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   const gfx_ctx_driver_t *ctx    = &video_st->current_video_context;
   return ctx->get_flags
      && BIT32_GET(ctx->get_flags((void*)video_st->context_data),
            GFX_CTX_FLAGS_HEADSET_INLINE);
}

bool video_driver_has_headset_path(const char *ident)
{
#if defined(ANDROID) && defined(HAVE_OPENGLES3)
   /* The Quest's GLES headset context shows gl2's frames. */
   if (string_is_equal(ident, "gl"))
      return true;
#endif
#ifdef HAVE_VULKAN
   if (string_is_equal(ident, "vulkan"))
      return true;
#endif
#ifdef HAVE_OPENXR_GL
   /* The desktop GL drivers, through a context in the window's share
    * group where the context driver makes one. */
#ifdef HAVE_GLCORE_DRIVER
   if (string_is_equal(ident, "glcore"))
      return true;
#endif
#ifdef HAVE_OPENGL
   if (string_is_equal(ident, "gl"))
      return true;
#endif
#endif
   return false;
}
#endif

#ifdef HAVE_THREADS
/* EGL bindings are per-thread. Under threaded video the context is made
 * current on the video thread, so an eglMakeCurrent() issued from the
 * frontend's releases that thread's (empty) binding and leaves the
 * surface current on the worker - and a later create_surface() would
 * bind the same context a second time, on a second thread. Both entry
 * points therefore run where the context lives. */
static uintptr_t video_context_surface_create_cb(void *data)
{
   video_driver_state_t *video_st = &video_driver_st;

   if (!video_st->current_video_context.create_surface)
      return 0;

   return video_st->current_video_context.create_surface(data) ? 1 : 0;
}

static uintptr_t video_context_surface_destroy_cb(void *data)
{
   video_driver_state_t *video_st = &video_driver_st;

   if (video_st->current_video_context.destroy_surface)
      video_st->current_video_context.destroy_surface(data);

   return 0;
}
#endif

bool video_context_surface_can_create(void)
{
   return video_driver_st.current_video_context.create_surface != NULL;
}

bool video_context_surface_create(void)
{
   video_driver_state_t *video_st = &video_driver_st;
#ifdef HAVE_THREADS
   /* The callback null-checks the hook and reports failure, and the
    * dispatch reports failure when the worker is gone. It goes to the
    * video thread, or straight through when the wrapper is inactive or
    * this already is the video thread. */
   return video_thread_texture_handle(video_st->context_data,
         video_context_surface_create_cb) != 0;
#else
   if (!video_st->current_video_context.create_surface)
      return false;
   return video_st->current_video_context.create_surface(
         video_st->context_data);
#endif
}

void video_context_surface_destroy(void)
{
   video_driver_state_t *video_st = &video_driver_st;

   if (!video_st->current_video_context.destroy_surface)
      return;

#ifdef HAVE_THREADS
   /* The video worker may still be recording a frame that references the
    * surface. Drain it before the context driver frees the surface. */
   video_thread_wait_idle();

   /* Dispatches to the video thread, or calls straight through when the
    * wrapper is inactive or this already is the video thread. */
   video_thread_texture_handle(video_st->context_data,
         video_context_surface_destroy_cb);
#else
   video_st->current_video_context.destroy_surface(video_st->context_data);
#endif
}

const char *video_driver_get_configured_ident(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   return video_st->cached_driver_id[0] ? video_st->cached_driver_id : NULL;
}

bool video_context_driver_get_ident(gfx_ctx_ident_t *ident)
{
   video_driver_state_t *video_st  = &video_driver_st;
   const gfx_ctx_driver_t *ctx     = &video_st->current_video_context;
   if (!ident)
      return false;
   ident->ident = ctx->ident;
   return true;
}

bool video_context_driver_get_flags(gfx_ctx_flags_t *flags)
{
   video_driver_state_t *video_st  = &video_driver_st;
   bool have_flags                 = false;

   /* Check the context driver (GL/Vulkan path). */
   {
      const gfx_ctx_driver_t *ctx = &video_st->current_video_context;
      void *ctx_data              = (void*)video_st->context_data;
      if (ctx->get_flags)
      {
         if ((uint32_t)retro_atomic_load_relaxed_int(&video_st->flags) & VIDEO_FLAG_DEFERRED_VIDEO_CTX_DRIVER_SET_FLAGS)
         {
            flags->flags     = video_st->deferred_flag_data.flags;
            video_driver_modify_disp_flags(0, VIDEO_FLAG_DEFERRED_VIDEO_CTX_DRIVER_SET_FLAGS);
         }
         else
            flags->flags     = ctx->get_flags(ctx_data);
         have_flags = true;
      }
   }

   /* Merge in flags from the video driver's poke interface.
    * D3D and Metal drivers provide all flags here (no context
    * driver).  GL drivers provide supplementary flags (hard
    * sync, BFI, etc.) alongside the context driver's flags
    * (shader types, adaptive vsync). */
   {
      const video_poke_interface_t *poke = video_st->poke;
      if (poke && poke->get_flags)
      {
         flags->flags |= poke->get_flags(video_st->data);
         have_flags    = true;
      }
   }

   return have_flags;
}

/**
 * video_driver_test_all_flags:
 * @testflag          : flag to test
 *
 * Poll both the video and context driver's flags and test
 * whether @testflag is set or not.
 **/
/* Can the named video driver present a 10-bit source surface?
 *
 * This exists because the flag-based test cannot answer the question
 * before drivers_init(): SET_PIXEL_FORMAT is issued from retro_load_game,
 * i.e. during CMD_EVENT_CORE_INIT, which on a cold start (RetroArch
 * launched straight into content) runs *before* any video driver or
 * context driver exists. video_context_driver_get_flags() then reports
 * nothing at all and every 10-bit request is refused, on all drivers,
 * purely because of when the core happens to ask. Loading the same
 * content from a running menu works, which made this look driver- or
 * core-specific when it is neither.
 *
 * The list mirrors the drivers that set GFX_CTX_FLAGS_SCREEN_10BPC_SOURCE
 * from a live instance; it is only consulted when no instance exists. */
static bool video_driver_ident_supports_10bit_source(const char *ident)
{
   if (string_is_empty(ident))
      return false;
   if (     string_is_equal(ident, "vulkan")
         || string_is_equal(ident, "d3d11")
         || string_is_equal(ident, "d3d12")
         || string_is_equal(ident, "glcore"))
      return true;
#if !defined(HAVE_OPENGLES) && !defined(HAVE_PSGL)
   /* gl2's 10-bit path is desktop-only (RGB10_A2 + packed 2-10-10-10
    * upload are not in GLES2), so the ident only counts in builds
    * where that path exists. */
   if (string_is_equal(ident, "gl"))
      return true;
#endif
   /* gl1 is unconditional: its PQ handling degrades through a pure-CPU
    * tonemap that has no GL requirements at all, so acceptance is safe
    * even on the GL 1.1 software rasterizers that driver exists for. */
   if (string_is_equal(ident, "gl1"))
      return true;
   return false;
}

/* Whether a 10-bit source surface can be presented, judged by the
 * *configured* driver alone - live instance state is deliberately never
 * consulted.
 *
 * SET_PIXEL_FORMAT always precedes the (re)creation of the video driver
 * for the session being started: on a cold start no instance exists,
 * and on an in-process core switch the instance that exists belongs to
 * the outgoing session and is mid-teardown - its flags describe the
 * wrong session at best and a freed instance at worst (the reported
 * failure: a stale poke->get_flags answering after video_driver_free).
 * The question being asked is about the *next* session, and the only
 * stable answer to that is the configured driver ident.
 *
 * This is deliberately optimistic where the capability is conditional:
 * glcore can only present 10-bit on a context with an scRGB backbuffer,
 * unknowable until that context exists. The two errors are not
 * symmetric - accepting and discovering otherwise is recoverable (the
 * driver tonemaps PQ for its actual output), refusing is final because
 * the core has committed to an SDR format before anything better is
 * known. */
bool video_driver_supports_10bit_source(void)
{
   settings_t *settings = config_get_ptr();
   return settings && video_driver_ident_supports_10bit_source(
         settings->arrays.video_driver);
}

/* Whether the driver settings name takes an FP16 scRGB source in HDR
 * @mode */
static bool video_driver_fp16_source_in(unsigned mode)
{
#if defined(HAVE_D3D11) || defined(HAVE_D3D12) || defined(HAVE_VULKAN) || defined(HAVE_GLCORE_DRIVER)
   settings_t *settings = config_get_ptr();
   const char *ident = settings ? settings->arrays.video_driver : NULL;
   if (     !settings
         || mode != 2
         || video_driver_hdr_display() == VIDEO_HDR_DISPLAY_SDR)
      return false;
   if (
#ifdef HAVE_D3D11
         !string_is_equal(ident, "d3d11") &&
#endif
#ifdef HAVE_D3D12
         !string_is_equal(ident, "d3d12") &&
#endif
#ifdef HAVE_VULKAN
         !string_is_equal(ident, "vulkan") &&
#endif
#ifdef HAVE_GLCORE_DRIVER
         !string_is_equal(ident, "glcore") &&
#endif
         true)
      return false;
   /* Before init this is an optimistic format negotiation, as for HDR10. */
   return !video_driver_get_ptr()
      || retro_atomic_load_acquire_int(&video_hdr_output_mode) == 2;
#else
   (void)mode;
   return false;
#endif
}

/* A core's pixel format is for the session it starts: the mode asked,
 * not one the outgoing content's frames hold */
bool video_driver_supports_fp16_source(void)
{
   video_hdr_values_t wanted;
   if (!config_get_ptr())
      return false;
   video_driver_hdr_main_wanted(&wanted);
   if (!video_driver_fp16_source_in(wanted.mode))
      return false;
#ifdef VIDEO_HAVE_DXGI_ANY_HDR
   /* No driver has looked at the display yet - content started with
    * RetroArch - and the drivers refuse this source on SDR. The core has
    * a format to fall back to now, and none once it was accepted. */
   if (     video_driver_hdr_display() == VIDEO_HDR_DISPLAY_UNKNOWN
         && dxgi_any_display_hdr() == VIDEO_HDR_DISPLAY_SDR)
   {
      RARCH_LOG("[Video] No display is in HDR mode, scRGB source refused.\n");
      return false;
   }
#endif
   return true;
}

bool video_driver_test_all_flags(enum display_flags testflag)
{
   gfx_ctx_flags_t flags;
   flags.flags = 0;

   if (video_context_driver_get_flags(&flags))
      if (BIT32_GET(flags.flags, testflag))
         return true;

   return false;
}

bool video_context_driver_set_flags(gfx_ctx_flags_t *flags)
{
   video_driver_state_t *video_st = &video_driver_st;
   const gfx_ctx_driver_t *ctx    = &video_st->current_video_context;
   void *ctx_data                 = (void*)video_st->context_data;
   if (!flags)
      return false;

   /* Flags set during a staged content load are for the context the
    * load is about to build, not the one it is about to free. */
   if (!ctx->set_flags || runloop_is_content_switching())
   {
      video_st->deferred_flag_data.flags  = flags->flags;
      video_driver_modify_disp_flags(VIDEO_FLAG_DEFERRED_VIDEO_CTX_DRIVER_SET_FLAGS, 0);
      return false;
   }

   ctx->set_flags(ctx_data, flags->flags);
   return true;
}

enum gfx_ctx_api video_context_driver_get_api(void)
{
   video_driver_state_t *video_st   = &video_driver_st;
   const gfx_ctx_driver_t *ctx      = &video_st->current_video_context;
   void *ctx_data                   = (void*)video_st->context_data;
   enum gfx_ctx_api         ctx_api = ctx_data
      ? ctx->get_api(ctx_data)
      : GFX_CTX_NONE;
   if (ctx_api == GFX_CTX_NONE)
   {
      /* The driver behind the threaded wrapper, not the wrapper */
      const char *video_ident  = video_driver_get_ident();
      if (!video_ident)
         return GFX_CTX_NONE;
      if (string_starts_with_size(video_ident, "d3d", STRLEN_CONST("d3d")))
      {
         if (     !strcmp(video_ident, "d3d9_hlsl")
               || !strcmp(video_ident, "d3d9_cg"))
            return GFX_CTX_DIRECT3D9_API;
         else if (!strcmp(video_ident, "d3d10"))
            return GFX_CTX_DIRECT3D10_API;
         else if (!strcmp(video_ident, "d3d11"))
            return GFX_CTX_DIRECT3D11_API;
         else if (!strcmp(video_ident, "d3d12"))
            return GFX_CTX_DIRECT3D12_API;
      }
      if (string_starts_with_size(video_ident, "gl", STRLEN_CONST("gl")))
      {
         if (!strcmp(video_ident, "gl"))
            return GFX_CTX_OPENGL_API;
         else if (!strcmp(video_ident, "gl1"))
            return GFX_CTX_OPENGL_API;
         else if (!strcmp(video_ident, "glcore"))
            return GFX_CTX_OPENGL_API;
      }
      else if (!strcmp(video_ident, "vulkan"))
         return GFX_CTX_VULKAN_API;
      else if (!strcmp(video_ident, "metal"))
         return GFX_CTX_METAL_API;
      else if (!strcmp(video_ident, "rsx"))
         return GFX_CTX_RSX_API;
      return GFX_CTX_NONE;
   }
   return ctx_api;
}

bool video_driver_fullscreen_is_exclusive(void)
{
   settings_t *settings           = config_get_ptr();
   video_driver_state_t *video_st = &video_driver_st;

   return !settings->bools.video_windowed_fullscreen
      && video_st->display_type != RARCH_DISPLAY_WAYLAND;
}

#if !(defined(RARCH_CONSOLE) || defined(RARCH_MOBILE))
bool video_driver_has_windowed(void)
{
   video_driver_state_t *video_st   = &video_driver_st;
   const video_driver_t *vid        = video_st->current_video;
   if (video_st->data && vid->has_windowed)
      return vid->has_windowed(video_st->data);
   return false;
}
#endif

void video_shader_driver_set_parameter(struct video_shader *live_shader,
      unsigned index, float value)
{
   if (!live_shader || index >= live_shader->num_parameters)
      return;
   /* One atomic store: under the threaded wrapper the video thread
    * reads it for its next frame, and nothing waits */
   video_shader_param_set(&live_shader->parameters[index], value);
}

bool video_shader_driver_get_current_shader(video_shader_ctx_t *shader)
{
   video_driver_state_t *video_st     = &video_driver_st;
   void *vid_data                     = video_st->data;
   const video_poke_interface_t *poke = video_st->poke;

   shader->data = NULL;
   if (!poke || !vid_data || !poke->get_current_shader)
      return false;
   shader->data = poke->get_current_shader(vid_data);
   return true;
}

float video_driver_get_window_refresh_rate(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   if (!video_st->window_refresh_known)
   {
      void *data;
      float rate                      = 0.0f;
      const video_display_server_t *s = video_display_server_modes(&data);
      if (video_st->window_refresh_hint > 0.0f)
         rate = video_st->window_refresh_hint;
      else if (s && s->get_window_refresh_rate)
         rate = s->get_window_refresh_rate(data);
      if (!(rate > 0.0f))
         rate = video_driver_get_refresh_rate();
      /* Anything outside what a display runs at is a reading gone
       * wrong, not a rate to pace by */
      if (!(rate >= 10.0f && rate <= 1000.0f))
         rate = 0.0f;
      video_st->window_refresh_rate  = rate;
      video_st->window_refresh_known = true;
   }
   return video_st->window_refresh_rate;
}

void video_driver_window_output_changed(void)
{
   retro_atomic_store_release_int(&video_media_refresh_output_changed, 1);
   video_driver_st.window_refresh_known = false;
}

void video_driver_set_window_refresh_rate(float hz)
{
   video_driver_st.window_refresh_hint  = hz;
   video_driver_st.window_refresh_known = false;
}

float video_driver_get_core_hz(void)
{
   return video_driver_st.core_hz;
}

float video_driver_get_refresh_rate(void)
{
   float rate;
   video_driver_state_t *video_st     = &video_driver_st;
   const video_poke_interface_t *poke = video_st->poke;
   rate = video_display_server_get_refresh_rate();
   if (rate != 0.0f)
      return rate;
   if (poke && poke->get_refresh_rate)
      return poke->get_refresh_rate(video_st->data);

   return 0.0f;
}


/* The largest window at 'aspect' (0: any shape) inside an area, kept
 * 'margin' in from each edge; the margin gives way where it would
 * leave less than a quarter of an axis */
static unsigned video_driver_window_fit_dims(unsigned area,
      unsigned margin, float aspect)
{
   unsigned w  = VIDEO_SCALE_W(area);
   unsigned h  = VIDEO_SCALE_H(area);
   unsigned mw = MIN(margin, w * 3 / 8);
   unsigned mh = MIN(margin, h * 3 / 8);

   w          -= mw * 2;
   h          -= mh * 2;
   if (aspect <= 0.0f || !w || !h)
      return VIDEO_SCALE_PACK(w, h);
   if ((float)w / (float)h > aspect)
      return VIDEO_SCALE_PACK(MAX((unsigned)(h * aspect + 0.5f), 1), h);
   return VIDEO_SCALE_PACK(w, MAX((unsigned)(w / aspect + 0.5f), 1));
}

/* The window Fit Window to Display asks for: the display in the
 * compositor's units where it scales, else its pixels */
static void video_driver_window_fit_size(settings_t *settings,
      unsigned *out_width, unsigned *out_height)
{
   unsigned idx    = settings->uints.video_window_fit_aspect_ratio_idx;
   float aspect    = 0.0f;
   unsigned dims   = video_display_server_metric_pair(
         DISPLAY_METRIC_LOGICAL_WIDTH, DISPLAY_METRIC_LOGICAL_HEIGHT);

   if (     !dims
         && (  !video_display_server_get_video_output_size(&dims, NULL, 0)
            || !VIDEO_SCALE_W(dims)
            || !VIDEO_SCALE_H(dims)))
      dims = VIDEO_SCALE_PACK(
            settings->uints.video_fullscreen_x,
            settings->uints.video_fullscreen_y);
   if (!VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims))
      dims = VIDEO_SCALE_PACK(
            DEFAULT_WINDOW_AUTO_WIDTH_MAX,
            DEFAULT_WINDOW_AUTO_HEIGHT_MAX);

   switch (idx)
   {
      case ASPECT_RATIO_FULL:
         break;
      case ASPECT_RATIO_CUSTOM:
         {
            unsigned vp = VIDEO_ACTIVE_CUSTOM_VIEWPORT(settings)->dims;
            aspect      = (VIDEO_SCALE_W(vp) && VIDEO_SCALE_H(vp))
               ? (float)VIDEO_SCALE_W(vp) / VIDEO_SCALE_H(vp)
               : aspectratio_lut[ASPECT_RATIO_CORE].value;
         }
         break;
      default:
         if (idx < ASPECT_RATIO_END)
            aspect = aspectratio_lut[idx].value;
         break;
   }

   dims        = video_driver_window_fit_dims(dims,
         settings->uints.video_window_fit_margin, aspect);
   *out_width  = VIDEO_SCALE_W(dims);
   *out_height = VIDEO_SCALE_H(dims);
}

/* The size the video driver asks its window for: the configured
 * fullscreen size, or for a window the fitted, saved or custom size, else the
 * core's geometry times the window scale, kept within the largest
 * window allowed. Used when the driver starts and when a fullscreen
 * toggle changes the window it already has. */
static void video_driver_window_size(settings_t *settings,
      video_driver_state_t *video_st, bool fullscreen,
      unsigned *out_width, unsigned *out_height)
{
   struct retro_game_geometry *geom = &video_st->av_info.geometry;
   unsigned int rotation            = retroarch_get_rotation();
   unsigned width                   = 0;
   unsigned height                  = 0;

   if (fullscreen)
   {
      width  = settings->uints.video_fullscreen_x;
      height = settings->uints.video_fullscreen_y;
   }
   else
   {
#ifdef __WINRT__
      if (is_running_on_xbox())
      {
         unsigned display_dims = uwp_get_dims();
         width                 = VIDEO_SCALE_W(display_dims);
         height                = VIDEO_SCALE_H(display_dims);
      }
      else
#endif
      {
#if (defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)) ||  \
    (defined(HAVE_COCOA) && !defined(HAVE_COCOATOUCH)) ||     \
    defined(HAVE_SDL3) && !defined(WEBOS)
         bool window_custom_size_enable = settings->bools.video_window_save_positions;
#else
         bool window_custom_size_enable = settings->bools.video_window_custom_size_enable;
#endif
         if (settings->bools.video_window_fit_display)
            video_driver_window_fit_size(settings, &width, &height);
         /* TODO/FIXME: remove when the new window resizing core is hooked */
         else if (  window_custom_size_enable
            && VIDEO_SCALE_W(settings->uints.window_position_dims)
            && VIDEO_SCALE_H(settings->uints.window_position_dims))
         {
            width  = VIDEO_SCALE_W(settings->uints.window_position_dims);
            height = VIDEO_SCALE_H(settings->uints.window_position_dims);
         }
         else
         {
            unsigned video_scale    = settings->uints.video_scale;
            /* Determine maximum allowed window dimensions
             * NOTE: We cannot read the actual display
             * metrics here, because the context driver
             * has not yet been initialised... */
             /* > Try explicitly configured values */
            unsigned max_win_dims   = settings->uints.window_auto_dims_max;

            /* > Handle invalid settings */
            if (!VIDEO_SCALE_W(max_win_dims) || !VIDEO_SCALE_H(max_win_dims))
            {
               /* > Try configured fullscreen width/height */
               max_win_dims = VIDEO_SCALE_PACK(
                     settings->uints.video_fullscreen_x,
                     settings->uints.video_fullscreen_y);

               if (!VIDEO_SCALE_W(max_win_dims) || !VIDEO_SCALE_H(max_win_dims))
               {
                  /* Maximum window width/size *must* be non-zero;
                   * try querying the display server for the actual
                   * monitor resolution before falling back to the
                   * compiled-in default */
                  if (  !video_display_server_get_video_output_size(
                           &max_win_dims, NULL, 0)
                     || !VIDEO_SCALE_W(max_win_dims)
                     || !VIDEO_SCALE_H(max_win_dims))
                     max_win_dims = VIDEO_SCALE_PACK(
                           DEFAULT_WINDOW_AUTO_WIDTH_MAX,
                           DEFAULT_WINDOW_AUTO_HEIGHT_MAX);
               }
            }

            /* Where the compositor scales, windows are sized in its
             * units, not the display's pixels */
            {
               unsigned logical = video_display_server_metric_pair(
                     DISPLAY_METRIC_LOGICAL_WIDTH,
                     DISPLAY_METRIC_LOGICAL_HEIGHT);
               if (logical)
                  max_win_dims = VIDEO_SCALE_PACK(
                        MIN(VIDEO_SCALE_W(max_win_dims), VIDEO_SCALE_W(logical)),
                        MIN(VIDEO_SCALE_H(max_win_dims), VIDEO_SCALE_H(logical)));
            }

            /* rotated games send unrotated width/height and
             * require special handling here because of it */
            if (rotation % 2)
            {
                /* Determine nominal window size based on
                 * core geometry */
                if (settings->bools.video_force_aspect)
                {
                   /* Do rounding here to simplify integer
                    * scale correctness. */
                   unsigned base_width = roundf(geom->base_width *
                      VIDEO_DRIVER_ASPECT_RATIO(video_st));
                   width = base_width * video_scale;
                }
                else
                   width = geom->base_height * video_scale;

                height = geom->base_width * video_scale;
            }
            else
            {
                /* Determine nominal window size based on
                 * core geometry */
                if (settings->bools.video_force_aspect)
                {
                   /* Do rounding here to simplify integer
                    * scale correctness. */
                   unsigned base_width = roundf(geom->base_height *
                      VIDEO_DRIVER_ASPECT_RATIO(video_st));
                   width = base_width * video_scale;
                }
                else
                   width = geom->base_width * video_scale;

                height = geom->base_height * video_scale;
            }

            /* Cap window size to maximum allowed values */
            if (     (width  > VIDEO_SCALE_W(max_win_dims))
                  || (height > VIDEO_SCALE_H(max_win_dims)))
            {
               unsigned geom_width  = (width  > 0) ? width  : 1;
               unsigned geom_height = (height > 0) ? height : 1;
               float geom_aspect    = (float)geom_width / (float)geom_height;
               float max_win_aspect = (float)VIDEO_SCALE_W(max_win_dims)
                                    / (float)VIDEO_SCALE_H(max_win_dims);

               if (geom_aspect > max_win_aspect)
               {
                  width     = VIDEO_SCALE_W(max_win_dims);
                  height    = geom_height * width / geom_width;
                  /* Account for any possible rounding errors... */
                  if (height < 1)
                     height = 1;
                  else if (height > VIDEO_SCALE_H(max_win_dims))
                     height = VIDEO_SCALE_H(max_win_dims);
               }
               else
               {
                  height    = VIDEO_SCALE_H(max_win_dims);
                  width     = geom_width * height / geom_height;
                  /* Account for any possible rounding errors... */
                  if (width < 1)
                     width  = 1;
                  else if (width > VIDEO_SCALE_W(max_win_dims))
                     width  = VIDEO_SCALE_W(max_win_dims);
               }
            }
         }
      }
   }

   *out_width  = width;
   *out_height = height;
}

unsigned video_driver_window_dims(bool fullscreen)
{
   unsigned width  = 0;
   unsigned height = 0;
   video_driver_window_size(config_get_ptr(), &video_driver_st,
         fullscreen, &width, &height);
   return VIDEO_SCALE_PACK(width, height);
}

#ifdef HAVE_OPENXR
void video_driver_vr_driver_changed(void)
{
   if (vr_saved_valid)
   {
      video_vr_content_info_t i = vr_saved_info;
      i.reference_space = vr_asked_space;
      if (video_driver_set_vr_content_info(&i))
         video_driver_vr_resume();
   }
   /* A core sampled through its pose calls alone has an origin too. */
   else if (runloop_state_get_ptr()->core_vr_content)
      video_driver_vr_resume();
}
#endif

#if defined(ANDROID) && defined(HAVE_VULKAN) && defined(HAVE_OPENGL)
/* Android: when the Vulkan driver will not start, switch to OpenGL ES
 * in the same launch rather than exit.  A fresh install picks Vulkan
 * from what the device declares, and a declared driver can still fail
 * here; without this the app would close on every start, and a config
 * that names Vulkan would keep it closing until the app's data is
 * cleared.  Not for a core that renders with Vulkan itself: OpenGL ES
 * cannot stand in for it.  The choice is saved at once, so the next
 * start does not try Vulkan again. */
static bool video_driver_android_gl_fallback(
      video_driver_state_t *video_st, settings_t *settings)
{
   if (     video_st->current_video != &video_vulkan
         || video_driver_is_hw_context())
      return false;

   RARCH_WARN("[Video] Vulkan driver failed to start, "
         "falling back to \"gl\".\n");
   configuration_set_string(settings, settings->arrays.video_driver, "gl");
   video_st->current_video = &video_gl2;
   video_driver_views_publish_caps(0);
   /* As before the first attempt: whatever the Vulkan context said
    * about the window, or its swapchain about HDR, does not carry
    * over. */
   input_driver_video_init_begin();
   video_driver_set_hdr_main_serves(0);
   video_driver_hdr_outcomes_clear();
   retro_atomic_store_release_int(&video_st->hdr_main_read, 0);
   return true;
}
#endif

/* The drivers refuse an FP16 scRGB source where the output did not come up
 * in scRGB: the display is not in HDR mode, or no longer. A hardware core
 * draws into an image of its own and hands that over, so the driver can
 * come up without the source format and show the image as it is, if with
 * the wrong brightness; the core's format is settled when content loads,
 * and the alternative is to exit. A software core's frame would be read as
 * another format, so there is nothing to do for it. */
static bool video_driver_fp16_refused_fallback(video_info_t *video)
{
   const char *msg = "The core outputs scRGB but the display is not in HDR mode: its colors may be wrong until HDR is on or its color format is changed.";
   if (!video->source_fp16 || !video_driver_is_hw_context())
      return false;
   video->source_fp16 = false;
   RARCH_WARN("[Video] %s\n", msg);
   runloop_msg_queue_push(msg, strlen(msg), 1, 360, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
   /* As before the first attempt */
   video_driver_views_publish_caps(0);
   input_driver_video_init_begin();
   video_driver_set_hdr_main_serves(0);
   video_driver_hdr_outcomes_clear();
   retro_atomic_store_release_int(&video_driver_st.hdr_main_read, 0);
   return true;
}

bool video_driver_init_internal(bool *video_is_threaded, bool verbosity_enabled)
{
   video_info_t video;
   bool defer_unthreaded_init = false;
   bool shader_loads_away     = false;
   unsigned scale, width, height;
#ifdef HAVE_VIDEO_FILTER
   bool frame_rgb32;
#else
   unsigned max_dim;
#endif
   video_viewport_settings_t *custom_vp            = NULL;
   input_driver_t *tmp                    = NULL;
   static uint16_t dummy_pixels[32]       = {0};
   runloop_state_t *runloop_st            = runloop_state_get_ptr();
   settings_t       *settings             = config_get_ptr();

   video_driver_state_t *video_st         = &video_driver_st;
   struct retro_game_geometry *geom       = &video_st->av_info.geometry;
   const enum retro_pixel_format
      video_driver_pix_fmt                = video_st->pix_fmt;
   unsigned int rotation                  = retroarch_get_rotation();
#ifdef HAVE_VIDEO_FILTER
   const char *path_softfilter_plugin     = settings->paths.path_softfilter_plugin;
#endif

   video_driver_set_hdr_display(VIDEO_HDR_DISPLAY_UNKNOWN);
   video_driver_views_publish_caps(0);
   video_driver_set_window_hdr_seen(false);
   video_driver_set_hdr_main_serves(0);
   video_driver_hdr_outcomes_clear();
   retro_atomic_store_release_int(&video_st->hdr_main_read, 0);
   video_driver_hdr_main_adopt();
   video_st->local_memory_mb = 0;
   video_st->movie_refused = false;
#if defined(HAVE_SLANG) && defined(HAVE_GLSLANG)
   /* before the video thread and the shader tasks exist */
   glslang_process_init();
#endif
   /* Bound before any driver or wrapper exists: under threaded video
    * the OSD fonts live on the video thread, and the font driver
    * reaches ra-video state through this capture, not the getter. */
   font_driver_bind_video_state(video_state_get_ptr());

#ifdef HAVE_VIDEO_FILTER
   /* Init video filter only when game is running */
   if ((     runloop_st->current_core.flags & RETRO_CORE_FLAG_GAME_LOADED)
         && (path_softfilter_plugin && *path_softfilter_plugin))
      video_driver_init_filter(video_driver_pix_fmt, settings);
#endif

#if defined(HAVE_THREADS) && !defined(FRAME_CACHE_HAZARDS)
   /* Lazily allocate the cached-frame tuple lock on first video
    * driver init.  Kept across video driver reinits (HDR toggle,
    * fullscreen change) and for the rest of the process: the cache is
    * still invalidated from retroarch_deinit_drivers() after the video
    * driver itself is gone, so there is no point at which freeing
    * this would be safe. */
   if (!cached_frame_lock)
      cached_frame_lock = slock_new();
#endif

#ifdef HAVE_VIDEO_FILTER
   video_driver_frame_format(video_st, settings, &frame_rgb32, &scale);
#else
   max_dim   = MAX(geom->max_width, geom->max_height);
   scale     = next_pow2(max_dim) / RARCH_SCALE_BASE;
   scale     = MAX(scale, 1);
#endif

   strlcpy(aspectratio_lut[ASPECT_RATIO_CONFIG].name,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_ASPECT_RATIO_CONFIG),
         sizeof(aspectratio_lut[ASPECT_RATIO_CONFIG].name));
   strlcpy(aspectratio_lut[ASPECT_RATIO_CORE].name,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_ASPECT_RATIO_CORE_PROVIDED),
         sizeof(aspectratio_lut[ASPECT_RATIO_CORE].name));
   strlcpy(aspectratio_lut[ASPECT_RATIO_CUSTOM].name,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_ASPECT_RATIO_CUSTOM),
         sizeof(aspectratio_lut[ASPECT_RATIO_CUSTOM].name));
   strlcpy(aspectratio_lut[ASPECT_RATIO_FULL].name,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_ASPECT_RATIO_FULL),
         sizeof(aspectratio_lut[ASPECT_RATIO_FULL].name));

   /* Update core-dependent aspect ratio values. */
   video_driver_set_viewport_square_pixel(geom, rotation);
   video_driver_set_viewport_core();
   video_driver_set_viewport_config(geom,
         settings->floats.video_aspect_ratio,
         settings->bools.video_aspect_ratio_auto);

   /* Update CUSTOM viewport. */
   custom_vp = VIDEO_ACTIVE_CUSTOM_VIEWPORT(settings);

   if (settings->uints.video_aspect_ratio_idx == ASPECT_RATIO_CUSTOM)
      aspectratio_lut[ASPECT_RATIO_CUSTOM].value = video_custom_aspect(settings);

   {
      /* Guard against aspect ratio index possibly being out of bounds */
      unsigned new_aspect_idx = settings->uints.video_aspect_ratio_idx;
      if (new_aspect_idx > ASPECT_RATIO_END)
         new_aspect_idx       = settings->uints.video_aspect_ratio_idx = 0;
      video_driver_aspect_ratio_put(&video_st->aspect_ratio_bits,
            aspectratio_lut[new_aspect_idx].value);
   }

   /* Seed the viewport-parameter snapshot before the driver's init
    * runs: drivers call video_driver_update_viewport() from inside
    * init. This must come after the aspect ratio above is stored -
    * published any earlier, the snapshot carries the previous (on a
    * cold start, zero) aspect, and init-time viewports come out
    * 0 pixels wide until the first frame republishes. */
   video_driver_publish_vp_params();

   video_driver_window_size(settings, video_st,
            settings->bools.video_fullscreen
         || ((uint32_t)retro_atomic_load_relaxed_int(&video_st->flags) & VIDEO_FLAG_FORCE_FULLSCREEN),
         &width, &height);

   if (width && height)
      RARCH_LOG("[Video] Set video size to: %ux%u.\n", width, height);
   else
      RARCH_LOG("[Video] Set video size to: fullscreen.\n");

   video_st->display_type     = RARCH_DISPLAY_NONE;
   video_st->display          = 0;
   video_st->display_userdata = 0;
   video_st->window           = 0;

   video_st->scaler_ptr       = video_driver_pixel_converter_init(
         video_st->pix_fmt,
         VIDEO_DRIVER_GET_HW_CONTEXT_INTERNAL(video_st),
         RARCH_SCALE_BASE * scale);

   /* The XRGB2101010 -> XRGB8888 scratch, for a driver that cannot
    * take the 10-bit surface: sized here from the declared geometry
    * so the narrow never allocates on the frame path. */
   if (     video_st->pix_fmt == RETRO_PIXEL_FORMAT_XRGB2101010
         && geom->max_width && geom->max_height)
   {
      size_t needed = (size_t)geom->max_width * geom->max_height;
      if (video_st->pix10_convert_cap < needed)
      {
         uint32_t *buf = (uint32_t*)realloc(video_st->pix10_convert_buf,
               needed * sizeof(uint32_t));
         if (buf)
         {
            video_st->pix10_convert_buf = buf;
            video_st->pix10_convert_cap = needed;
         }
      }
   }

   video.dims                        = VIDEO_SCALE_PACK(width, height);
   video.fullscreen                  = settings->bools.video_fullscreen
         || ((uint32_t)retro_atomic_load_relaxed_int(&video_st->flags) & VIDEO_FLAG_FORCE_FULLSCREEN);
   video.vsync                       = runloop_vsync_blocks(
         settings->bools.video_vsync,
         settings->bools.video_scanline_sync,
         (runloop_st->flags & RUNLOOP_FLAG_FORCE_NONBLOCK) != 0,
         false);
   video.force_aspect                = settings->bools.video_force_aspect;
   video.swap_interval               = runloop_get_video_swap_interval(
         settings->uints.video_swap_interval);
   video.adaptive_vsync              = settings->bools.video_adaptive_vsync;
#ifdef GEKKO
   video.viwidth                     = settings->uints.video_viwidth;
   video.vfilter                     = settings->bools.video_vfilter;
#endif
   video.smooth                      = settings->bools.video_smooth;
   video.ctx_scaling                 = settings->bools.video_ctx_scaling;
   video.input_scale                 = scale;
   video.font_enable                 = settings->bools.video_font_enable;
   video.font_size                   = settings->floats.video_font_size;
   video.path_font                   = settings->paths.path_font;
   /* Both XRGB8888 and XRGB2101010 sources are 32-bit; the latter is
    * down-converted to XRGB8888 before the driver sees it (until a driver
    * gains native 10-bit support), so from the driver's perspective it is a
    * 32-bit frame either way. */
#ifdef HAVE_VIDEO_FILTER
   /* A disabled filter stays loaded for the toggle, but the driver then
    * gets the core's frames as they are, in the core's format */
   video.rgb32                       = frame_rgb32;
#else
   video.rgb32                       =
         (video_driver_pix_fmt == RETRO_PIXEL_FORMAT_XRGB8888
         || video_driver_pix_fmt == RETRO_PIXEL_FORMAT_XRGB2101010
         || video_driver_pix_fmt == RETRO_PIXEL_FORMAT_HDR10_2101010
         || video_driver_pix_fmt == RETRO_PIXEL_FORMAT_SCRGB_RGBA16F);
#endif
   /* This describes the new driver before its instance exists. Use the
    * configured driver's capability, as pixel-format negotiation does;
    * live flags here can describe no driver or the outgoing session. */
   /* Both 10-bit formats share the packed 2-10-10-10 upload; they differ
    * only in how the samples are interpreted downstream.  HDR10 is refused
    * outright unless the driver can present it (see SET_PIXEL_FORMAT), so it
    * needs no capability test here. */
#ifdef HAVE_VIDEO_FILTER
   video.source_10bit                =
         video_driver_wants_10bit(video_st, settings);
#else
   video.source_10bit                =
         (   (video_driver_pix_fmt == RETRO_PIXEL_FORMAT_XRGB2101010)
          && video_driver_supports_10bit_source())
         || (video_driver_pix_fmt == RETRO_PIXEL_FORMAT_HDR10_2101010);
#endif
   video_st->source_10bit            = video.source_10bit;
   video.source_hdr10                =
         (video_driver_pix_fmt == RETRO_PIXEL_FORMAT_HDR10_2101010);
   video.source_fp16                 =
         (video_driver_pix_fmt == RETRO_PIXEL_FORMAT_SCRGB_RGBA16F);
   video.parent                      = 0;
#ifdef HAVE_SLANG
   /* With no task thread the frames would do the compiling. */
   video.shader_later                = task_queue_is_threaded()
         && settings->bools.video_shader_deferred_loading;
#else
   video.shader_later                = false;
#endif

   if (video.fullscreen)
      video_driver_modify_disp_flags(VIDEO_FLAG_STARTED_FULLSCREEN, 0);
   else
      video_driver_modify_disp_flags(0, VIDEO_FLAG_STARTED_FULLSCREEN);

   /* Reset video frame count */
   video_st->frame_count             = 0;
   video_st->frame_drop_count        = 0;

   tmp                               = input_driver_get_current();
   input_driver_video_init_begin();
   /* Need to grab the "real" video driver interface on a reinit. */
   video_driver_find_driver(settings, "video driver", verbosity_enabled);

   /* A hardware-context request or reinit can change the selected driver
    * after pixel-format negotiation. Do not reinterpret FP16 as packed RGB. */
   if (video.source_fp16 &&
         (video_st->hdr_main.mode != 2 ||
          (strcmp(video_st->current_video->ident, "d3d11") &&
           strcmp(video_st->current_video->ident, "d3d12") &&
           strcmp(video_st->current_video->ident, "vulkan") &&
           strcmp(video_st->current_video->ident, "glcore")))
         && !video_driver_fp16_refused_fallback(&video))
   {
      RARCH_ERR("[Video] Selected driver/output cannot submit FP16 scRGB.\n");
      return false;
   }

#ifdef HAVE_THREADS
   video.is_threaded                 = VIDEO_DRIVER_IS_THREADED_INTERNAL(video_st);
   *video_is_threaded                = video.is_threaded;

   /* The setting is on but this session cannot honour it; say which
    * veto applied, once, so the cfg bit is not mistaken for a live one.
    * Hardware-rendered cores wait on a fenced present thread; the
    * main-thread-only contexts (iOS GL) stay vetoed. */
   if (video_st->threaded && !video.is_threaded)
   {
      if (video_driver_is_hw_context())
         RARCH_WARN("[Video] Threaded video is enabled but this core renders "
               "with SET_HW_RENDER, which the threaded driver does not support; "
               "running unthreaded for this session.\n");
      else if (video_driver_render_context_is_main_thread_only())
         RARCH_WARN("[Video] Threaded video is enabled but this platform's "
               "render context must stay on the main thread; running "
               "unthreaded for this session.\n");
   }

#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
   defer_unthreaded_init = !video.is_threaded && video_thread_host_is_held();
#endif
   if (video.is_threaded)
   {
      bool ret;
      RARCH_LOG("[Video] Starting threaded video driver...\n");

      video_thread_set_prefer_fast_cores(
            settings->bools.thread_prefer_fast_cores);
      video_thread_set_raise_priority(
            settings->bools.video_thread_priority);
      ret = video_init_thread(
            (const video_driver_t**)&video_st->current_video,
            &video_st->data,
            video_st->current_video,
            video);
#if defined(ANDROID) && defined(HAVE_VULKAN) && defined(HAVE_OPENGL)
      /* A failed start puts back the driver and leaves no thread. */
      if (!ret && video_driver_android_gl_fallback(video_st, settings))
      {
         if ((ret = video_init_thread(
               (const video_driver_t**)&video_st->current_video,
               &video_st->data,
               video_st->current_video,
               video)))
            command_event(CMD_EVENT_MENU_SAVE_CURRENT_CONFIG, NULL);
      }
#endif
      if (!ret && video_driver_fp16_refused_fallback(&video))
         ret = video_init_thread(
               (const video_driver_t**)&video_st->current_video,
               &video_st->data,
               video_st->current_video,
               video);
      if (!ret)
      {
         video_driver_views_publish_caps(0);
#ifdef HAVE_WAYLAND
         gfx_ctx_wl_release_kept();
#endif
         VIDEO_EGL_RELEASE_KEPT();
         VIDEO_SDL_RELEASE_KEPT();
         VIDEO_WIN32_RELEASE_KEPT_WINDOW();
         VIDEO_ANDROID_RELEASE_KEPT_WINDOWS();
         video_driver_release_kept_windows();
         RARCH_ERR("[Video] Cannot open threaded video driver. Exiting...\n");
         return false;
      }
   }
   else if (!defer_unthreaded_init)
#endif
   {
      video_st->data = video_st->current_video->init(&video);
      if (!video_st->data && video_driver_fp16_refused_fallback(&video))
         video_st->data = video_st->current_video->init(&video);
   }

#ifdef HAVE_WAYLAND
   /* A Wayland window kept across the reinit that this driver did not
    * take back goes now that the new one is up. */
   gfx_ctx_wl_release_kept();
#endif
   VIDEO_EGL_RELEASE_KEPT();
   VIDEO_SDL_RELEASE_KEPT();
   /* and so does a Windows one */
   VIDEO_WIN32_RELEASE_KEPT_WINDOW();

   /* Activation must not wait on the retained window's sleeping thread. */
   if (defer_unthreaded_init)
   {
      video_st->data = video_st->current_video->init(&video);
      if (!video_st->data && video_driver_fp16_refused_fallback(&video))
         video_st->data = video_st->current_video->init(&video);
   }

#if defined(ANDROID) && defined(HAVE_VULKAN) && defined(HAVE_OPENGL)
   if (     !video_st->data
         && video_driver_android_gl_fallback(video_st, settings)
         && (video_st->data = video_st->current_video->init(&video)))
      command_event(CMD_EVENT_MENU_SAVE_CURRENT_CONFIG, NULL);
#endif
   /* Android's after the GLES fallback, which takes them too */
   VIDEO_ANDROID_RELEASE_KEPT_WINDOWS();
   /* With threaded video, kept windows go in CMD_INIT, on the video
    * thread. On Windows, windows kept on the main thread go only from
    * it; no frame has run since CMD_INIT replied, so the video thread's
    * tables hold still. */
#ifndef _WIN32
   if (!video.is_threaded)
#endif
      video_driver_release_kept_windows();

   if (!video_st->data)
   {
      video_driver_views_publish_caps(0);
      RARCH_ERR("[Video] Cannot open video driver. Exiting...\n");
      return false;
   }

   video_fp16_source_taken = video.source_fp16;

   {
      const video_driver_t *driver = video_st->current_video;
#ifdef HAVE_THREADS
      if (video_st->thread_wrapper_active)
         driver = ((thread_video_t*)video_st->data)->driver;
#endif
      video_st->max_geometry_capacity = 0;
      video_st->max_geometry_format = video_st->pix_fmt;
      shader_loads_away             = driver->shader_loads_away;
      video_st->source_10bit_sdr    = driver->source_10bit_sdr;
      video_st->views_images        = driver->views_images;
      video_st->screen_presets      = driver->screen_presets;
      video_driver_views_refresh_hdr(video_st, settings);
      if (     driver->max_geometry_in_place
            && !video_driver_is_hw_context()
#ifdef HAVE_VIDEO_FILTER
            && !video_st->state_filter
#endif
            && (video_st->pix_fmt == RETRO_PIXEL_FORMAT_0RGB1555
               || video_st->pix_fmt == RETRO_PIXEL_FORMAT_RGB565
               || video_st->pix_fmt == RETRO_PIXEL_FORMAT_XRGB8888))
         video_st->max_geometry_capacity = RARCH_SCALE_BASE * scale;
   }

   /* Create the OSD font for drivers that have handed the lifecycle
    * up. Threaded video is excluded: the wrapper creates it from
    * CMD_INIT on the video thread, where the graphics context lives.
    *
    * Pairing creation and destruction here rather than inside each
    * driver is what makes the font's lifetime match the driver
    * instance. When a driver owns it, a teardown path that does not
    * reach the driver's free() leaves the font alive across the
    * reinit, holding GPU handles from a device that is gone -
    * font_driver_init_osd() then no-ops because the pointer is still
    * set, and the stale object keeps drawing. */
   if (video_st->current_video->font_backend)
      font_driver_init_osd(video_st->data, &video,
            video.is_threaded, video_st->current_video->font_backend);

#ifdef HAVE_VIDEO_FILTER
   video_st->frame_rgb32        = frame_rgb32;
   video_st->frame_scale        = scale;
#endif
   video_st->poke               = NULL;
   video_st->views_driver_count = 0;
   retro_atomic_store_relaxed_int(&video_st->views_load_wanted, 0);
   if (video_st->current_video->poke_interface)
      video_st->current_video->poke_interface(
            video_st->data, &video_st->poke);
   video_driver_texture_caps_ask();

#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   /* Load the initial shader preset for drivers that don't
    * load shaders during their own init().  GL and Vulkan
    * drivers load shaders inside init() using their real
    * context driver for flag queries.  D3D and Metal drivers
    * cannot do this because they don't have a context driver,
    * so shader loading is deferred to here where the poke
    * interface (which provides the same flags) is available.
    *
    * Previously each D3D/Metal driver installed a fake
    * gfx_ctx_driver_t inside init() as a workaround.
    * This centralized loading eliminates that workaround.
    *
    * The guard checks whether the context driver provides
    * get_flags — if it does, the driver loaded its own
    * shaders during init and we must not reload them here
    * (which would tear down and rebuild the filter chain). */
   if (     video_st->current_video->set_shader
         && (  !video_st->current_video_context.get_flags
            || (video.shader_later && shader_loads_away)))
   {
      const char *shader_preset   = video_shader_get_current_shader_preset();
      if (shader_preset && *shader_preset)
      {
         enum rarch_shader_type type = video_shader_parse_type(shader_preset);
         if (     video.shader_later && shader_loads_away
               && (  (video_st->screen_presets & (1u << type))
                  /* GLCore's, whose screens' own are slang */
                  || (  type == RARCH_SHADER_GLSL
                     && video_st->current_video_context.get_flags
                     && BIT32_GET(video_st->current_video_context.get_flags(
                           video_st->context_data),
                        GFX_CTX_FLAGS_SHADERS_GLSL))
                  /* Direct3D 9's, which draws no screen's own */
                  || (  type == RARCH_SHADER_CG
                     && !video_st->current_video_context.get_flags)))
         {
            /* Not one that init() loaded, having no thread to spare; a
             * GLSL driver's stock picture is a pass without a file */
            video_shader_ctx_t live = {0};
            video_shader_driver_get_current_shader(&live);
            if (!live.data || !*live.data->pass[0].source.path)
               video_shader_apply_shader(settings, type, shader_preset,
                     false);
         }
         /* a driver with a context tried any other in its init() */
         else if (!video_st->current_video_context.get_flags)
            video_st->current_video->set_shader(
               video_st->data, type, shader_preset);
      }
   }
#endif

   if (video_st->current_video->viewport_info &&
         (   !VIDEO_SCALE_W(custom_vp->dims)
          || !VIDEO_SCALE_H(custom_vp->dims)))
   {
      /* Force custom viewport to have sane parameters. */
      video_viewport_t vp;
      vp.pos     = custom_vp->pos;
      vp.dims    = VIDEO_SCALE_PACK(width, height);
      vp.full_dims = 0;

      video_st->current_video->viewport_info(video_st->data, &vp);

      custom_vp->pos    = vp.pos;
      custom_vp->dims   = vp.dims;
   }

   /* Starting with vertical content can leave the regular viewport
    * empty. Keep switching the option off usable in the same session. */
   if (custom_vp == &settings->video_vp_custom_vertical
         && !settings->video_vp_custom.dims)
      settings->video_vp_custom.dims = custom_vp->dims;

   video_driver_set_rotation(rotation % 4);

   video_st->current_video->suppress_screensaver(video_st->data,
         settings->bools.ui_suspend_screensaver_enable);

   /* The input driver is the frontend's to start, for the kind of
    * window this driver said it put up. */
   if (!video_driver_init_input(tmp, settings, verbosity_enabled))
         return false;

#ifdef HAVE_OVERLAY
   input_overlay_unload();
   input_overlay_init();
#endif

   if (!(runloop_st->current_core.flags & RETRO_CORE_FLAG_GAME_LOADED))
      video_driver_cached_frame_publish(&dummy_pixels,
            VIDEO_SCALE_PACK(4, 4), 8);

#if defined(PSP)
   if (     video_st->poke
         && video_st->poke->set_texture_frame)
      video_st->poke->set_texture_frame(video_st->data,
            &dummy_pixels, false, VIDEO_SCALE_PACK(1, 1), 1.0f);
#endif

   video_context_driver_reset();

   video_display_server_init(video_st->display_type);

   /* Read the output lines here, outside the frame path, when
    * Scanline Sync is on; otherwise its first frame reads them */
   if (settings->bools.video_scanline_sync)
      video_driver_scanline_init();
   else
      video_st->scanline[SCANLINE_ACTIVE] = 0;

   if ((enum rotation)settings->uints.screen_orientation != ORIENTATION_NORMAL)
      video_display_server_set_screen_orientation((enum rotation)settings->uints.screen_orientation);

   /* The reasons the pointer is captured for are kept above the
    * drivers. What fullscreen adds is worked out for this video mode,
    * and all of it is applied to the driver that has just started. */
   input_pointer_capture_set_fullscreen(video.fullscreen,
         !settings->bools.video_windowed_fullscreen);
   input_pointer_capture_apply(true);

#ifdef HAVE_OVERLAY
   input_overlay_check_mouse_cursor();
#endif

#ifdef HAVE_OPENXR
   video_driver_vr_driver_changed();
#endif

   /* Initialization has completed, before any frames can change driver state. */
   {
      gfx_ctx_flags_t flags;
      flags.flags = 0;
      video_context_driver_get_flags(&flags);
      retro_atomic_store_release_int(&video_hdr_source_10bpc,
            BIT32_GET(flags.flags, GFX_CTX_FLAGS_SCREEN_10BPC_SOURCE) ? 2 : 1);
      if (BIT32_GET(flags.flags, GFX_CTX_FLAGS_SCRGB_FRAMEBUFFER))
         video_driver_set_hdr_output_mode(2);
      else if (BIT32_GET(flags.flags, GFX_CTX_FLAGS_HDR10_FRAMEBUFFER))
         video_driver_set_hdr_output_mode(1);
   }
#ifdef HAVE_WEBMPLAYER
   if (runloop_state_get_ptr()->current_core_type == CORE_TYPE_WEBM)
      libretro_media_video_hw_ready();
#endif
   return true;
}

void video_driver_convert_xrgb2101010_into(void *output,
      const void *data, unsigned dims, size_t in_pitch, size_t out_pitch)
{
   unsigned x, y;
   const uint8_t *src_row = (const uint8_t*)data;
   uint8_t *dst_row = (uint8_t*)output;

   for (y = 0; y < VIDEO_SCALE_H(dims); y++)
   {
      uint32_t *dst = (uint32_t*)dst_row;
      const uint32_t *src = (const uint32_t*)src_row;
      const unsigned  w   = VIDEO_SCALE_W(dims);
      /* Each channel's high 8 bits land in place with one shift and
       * one mask per channel; the compiler vectorises this form,
       * where the extract-then-reinsert one it did not. */
      for (x = 0; x < w; x++)
      {
         uint32_t p = src[x];
         dst[x]     = 0xff000000u
                    | ((p >> 6) & 0x00ff0000u)
                    | ((p >> 4) & 0x0000ff00u)
                    | ((p >> 2) & 0x000000ffu);
      }
      dst_row += out_pitch;
      src_row += in_pitch;
   }
}

/* Down-convert an XRGB2101010 source frame to XRGB8888 in place of a scratch
 * buffer, used when the active video driver cannot present a native 10-bit
 * source surface. Each channel is narrowed 10 -> 8 bits by taking the high 8
 * bits (>> 2), which matches the truncation a core would otherwise apply
 * itself. Returns the scratch buffer and its tight stride, or NULL on
 * allocation failure (in which case the caller leaves the frame untouched).
 * The packed layout is bits [29:20]=R, [19:10]=G, [9:0]=B, 2 ignored high
 * bits; output is 0xFFRRGGBB (XRGB8888, native endian). */
VIDEO_NOINLINE const void *video_driver_convert_xrgb2101010(
      video_driver_state_t *video_st,
      const void *data, unsigned dims,
      size_t in_pitch, size_t *out_pitch)
{
   size_t needed = VIDEO_SCALE_AREA(dims);

   /* Sized once at video init from the core's declared max geometry
    * (video_driver_init_internal); this grow is only reached
    * by a core that delivers a frame larger than it declared. */
   if (video_st->pix10_convert_cap < needed)
   {
      uint32_t *buf = (uint32_t*)realloc(video_st->pix10_convert_buf,
            needed * sizeof(uint32_t));
      if (!buf)
         return NULL;
      video_st->pix10_convert_buf = buf;
      video_st->pix10_convert_cap = needed;
   }

   video_driver_convert_xrgb2101010_into(video_st->pix10_convert_buf,
         data, dims, in_pitch, (size_t)VIDEO_SCALE_W(dims) * sizeof(uint32_t));

   *out_pitch = (size_t)VIDEO_SCALE_W(dims) * sizeof(uint32_t);
   return video_st->pix10_convert_buf;
}

static void *video_driver_convert_lend(video_driver_state_t *video_st,
      const video_poke_interface_t *poke, void *driver_data,
      const void *data, unsigned dims, unsigned in_pitch,
      unsigned bpp, unsigned *pitch)
{
   struct retro_framebuffer fb;
   uintptr_t src = (uintptr_t)data;
   uintptr_t dst;
   size_t src_size = (size_t)in_pitch * VIDEO_SCALE_H(dims);
   size_t dst_size;
   if (     !poke || !poke->get_current_software_framebuffer
         || !driver_data || !VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims)
         || retro_atomic_load_acquire_size(&video_st->frame_cache_keeper))
      return NULL;
   fb.data         = NULL;
   fb.width        = VIDEO_SCALE_W(dims);
   fb.height       = VIDEO_SCALE_H(dims);
   fb.pitch        = 0;
   fb.format       = RETRO_PIXEL_FORMAT_UNKNOWN;
   fb.access_flags = RETRO_MEMORY_ACCESS_WRITE;
   fb.memory_flags = 0;
   /* The driver owns the loan through frame(); keep the raw cached source. */
   retro_atomic_store_release_size(&video_st->frame_cache_keeper,
         VIDEO_CACHE_KEEPER);
   if (     !poke->get_current_software_framebuffer(driver_data, &fb)
         || !fb.data || fb.width != VIDEO_SCALE_W(dims)
         || fb.height != VIDEO_SCALE_H(dims)
         || fb.format != (bpp == sizeof(uint32_t)
            ? RETRO_PIXEL_FORMAT_XRGB8888 : RETRO_PIXEL_FORMAT_RGB565)
         || fb.pitch < (size_t)VIDEO_SCALE_W(dims) * bpp
         || fb.pitch > INT_MAX || (fb.pitch & (bpp - 1))
         || ((uintptr_t)fb.data & (bpp - 1)))
      goto decline;
   dst      = (uintptr_t)fb.data;
   dst_size = fb.pitch * VIDEO_SCALE_H(dims);
   if (     src_size / VIDEO_SCALE_H(dims) != in_pitch
         || dst_size / VIDEO_SCALE_H(dims) != fb.pitch
         || (dst >= src ? dst - src < src_size : src - dst < dst_size))
      goto decline;
   *pitch = (unsigned)fb.pitch;
   return fb.data;

decline:
   retro_atomic_store_release_size(&video_st->frame_cache_keeper, 0);
   return NULL;
}

bool video_driver_convert_frame(video_driver_state_t *video_st,
      const video_poke_interface_t *poke, void *driver_data,
      enum retro_pixel_format format, const void **data,
      unsigned dims, unsigned *pitch, bool allow_lend)
{
   if (!*data)
      return false;

   switch (format)
   {
      case RETRO_PIXEL_FORMAT_0RGB1555:
         if (video_st->scaler_ptr)
         {
            unsigned out_pitch = VIDEO_SCALE_W(dims) * sizeof(uint16_t);
            void *lent = allow_lend ? video_driver_convert_lend(video_st,
                  poke, driver_data, *data, dims, *pitch,
                  sizeof(uint16_t), &out_pitch) : NULL;
            if (lent)
            {
               struct scaler_ctx *scaler = video_st->scaler_ptr->scaler;
               scaler->in_width   = scaler->out_width  = VIDEO_SCALE_W(dims);
               scaler->in_height  = scaler->out_height = VIDEO_SCALE_H(dims);
               scaler->in_stride  = (int)*pitch;
               scaler->out_stride = (int)out_pitch;
               scaler_ctx_scale_direct(scaler, lent, *data);
               *data  = lent;
               *pitch = out_pitch;
               return true;
            }
            video_pixel_frame_scale(
                  video_st->scaler_ptr->scaler,
                  video_st->scaler_ptr->scaler_out,
                  *data, VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), *pitch);
            *data  = video_st->scaler_ptr->scaler_out;
            *pitch = video_st->scaler_ptr->scaler->out_stride;
         }
         break;
      case RETRO_PIXEL_FORMAT_XRGB2101010:
         {
            unsigned out_pitch = VIDEO_SCALE_W(dims) * sizeof(uint32_t);
            void *lent = allow_lend ? video_driver_convert_lend(video_st,
                  poke, driver_data, *data, dims, *pitch,
                  sizeof(uint32_t), &out_pitch) : NULL;
            size_t      conv_pitch = *pitch;
            const void *converted;
            if (lent)
            {
               video_driver_convert_xrgb2101010_into(lent, *data,
                     dims, *pitch, out_pitch);
               *data  = lent;
               *pitch = out_pitch;
               return true;
            }
            converted = video_driver_convert_xrgb2101010(
                  video_st, *data, dims, *pitch, &conv_pitch);
            if (converted)
            {
               *data  = converted;
               *pitch = (unsigned)conv_pitch;
            }
         }
         break;
      default:
         break;
   }
   return false;
}

/* Swaps a single driver frame call puts on the display: the light
 * frame, its BFI dark frames, and each shader sub-frame of every one of
 * those. The same product video_driver_get_refresh_rate() scales by. */
uint64_t video_driver_presents_per_frame(const video_frame_info_t *video_info)
{
   uint64_t n = (uint64_t)video_info->black_frame_insertion + 1;
   if (video_info->shader_subframes > 1)
      n *= video_info->shader_subframes;
   return n;
}

#if defined(HAVE_VIDEO_FILTER) && defined(HAVE_THREADS)
/* Under the threaded video wrapper the worker runs the software filter
 * on the raw frame, as it does the rest of the frame's processing -
 * unless the filtered frame is being recorded, which happens here.
 * True when the frame goes to the worker raw. */
static bool video_driver_filter_on_worker(video_driver_state_t *video_st,
      bool post_filter_record, recording_state_t *recording_st)
{
   if (!video_st->thread_wrapper_active)
      return false;
   if (     post_filter_record
         && recording_st->data
         && recording_st->driver
         && recording_st->driver->push_video)
      return false;
   video_thread_defer_filter(
         (     video_st->pix_fmt == RETRO_PIXEL_FORMAT_XRGB8888
            || video_st->pix_fmt == RETRO_PIXEL_FORMAT_XRGB2101010)
         ? sizeof(uint32_t) : sizeof(uint16_t));
   return true;
}
#endif

#ifdef HAVE_THREADS
/* Under the threaded video wrapper the worker converts a source pixel
 * format the driver does not take, on the frame's way to it - unless
 * the frame is being recorded from the CPU here, which reads the
 * converted frame on this thread. True when the frame goes raw. */
static bool video_driver_convert_on_worker(video_driver_state_t *video_st,
      recording_state_t *recording_st, enum video_thread_convert kind)
{
   if (!video_st->thread_wrapper_active)
      return false;
   if (     recording_st->data
         && recording_st->driver
         && recording_st->driver->push_video)
      return false;
   video_thread_defer_convert(kind);
   return true;
}
#endif

static bool video_driver_convert_at_present(video_driver_state_t *video_st,
      const video_driver_t *vid, recording_state_t *recording_st,
      bool render_frame, size_t pitch)
{
   return render_frame && vid && vid->frame && video_st->data
      && video_st->poke && video_st->poke->get_current_software_framebuffer
      && !video_driver_thread_wrapper_active() && !video_st->frame_repeat
      && !(video_st->main_flags & VIDEO_FLAG_STUB_FRAME)
      && !recording_st->data && !recording_st->start_pending
#ifdef HAVE_VIDEO_FILTER
      && !video_st->state_filter
#endif
      && pitch <= INT_MAX
      && !retro_atomic_load_acquire_size(&video_st->frame_cache_keeper);
}

/* Appends to the statistics text, which stays terminated and within
 * VIDEO_STAT_TEXT_SIZE whatever is asked of it: a full buffer takes
 * nothing more, and the length never passes its last byte. */
size_t video_driver_stat_appendf(char *s, size_t len, const char *fmt, ...)
{
   int _n;
   va_list ap;
   if (len >= VIDEO_STAT_TEXT_SIZE - 1)
      return len;
   va_start(ap, fmt);
   _n = vsnprintf(s + len, VIDEO_STAT_TEXT_SIZE - len, fmt, ap);
   va_end(ap);
   if (_n < 0)
      return len;
   if ((size_t)_n >= VIDEO_STAT_TEXT_SIZE - len)
      return VIDEO_STAT_TEXT_SIZE - 1;
   return len + (size_t)_n;
}

/* The statistics overlay's text. Cold, so out of the frame body. */
VIDEO_NOINLINE static void video_driver_frame_statistics(
      video_driver_state_t *video_st, runloop_state_t *runloop_st,
      settings_t *settings, video_frame_info_t *video_info,
      unsigned rotation, bool menu_is_alive, bool worker_redraw)
{
   struct retro_system_av_info *av_info   = &video_st->av_info;
   audio_driver_state_t *audio_st         = audio_state_get_ptr();
   /* The driver's name, not the wrapper's under threaded video. */
   const char *video_ident                = video_driver_get_ident();
   const void *cache_data                 = NULL;
   unsigned cache_dims                    = 0;
   size_t   cache_pitch                   = 0;
   float font_size_ratio                  = (float)(DEFAULT_FONT_SIZE / video_info->font_size);
   float scale                            = (float)VIDEO_SCALE_H(video_info->dims) / (video_info->font_size * 30)
         * 0.50f * font_size_ratio;

   char *stat_text = video_st->stat_text;

   /* Divide scale evenly to maintain size and readability in small screens */
   if (font_size_ratio && scale < 0.20f)
      scale                               = 0.25f;
   else if (scale < 0.55f)
      scale                               = 0.50f;
   else
      scale                               = 1.00f;

   video_info->osd_stat_params.x           = 0.001f;
   video_info->osd_stat_params.y           = 0.970f;
   video_info->osd_stat_params.text_align  = TEXT_ALIGN_LEFT;
#ifdef HAVE_GFX_WIDGETS
   if (settings->uints.widget_stats_position == 2 || settings->uints.widget_stats_position == 3)
   {
      bool center = settings->uints.widget_stats_position == 2;
      video_info->osd_stat_params.x = center ? 0.5f : 0.999f;
      video_info->osd_stat_params.text_align = center ? TEXT_ALIGN_CENTER : TEXT_ALIGN_RIGHT;
   }
#endif
   video_info->osd_stat_params.scale       = scale;
   video_info->osd_stat_params.x_scale     = 1.0f;
   video_info->osd_stat_params.full_screen = true;
   video_info->osd_stat_params.drop_x      = 2;
   video_info->osd_stat_params.drop_y      = -2;
   video_info->osd_stat_params.drop_mod    = 0.0f;
   video_info->osd_stat_params.drop_alpha  = 1.0f;
   video_info->osd_stat_params.color       = COLOR_ABGR(255,
         (int)(settings->floats.video_msg_color_b * 255.0f),
         (int)(settings->floats.video_msg_color_g * 255.0f),
         (int)(settings->floats.video_msg_color_r * 255.0f));
#ifdef HAVE_GFX_WIDGETS
   /* The default follows the user's OSD text color. */
   if (settings->uints.widget_stats_color <= 0xffffff)
   {
      unsigned rgb = settings->uints.widget_stats_color;
      video_info->osd_stat_params.color = COLOR_ABGR(255, rgb & 255,
            (rgb >> 8) & 255, rgb >> 16);
   }
#endif
   video_info->osd_stat_params.color_hp    = NULL;

   /* An inline redraw uses the panel held by the video thread.
    * Only the producer samples and formats a new panel. */
   if (worker_redraw)
      return;
   frame_cache_peek(&cache_data, &cache_dims, &cache_pitch);
#ifdef HAVE_THREADS
   if (video_st->thread_wrapper_active && video_st->data)
      stat_text = ((thread_video_t*)video_st->data)->stat_write;
#endif
   stat_text[0] = '\0';

   {
#ifdef HAVE_THREADS
      video_thread_handoff_stats_t ho;
      bool have_ho = video_thread_get_handoff_stats(&ho);
#endif
      size_t __len = video_driver_stat_appendf(stat_text, 0,
            "CORE AV_INFO\n"
            " Size:       %ux%u\n"
            " -Base:      %ux%u\n"
            " -Max:       %ux%u\n"
            " Aspect:     %3.5f\n"
            " FPS:        %3.4f\n"
            " SampleRate: %.0f\n"
            " -Format:    %s\n"
            "VIDEO: %s %s\n"
            " Viewport:   %ux%u\n"
            " Scale:      %ux%u\n"
            " Scale X/Y:  %2.2f/%2.2f\n"
            " Refresh:  %7.2f hz\n"
            " FrameRate:%7.2f fps\n"
            " FrameTime %s:%5.2f ms\n"
            ,
            VIDEO_SCALE_W(cache_dims),
            VIDEO_SCALE_H(cache_dims),
            av_info->geometry.base_width,
            av_info->geometry.base_height,
            av_info->geometry.max_width,
            av_info->geometry.max_height,
            av_info->geometry.aspect_ratio,
            av_info->timing.fps,
            av_info->timing.sample_rate,
            (audio_st->stat_core_is_float) ? "FLOAT" : "INT16",
            video_ident ? video_ident : "n/a",
            pixel_format_name(video_st->pix_fmt),
            VIDEO_SCALE_W(video_info->dims),
            VIDEO_SCALE_H(video_info->dims),
            VIDEO_SCALE_W(video_info->scale_dims),
            VIDEO_SCALE_H(video_info->scale_dims),
            (float)VIDEO_SCALE_W(video_info->scale_dims) / ((rotation % 2)
                  ? (float)VIDEO_SCALE_H(cache_dims)
                  : (float)VIDEO_SCALE_W(cache_dims)),
            (float)VIDEO_SCALE_H(video_info->scale_dims) / ((rotation % 2)
                  ? (float)VIDEO_SCALE_W(cache_dims)
                  : (float)VIDEO_SCALE_H(cache_dims)),
            video_info->refresh_rate,
            (runloop_st->pace_period_usec) ? 1000000.0f / (double)runloop_st->pace_period_usec : 0,
            video_st->frame_time_from_display ? "D" : "L",
            (runloop_st->pace_period_usec) ? runloop_st->pace_period_usec / 1000.0f : 0);

      /* Frame times are not sampled under threaded video, so there
       * is no deviation to show. */
      if (!VIDEO_DRIVER_IS_THREADED_INTERNAL(video_st))
      {
         double stddev = 0.0;
         video_monitor_fps_statistics(NULL, &stddev, NULL);
         __len = video_driver_stat_appendf(stat_text, __len,
               " -Deviation:%6.2f %%\n", 100.0f * stddev);
      }

      __len = video_driver_stat_appendf(stat_text, __len,
            " Frames:  %8" PRIu64"\n", video_st->frame_count);

#ifdef HAVE_THREADS
      if (have_ho)
         __len = video_driver_stat_appendf(stat_text, __len,
               " -Pushed:   %6u\n", ho.pushed);
#endif

      __len = video_driver_stat_appendf(stat_text, __len,
            " -Dropped:  %6u\n", video_st->frame_drop_count);

#ifdef HAVE_THREADS
      /* What handing the frame to the video thread costs the
       * runloop, with the slot wait - pacing, not handoff -
       * on its own line. */
      if (have_ho)
         __len = video_driver_stat_appendf(stat_text, __len,
               " Handoff:   %3" PRIu64 ".%02" PRIu64 " us (worst %" PRIu64 ")\n"
               " -Copy:     %3" PRIu64 ".%02" PRIu64 " us (worst %" PRIu64 ") %" PRIu64 " KB/frame\n"
               " -Wait:     %3" PRIu64 ".%02" PRIu64 " us (worst %" PRIu64 ")\n"
               " -Frames: %3u copied, %u zero-copy, %u hw, %u waited, %u dropped, %u drains\n"
               " -Lend:   %3u asked, %u lent, %u lapsed, %u ring, %u size\n",
               ho.handoff_avg_x100 / 100, ho.handoff_avg_x100 % 100, ho.handoff_worst,
               ho.copy_avg_x100 / 100, ho.copy_avg_x100 % 100, ho.copy_worst,
               ho.bytes_per_frame / 1024,
               ho.wait_avg_x100 / 100, ho.wait_avg_x100 % 100, ho.wait_worst,
               ho.frames_copied, ho.frames_zero_copy, ho.frames_hw,
               ho.waits, ho.dropped, ho.drains, ho.asked, ho.lent, ho.lapsed,
               ho.declined_ring, ho.declined_size);
#endif

#ifdef HAVE_MENU
      if (menu_is_alive)
      {
         /* What the menu's quad batching did in the last menu
          * frame drawn: how many strips its quads went out in,
          * and what ended each strip. */
         gfx_display_stats_t ui;
         gfx_display_stats_get(&ui);
         __len = video_driver_stat_appendf(stat_text, __len,
               "MENU UI\n"
               " Quads:   %5u in %u strips (max %u)\n"
               " Ended by text %u tex %u blend %u sciss %u draw %u full %u end %u\n"
               " Text:    %5u calls, %u bytes, %u font draws\n"
               ,
               ui.v[GFX_DISPLAY_STAT_QUADS],
               ui.v[GFX_DISPLAY_STAT_BATCHES],
               ui.v[GFX_DISPLAY_STAT_BATCH_MAX],
               ui.v[GFX_DISPLAY_STAT_FLUSH_IDX(GFX_DISPLAY_FLUSH_TEXT)],
               ui.v[GFX_DISPLAY_STAT_FLUSH_IDX(GFX_DISPLAY_FLUSH_TEXTURE)],
               ui.v[GFX_DISPLAY_STAT_FLUSH_IDX(GFX_DISPLAY_FLUSH_BLEND)],
               ui.v[GFX_DISPLAY_STAT_FLUSH_IDX(GFX_DISPLAY_FLUSH_SCISSOR)],
               ui.v[GFX_DISPLAY_STAT_FLUSH_IDX(GFX_DISPLAY_FLUSH_DRAW)],
               ui.v[GFX_DISPLAY_STAT_FLUSH_IDX(GFX_DISPLAY_FLUSH_CAPACITY)],
               ui.v[GFX_DISPLAY_STAT_FLUSH_IDX(GFX_DISPLAY_FLUSH_EXPLICIT)],
               ui.v[GFX_DISPLAY_STAT_TEXT_CALLS],
               ui.v[GFX_DISPLAY_STAT_TEXT_BYTES],
               ui.v[GFX_DISPLAY_STAT_FONT_DRAWS]);
      }
#endif

      /* Split from the block above: a single concatenated format
       * literal exceeded the 509-byte minimum ISO C90 guarantees
       * (-Werror=overlength-strings in the C89 lane). */
      {
         /* The driver's name, not the wrapper's under the threaded
          * pipeline. */
         const char *audio_ident   = audio_driver_get_ident();
         /* The buffer the driver opened with. Half is where rate
          * control holds the fill. */
         double      buffer_ms     = audio_driver_get_buffer_latency_ms();
         __len = video_driver_stat_appendf(stat_text, __len,
               "AUDIO: %s %s\n"
               " SampleRate: %u %s\n"
               " Speakers:   "
               ,
               audio_ident ? audio_ident : "n/a",
               (audio_st->stat_frontend_is_float) ? "FLOAT" : "INT16",
               settings->uints.audio_output_sample_rate,
               (audio_st->src_ratio_orig == 1.0) ? "" : "R");
         __len += audio_driver_get_layout_desc(stat_text + __len,
               VIDEO_STAT_TEXT_SIZE - __len);
         {
            /* The device stage behind the buffer, where the driver
             * reports one: the part of the path the setting cannot
             * reach, and what differs most between devices. Shown as
             * ring+device so the sum is what leaves RetroArch. */
            if (buffer_ms > 0.0)
            {
               double device_ms = audio_driver_get_device_latency_ms();
               bool held = (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_CONTROL) != 0;
               if (device_ms > 0.0)
                  __len = video_driver_stat_appendf(stat_text, __len,
                        held ? "\n Buffer:     %.2f+%.2f ms\n -Held:      %.2f ms\n"
                             : "\n Buffer:  %.2f+%.2f ms\n",
                        buffer_ms, device_ms, buffer_ms / 2.0);
               else
                  __len = video_driver_stat_appendf(stat_text, __len,
                        held ? "\n Buffer:     %.2f ms\n -Held:      %.2f ms\n"
                             : "\n Buffer:  %.2f ms\n",
                        buffer_ms, buffer_ms / 2.0);
            }
            else
               __len = video_driver_stat_appendf(stat_text, __len,
                     "\n Buffer:  n/a ms\n");
         }
         {
            /* The device's and the core's real rates against the
             * host clock, as ppm off the output rate on the line
             * above, and the bias the resampler carries for the
             * sink; once a window has measured. */
            double sink_bias = 1.0, source_hz = 0.0;
            double sink_hz   = audio_driver_get_sink_rate_hz(&sink_bias, &source_hz);
            if (sink_hz > 0.0)
            {
               /* Where the driver keeps a second, approximate count
                * of the device's consumption beside the clock it
                * reads, how far apart they are. Nothing acts on it;
                * it says what the approximation would have cost. */
               double alt_ppm = audio_driver_get_sink_alt_ppm();
               __len = video_driver_stat_appendf(stat_text, __len,
                     " Sink:      %+6.0f ppm\n"
                     " -Src:      %+6.0f ppm\n"
                     " -Bias:     %+6.0f ppm\n",
                     (sink_hz / (double)settings->uints.audio_output_sample_rate - 1.0) * 1e6,
                     (source_hz / (double)settings->uints.audio_output_sample_rate - 1.0) * 1e6,
                     (sink_bias - 1.0) * 1e6);
               if (alt_ppm != 0.0)
                  __len = video_driver_stat_appendf(stat_text, __len,
                        " Clock/Events:%+4.0f ppm\n", alt_ppm);
               /* What the device's own clock says it is doing,
                * where the driver can measure it - fitted from
                * whatever pairing of position and time its API
                * provides. Nothing acts on it. It is here so it
                * can be watched settle against the sink figure
                * above, live, on real hardware. */
               {
                  double dev_ppm = 0.0;
                  if (audio_driver_get_device_clock_ppm(&dev_ppm))
                     __len = video_driver_stat_appendf(stat_text, __len,
                           " DeviceClock:%+5.0f ppm\n", dev_ppm);
               }
            }
         }
      }

      if (audio_st->rate_control_delta && __len < VIDEO_STAT_TEXT_SIZE - 1)
      {
         audio_statistics_t audio_stats = {0};
         audio_compute_buffer_statistics(&audio_stats);
         __len = video_driver_stat_appendf(stat_text, __len,
               " Saturation:%6.2f %%\n"
               " Deviation: %6.2f %%\n"
               " Underrun:  %6.2f %%\n"
               " Blocking:  %6.2f %%\n"
               " Samples: %8d\n"
               ,
               audio_stats.average_buffer_saturation,
               audio_stats.std_deviation_percentage,
               audio_stats.close_to_underrun,
               audio_stats.close_to_blocking,
               audio_stats.samples);
      }

      /* Periods the device played silence for want of audio, from
       * the driver's own count where it keeps one: the number that
       * says whether a stutter was heard, against the percentages
       * above that say how near the buffer came. */
      if (audio_st->current_audio && audio_st->current_audio->underruns)
         __len = video_driver_stat_appendf(stat_text, __len,
               " -Dropped:%8u\n", (unsigned)audio_driver_get_underruns());

      __len = video_driver_stat_appendf(stat_text, __len,
            "LATENCY\n"
            " Core:       %5.2f ms\n",
            runloop_st->core_run_time / 1000.0f);

      if (video_info->scanline_sync)
         __len = video_driver_stat_appendf(stat_text, __len,
               " Scanline:    %4u\n"
               " -Total:      %4u\n"
               " -Offset/Hold:%u/%u\n",
               video_st->scanline[SCANLINE_TARGET],
               video_st->scanline[SCANLINE_TOTAL],
               video_st->scanline[SCANLINE_OFFSET],
               video_st->scanline[SCANLINE_HOLD]);

      /* Which sources held the loop on the last frame, with the
       * measured rate; the same string System Information shows. */
      if (__len < VIDEO_STAT_TEXT_SIZE - 1)
      {
         char *text = stat_text;
         strlcpy_append(text, VIDEO_STAT_TEXT_SIZE, &__len, " Pacing: ");
         __len += runloop_pace_string(text + __len, VIDEO_STAT_TEXT_SIZE - __len);
         strlcpy_append(text, VIDEO_STAT_TEXT_SIZE, &__len, "\n");
         if (settings->uints.video_driver_pacing && __len < VIDEO_STAT_TEXT_SIZE - 1)
         {
            strlcpy_append(text, VIDEO_STAT_TEXT_SIZE, &__len, " Driver Pacing: ");
            __len += runloop_driver_pacing_string(text + __len,
                  VIDEO_STAT_TEXT_SIZE - __len);
            strlcpy_append(text, VIDEO_STAT_TEXT_SIZE, &__len, "\n");
         }
      }

#ifdef HAVE_THREADS
      {
         uint64_t repeats;
         bool display_phase;
         if (video_thread_presenter_stats(&repeats, &display_phase))
            __len = video_driver_stat_appendf(stat_text, __len,
                  " Repeat:     %llu (%s phase)\n",
                  (unsigned long long)repeats,
                  display_phase ? "display" : "timer");
      }
      {
         bool display_pacing;
         retro_time_t core_time, render_time;
         if (     video_thread_pacing_stats(&display_pacing, &core_time, &render_time)
               && display_pacing)
            __len = video_driver_stat_appendf(stat_text, __len,
                  " Core Start:  Display (core %.2f ms, render %.2f ms)\n",
                  core_time / 1000.0f, render_time / 1000.0f);
      }
      {
         /* How long the driver's present waits for the display, where
          * the driver says: time the render figure does not count, and
          * the place a frame's lateness shows - a wait of most of a
          * period is a frame that missed its vblank, or a queue. */
         retro_time_t wait;
         if (video_thread_present_wait_stats(&wait) && wait > 0)
            __len = video_driver_stat_appendf(stat_text, __len,
                  " Swap Wait:  %5.2f ms for the display\n",
                  wait / 1000.0f);
      }
      {
         /* What the present waited for ahead of the display: the
          * frame's own fence, waited out before presenting for a
          * hardware core under the wrapper, and the queue lock a core
          * submitting from its own thread may hold. */
         retro_time_t fence, lock;
         if (video_thread_present_sync_stats(&fence, &lock))
            __len = video_driver_stat_appendf(stat_text, __len,
                  " Present:    %5.2f ms frame fence, %5.2f ms queue lock\n",
                  fence / 1000.0f, lock / 1000.0f);
      }
      {
         retro_time_t lat_avg, lat_max;
         bool lat_display;
         if (video_thread_latency_stats(&lat_avg, &lat_max, &lat_display))
            __len = video_driver_stat_appendf(stat_text, __len,
                  " Latency:    %5.2f ms to vblank%s (worst %.2f ms, last 2 s)\n",
                  lat_avg / 1000.0f,
                  lat_display ? "" : " (est.)",
                  lat_max / 1000.0f);
      }
      {
         /* How old the input is that the frame on screen was made
          * from: from the poll that read the devices to that frame's
          * present. The line above starts at the core's handover; this
          * one starts earlier by however long the core ran after it
          * polled, which is what the poll mode changes. */
         retro_time_t in_avg, in_max;
         if (video_thread_input_age_stats(&in_avg, &in_max))
            __len = video_driver_stat_appendf(stat_text, __len,
                  " Input age:  %5.2f ms poll to vblank (worst %.2f ms, last 2 s)\n",
                  in_avg / 1000.0f,
                  in_max / 1000.0f);
      }
      {
         static const char *const grants[] = {
            NULL, "-", "no", "high", "MMCSS" };
         unsigned g = (unsigned)audio_driver_get_thread_grant();
         __len += thread_elevation_status(stat_text + __len,
               VIDEO_STAT_TEXT_SIZE - __len,
               g < ARRAY_SIZE(grants) ? grants[g] : NULL);
      }
#endif

      if (video_st->frame_delay_target > 0)
         __len = video_driver_stat_appendf(stat_text, __len,
               " Frame Delay:%2u.00 ms\n"
               " -Target:    %2u.00 ms\n"
               " -Idle:      %5.2f ms\n"
               " -Reserve:   %5.2f ms\n",
               video_st->frame_delay_effective,
               video_st->frame_delay_target,
               (1000.0f / video_info->refresh_rate) - video_st->frame_delay_effective - (runloop_st->core_run_time / 1000.0f),
               video_st->frame_time_reserve / 1000.0f);

      if (video_info->runahead && !video_info->runahead_second_instance)
         __len = video_driver_stat_appendf(stat_text, __len,
               " Run-Ahead: %u SinInst\n",
               video_info->runahead_frames);
      else if (video_info->runahead && video_info->runahead_second_instance)
         __len = video_driver_stat_appendf(stat_text, __len,
               " Run-Ahead: %u SecInst\n",
               video_info->runahead_frames);
      else if (video_info->preemptive_frames)
         __len = video_driver_stat_appendf(stat_text, __len,
               " Run-Ahead: %u Preempt\n",
               video_info->runahead_frames);

      /* Tracked length of stat_text; consumed by driver frame()
       * callbacks instead of strlen on every frame. */
      video_info->stat_text     = stat_text;
      video_info->stat_text_len = __len;
   }
}


/* Write decimal digits directly into the status line. If a long
 * translated label leaves little space, retain the leading digits. */
static INLINE size_t video_status_frame_count(char *dst, size_t capacity,
      uint64_t count)
{
   uint64_t n = count;
   size_t digits = 1;
   size_t len;

   if (!capacity)
      return 0;
   /* Shorten the chain of dependent divisions for the digit count. */
   while (n >= 10000)
   {
      n /= 10000;
      digits += 4;
   }
   digits += (n >= 1000) + (n >= 100) + (n >= 10);
   while (digits >= capacity)
   {
      count /= 10;
      digits--;
   }
   len = digits;
   dst[len] = '\0';
   while (digits)
   {
      dst[--digits] = (char)('0' + count % 10);
      count /= 10;
   }
   return len;
}

/* The clock of the status text. Formatted anew once per minute or half
 * second and off by default: kept out of the frame's own code. */
static VIDEO_NOINLINE const char *video_status_time(unsigned time_show,
      retro_time_t new_time, size_t *len)
{
   static char time_text[64];
   static size_t time_len;
   static retro_time_t next_time_update;
   static unsigned time_show_last_format;
   time_t time_;

   if (   !next_time_update
       || (new_time >= next_time_update)
       || time_show != time_show_last_format)
   {
      struct tm tm_;
      retro_time_t time_update_interval = 0;

      time(&time_);

      time_show_last_format = time_show;
      rtime_localtime(&time_, &tm_);

      switch (time_show)
      {
         case TIME_SHOW_HM:
            time_len = strftime(time_text, sizeof(time_text), "%H:%M", &tm_);
            time_update_interval = (60 - tm_.tm_sec) * 1000000;
            break;
         case TIME_SHOW_HMS:
            time_len = strftime(time_text, sizeof(time_text), "%H:%M:%S", &tm_);
            time_update_interval = 500000;
            break;
         case TIME_SHOW_HM_AMPM:
            time_len = strftime_am_pm(time_text, sizeof(time_text), "%I:%M %p", &tm_);
            time_update_interval = (60 - tm_.tm_sec) * 1000000;
            break;
         case TIME_SHOW_HMS_AMPM:
            time_len = strftime_am_pm(time_text, sizeof(time_text), "%I:%M:%S %p", &tm_);
            time_update_interval = 500000;
            break;
      }

      time_text[sizeof(time_text) - 1] = '\0';
      if (!time_len)
         time_text[0] = '\0';
      next_time_update = new_time + time_update_interval;
   }
   *len = time_len;
   return time_text;
}

/* The memory figures of the status text, on their tick */
static VIDEO_NOINLINE size_t video_status_memory(char *mem_text,
      size_t mem_text_size)
{
   /* Both are snapshots of a machine that moves underneath
    * them, and a platform with no accounting of its own has to
    * probe for the free figure, so the pair can disagree.
    * Subtracting unsigned without checking turned any such
    * disagreement into a number in the trillions of MB. */
   uint64_t total_memory = mem_stats_total();
   uint64_t free_memory  = mem_stats_free();
   uint64_t used_memory  = (total_memory > free_memory)
                         ? (total_memory - free_memory)
                         : 0;
   int written = snprintf(mem_text, mem_text_size, "MEM: %.2f/%.2fMB",
         used_memory  / (1024.0f * 1024.0f),
         total_memory / (1024.0f * 1024.0f));
   return (size_t)written < mem_text_size
         ? (size_t)written : strlen(mem_text);
}

/* Keep the stored byte count, even when a long field fills the line.
 * Leave off the separator if there is no room for any following text. */
static INLINE size_t video_status_append(char *dst, size_t capacity,
      size_t used, const char *field, size_t len)
{
   if (!len || used >= capacity)
      return used;
   if (used)
   {
      if (capacity - used <= 5)
         return used;
      memcpy(dst + used, " || ", 4);
      used += 4;
   }
   if (len >= capacity - used)
      len = capacity - used - 1;
   memcpy(dst + used, field, len);
   dst[used + len] = '\0';
   return used + len;
}

/* The frame time measured from the display: the delta between
 * consecutive reported presents is the display's period with the
 * core's cadence and the loop's own jitter removed. A report that has
 * not moved (compositor bypassed, driver cannot say yet) leaves the
 * loop measurement, @frame_time, in place. Where the driver says which
 * frame a report is of, two reports are that many frames apart: its
 * reports come late and several at a time, and the delta is spread
 * over the frames between. Kept out of the frame function's body: it
 * runs only when the setting asks for it. */
static VIDEO_NOINLINE retro_time_t video_driver_frame_time_from_display(
      video_driver_state_t *video_st, retro_time_t frame_time)
{
   retro_time_t present   = video_st->poke->get_last_present_time(
         video_st->data);
   uint32_t present_frame = video_st->poke->get_last_present_frame
      ? video_st->poke->get_last_present_frame(video_st->data) : 0;

   video_st->frame_time_from_display = false;
   if (present <= 0)
      return frame_time;
   /* Not across a change of who reports: a counted report and an
    * uncounted one are from different sources */
   if (     video_st->last_present_time > 0
         && present > video_st->last_present_time
         && !present_frame == !video_st->last_present_frame)
   {
      uint32_t frames = present_frame
         ? present_frame - video_st->last_present_frame : 1;
      if (frames)
      {
         frame_time = (present - video_st->last_present_time) / frames;
         video_st->frame_time_from_display = true;
      }
   }
   video_st->last_present_time  = present;
   video_st->last_present_frame = present_frame;
   return frame_time;
}

static VIDEO_NOINLINE size_t video_status_extra(
      const video_frame_info_t *video_info, runloop_state_t *runloop_st,
      retro_time_t new_time, char *status_text, size_t capacity,
      size_t _len, const char **status_line)
{
   /* Add core status message to status text */
   if (video_info->core_status_msg_show)
   {
      /* core_status_msg is main-thread state, like the message
       * queue: this decay, the SET_MESSAGE_EXT writer and the
       * off-main deferral's drain all run here. */

      /* Check whether duration timer has elapsed */
      runloop_st->core_status_msg.duration -= anim_get_ptr()->delta_time;

      if (runloop_st->core_status_msg.duration < 0.0f)
      {
         runloop_st->core_status_msg.str[0]   = '\0';
         runloop_st->core_status_msg.priority = 0;
         runloop_st->core_status_msg.duration = 0.0f;
         runloop_st->core_status_msg.len      = 0;
      }
      else
      {
         const char *core_text = runloop_st->core_status_msg.str;
         _len = video_status_append(status_text, capacity,
               _len, core_text, runloop_st->core_status_msg.len);
      }
   }

   if (video_info->time_show)
   {
      size_t time_len;
      const char *time_text = video_status_time(video_info->time_show,
            new_time, &time_len);

      if (!_len)
      {
         *status_line = time_text;
         _len        = time_len;
      }
      else
         _len = video_status_append(status_text, capacity,
               _len, time_text, time_len);
   }
   return _len;
}

static bool video_driver_frame_present(const void *data, unsigned width,
      unsigned height, size_t pitch, unsigned repeat)
{
   /* Static: video_info leaves it no room in a 4 KiB frame. A repeat can
    * run inside a new frame, a transient one included, and a worker redraw
    * beside either */
   static char status_texts[3][256];
   char *status_text = status_texts[repeat == VIDEO_FRAME_TRANSIENT
      ? 0 : MIN(repeat, VIDEO_REPLAY_WORKER_REPEAT)];
   const char *status_line = status_text;
   unsigned dims        = VIDEO_SCALE_PACK(width, height);
   settings_t *settings = config_get_ptr();
   static char video_driver_msg[256];
   const char *frame_msg = "";
   static retro_time_t last_render_time;
   static retro_time_t curr_time;
   static retro_time_t fps_time;
   static uint64_t last_fps_count;
   /* Repeats Skip Duplicate Frames left off the display since the
    * FPS window opened; the window counts only what was shown */
   static unsigned fps_dupes_skipped;
   static uint64_t last_memory_count;
   static size_t fps_memory_len;
   static char fps_text[16];
   static float last_fps, frame_time;
   /* Initialise 'last_frame_duped' to 'true'
    * to ensure that the first frame is rendered */
   static bool last_frame_duped   = true;
   bool render_frame              = true;
   bool consumed                  = false;
   bool worker_redraw             = repeat == VIDEO_REPLAY_WORKER_REPEAT
                                  || repeat == VIDEO_REPLAY_WORKER_UPLOAD;
   bool dupe_skipped              = false;
   bool convert_deferred          = false;
   bool convert_lent              = false;
   retro_time_t new_time;
   retro_time_t render_frame_time = 0;
   retro_perf_tick_t new_mark;
   video_frame_info_t video_info;
   size_t _len                    = 0;
   unsigned core_dims;
   unsigned view_dims;
#if defined(HAVE_VIDEO_FILTER) && defined(HAVE_THREADS)
   bool filter_deferred           = false;
#endif
#ifdef HAVE_VIDEO_FILTER
   bool filter_lent               = false;
#endif
   video_driver_state_t *video_st = &video_driver_st;
   const video_driver_t *vid      = video_st->current_video;
   runloop_state_t *runloop_st    = runloop_state_get_ptr();
   unsigned int rotation          = retroarch_get_rotation();
   const enum retro_pixel_format
      video_driver_pix_fmt        = video_st->pix_fmt;

   bool runloop_idle              = (runloop_st->flags & RUNLOOP_FLAG_IDLE) ? true : false;
   bool video_driver_active       = (video_st->main_flags   & VIDEO_FLAG_ACTIVE) ? true : false;
   bool menu_is_alive             = false;
#if defined(HAVE_GFX_WIDGETS)
   dispgfx_widget_t *p_dispwidget = dispwidget_get_ptr();
   bool widgets_active            = p_dispwidget->active;
#endif
   recording_state_t *recording_st= recording_state_get_ptr();

#ifdef HAVE_VIDEO_FILTER
   /* The same memory may hold another frame now, shown or not */
   if (repeat != true && !worker_redraw)
      video_st->state_kept        = NULL;
#endif

#ifdef HAVE_THREADS
   if (repeat == true && data && frame_cache_repeat_ticket)
   {
      enum video_thread_stock_replay stock =
         video_thread_stock_claim(frame_cache_repeat_ticket);
      if (stock == VIDEO_THREAD_STOCK_IN_FLIGHT)
         return false;
      if (stock == VIDEO_THREAD_STOCK_REPEAT)
         data = NULL;
   }
#endif

   /* Per-frame catch-all publish of the viewport-parameter snapshot
    * (main thread; plain settings toggles land within a frame, the
    * ordered publishes in set_rotation/set_aspect_ratio land before
    * their consumers). */
   if (!worker_redraw)
      video_driver_publish_vp_params();

   status_text[0]                 = '\0';

   if (!video_driver_active)
      return false;

   /* The frame's time: the iteration's reading moved on to this
    * instant, or a reading of its own outside an iteration */
   if (runloop_st->iter_time)
   {
      new_mark                   = CPU_FEATURES_MARK();
      new_time                   = RUNLOOP_NOW(runloop_st, new_mark);
   }
   else
   {
      new_time                   = cpu_features_get_time_usec();
      new_mark                   = CPU_FEATURES_MARK_WITH(new_time);
   }
   runloop_st->core_run_time     = new_time - runloop_st->core_run_time;

   if (     runloop_st->flags & RUNLOOP_FLAG_PAUSED
         || runloop_st->core_run_time > runloop_st->core_runtime_last)
      runloop_st->core_run_time     = 0;

   if (data && data != RETRO_HW_FRAME_BUFFER_VALID && video_st->movie_frame)
      video_driver_movie_clear();

   core_dims = dims;

   video_driver_build_info_base(&video_info);
   video_info.frame_repeat = repeat == true || repeat == VIDEO_REPLAY_WORKER_REPEAT;
   video_info.frame_time  = new_time;
   video_info.frame_mark  = new_mark;
   recording_gpu_frame_info(&video_info, true);
#ifdef HAVE_OPENXR
   /* The eyes the core drew this frame from, for the drawing thread */
   video_info.vr_give = video_driver_vr_give_take();
#endif

#ifdef HAVE_MENU
   menu_is_alive = (video_info.menu_st_flags & MENU_ST_FLAG_ALIVE) ? true : false;
#endif

   /* Take target refresh rate as initial FPS value instead of 0.00 */
   if (!last_fps)
      last_fps = video_info.refresh_rate;

   /* The fast-forward frameskip's decision, made before the core ran
    * (video_driver_ff_frameskip_decide), or here for a frame no
    * decision waits for. Always rendered regardless:
    * - The menu is open
    * - The last frame was NULL and the
    *   current frame is not (i.e. if core was
    *   previously sending duped frames, ensure
    *   that the next frame update is captured) */
   if (!worker_redraw)
   {
      if (!(video_st->main_flags & VIDEO_FLAG_FF_DECIDED))
         video_driver_ff_frameskip_decide(new_time);
      video_st->main_flags &= ~VIDEO_FLAG_FF_DECIDED;
      if (     video_info.input_driver_nonblock_state
            && video_info.fastforward_frameskip
            && !( menu_is_alive
               || (last_frame_duped && !!data))
         )
      {
         render_frame = !(video_st->main_flags & VIDEO_FLAG_FF_SKIP_FRAME);
         /* A turn spent on a dupe leaves the next real frame to the rule
          * above, so a core that skips rendering on the hint must render it */
         if (render_frame && !data)
            video_st->main_flags |=  VIDEO_FLAG_FF_FRAME_OWED;
      }
      else
      {
         video_st->ff_nonblock_active = 0;
         video_st->ff_accumulator     = 0;
      }
      if (data)
         video_st->main_flags &= ~VIDEO_FLAG_FF_FRAME_OWED;
      last_frame_duped = !data;
   }

   /* Skip Duplicate Frames: a repeat from the core is left unpresented,
    * so the display gets the content's own rate. Only a repeat the core
    * sent, not the cached frame sent again for pause or the menu, and
    * not where the presents themselves are the effect: Black Frame
    * Insertion, shader sub-frames, the threaded presenter's repeats or
    * a headset's interval. The hold tells the runloop to pace these
    * iterations itself (runloop_pace_dupe_skip_engages). */
   if (     !data
         && render_frame
         && settings->bools.video_skip_dupe_frames
         && !repeat
         && !menu_is_alive
         && !video_info.input_driver_nonblock_state
         && !video_info.black_frame_insertion
         && video_info.shader_subframes <= 1
         && !video_st->headset_interval
#ifdef HAVE_THREADS
         && !(   video_st->thread_wrapper_active
              && video_info.threaded_present_repeat)
#endif
      )
   {
      render_frame               = false;
      video_st->dupe_skip_hold   = VIDEO_DUPE_SKIP_HOLD;
      dupe_skipped               = true;
   }
   else if (video_st->dupe_skip_hold && !repeat)
      video_st->dupe_skip_hold--;

   /* Cache skipped software too. A redraw must never read packed
    * pixels whose geometry may still be in flight to the backend. */
   if (!repeat)
   {
      bool mapped = false;
#ifdef HAVE_THREADS
      if (video_st->thread_wrapper_active && data && data != RETRO_HW_FRAME_BUFFER_VALID
            && (video_st->views.num_views
               || settings->uints.video_split_screens != VIDEO_SPLIT_SCREENS_OFF))
      {
         const video_views_map_t *map = video_st->views.num_views
            ? &video_st->views
            : video_driver_views_split(video_st, settings, dims, true);
         if (map->num_views && video_views_fit_frame(map, dims))
         {
            gfx_ctx_flags_t flags;
            flags.flags = 0;
            video_context_driver_get_flags(&flags);
            mapped = BIT32_GET(flags.flags, GFX_CTX_FLAGS_VIDEO_VIEWS);
         }
      }
#endif
      video_driver_cached_frame_publish_state(video_st->movie_frame && !data
            ? RETRO_HW_FRAME_BUFFER_VALID : data, dims, pitch,
            !render_frame && data && data != RETRO_HW_FRAME_BUFFER_VALID, mapped);
#ifdef HAVE_THREADS
      if (video_st->thread_wrapper_active && !render_frame && data
            && data != RETRO_HW_FRAME_BUFFER_VALID && !mapped
            && video_driver_pix_fmt != RETRO_PIXEL_FORMAT_0RGB1555
#ifdef HAVE_VIDEO_FILTER
            && !video_st->state_filter
#endif
            )
         video_thread_stock_offer(data, dims, pitch, frame_cache_state());
#endif
   }

   /* What the shader chains read as FrameTimeDelta, from the reading
    * taken at the top of this function. Measured between the frames
    * the driver is handed, so a frame dropped by fast-forward
    * frameskip does not shorten it, and zero until there is a
    * previous one to measure against. */
   if (render_frame && !worker_redraw)
   {
      retro_atomic_store_relaxed_int(&video_st->frame_time_delta_us,
            last_render_time ? (int)(unsigned)(new_time - last_render_time) : 0);
      last_render_time              = new_time;
   }

   if (
            video_st->scaler_ptr
         && data
         && (video_driver_pix_fmt == RETRO_PIXEL_FORMAT_0RGB1555)
         && (data != RETRO_HW_FRAME_BUFFER_VALID)
         && (render_frame || (recording_st->data
               && recording_st->driver && recording_st->driver->push_video))
#ifdef HAVE_THREADS
         && !video_driver_convert_on_worker(video_st, recording_st,
               VIDEO_THREAD_CONVERT_0RGB1555)
#endif
      )
   {
      if (video_driver_convert_at_present(video_st, vid, recording_st,
               render_frame, pitch))
         convert_deferred = true;
      else
      {
         video_pixel_frame_scale(
               video_st->scaler_ptr->scaler,
               video_st->scaler_ptr->scaler_out,
               data, width, height, pitch);
         data                = video_st->scaler_ptr->scaler_out;
         pitch               = video_st->scaler_ptr->scaler->out_stride;
      }
   }

   /* XRGB2101010 fallback: if the active video driver cannot present a native
    * 10-bit source surface, transparently narrow to XRGB8888 before the driver
    * sees the frame. A driver that advertises GFX_CTX_FLAGS_SCREEN_10BPC_SOURCE
    * takes the packed 10-bit frame directly and this branch is skipped, but
    * for a CPU filter, which has 8 bits a channel. */
   if (
            (video_driver_pix_fmt == RETRO_PIXEL_FORMAT_XRGB2101010)
         && data
         && (data != RETRO_HW_FRAME_BUFFER_VALID)
         && (render_frame || (recording_st->data
               && recording_st->driver && recording_st->driver->push_video))
         && !video_driver_shows_10bit(video_st)
#ifdef HAVE_THREADS
         && !video_driver_convert_on_worker(video_st, recording_st,
               VIDEO_THREAD_CONVERT_XRGB2101010)
#endif
      )
   {
      if (video_driver_convert_at_present(video_st, vid, recording_st,
               render_frame, pitch))
         convert_deferred = true;
      else
      {
         size_t      conv_pitch = pitch;
         const void *converted  = video_driver_convert_xrgb2101010(
               video_st, data, dims, pitch,
               &conv_pitch);
         if (converted)
         {
            data  = converted;
            pitch = conv_pitch;
         }
      }
   }

   /* A worker redraw presents the existing frame. Leave the producer's
    * sample history, title, status timers and pending widget text alone. */
   if (worker_redraw)
      goto status_done;

   /* Get the amount of frames per seconds. */
   if (video_st->frame_count)
   {
      unsigned fps_update_interval              = video_info.fps_update_interval;
      unsigned memory_update_interval           = video_info.memory_update_interval;
      frame_time                                = new_time - fps_time;
      fps_time                                  = new_time;

      /* From the display rather than the frame loop, when asked and
       * when something can report it. Not under the threaded wrapper:
       * the video thread owns the query there, and this thread's frame
       * boundaries are not presents. */
      if (     settings->bools.video_frame_time_sample_from_display
            && !video_driver_thread_wrapper_active()
            && video_st->poke
            && video_st->poke->get_last_present_time)
         frame_time = video_driver_frame_time_from_display(video_st,
               frame_time);
      else
      {
         video_st->last_present_time       = 0;
         video_st->last_present_frame      = 0;
         video_st->frame_time_from_display = false;
      }

      /* Frame-time sampling.  Two modes:
       *
       *   1. Legacy (default; video_frame_time_sample_gated == false):
       *      sample every frame, substituting frame_time_target for
       *      fast-forward and startup frames.  This is the historical
       *      behaviour the reset toggles (Reset After Save State / Load
       *      State / Fast-Forward) were designed around -- the buffer
       *      accumulates contamination from menu sleep, blocking I/O,
       *      pause transitions, etc., and the toggles offer one-shot
       *      drains for known contaminators.
       *
       *   2. Gated (opt-in; video_frame_time_sample_gated == true):
       *      skip the write entirely when we're not in a steady-state
       *      that the buffer is supposed to be measuring.  The ring
       *      retains its last N clean samples; samples taken during
       *      menu, pause, fast-forward, or with frame_time outside a
       *      sanity envelope are not written and frame_time_count is
       *      not advanced.  The reset toggles become redundant under
       *      this mode since contamination never enters the buffer.
       *
       * Both modes still record the dropped-frame counter below
       * (separate from the rate-estimation buffer).
       */
      if (settings->bools.video_frame_time_sample_gated)
      {
         /* The clean-sample predicate.  Inline rather than factored
          * out so all conditions are visible in one place. */
         bool sample_clean    = true;
         retro_time_t expected_us = (retro_time_t)video_info.frame_time_target;

         /* Startup warmup (same threshold the legacy path uses for
          * its substitution; here we just skip instead of substituting). */
         if (video_st->frame_count < 8)
            sample_clean      = false;
         /* Fast-forward / rewind: deltas are tiny and meaningless
          * for refresh estimation. */
         else if (video_info.input_driver_nonblock_state)
            sample_clean      = false;
         /* Paused: no new core advancement, only menu/cached_frame
          * replays. */
         else if (runloop_st->flags & RUNLOOP_FLAG_PAUSED)
            sample_clean      = false;
         /* Menu with libretro paused: only menu replays are firing,
          * pace reflects menu throttle (sleep / vsync), not core.
          * Menu with content actively running behind it (overlay-
          * menu, menu_pause_libretro == false) is still a valid
          * sample of core cadence and is allowed through. */
         else if (    menu_is_alive
                  &&  settings->bools.menu_pause_libretro)
            sample_clean      = false;
         /* Sanity envelope on the delta itself: reject anything
          * obviously outside steady-state.  Catches blocking I/O
          * gaps (save/load state, content boot, shader compile)
          * that don't have a per-frame flag we can check. */
         else if (expected_us > 0
                  && (   frame_time > expected_us * 2
                      || frame_time < expected_us / 2))
            sample_clean      = false;

         if (sample_clean)
         {
            unsigned write_index                      = video_st->frame_time_count++
                                                     & (MEASURE_FRAME_TIME_SAMPLES_COUNT - 1);
            video_st->frame_time_samples[write_index] = frame_time;
         }
         /* else: skip the write, don't advance count.  Ring keeps
          * its last N clean samples; statistics computed over them
          * remain meaningful even though the loop has been doing
          * other things since. */
      }
      else
      {
         /* Legacy path -- unchanged from pre-gating behaviour. */
         unsigned write_index                      = video_st->frame_time_count++
                                                  & (MEASURE_FRAME_TIME_SAMPLES_COUNT - 1);
         /* Don't let fast-forward frame times and startup hiccups to skew the stats */
         video_st->frame_time_samples[write_index] = (  video_info.input_driver_nonblock_state
                                                     || video_st->frame_count < 8)
                                                      ? video_info.frame_time_target : frame_time;
      }

      /* Try to count dropped frames */
      if (     video_st->frame_count > 8
            && !menu_is_alive)
      {
         float frame_time_av_info = 1000000.0f / video_st->av_info.timing.fps;

         if (     (frame_time > frame_time_av_info * 1.75f)
               || (runloop_st->core_run_time > frame_time_av_info * 1.5f)
            )
            video_st->frame_drop_count++;
      }

      if (video_info.fps_show)
      {
         /* last_fps moves once per fps_update_interval; format it
          * then, not on every frame in between. */
         static size_t fps_len;
         static float fps_text_val = -1.0f;
         if (last_fps != fps_text_val)
         {
            int written = snprintf(fps_text, sizeof(fps_text), "FPS: %6.2f", last_fps);
            fps_len = (size_t)written < sizeof(fps_text)
                  ? (size_t)written : strlen(fps_text);
            fps_text_val = last_fps;
            fps_memory_len = 0;
         }
         /* Borrow the FPS prefix for the cached FPS + memory line. */
         if (video_info.framecount_show || video_info.core_status_msg_show
               || video_info.time_show)
            memcpy(status_text, fps_text, fps_len + 1);
         else
            status_line = fps_text;
         _len = fps_len;
      }

      if (video_info.framecount_show)
      {
         /* Borrow the translation table entry until the language changes. */
         static const char *label;
         static size_t label_len;
         static unsigned label_generation;
         unsigned generation = msg_hash_get_generation();

         if (label_generation != generation)
         {
            label            = msg_hash_to_str(MSG_FRAMES);
            label_len        = strlen(label);
            label_generation = generation;
         }
         _len = video_status_append(status_text, sizeof(status_texts[0]),
               _len, label, label_len);
         if (sizeof(status_texts[0]) - _len > 3)
         {
            status_text[_len++] = ':';
            status_text[_len++] = ' ';
            _len += video_status_frame_count(status_text + _len,
                  sizeof(status_texts[0]) - _len, video_st->frame_count);
         }
      }

      if (video_info.memory_show)
      {
         /* The figures move once per memory_update_interval; the
          * text is formatted on that tick and copied in between. */
         static char mem_text[48];
         static size_t mem_len;

         if (     (video_st->frame_count - last_memory_count) >= memory_update_interval
               || !mem_text[0])
         {
            mem_len           = video_status_memory(mem_text, sizeof(mem_text));
            last_memory_count = video_st->frame_count;
            fps_memory_len    = 0;
         }

         /* Both fields can stay unchanged for many frames. Invalidate
          * on either refresh, even while the other field is hidden. */
         if (status_line == fps_text)
         {
            static char combined[sizeof(fps_text) + 4 + sizeof(mem_text)];
            if (!fps_memory_len)
            {
               memcpy(combined, status_line, _len + 1);
               fps_memory_len = video_status_append(combined,
                     sizeof(combined), _len, mem_text, mem_len);
            }
            status_line = combined;
            _len        = fps_memory_len;
         }
         else if (!_len && !video_info.core_status_msg_show && !video_info.time_show)
         {
            status_line = mem_text;
            _len        = mem_len;
         }
         else
            _len = video_status_append(status_text, sizeof(status_texts[0]),
                  _len, mem_text, mem_len);
      }

      if ((video_st->frame_count - last_fps_count) >= fps_update_interval)
      {
         size_t __len;
         char *title;
         last_fps = TIME_TO_FPS(curr_time, new_time,
               video_st->frame_count - last_fps_count - fps_dupes_skipped);

         /* Under the mailbox the title is assembled in a slot no
          * other thread can see until video_title_publish()
          * exchanges it in; under the lock protocol the assembly
          * runs inside display_lock so the video thread cannot copy
          * a title halfway through being assembled. */
         VIDEO_TITLE_LOCK(video_st);
         title = VIDEO_TITLE_SCRATCH(video_st);
         __len = video_st->title_buf_len;
         memcpy(title, video_st->title_buf, __len + 1);

         __len = video_status_append(title, VIDEO_WINDOW_TITLE_LEN,
               __len, status_line, _len);
         video_title_publish(video_st, __len);
         VIDEO_TITLE_UNLOCK(video_st);

         curr_time                  = new_time;
         last_fps_count             = video_st->frame_count;
         fps_dupes_skipped          = 0;
      }
   }
   else
   {
      curr_time = fps_time = new_time;
      last_fps_count = 0;
      fps_dupes_skipped = 0;
      last_memory_count = 0;

      VIDEO_TITLE_LOCK(video_st);
      memcpy(VIDEO_TITLE_SCRATCH(video_st), video_st->title_buf,
            video_st->title_buf_len + 1);
      video_title_publish(video_st, video_st->title_buf_len);
      VIDEO_TITLE_UNLOCK(video_st);

      status_text[0] = '\0';
   }

   /* This call is counted from frame_count in the window it opens or
    * continues, so its skip is too */
   fps_dupes_skipped += dupe_skipped;

   if (video_info.core_status_msg_show || video_info.time_show)
      _len = video_status_extra(&video_info, runloop_st, new_time,
            status_text, sizeof(status_texts[0]), _len, &status_line);

status_done:
   /* Slightly messy code,
    * but we really need to do processing before blocking on VSync
    * for best possible scheduling.
    */
   if (
         (
#ifdef HAVE_VIDEO_FILTER
             !video_st->state_filter
          ||
#endif
             !video_info.post_filter_record
          || !data
          || video_st->record_gpu_size
         ) && recording_st->data
           && recording_st->driver
           && recording_st->driver->push_video)
      recording_dump_frame(
            data, dims, pitch, runloop_idle, runloop_st->perfcnt_enable);

#ifdef HAVE_VIDEO_FILTER
   if (     settings->bools.video_filter_enable
         && render_frame
         && data
         && video_st->state_filter
#ifdef HAVE_THREADS
         && !(filter_deferred = video_driver_filter_on_worker(video_st,
               video_info.post_filter_record, recording_st))
#endif
      )
   {
      unsigned output_dims  = 0;
      unsigned output_pitch = 0;
      void    *output       = NULL;

      rarch_softfilter_get_output_size(video_st->state_filter,
            &output_dims, dims);

      output_pitch = VIDEO_SCALE_W(output_dims) * video_st->state_out_bpp;
      /* A frame drawn again is filtered once more at most, into memory
       * that stays, which the driver then takes in once at most */
      if (!video_info.frame_repeat)
      {
         retro_atomic_store_release_size(&video_st->frame_cache_keeper,
               VIDEO_CACHE_KEEPER);
         if ((output = video_driver_filter_lend(video_st->poke,
                     video_st->data, output_dims, video_st->state_out_bpp,
                     &output_pitch, data, pitch, VIDEO_SCALE_H(dims),
                     (video_info.post_filter_record && recording_st->data)
                     || rarch_softfilter_reads_output(video_st->state_filter))))
            filter_lent = true;
         else
            retro_atomic_store_release_size(&video_st->frame_cache_keeper, 0);
      }
      if (!output)
         output    = video_st->state_buffer;

      if (     filter_lent
            || video_st->state_kept       != data
            || video_st->state_kept_dims  != dims
            || video_st->state_kept_pitch != pitch)
      {
         rarch_softfilter_process(video_st->state_filter,
               output, output_pitch,
               data, dims, pitch);
         if (!filter_lent
#ifdef HAVE_THREADS
               && !video_st->thread_wrapper_active
#endif
            )
         {
            video_st->state_kept       = data;
            video_st->state_kept_dims  = dims;
            video_st->state_kept_pitch = pitch;
         }
      }

      if (     video_info.post_filter_record
            && recording_st->data
            && recording_st->driver
            && recording_st->driver->push_video)
         recording_dump_frame(
               output, output_dims, output_pitch,
               runloop_idle, runloop_st->perfcnt_enable);

      data   = output;
      dims   = output_dims;
      pitch  = output_pitch;
   }
#endif

   /* A frame deferred to the worker is still raw here; scale the map to
    * the filter's output size. */
   view_dims = dims;
#if defined(HAVE_VIDEO_FILTER) && defined(HAVE_THREADS)
   if (filter_deferred)
      rarch_softfilter_get_output_size(video_st->state_filter,
            &view_dims, dims);
#endif
   video_driver_views_frame(video_st, settings, data, render_frame,
         core_dims, view_dims, new_time, &video_info, NULL);

   if (runloop_st->msg_queue_delay > 0)
      runloop_st->msg_queue_delay--;
   else if (runloop_st->notices.count)
   {
      /* If widgets are currently enabled, then
       * messages were pushed to the queue before
       * widgets were initialised - in this case, the
       * first item in the message queue should be
       * extracted and pushed to the widget message
       * queue instead */
#if defined(HAVE_GFX_WIDGETS)
      if (widgets_active)
      {
         const struct runloop_notice *notice = runloop_notice_take(&runloop_st->notices, true);
         gfx_widgets_push_notification(notice->msg, notice->len,
               roundf((float)notice->duration / 60.0f * 1000.0f), notice->category);
      }
      /* ...otherwise, just output message via
       * regular OSD notification text (if enabled) */
      else if (video_info.font_enable)
#else
      if (video_info.font_enable)
#endif
      {
         const struct runloop_notice *notice = runloop_notice_take(&runloop_st->notices, false);
         /* Hidden and skipped frames still count towards duration. */
         if (render_frame && !video_info.notifications_hidden
#if HAVE_MENU
               && !(video_info.menu_st_flags & MENU_ST_FLAG_SCREENSAVER_ACTIVE)
#endif
            )
         {
            size_t len = MIN(notice->len, sizeof(video_driver_msg) - 1);
            memcpy(video_driver_msg, notice->msg, len);
            video_driver_msg[len] = '\0';
            frame_msg = video_driver_msg;
         }
      }
   }

   if (render_frame && video_info.statistics_show)
      video_driver_frame_statistics(video_st, runloop_st, settings,
            &video_info, rotation, menu_is_alive, worker_redraw);

   if (video_info.scanline_sync && !video_info.input_driver_nonblock_state)
   {
      render_frame_time = cpu_features_get_time_usec() - new_time;
      video_driver_scanline_before_frame(video_st,
            video_info.frame_time_target, runloop_st->core_run_time + render_frame_time);
      /* Add the difference potential to wait time after frame */
      render_frame_time = cpu_features_get_time_usec() - new_time;
   }

   /* The vtable and the handle have independent lifetimes:
    * driver_uninit() releases video_st->data and leaves
    * current_video installed, and VIDEO_FLAG_ACTIVE is raised before
    * any video driver exists - retroarch_main_init() sets it, loads
    * the core through CMD_EVENT_CORE_INIT, and only reaches
    * drivers_init() after that. A frame produced anywhere inside
    * that window arrives here with no driver behind it, and every
    * driver's frame() dereferences its handle on entry, so the
    * handle is checked alongside the vtable and such a frame is
    * dropped instead of presented. VIDEO_FLAG_ACTIVE keeps its value
    * across the drop: no driver is a gap, not a failing driver, and
    * the next frame after drivers_init() presents normally. */
   if (render_frame && vid && vid->frame && video_st->data)
   {
#ifdef ANDROID
      video_driver_frame_t frame_cb =
            (video_st->main_flags & VIDEO_FLAG_STUB_FRAME)
            ? video_null.frame
            : vid->frame;
#else
      video_driver_frame_t frame_cb = vid->frame;
#endif
      video_info.current_subframe = 0;
#ifdef HAVE_VIDEO_WINDOWS
      /* The snapshot the driver's window layouts are drawn from; the
       * video thread stamps it under the wrapper */
      if (video_info.windows && !video_driver_thread_wrapper_active())
         video_st->windows_drawn = video_info.windows->serial;
#endif
#ifdef HAVE_THREADS
      /* The video thread owns and stamps this under the wrapper. */
      if (!video_st->thread_wrapper_active)
#endif
         video_info.swap_count    = video_st->swap_count;
#if defined(HAVE_THREADS) && defined(HAVE_GFX_WIDGETS)
      /* The worker that draws the widgets takes the panels' text with
       * the frame */
      else if (!worker_redraw && widgets_active
            && retro_atomic_load_relaxed_int(&p_dispwidget->worker))
      {
         gfx_widgets_status_text_to_frame(&video_info, status_line, _len);
         /* The worker owns this frame's copy. Skip direct delivery. */
         _len = 0;
      }
#endif
#ifdef HAVE_GFX_WIDGETS
      /* Under the wrapper the video thread answers this once it has
       * laid the widgets out */
      if (widgets_active
#ifdef HAVE_THREADS
            && !video_st->thread_wrapper_active
#endif
         )
         video_info.widgets_visible = gfx_widgets_visible(&video_info);
      if (video_info.camera_pip_only)
         video_info.widgets_visible = true;
#endif
      /* The text this frame draws is drawn inside the driver's frame -
       * on the video thread when it is threaded, which marks the frame
       * there instead */
      if (!VIDEO_DRIVER_IS_THREADED_INTERNAL(video_st))
         font_driver_frame_begin();
      if (convert_deferred)
      {
         unsigned convert_pitch = (unsigned)pitch;
         convert_lent = video_driver_convert_frame(video_st, video_st->poke,
               video_st->data, video_driver_pix_fmt, &data, dims,
               &convert_pitch, true);
         pitch = convert_pitch;
      }
      if (frame_cb(
               video_st->data, data, dims,
               video_st->frame_count, (unsigned)pitch,
               frame_msg,
               &video_info))
      {
         consumed = !video_info.frame_not_consumed;
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
         if (consumed
#ifdef HAVE_THREADS
               && !video_st->thread_wrapper_active
#endif
            )
            win32_window_reveal();
#endif
         if (!worker_redraw)
            video_st->main_flags |= VIDEO_FLAG_ACTIVE;
         if (repeat == true && !video_info.frame_repeat && consumed
#ifdef HAVE_THREADS
               && !video_st->thread_wrapper_active
#endif
               )
            video_driver_cached_frame_mark_drawn();
      }
      else if (!worker_redraw)
         video_st->main_flags &= ~VIDEO_FLAG_ACTIVE;

      if (convert_lent)
         retro_atomic_store_release_size(&video_st->frame_cache_keeper, 0);

#ifdef HAVE_VIDEO_FILTER
      if (filter_lent)
         retro_atomic_store_release_size(&video_st->frame_cache_keeper, 0);
#endif

#ifdef HAVE_THREADS
      /* Under the wrapper the video thread is the presenter and
       * advances the counter as it goes; this thread only pushed. */
      if (!video_st->thread_wrapper_active)
#endif
         video_st->swap_count += video_driver_presents_per_frame(&video_info);

      /* A frame has gone out, so fonts retired while it was being
       * built are one frame closer to being safe to release. Inside
       * this block rather than after it: render_frame is false when
       * the frame limiter skips, and a counter aged by a frame that
       * was never handed to the driver would release an atlas the
       * GPU could still be reading. */
      font_driver_free_pending(false);
   }

   video_st->frame_count++;

   /* Display the status text, with a higher priority. */
   if (  (   video_info.fps_show
          || video_info.framecount_show
          || video_info.memory_show
          || video_info.core_status_msg_show
          || video_info.time_show
         )
#if HAVE_MENU
       && !((video_info.menu_st_flags & MENU_ST_FLAG_SCREENSAVER_ACTIVE))
#endif
       && !video_info.notifications_hidden
       && _len
      )
   {
#if defined(HAVE_GFX_WIDGETS)
      if (widgets_active)
      {
#ifdef HAVE_THREADS
         /* The worker draws only the frames handed to it, and each
          * carries this text (gfx_widgets_status_text_to_frame()) */
         if (!retro_atomic_load_relaxed_int(&p_dispwidget->worker))
#endif
         {
            gfx_widgets_update_status(p_dispwidget, status_line, _len);
         }
      }
      else
#endif
      {
         /* _len was tracked accurately through the status_text
          * build above — no strlen needed. */
         runloop_msg_queue_push(status_line, _len, 2, 1, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      }
   }

#if defined(HAVE_MODELINE)
   /* trigger set resolution*/
   if (video_info.crt_switch_resolution)
   {
      unsigned native_width     = width;
      float source_hz           = video_st->core_hz;
      bool source_rotated       = (rotation & 1) != 0;
      bool dynamic_super_width  = false;
#if defined(HAVE_MENU)
      unsigned media_dims;
      float media_hz;
      if ((video_info.menu_st_flags & MENU_ST_FLAG_ALIVE)
            && config_get_ptr()->bools.media_player_crt_switch
            && menu_media_controls_display(&media_dims, &media_hz))
      {
         native_width = VIDEO_SCALE_W(media_dims);
         width = native_width;
         height = VIDEO_SCALE_H(media_dims);
         source_hz = media_hz;
         source_rotated = false;
      }
#endif

      retro_atomic_store_release_int(&video_st->crt_switching_active, 1);

      switch (video_info.crt_switch_resolution_super)
      {
         case 2560:
         case 3840:
         case 1920:
            width               = video_info.crt_switch_resolution_super;
            break;
         case 1:
            dynamic_super_width = true;
            break;
         default:
            break;
      }

      crt_switch_res_core(
            &video_st->crt_switch_st,
            native_width, VIDEO_SCALE_PACK(width, height),
            source_hz,
            source_rotated,
            video_info.crt_switch_resolution,
            video_info.crt_switch_center_adjust,
            video_info.crt_switch_porch_adjust,
            video_info.monitor_index,
            dynamic_super_width,
            video_info.crt_switch_resolution_super,
            video_info.crt_switch_hires_menu,
            config_get_ptr()->uints.video_aspect_ratio_idx,
            video_info.crt_switch_vert_adjust);
   }
   else if (!video_info.crt_switch_resolution)
#endif
      retro_atomic_store_release_int(&video_st->crt_switching_active, 0);

   if (video_info.scanline_sync && !video_info.input_driver_nonblock_state)
      video_driver_scanline_after_frame(video_st,
            video_info.frame_time_target, runloop_st->core_run_time + render_frame_time);
   return consumed;
}

static void video_driver_frame_inst(unsigned slot, const void *data,
      unsigned width, unsigned height, size_t pitch)
{
   CORE_INSTANCE_PROBE("video", NULL, slot);
#ifdef CORE_INSTANCE_HAVE_CONSOLES
   if (video_driver_st.session_consoles >= 2)
   {
      unsigned k                   = CORE_INSTANCE_SLOT_CONSOLE(slot);
      video_session_frame_t *frame = &video_driver_st.session_frames[k];
      /* a duplicate keeps the previous borrow, as does a frame that
       * run-ahead hides */
      if (data && (video_driver_st.main_flags & VIDEO_FLAG_ACTIVE))
      {
         /* its rectangles move at the next present */
         if (frame->width != width || frame->height != height)
            video_driver_st.session_map_dirty = true;
         frame->data   = data;
         frame->pitch  = pitch;
         frame->width  = width;
         frame->height = height;
         video_driver_st.session_fresh |= 1u << k;
         if (video_session_hw_active())
            video_session_hw_staged(k);
      }
      return;
   }
#endif
   video_driver_frame_present(data, width, height, pitch,
         video_driver_st.frame_repeat);
}

static unsigned video_driver_session_bpp(enum retro_pixel_format format)
{
   switch (format)
   {
      case RETRO_PIXEL_FORMAT_0RGB1555:
      case RETRO_PIXEL_FORMAT_RGB565:
         return sizeof(uint16_t);
      case RETRO_PIXEL_FORMAT_SCRGB_RGBA16F:
         return 4 * sizeof(uint16_t);
      default:
         break;
   }
   return sizeof(uint32_t);
}

static void video_driver_session_free_fallback(
      video_driver_state_t *video_st)
{
   if (!video_st->session_fallback)
      return;
   /* the cached frame may name it */
   video_driver_cached_frame_retire();
   free(video_st->session_fallback);
   video_st->session_fallback = NULL;
}

/* At the session frame's size, zeroed */
static void video_driver_session_alloc_fallback(
      video_driver_state_t *video_st)
{
   unsigned dims = video_st->session_frame_dims;

   video_driver_session_free_fallback(video_st);
   video_st->session_fallback_held  = 0;
   video_st->session_fallback_pitch = VIDEO_SCALE_W(dims)
         * video_driver_session_bpp(video_st->pix_fmt);
   /* consoles that draw with the GPU have no pixels here */
#ifdef CORE_INSTANCE_HAVE_CONSOLES
   if (video_session_hw_active())
      dims = 0;
#endif
   if (dims)
      video_st->session_fallback = calloc(VIDEO_SCALE_H(dims),
            video_st->session_fallback_pitch);
}

/* Leaves the consoles' maps: each sets its own as it loads */
void video_driver_session_begin(unsigned consoles)
{
   video_driver_state_t *video_st = &video_driver_st;

   memset(video_st->session_frames, 0, sizeof(video_st->session_frames));
   video_st->session_fresh     = 0;
   video_st->session_map_dirty = true;
   video_driver_session_alloc_fallback(video_st);
   video_st->session_consoles  = consoles;
}

void video_driver_session_end(void)
{
   video_driver_state_t *video_st = &video_driver_st;

   video_driver_session_free_fallback(video_st);
   video_st->session_fallback_pitch = 0;
   video_st->session_fallback_held  = 0;
   video_st->session_consoles       = 0;
   video_st->session_cell_dims      = 0;
   video_st->session_frame_dims     = 0;
   video_st->session_fresh          = 0;
   video_st->session_map_dirty      = false;
   memset(video_st->session_frames, 0, sizeof(video_st->session_frames));
   memset(video_st->session_origins, 0, sizeof(video_st->session_origins));
   memset(video_st->session_maps, 0, sizeof(video_st->session_maps));
   memset(video_st->session_aspects, 0, sizeof(video_st->session_aspects));
}

void video_driver_session_size(unsigned consoles, unsigned cell_dims)
{
   video_driver_state_t *video_st = &video_driver_st;

   video_st->session_cell_dims = cell_dims;
   video_views_session_cells(consoles, cell_dims,
         &video_st->session_frame_dims, video_st->session_origins);
   video_st->session_map_dirty = true;
   /* a re-pack, between iterations */
   if (video_st->session_consoles >= 2)
      video_driver_session_alloc_fallback(video_st);
}

bool video_driver_session_geometry(struct retro_game_geometry *geom)
{
   unsigned dims = video_driver_st.session_frame_dims;

   if (!dims)
      return false;
   geom->base_width   = VIDEO_SCALE_W(dims);
   geom->base_height  = VIDEO_SCALE_H(dims);
   geom->max_width    = geom->base_width;
   geom->max_height   = geom->base_height;
   geom->aspect_ratio = 0.0f;
   return true;
}

void video_driver_session_aspect(unsigned console,
      const struct retro_game_geometry *geom)
{
   video_driver_state_t *video_st = &video_driver_st;
   float aspect                   = geom->aspect_ratio;

   if (console >= VIDEO_SESSION_CONSOLES)
      return;
   /* 1:1 pixels when the core gives none, as a single game */
   if (aspect <= 0.0f && geom->base_height)
      aspect = (float)geom->base_width / (float)geom->base_height;
   /* a core can resend it every frame: a duplicate stays one */
   if (video_st->session_aspects[console] == aspect)
      return;
   video_st->session_aspects[console] = aspect;
   video_st->session_map_dirty        = true;
}

/* The session frame's target in memory the driver lends, asked and
 * checked as video_driver_convert_lend does; NULL when declined. No
 * keeper is held: the cached frame will lie in the lend, and the
 * driver's retire as it remakes or copies out that memory has to drop
 * it. */
static void *video_driver_session_lend(video_driver_state_t *video_st,
      unsigned dims, unsigned bpp, unsigned *pitch)
{
   struct retro_framebuffer fb;
   const video_poke_interface_t *poke = video_st->poke;
   recording_state_t *recording_st    = recording_state_get_ptr();
   /* a recording reads it back on this thread */
   bool read_back                     = recording_st->data
      && recording_st->driver && recording_st->driver->push_video;
   uintptr_t dst;
   size_t dst_size;
   unsigned k;

   if (     !poke || !poke->get_current_software_framebuffer
         || !video_st->data || !VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims)
         || (     video_st->pix_fmt != RETRO_PIXEL_FORMAT_XRGB8888
               && video_st->pix_fmt != RETRO_PIXEL_FORMAT_RGB565)
#ifdef HAVE_VIDEO_FILTER
         || (     video_st->state_filter
               && config_get_ptr()->bools.video_filter_enable)
#endif
      )
      return NULL;
   fb.data         = NULL;
   fb.width        = VIDEO_SCALE_W(dims);
   fb.height       = VIDEO_SCALE_H(dims);
   fb.pitch        = 0;
   fb.format       = RETRO_PIXEL_FORMAT_UNKNOWN;
   fb.access_flags = RETRO_MEMORY_ACCESS_WRITE
      | (read_back ? RETRO_MEMORY_ACCESS_READ : 0);
   fb.memory_flags = 0;
   if (     !poke->get_current_software_framebuffer(video_st->data, &fb)
         || !fb.data || fb.width != VIDEO_SCALE_W(dims)
         || fb.height != VIDEO_SCALE_H(dims)
         || fb.format != video_st->pix_fmt
         || fb.pitch < (size_t)VIDEO_SCALE_W(dims) * bpp
         || fb.pitch > INT_MAX || (fb.pitch & (bpp - 1))
         || ((uintptr_t)fb.data & (bpp - 1))
         || (read_back && !(fb.memory_flags & RETRO_MEMORY_TYPE_CACHED)))
      return NULL;
   dst      = (uintptr_t)fb.data;
   dst_size = fb.pitch * VIDEO_SCALE_H(dims);
   if (dst_size / VIDEO_SCALE_H(dims) != fb.pitch)
      return NULL;
   for (k = 0; k < video_st->session_consoles; k++)
   {
      const video_session_frame_t *frame = &video_st->session_frames[k];
      uintptr_t src   = (uintptr_t)frame->data;
      size_t src_size = frame->pitch * frame->height;
      if (     frame->data
            && (dst >= src ? dst - src < src_size : src - dst < dst_size))
         return NULL;
   }
   *pitch = (unsigned)fb.pitch;
   return fb.data;
}

/* Each console's last frame into its cell, clipped to it; the rest of
 * the frame zeroed, as a lend holds anything. The fallback (own) keeps
 * what was packed into it: its gaps stay zero from the allocation and
 * a cell in @keep already holds its console's frame. */
static void video_driver_session_pack(const video_driver_state_t *video_st,
      uint8_t *dst, size_t pitch, unsigned bpp, bool own, unsigned keep)
{
   unsigned frame_w = VIDEO_SCALE_W(video_st->session_frame_dims);
   unsigned frame_h = VIDEO_SCALE_H(video_st->session_frame_dims);
   unsigned cell_w  = VIDEO_SCALE_W(video_st->session_cell_dims);
   unsigned cell_h  = VIDEO_SCALE_H(video_st->session_cell_dims);
   unsigned y, k;

   for (y = 0; y < frame_h; y++, dst += pitch)
   {
      unsigned x = 0;
      for (k = 0; k < video_st->session_consoles; k++)
      {
         const video_session_frame_t *frame = &video_st->session_frames[k];
         unsigned ox  = (unsigned)VIDEO_POS_X(video_st->session_origins[k]);
         /* wraps above the cell */
         unsigned row = y
            - (unsigned)VIDEO_POS_Y(video_st->session_origins[k]);
         unsigned w   = 0;
         if (row >= cell_h)
            continue;
         if (keep & (1u << k))
         {
            x = ox + cell_w;
            continue;
         }
         if (!own)
            memset(dst + x * bpp, 0, (ox - x) * bpp);
         if (frame->data && row < frame->height)
         {
            w = MIN(frame->width, cell_w);
            memcpy(dst + ox * bpp,
                  (const uint8_t*)frame->data + row * frame->pitch,
                  w * bpp);
         }
         memset(dst + (ox + w) * bpp, 0, (cell_w - w) * bpp);
         x = ox + cell_w;
      }
      if (!own)
         memset(dst + x * bpp, 0, (frame_w - x) * bpp);
   }
}

/* Each console's rectangles at its frame's size, clipped to its cell;
 * a console with no frame yet fills it */
static void video_driver_session_merge(video_driver_state_t *video_st)
{
   unsigned cell_w = VIDEO_SCALE_W(video_st->session_cell_dims);
   unsigned cell_h = VIDEO_SCALE_H(video_st->session_cell_dims);
   unsigned sizes[VIDEO_SESSION_CONSOLES];
   unsigned k;

   for (k = 0; k < video_st->session_consoles; k++)
   {
      const video_session_frame_t *frame = &video_st->session_frames[k];
      sizes[k] = frame->data
         ? VIDEO_SCALE_PACK(MIN(frame->width, cell_w),
               MIN(frame->height, cell_h))
         : video_st->session_cell_dims;
   }
   video_views_merge(&video_st->views, video_st->session_maps, sizes,
         video_st->session_aspects, video_st->session_origins,
         video_st->session_consoles);
   video_st->views_gen++;
   video_st->session_map_dirty = false;
}

/* One present of every console's frame in its cell: into memory the
 * driver lends, else into the fallback, which the present body converts
 * or filters once. A duplicate when no console sent a frame and no map
 * changed. */
void video_driver_session_present(void)
{
   video_driver_state_t *video_st = &video_driver_st;
   unsigned dims                  = video_st->session_frame_dims;
   unsigned bpp                   = video_driver_session_bpp(
         video_st->pix_fmt);
   unsigned pitch                 = video_st->session_fallback_pitch;
   uint8_t *target                = NULL;
   unsigned every                 = (1u << video_st->session_consoles) - 1;
   unsigned keep;
   bool own;

   /* a frame that run-ahead hides: what is new is shown by the next */
   if (!(video_st->main_flags & VIDEO_FLAG_ACTIVE))
      return;

#ifdef CORE_INSTANCE_HAVE_CONSOLES
   if (video_session_hw_active())
   {
      const void *data = NULL;
      if (video_st->session_fresh || video_st->session_map_dirty)
      {
         if (video_session_hw_compose(video_st->session_fresh,
                  video_st->session_map_dirty))
            data                 = RETRO_HW_FRAME_BUFFER_VALID;
         if (video_st->session_map_dirty)
            video_driver_session_merge(video_st);
         video_st->session_fresh = 0;
      }
      video_driver_frame_present(data, VIDEO_SCALE_W(dims),
            VIDEO_SCALE_H(dims), 0, false);
      return;
   }
#endif

   /* a changed map packs too: a re-pack moves the cells under it */
   if (video_st->session_fresh || video_st->session_map_dirty)
   {
      if (!(target = (uint8_t*)video_driver_session_lend(video_st, dims,
                  bpp, &pitch)))
      {
         target = (uint8_t*)video_st->session_fallback;
         pitch  = video_st->session_fallback_pitch;
      }
   }
   if (!target)
   {
      const void *cached;
      unsigned cached_dims;
      size_t cached_pitch;
      /* at the cached frame's pitch, which the cache then keeps */
      frame_cache_peek(&cached, &cached_dims, &cached_pitch);
      video_driver_frame_present(NULL, VIDEO_SCALE_W(dims),
            VIDEO_SCALE_H(dims),
            cached_dims == dims ? cached_pitch : pitch, false);
      return;
   }
   own  = target == (uint8_t*)video_st->session_fallback;
   keep = own ? video_st->session_fallback_held & ~video_st->session_fresh
              : 0;
   /* a map change alone over a fallback that holds every cell: nothing
    * to pack */
   if (keep != every)
      video_driver_session_pack(video_st, target, pitch, bpp, own, keep);
   /* packed there, every console's cell holds its frame; a fresh one
    * that went to a lend leaves its fallback cell behind */
   if (own)
      video_st->session_fallback_held = every;
   else
      video_st->session_fallback_held &= ~video_st->session_fresh;
   if (video_st->session_map_dirty)
      video_driver_session_merge(video_st);
   video_driver_frame_present(target, VIDEO_SCALE_W(dims),
         VIDEO_SCALE_H(dims), pitch, false);
   video_st->session_fresh = 0;
}

bool video_driver_session_point(unsigned console, int16_t *x, int16_t *y)
{
   const video_driver_state_t *video_st = &video_driver_st;
   const video_session_frame_t *frame;

   /* console 0's screens are the whole output */
   if (video_st->session_consoles < 2)
      return console == 0;
   if (console >= video_st->session_consoles)
      return false;
   frame = &video_st->session_frames[console];
   return video_views_unit_point(&video_st->views, console,
         video_st->session_origins[console],
         VIDEO_SCALE_PACK(frame->width, frame->height),
         video_st->session_frame_dims, x, y);
}

/* The views and screens the maps merge into, @map in @console's place;
 * a console without a map shows its whole frame */
static bool video_driver_session_fits(const video_driver_state_t *video_st,
      unsigned units, unsigned console, const video_views_map_t *map)
{
   unsigned views   = 0;
   unsigned screens = 0;
   unsigned k;

   for (k = 0; k < units; k++)
   {
      const video_views_map_t *m = (k == console)
         ? map : &video_st->session_maps[k];
      views   += m->num_views ? m->num_views   : 1;
      screens += m->num_views ? m->num_screens : 1;
   }
   return views <= RETRO_VIDEO_VIEWS_MAX && screens <= RETRO_VIDEO_VIEWS_MAX;
}

bool video_driver_session_set_views(unsigned console,
      const struct retro_video_views *views)
{
   video_driver_state_t *video_st = &video_driver_st;
   video_views_map_t map;
   /* before the session begins, the consoles up so far */
   unsigned units = video_st->session_consoles
      ? video_st->session_consoles : console + 1;

   if (     !views || console >= VIDEO_SESSION_CONSOLES
         /* a headset follows one pair of eyes */
         || (views->num_views
            && (views->flags & RETRO_VIDEO_VIEWS_FLAG_TRACKED))
         || !video_views_validate(views->views, views->num_views, &map)
         || !video_driver_session_fits(video_st, units, console, &map))
      return false;
   video_st->session_maps[console] = map;
   video_st->session_map_dirty     = true;
   /* Taken as views alone: a screen without a view has no place */
   if (     (views->flags & RETRO_VIDEO_VIEWS_FLAG_SCREENS)
         && views->screens_left_out)
   {
      unsigned n = MIN(views->num_screens, RETRO_VIDEO_SCREENS_MAX);
      *views->screens_left_out = ((1u << n) - 1)
         & ~((1u << map.num_screens) - 1);
   }
   /* The consoles run the loaded core: its screen choices apply */
   if (     map.num_views
         && video_st->screen_prefs.core_loaded
         && !video_st->screen_prefs.in_use)
   {
      video_st->screen_prefs.in_use = true;
      video_screen_prefs_layouts_moved(&video_st->screen_prefs);
   }
   return true;
}

bool video_driver_session_maps_fit(void)
{
   const video_driver_state_t *video_st = &video_driver_st;
   return video_driver_session_fits(video_st, video_st->session_consoles,
         VIDEO_SESSION_CONSOLES, NULL);
}

void video_driver_session_drop(unsigned console)
{
   video_driver_state_t *video_st = &video_driver_st;

   if (console >= VIDEO_SESSION_CONSOLES)
      return;
   memset(&video_st->session_frames[console], 0,
         sizeof(video_st->session_frames[console]));
   memset(&video_st->session_maps[console], 0,
         sizeof(video_st->session_maps[console]));
   video_st->session_fresh         &= ~(1u << console);
   video_st->session_fallback_held &= ~(1u << console);
   video_st->session_map_dirty      = true;
}

void video_driver_session_retire(unsigned console)
{
   video_driver_state_t *video_st = &video_driver_st;

   if (     console >= VIDEO_SESSION_CONSOLES
         || !video_st->session_frames[console].data)
      return;
   memset(&video_st->session_frames[console], 0,
         sizeof(video_st->session_frames[console]));
   video_st->session_fresh         &= ~(1u << console);
   video_st->session_fallback_held &= ~(1u << console);
   video_st->session_map_dirty      = true;
}

void video_driver_frame_transient(const void *data, unsigned width,
      unsigned height, size_t pitch)
{
   /* Present fresh pixels without publishing a core frame, offering
    * its pointer for replay or staging a console's borrowed frame. */
   video_driver_frame_present(data, width, height, pitch, VIDEO_FRAME_TRANSIENT);
}

void video_driver_frame(const void *data, unsigned width,
      unsigned height, size_t pitch)
{
   video_driver_frame_inst(CORE_INSTANCE_MAIN_SLOT, data, width, height,
         pitch);
}

#ifdef CORE_INSTANCE_HAVE_SHADOW
static void video_driver_frame_shadow(const void *data, unsigned width,
      unsigned height, size_t pitch)
{
   video_driver_frame_inst(CORE_INSTANCE_SHADOW_SLOT, data, width, height,
         pitch);
}
#endif

#ifdef CORE_INSTANCE_HAVE_CONSOLES
#define VIDEO_DRIVER_FRAME_CONSOLE(k) \
static void video_driver_frame_console##k(const void *data, unsigned width, \
      unsigned height, size_t pitch) \
{ \
   video_driver_frame_inst(CORE_INSTANCE_CONSOLE_SLOT(k), data, width, \
         height, pitch); \
}
CORE_INSTANCE_FOR_CONSOLES(VIDEO_DRIVER_FRAME_CONSOLE)
#endif

const retro_video_refresh_t video_driver_frame_slot[CORE_INSTANCE_SLOTS] =
   CORE_INSTANCE_SLOT_TABLE(video_driver_frame, video_driver_frame_shadow);

static void video_driver_reinit_context(settings_t *settings, int flags)
{
   /* RARCH_DRIVER_CTL_UNINIT clears the callback struct so we
    * need to make sure to keep a copy */
   struct retro_hw_render_callback hwr_copy;
   video_driver_state_t *video_st       = &video_driver_st;
   struct retro_hw_render_callback *hwr =
      VIDEO_DRIVER_GET_HW_CONTEXT_INTERNAL(video_st);
   const struct retro_hw_render_context_negotiation_interface *iface =
      video_st->hw_render_context_negotiation;
   if (flags & DRIVER_VIDEO_AND_INPUT_MASK)
      memcpy(&hwr_copy, hwr, sizeof(hwr_copy));

   driver_uninit(flags, DRIVER_LIFETIME_RESET);

   if (flags & DRIVER_VIDEO_AND_INPUT_MASK)
   {
      memcpy(hwr, &hwr_copy, sizeof(*hwr));
      video_st->hw_render_context_negotiation = iface;
      /* Video teardown clears the type mirror too. */
      retro_atomic_store_release_int(&video_st->hw_context_type,
            (int)hwr_copy.context_type);
   }

   drivers_init(settings, flags, DRIVER_LIFETIME_RESET, verbosity_is_enabled());
}

/* Set when the reinit to come is because the GPU device was lost.  Main
 * thread. */
static bool video_hw_device_lost;

void video_driver_hw_device_lost_note(void)
{
   video_hw_device_lost = true;
}

void video_driver_reinit(int flags)
{
   settings_t *settings                    = config_get_ptr();
   video_driver_state_t *video_st          = &video_driver_st;
   struct retro_hw_render_callback *hwr    =
         VIDEO_DRIVER_GET_HW_CONTEXT_INTERNAL(video_st);
#ifdef HAVE_OPENXR
   /* A headset's own Vulkan context keeps its session across a reinit. */
   bool cache_openxr_context =
         video_context_driver_headset_inline()
      && string_is_equal(settings->arrays.video_driver, "vulkan");
#endif

   /* A device that was lost is not kept, whatever the core asked for: the
    * driver would come back up on it and lose it again, until the recovery
    * gives up. The core's context is destroyed and reset instead, its
    * objects freed while the lost device is still there to free them on. */
   bool device_lost                        = video_hw_device_lost
      || ((uint32_t)retro_atomic_load_relaxed_int(&video_st->flags)
            & VIDEO_FLAG_GPU_DEVICE_LOST);

   video_hw_device_lost = false;
#ifdef HAVE_OPENXR
   if (!device_lost && (hwr->cache_context || cache_openxr_context))
#else
   if (!device_lost && hwr->cache_context)
#endif
      video_driver_modify_disp_flags(VIDEO_FLAG_CACHE_CONTEXT, 0);
   else
      video_driver_modify_disp_flags(0, VIDEO_FLAG_CACHE_CONTEXT);
   video_driver_cache_context_ack_clear();

   /* A driver that failed a frame, as one that lost its device does, is
    * given no more of them. The one built in its place is, and it is
    * raised before that one is built: drivers_init() sets the blocking
    * state only on a driver that is active. */
   if (flags & DRIVER_VIDEO_MASK)
      video_st->main_flags |= VIDEO_FLAG_ACTIVE;

   video_driver_reinit_context(settings, flags);
   video_driver_modify_disp_flags(0, VIDEO_FLAG_CACHE_CONTEXT);

   video_st->window_title_prev[0]          = '\0';
}

static void video_frame_delay_leftover(video_driver_state_t *video_st,
      runloop_state_t *runloop_st,
      float refresh_rate,
      uint8_t frame_time_interval,
      uint8_t *skip_update,
      uint8_t *video_frame_delay_effective)
{
   /* The iteration's reading, moved on to here by a mark */
   retro_time_t time_now         = RUNLOOP_NOW(runloop_st, CPU_FEATURES_MARK());
   static retro_time_t time_prev = 0;
   retro_time_t core_run_time    = (runloop_st->core_run_time) ? runloop_st->core_run_time : 500;
   static int16_t frame_time_dev = 0;
   uint16_t frame_time_target    = 1000000.0f / refresh_rate;
   uint16_t frame_time           = 0;
#if FRAME_DELAY_AUTO_DEBUG
   static uint16_t frame_drops   = 0;
#endif
   static uint8_t hold_count     = 0; /* Frames to prevent delay increase */
   static uint8_t overtime_count = 0; /* Frames to wait for another frame drop to increase reserve */
   static uint8_t predict_count  = 0; /* Frames to wait for another predictive delay decrease */
   int8_t frame_delay_cur        = *video_frame_delay_effective;
   int8_t frame_delay_new        = 0;
   bool frame_time_over          = false;
   bool frame_time_near          = false;

   /* Ignore overtime counting on initial frames */
   if (video_st->frame_count < frame_time_interval)
      overtime_count = 0;

   /* Calibration levels */
   frame_time                    = (*skip_update) ? frame_time_target : time_now - time_prev;
   time_prev                     = time_now;
   frame_time_over               = frame_time > frame_time_target * 1.75f || core_run_time >= frame_time_target;
   frame_time_near               = abs(frame_time - frame_time_target) < frame_time_target * 0.125f;

   /* Prevent average calculations when the core takes too long to run the frame */
   if (frame_time_over && core_run_time >= frame_time_target)
      *skip_update = frame_time_interval;

   /* No increasing allowed until safe */
   if (!frame_time_near)
      hold_count += (frame_time > frame_time_target) ? 2 : 1;

   if (frame_time_over)
      hold_count += frame_time_interval;

   /* Overflow looping */
   if (hold_count > refresh_rate * 3)
      hold_count = refresh_rate * 2;

   /* Depletions */
   if (hold_count)
      hold_count--;

   if (overtime_count)
      overtime_count--;

   if (predict_count)
      predict_count--;

   /* Cumulative frame time vs target difference */
   if (!overtime_count)
      frame_time_dev += frame_time - frame_time_target;

   /* Increase reserve when doing overtime */
   if (frame_time_over && frame_delay_cur)
   {
      if (     core_run_time >= frame_time_target
            || !runloop_st->core_run_time
            || *skip_update)
         overtime_count = 0;

      if (overtime_count && overtime_count < refresh_rate - 2)
      {
         video_st->frame_time_reserve += 1000;
         overtime_count = 0;
         *skip_update = frame_time_interval;
      }
      else if (!*skip_update
            && !overtime_count
            && core_run_time + video_st->frame_time_reserve < frame_time_target)
         overtime_count = refresh_rate;

      if (core_run_time < frame_time_target / 1.5f)
         hold_count = refresh_rate * 2;
   }

   /* Reserve can't exceed frame time target */
   if (video_st->frame_time_reserve > frame_time_target)
      video_st->frame_time_reserve = (frame_time_target / 1000) * 1000;

   /* New delay */
   frame_delay_new = (frame_time_target - core_run_time - video_st->frame_time_reserve) / 1000;

   /* Previous frame time excess compensation */
   if (     video_st->frame_count > refresh_rate
         && !frame_time_over
         && !frame_time_near
         && frame_delay_cur
         && frame_delay_new
         && frame_time > frame_time_target
         && (abs(frame_time - frame_time_target) >= 1000)
         && !*skip_update)
   {
      int delay_delta = ceil((frame_time - frame_time_target) / 1000.0f);
      *skip_update = frame_time_interval;
      frame_delay_new -= delay_delta;
      if (frame_delay_new < 0)
         frame_delay_new = 0;
   }
   /* Predictive delay decrease */
   else if (video_st->frame_count > refresh_rate
         && !frame_time_over
         && !overtime_count
         && frame_delay_cur
         && frame_delay_new
         && frame_delay_new <= video_st->frame_delay_target
         && core_run_time <= video_st->frame_delay_target * 1000
         && video_st->frame_time_reserve < video_st->frame_delay_target * 1000
         && (  abs(frame_time_dev) >= 100
            || abs(frame_time - frame_time_target) >= 100))
   {
      frame_delay_new--;
      frame_time_dev = 0;
      predict_count  = refresh_rate / 5;
   }

   /* - Negative delay calculation falls back to current delay
      - Increase only in single steps and postponed
      - Decrease immediately as much as required */
   if (frame_delay_new < 0)
      frame_delay_new = (frame_time_over) ? frame_delay_cur : 0;
   else if (frame_delay_new > frame_delay_cur)
   {
      frame_delay_new = frame_delay_cur;

      if (!hold_count && !overtime_count && !predict_count && frame_time_near)
      {
         frame_delay_new++;
         hold_count = refresh_rate;
      }
   }
   else if (frame_delay_new < frame_delay_cur)
   {
      if (!predict_count)
         hold_count = refresh_rate;
   }

   /* Make sure leftover stays above reserve */
   if (     frame_delay_cur
         && frame_delay_new
         && frame_time_target - core_run_time - (frame_delay_new * 1000) < video_st->frame_time_reserve
      )
   {
      frame_delay_new--;
      if (frame_delay_cur != frame_delay_new)
         hold_count = refresh_rate;
   }

   /* Decrease hold faster if there is enough leftover */
   if (     hold_count
         && !frame_time_over
         && frame_time_target - core_run_time - (frame_delay_new * 1000) > video_st->frame_time_reserve + core_run_time)
      hold_count--;

   /* Limit by target */
   if (frame_delay_new > video_st->frame_delay_target)
      frame_delay_new = video_st->frame_delay_target;

   /* Reset cumulative frame time deviation count */
   if (frame_time_over || frame_delay_new != frame_delay_cur || abs(frame_time_dev) > 1000)
      frame_time_dev = 0;

   /* Return final result */
   *video_frame_delay_effective = frame_delay_new;

#if FRAME_DELAY_AUTO_DEBUG
   /* Overtime counts as a dropped frame */
   if (frame_time_over)
      frame_drops++;

   RARCH_DBG("[Video] time:%5d near:%d over:%d core:%5d left:%5d,%5d new:%2d,%2d h-o-p:%3d,%3d,%3d su:%d drop:%2d dev:%5d,%5d\n",
         frame_time, frame_time_near, frame_time_over, runloop_st->core_run_time,
         frame_time_target - core_run_time - (frame_delay_new * 1000),
         video_st->frame_time_reserve, frame_delay_new, frame_delay_cur,
         hold_count, overtime_count, predict_count, *skip_update,
         frame_drops, frame_time_dev, frame_time - frame_time_target);
#endif
}

static void video_frame_delay_auto(video_driver_state_t *video_st, video_frame_delay_auto_t *vfda)
{
   int i;
   retro_time_t frame_time_avg    = 0;
   retro_time_t frame_time_delta  = 0;
   retro_time_t frame_time_target = 1000000.0f / vfda->refresh_rate;
   retro_time_t frame_time_min    = frame_time_target;
   retro_time_t frame_time_max    = frame_time_target;
   uint16_t frame_time_limit_min  = frame_time_target * 1.25f;
   uint16_t frame_time_limit_med  = frame_time_target * 1.50f;
   uint16_t frame_time_limit_max  = frame_time_target * 1.75f;
   uint16_t frame_time_limit_cap  = frame_time_target * 3.00f;
   uint16_t frame_time_index      = video_st->frame_time_count & (MEASURE_FRAME_TIME_SAMPLES_COUNT - 1);
   uint8_t frame_time_frames      = vfda->frame_time_interval;
   static uint8_t count_pos_avg   = 0;
   uint8_t count_pos              = 0;
   uint8_t count_min              = 0;
   uint8_t count_med              = 0;
#if FRAME_DELAY_AUTO_DEBUG
   uint8_t count_max              = 0;
#endif
   int8_t mode                    = 0;

   /* Calculate average frame time.
    *
    * The sample ring (frame_time_samples) is power-of-two sized and masked
    * with (MEASURE_FRAME_TIME_SAMPLES_COUNT - 1). Wrap the read index the
    * same way so that when frame_time_index is small (e.g. just after the
    * ring wrapped), we correctly fetch the most recent samples from the
    * tail of the buffer instead of skipping them.
    *
    * The caller already guarantees video_st->frame_count > frame_time_interval
    * before invoking this function, so the ring is always populated by the
    * time we get here. */
   for (i = 1; i < frame_time_frames + 1; i++)
   {
      retro_time_t frame_time_i = 0;
      uint16_t sample_index     = (uint16_t)
         ((frame_time_index - i) & (MEASURE_FRAME_TIME_SAMPLES_COUNT - 1));

      frame_time_i = video_st->frame_time_samples[sample_index];

      if (frame_time_i > frame_time_limit_cap)
         frame_time_i = frame_time_target;

      if (frame_time_max < frame_time_i)
         frame_time_max = frame_time_i;
      if (frame_time_min > frame_time_i)
         frame_time_min = frame_time_i;

      /* Count frames over the target */
      if (frame_time_i > frame_time_target)
      {
         count_pos++;
         if (frame_time_i > frame_time_limit_min)
            count_min++;
         if (frame_time_i > frame_time_limit_med)
            count_med++;
#if FRAME_DELAY_AUTO_DEBUG
         if (frame_time_i > frame_time_limit_max)
            count_max++;
#endif
      }

      frame_time_avg += frame_time_i;
   }

   frame_time_avg   /= frame_time_frames;
   frame_time_delta  = frame_time_max - frame_time_min;

   /* Count consecutive positive averages */
   if (frame_time_avg > frame_time_target)
      count_pos_avg++;
   else
      count_pos_avg = 0;

   /* Special handlings for different video driver frame timings */
   if (     (  frame_time_avg > frame_time_target
            && frame_time_avg < frame_time_limit_med)
         || (frame_time_delta > frame_time_limit_max))
   {
      uint8_t frame_time_frames_half = frame_time_frames / 2;

      /* All interval frames are above the target */
      if (count_pos == frame_time_frames)
         mode = 1;
      /* Over half of interval frames are above minimum level */
      else if (count_min > frame_time_frames_half)
         mode = 2;
      /* Too many frame time averages over target in sequence */
      else if (count_pos_avg > frame_time_frames * 2)
         mode = 3;
      /* Ignore */
      else if (
               (frame_time_delta > frame_time_target)
            && (count_med == 0)
         )
         mode = -1;

#if FRAME_DELAY_AUTO_DEBUG
      if (mode > 0)
         RARCH_DBG("[Video] Frame delay nudge %d by mode %d.\n", frame_time_avg, mode);
      else if (mode < 0)
         RARCH_DBG("[Video] Frame delay ignore %d.\n", frame_time_avg);
#endif
   }

   /* Final output decision */
   if (frame_time_avg > frame_time_limit_min || mode > 0)
   {
      uint8_t delay_decrease = 1;

      /* Increase decrease the more frame time is off target */
      if (     (frame_time_avg > frame_time_limit_med || mode == 2)
            && video_st->frame_delay_effective > delay_decrease)
      {
         delay_decrease++;
         if (     frame_time_avg > frame_time_limit_max
               && video_st->frame_delay_effective > delay_decrease)
            delay_decrease++;
      }

      vfda->delay_decrease = delay_decrease;
      count_pos_avg = 0;
   }

   vfda->frame_time_target = frame_time_target;

#if FRAME_DELAY_AUTO_DEBUG
   {
      /* Match the averager's wrapped read order so debug output
       * reflects the samples actually used. */
      const uint16_t mask = MEASURE_FRAME_TIME_SAMPLES_COUNT - 1;
      RARCH_DBG("[Video] %5d / pos:%d,%d min:%d med:%d max:%d / delta:%5d = %5d %5d %5d %5d %5d %5d %5d %5d\n",
            frame_time_avg,
            count_pos,
            count_pos_avg,
            count_min,
            count_med,
            count_max,
            frame_time_max - frame_time_min,
            video_st->frame_time_samples[(uint16_t)((frame_time_index - 8) & mask)],
            video_st->frame_time_samples[(uint16_t)((frame_time_index - 7) & mask)],
            video_st->frame_time_samples[(uint16_t)((frame_time_index - 6) & mask)],
            video_st->frame_time_samples[(uint16_t)((frame_time_index - 5) & mask)],
            video_st->frame_time_samples[(uint16_t)((frame_time_index - 4) & mask)],
            video_st->frame_time_samples[(uint16_t)((frame_time_index - 3) & mask)],
            video_st->frame_time_samples[(uint16_t)((frame_time_index - 2) & mask)],
            video_st->frame_time_samples[(uint16_t)((frame_time_index - 1) & mask)]
      );
   }
#endif
}

void video_frame_delay(video_driver_state_t *video_st,
      settings_t *settings)
{
   runloop_state_t *runloop_st         = runloop_state_get_ptr();
   float refresh_rate                  = settings->floats.video_refresh_rate;
   uint8_t video_frame_delay           = settings->uints.video_frame_delay;
   uint8_t video_frame_delay_effective = video_st->frame_delay_effective;
   float video_frame_delay_ms          = 0.0f;
   uint16_t video_frame_delay_remainder= 0;
   uint8_t video_swap_interval         = runloop_get_video_swap_interval(settings->uints.video_swap_interval);
   uint8_t video_bfi                   = settings->uints.video_black_frame_insertion;
   uint8_t shader_subframes            = settings->uints.video_shader_subframes;
   bool skip_delay                     = video_st->frame_count < 4
         || (runloop_st->flags & RUNLOOP_FLAG_SLOWMOTION)
         || (runloop_st->flags & RUNLOOP_FLAG_FASTMOTION)
         || state_manager_frame_is_reversed();

   /* The delay target is derived from the frame time and is therefore
    * rarely a whole number of milliseconds - 3/4 of a 60 Hz frame is
    * 12.5 ms. The auto tuner below works in whole millisecond steps, so
    * the target is still carried as milliseconds, but the sub-millisecond
    * remainder is kept here and added back when actually sleeping instead
    * of being truncated away. At 60 Hz that recovers up to 6% of a frame. */

   /* Treat values 20+ as frame time percentage */
   if (video_frame_delay >= 20)
      video_frame_delay_ms = 1 / refresh_rate * 1000 * (video_frame_delay / 100.0f);
   /* Set 0 (Auto) delay target as 3/4 frame time */
   else if (video_frame_delay == 0 && settings->bools.video_frame_delay_auto)
      video_frame_delay_ms = 1 / refresh_rate * 1000 * 0.75f;

   if (video_frame_delay_ms > 0.0f)
   {
      video_frame_delay           = (uint8_t)video_frame_delay_ms;
      /* Keep the truncated fraction so it can be added back when
       * sleeping. Derived from the same value that produced the integer
       * target above, so the target itself is bit for bit unchanged. */
      video_frame_delay_remainder = (uint16_t)
            ((video_frame_delay_ms - (float)video_frame_delay) * 1000.0f);
   }

   /* Black frame insertion + swap interval multiplier */
   refresh_rate = (refresh_rate / (video_bfi + 1.0f) / video_swap_interval / shader_subframes);

   if (settings->bools.video_frame_delay_auto)
   {
      static uint8_t skip_update  = 0;
      uint8_t frame_time_interval = 8;
      static bool skip_delay_prev = false;
      bool frame_time_update      =
            /* Skip some initial frames for stabilization */
               video_st->frame_count > frame_time_interval
            /* Only update when there are enough frames for averaging */
            && video_st->frame_count % frame_time_interval == 0;

      /* A few frames must be ignored after slow+fastmotion/pause
       * is disabled or geometry change is triggered. Also ignore
       * processing when window is not focused, but allow sleeping. */
      if (     (!skip_delay && skip_delay_prev)
            || (video_st->frame_delay_pause)
            || (runloop_st->flags & RUNLOOP_FLAG_PAUSED)
            || !(runloop_st->flags & RUNLOOP_FLAG_FOCUSED))
      {
         video_st->frame_delay_pause = false;
         skip_update = frame_time_interval * 4;
      }

      if (skip_update)
         skip_update--;

      skip_delay_prev = skip_delay;

      /* Always skip when slow+fastmotion/pause is active */
      if (skip_delay_prev && !skip_update)
         skip_update = 1;

      /* Reset new desired delay target and reserve */
      if (video_st->frame_delay_target != video_frame_delay || !video_st->frame_delay_target)
      {
         frame_time_update            = false;
         video_st->frame_delay_target = video_frame_delay_effective = video_frame_delay;
         video_st->frame_time_reserve = ((int)(1 / refresh_rate * 1000) - video_st->frame_delay_target) * 1000;
#if 0
         RARCH_DBG("[Video] Frame delay target reset to %d ms.\n", video_frame_delay);
#endif

         /* Enforce minimum reserve */
         if (video_st->frame_time_reserve < 1000)
         {
            video_st->frame_time_reserve = 1000;
            video_frame_delay_effective -= video_st->frame_time_reserve / 1000;
         }
      }

      /* Negative leftover force update */
      if ((1000000.0f / refresh_rate) - (video_frame_delay_effective * 1000) - runloop_st->core_run_time < 0)
         skip_delay = false;

      /* Immediate reaction based on core time */
      if (!skip_delay)
      {
         video_frame_delay_leftover(video_st, runloop_st,
               refresh_rate, frame_time_interval,
               &skip_update, &video_frame_delay_effective);

         if (video_frame_delay_effective > video_frame_delay)
            video_frame_delay_effective = video_frame_delay;
      }

      if (skip_update)
         frame_time_update = false;

      /* Average calculations */
      if (video_frame_delay_effective > 0 && frame_time_update)
      {
         video_frame_delay_auto_t vfda = {0};
         vfda.frame_time_interval      = frame_time_interval;
         vfda.refresh_rate             = refresh_rate;

         video_frame_delay_auto(video_st, &vfda);
         if (vfda.delay_decrease > 0)
         {
            video_st->frame_time_reserve += vfda.delay_decrease * 1000;
            skip_update = frame_time_interval;
         }
      }
   }
   else
      video_st->frame_delay_target = video_frame_delay_effective = video_frame_delay;

   video_st->frame_delay_effective = video_frame_delay_effective;

   /* Never apply frame delay when slow/fastmotion is active */
   if (video_frame_delay_effective > 0 && !skip_delay)
   {
      unsigned delay_us = (unsigned)video_frame_delay_effective * 1000;

      /* Only add the sub-millisecond remainder while the delay is still
       * at the target. If the auto tuner has reduced it, frames were
       * being missed, and time must not be handed back. */
      if (video_frame_delay_effective == video_st->frame_delay_target)
         delay_us += video_frame_delay_remainder;

      retro_sleep_us(delay_us);
   }
}

/* Scanline Sync */
typedef struct
{
   uint16_t width;
   uint16_t height;
   uint16_t height_total;
} common_resolution_lut_t;

static const common_resolution_lut_t resolution_lut[] = {
   { 1280, 720,  750  },
   { 1920, 1080, 1125 },
   { 1920, 1200, 1235 },
   { 2560, 1440, 1481 },
   { 3840, 2160, 2250 },
   { 7680, 4320, 4400 },
};

static uint16_t video_driver_scanline_get_total(
      uint16_t video_width,
      uint16_t video_height)
{
   /* Initial guesstimation for no match */
   uint16_t scanline_total = video_height * ((double)1125 / (double)1080);
   uint8_t res_lut_size    = ARRAY_SIZE(resolution_lut);
   uint8_t i               = 0;
   float display_total     = 0.0f;

   /* The display's own count, where the server knows the mode */
   if (     video_display_server_get_metrics(
               DISPLAY_METRIC_TOTAL_LINES, &display_total)
         && display_total >= video_height
         && display_total < 65536.0f)
      return (uint16_t)display_total;

   for (i = 0; i < res_lut_size; i++)
   {
      if (     resolution_lut[i].width  == video_width
            && resolution_lut[i].height == video_height)
      {
         scanline_total = resolution_lut[i].height_total;
         break;
      }
   }

   return scanline_total;
}

void video_driver_scanline_init(void)
{
   video_driver_state_t *video_st      = video_state_get_ptr();
   unsigned dims                       = 0;

   video_driver_get_video_output_size(&dims, NULL, 0);

   video_st->scanline[SCANLINE_ACTIVE] = VIDEO_SCALE_H(dims);
   video_st->scanline[SCANLINE_TOTAL]  = video_driver_scanline_get_total(
         VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims));
   video_st->scanline[SCANLINE_TARGET] = 0;
   video_st->scanline[SCANLINE_HOLD]   = 0;
   video_st->scanline[SCANLINE_TIME]   = 0;
}

/* The beam position through the display server; a server without
 * get_scanline() reports -1 and the tuner disables itself below. */
static INLINE int16_t video_driver_scanline_get(void)
{
   return (int16_t)video_display_server_get_scanline();
}

VIDEO_NOINLINE static void video_driver_scanline_before_frame(video_driver_state_t *video_st,
      uint16_t frame_time_target,
      uint16_t core_run_time)
{
   uint16_t core_run_time_prev = video_st->scanline[SCANLINE_TIME];
   uint16_t core_run_time_diff = 0;

   /* Balance frame times by waiting the difference towards the longer frame */
   if (     core_run_time_prev > core_run_time
         && core_run_time_prev < frame_time_target)
   {
      core_run_time_diff = core_run_time_prev - core_run_time;
      core_run_time      = core_run_time_prev - (core_run_time_diff / 10);
   }

   if (core_run_time_diff)
   {
      retro_time_t deadline = cpu_features_get_time_usec() + core_run_time_diff;
      while (cpu_features_get_time_usec() < deadline) {}
   }

   video_st->scanline[SCANLINE_TIME] = core_run_time;
}

VIDEO_NOINLINE static void video_driver_scanline_after_frame(video_driver_state_t *video_st,
      uint16_t frame_time_target,
      uint16_t core_run_time)
{
   retro_perf_tick_t mark;
   retro_perf_tick_t span;
   retro_time_t deadline    = 0;
   int16_t scanline         = 0;
   int16_t scanline_last    = -1;
   int scanline_target      = video_st->scanline[SCANLINE_TARGET];
   uint16_t scanline_active = video_st->scanline[SCANLINE_ACTIVE];
   uint16_t scanline_hold   = video_st->scanline[SCANLINE_HOLD];
   uint16_t scanline_total  = video_st->scanline[SCANLINE_TOTAL];
   uint16_t scanline_blank  = (video_st->scanline[SCANLINE_TOTAL] >= scanline_active)
         ? video_st->scanline[SCANLINE_TOTAL] - scanline_active : 0;
   uint8_t wraps            = 0;
   bool wait                = (scanline_target) ? true : false;

   /* Output lines are read on first use when Scanline Sync was
    * switched on after the driver came up, so nothing is fetched
    * while it is off; an unknown output size is retried about once
    * a second */
   if (     !scanline_active
         && !scanline_hold)
   {
      video_driver_scanline_init();
      if (!video_st->scanline[SCANLINE_ACTIVE])
         scanline_hold = 60;
   }

   /* Allow change */
   if (!scanline_hold && scanline_active && frame_time_target)
   {
      /* More lines than 16 bits hold when one frame takes many
       * refreshes of a tall mode */
      int corelines           = scanline_total * ((double)core_run_time / (double)frame_time_target);
      int scanline_offset     = config_get_ptr()->uints.video_scanline_sync_offset;

      /* Automatic offset */
      if (!scanline_offset)
      {
         /* A mode can have no blanking lines: simpledrm's do not */
         double scanline_ratio = 1 + (scanline_blank
               ? (double)(scanline_total / scanline_blank) / 100 : 0);

         scanline_offset       = (VIDEO_SCALE_W(frame_cache_dims) * VIDEO_SCALE_H(frame_cache_dims))
               / ((double)frame_time_target / scanline_ratio);

         if (     (scanline_offset < scanline_blank)
               || (video_driver_is_hw_context() && scanline_offset > scanline_blank))
            scanline_offset = scanline_blank;
      }
      video_st->scanline[SCANLINE_OFFSET] = scanline_offset;

      /* Target calculation */
      scanline_target = scanline_active - corelines - scanline_offset;

      /* Avoid targeting blanking period by a safe margin,
       * because wait will fail and fall to the next frame */
      if (scanline_target > scanline_active - 1)
         scanline_target = scanline_active - 1;

      /* Negative waiting means sync must be disabled,
       * and hold it accordingly to delay reactivation */
      if (scanline_target <= 0)
      {
         if (scanline_target < -(scanline_active / 10))
            scanline_hold += 1 - ((double)scanline_active / (double)scanline_target * 5);
         scanline_target = 0;
      }
   }
   else if (scanline_hold)
      scanline_hold--;

   video_st->scanline[SCANLINE_TARGET] = scanline_target;
   video_st->scanline[SCANLINE_HOLD]   = scanline_hold;

   /* Invalid target skips wait */
   if (     !frame_time_target
         || !scanline_target
         || !scanline_active
         || scanline_target >= scanline_active
         || scanline_hold
      )
      return;

   /* Use CPU friendlier sleep as much as possible with a safe headroom,
    * but at least 1ms is required to push next wait to the next frame */
   if (wait)
   {
      int8_t sleep = (frame_time_target > core_run_time)
            ? ((frame_time_target - core_run_time) / 1000) - (frame_time_target / 4000)
            : 1;

      sleep = (sleep < 1) ? 1 : sleep;
      retro_sleep(sleep);
   }

   /* Lockup prevention: a frame's time from here, held against marks;
    * against the clock while a mark's rate is not known */
   span = CPU_FEATURES_USEC_TO_MARK(frame_time_target);
   mark = CPU_FEATURES_MARK();
   if (!span)
      deadline = cpu_features_get_time_usec() + frame_time_target;

   while (wait)
   {
      scanline = video_driver_scanline_get();

      /* No beam to wait for: leave the pacing to what else there is,
       * and ask the display again in about a second */
      if (scanline < 0)
      {
         video_st->scanline[SCANLINE_TARGET] = 0;
         video_st->scanline[SCANLINE_ACTIVE] = 0;
         video_st->scanline[SCANLINE_HOLD]   = 60;
         break;
      }

      /* Never wait for a missed target */
      if (scanline >= scanline_target)
         break;

      /* The beam wrapped: it went back above the target */
      if (scanline < scanline_last && ++wraps > 1)
         break;
      scanline_last = scanline;

      if (span
            ? (CPU_FEATURES_MARK() - mark >= span)
            : (cpu_features_get_time_usec() >= deadline))
         break;
   }
}

#ifdef HAVE_OPENXR
void video_driver_set_xr_host(const video_xr_host_t *host)
{
   if (host)
      video_xr_host = *host;
   else
      memset(&video_xr_host, 0, sizeof(video_xr_host));
}

unsigned video_driver_xr_headset(void)
{
   if (!video_xr_host.state)
      return 0;
   return video_xr_host.state(video_xr_host.user);
}

/* The headset context's state belongs to the thread drawing its frames:
 * under the threaded wrapper the video thread, so it runs there, after
 * the frames already handed over. Those keep the poses, space and
 * stereo state they were made with, and a sample predicts from the
 * last one's display time. */
static uintptr_t video_driver_vr_ctx_run(uintptr_t (*func)(void*),
      void *data)
{
#ifdef HAVE_THREADS
   if (video_driver_thread_wrapper_active())
   {
      video_thread_wait_idle();
      return video_thread_run_blocking(func, data);
   }
#endif
   return func(data);
}

/* The same, for a call with no answer: queued ahead of the next frame
 * rather than waited for, and run there and then only when it cannot
 * be queued. */
static void video_driver_vr_ctx_post(uintptr_t (*func)(void*))
{
#ifdef HAVE_THREADS
   if (     video_driver_thread_wrapper_active()
         && video_thread_run_queued(func, NULL))
      return;
#endif
   video_driver_vr_ctx_run(func, NULL);
}

static uintptr_t video_driver_vr_content_clear_cb(void *data)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   (void)data;
   if (     video_st->data && video_st->current_video
         && video_st->current_video->set_vr_content_info)
      video_st->current_video->set_vr_content_info(video_st->data, NULL);
   return 0;
}

static uintptr_t video_driver_vr_resume_cb(void *data)
{
   (void)data;
   video_xr_host.resume(video_xr_host.user);
   return 0;
}

/* The core's kept frame was drawn from the views it was last given, in
 * an origin the reinit may have moved. */
static void video_driver_vr_resume(void)
{
   if (video_xr_host.resume)
      video_driver_vr_ctx_post(video_driver_vr_resume_cb);
}

/* The core is going: its VR content with it. */
void video_driver_vr_content_clear(void)
{
   if (vr_saved_valid)
      video_driver_vr_ctx_post(video_driver_vr_content_clear_cb);
   vr_saved_valid = false;
   vr_given_w     = 0;
   vr_given_h     = 0;
   vr_resized     = false;
   vr_hands_on    = false;
   video_vr_frame_flags = 0;
   retro_atomic_store_release_int(&vr_sampling, 0);
   retro_atomic_store_release_int(&vr_sample_flags, 0);
   memset(&vr_cur, 0, sizeof(vr_cur));
   vr_give_pending = false;
}

/* The drawing thread: samples for the core's next frame, @ahead frames
 * past those handed over, and publishes it. */
static void video_driver_vr_publish_now(unsigned ahead, int want)
{
   video_vr_sample_t *s;
   uint32_t flags = 0;

   if (     !video_xr_host.sample
         || !(video_driver_xr_headset() & VIDEO_XR_HEADSET_TRACKING))
      return;
   s = (video_vr_sample_t*)retro_triple_buffer_back(&vr_sample_tb);
   memset(s, 0, sizeof(*s));
   s->ok = video_xr_host.sample(video_xr_host.user, ahead, &flags);
   if (s->ok)
   {
      if (     (want & VIDEO_VR_SAMPLING_HANDS)
            && video_xr_host.locate_hands && video_xr_host.controller_poses)
      {
         video_xr_host.locate_hands(video_xr_host.user);
         s->hands_ok = video_xr_host.controller_poses(video_xr_host.user,
               &s->hands);
      }
      s->head_ok = video_xr_host.head_pose
         && video_xr_host.head_pose(video_xr_host.user, &s->head);
      s->eyes_ok = video_xr_host.eye_state
         && video_xr_host.eye_state(video_xr_host.user, s->eyes,
               &s->token);
   }
   retro_triple_buffer_publish(&vr_sample_tb);
   if (flags)
      retro_atomic_fetch_or_int(&vr_sample_flags, (int)flags);
}

void video_driver_vr_publish(unsigned ahead)
{
   int want = retro_atomic_load_acquire_int(&vr_sampling);
   if (want & VIDEO_VR_SAMPLING)
      video_driver_vr_publish_now(ahead, want);
}

/* The drawing thread, before the frame the core drew from the eyes
 * @token names */
void video_driver_vr_give(unsigned token)
{
   if (video_xr_host.give)
      video_xr_host.give(video_xr_host.user, token);
}

unsigned video_driver_vr_give_take(void)
{
   if (!vr_give_pending)
      return 0;
   vr_give_pending = false;
   return vr_give_token + 1;
}

/* Called by the runloop once per iteration, BEFORE retro_run(): the
 * newest sample is the one the core reads this frame. */
bool video_driver_vr_sample_tracking(void)
{
   uint32_t flags;
   bool ok = false;

   if (     video_xr_host.sample
         && (video_driver_xr_headset() & VIDEO_XR_HEADSET_TRACKING))
   {
      int want = VIDEO_VR_SAMPLING
         | (vr_hands_on ? VIDEO_VR_SAMPLING_HANDS : 0);
      retro_atomic_store_release_int(&vr_sampling, want);
#ifdef HAVE_THREADS
      if (!video_driver_thread_wrapper_active())
#endif
         video_driver_vr_publish_now(0, want);
      vr_cur = *(const video_vr_sample_t*)
         retro_triple_buffer_front(&vr_sample_tb);
      ok     = vr_cur.ok != 0;
   }
   else
      memset(&vr_cur, 0, sizeof(vr_cur));

   flags = (uint32_t)retro_atomic_exchange_int(&vr_sample_flags, 0);
   if (vr_resized)
   {
      flags     |= RETRO_VR_FRAME_TARGET_RESIZED;
      vr_resized = false;
   }
   /* Until a frame state returns them: a sample that failed, or one
    * the core did not read, keeps its flags for the next. */
   if (!vr_flags_read)
      flags |= video_vr_frame_flags;

   video_vr_frame_flags = flags;
   vr_flags_read        = false;

   return ok;
}

static uintptr_t video_driver_vr_content_info_apply(void *data)
{
   video_vr_content_info_t *info  = (video_vr_content_info_t*)data;
   video_driver_state_t *video_st = video_state_get_ptr();
   unsigned w = 0, h = 0;

   if (!video_st->current_video || !video_st->current_video->set_vr_content_info)
   {
      RARCH_DBG("[XR] set_vr_content_info unavailable\n");
      vr_saved_valid = false;
      return false;
   }

   if (!video_st->current_video->set_vr_content_info(video_st->data, info))
   {
      RARCH_ERR("[XR] Unable to set VR content info...\n");
      vr_saved_valid = false;
      return false;
   }

   if (!info)
   {
      RARCH_DBG("[XR] VR content info cleared.\n");
      vr_saved_valid = false;
      return true;
   }

   if (     !video_xr_host.set_space
         || !video_xr_host.set_space(video_xr_host.user,
               &info->reference_space, &w, &h)
         || !w || !h)
   {
      RARCH_ERR("[XR] No eye target size available.\n");
      video_st->current_video->set_vr_content_info(video_st->data, NULL);
      vr_saved_valid = false;
      return false;
   }

   /* A new session after a reinit may want another size. */
   if (     (vr_given_w || vr_given_h)
         && (w != vr_given_w || h != vr_given_h))
      vr_resized = true;

   info->recommended_eye_width  = w;
   info->recommended_eye_height = h;

   vr_saved_info  = *info;
   vr_saved_valid = true;

   /* Poses read after this in the same run are in the space just set */
   video_driver_vr_publish_now(0, VIDEO_VR_SAMPLING
         | (vr_hands_on ? VIDEO_VR_SAMPLING_HANDS : 0));

   return true;
}

static bool video_driver_set_vr_content_info(video_vr_content_info_t *info)
{
   return video_driver_vr_ctx_run(video_driver_vr_content_info_apply,
         info) != 0;
}

bool video_driver_get_vr_head_pose(struct retro_vr_head_pose *out)
{
   if (!vr_cur.head_ok)
      return false;
   *out = vr_cur.head;
   return true;
}

bool video_driver_get_vr_controller_poses(
      struct retro_vr_controller_poses *out)
{
   if (!video_xr_host.controller_poses || !video_xr_host.locate_hands)
      return false;
   /* The first ask locates them at the head's sample where this is
    * the drawing thread; each sample does from then on */
   if (!vr_hands_on)
   {
      vr_hands_on = true;
      retro_atomic_fetch_or_int(&vr_sampling, VIDEO_VR_SAMPLING_HANDS);
#ifdef HAVE_THREADS
      if (!video_driver_thread_wrapper_active())
#endif
      {
         video_xr_host.locate_hands(video_xr_host.user);
         return video_xr_host.controller_poses(video_xr_host.user, out);
      }
   }
   if (!vr_cur.hands_ok)
      return false;
   *out = vr_cur.hands;
   return true;
}

bool video_driver_get_vr_frame_state(struct retro_vr_frame_state *out)
{
   if (!vr_cur.eyes_ok)
      return false;

   out->eyes[0]  = vr_cur.eyes[0];
   out->eyes[1]  = vr_cur.eyes[1];
   out->flags    = video_vr_frame_flags;
   vr_flags_read = true;

   /* The core draws its frame from these: given when that frame is
    * drawn */
#ifdef HAVE_THREADS
   if (video_driver_thread_wrapper_active())
   {
      vr_give_token   = vr_cur.token;
      vr_give_pending = true;
   }
   else
#endif
      video_driver_vr_give(vr_cur.token);

   return true;
}
#endif

bool video_driver_views_load_want(void)
{
#ifdef SHADER_LOAD_STEPPER
   video_driver_state_t *video_st = &video_driver_st;
   if (!retro_atomic_load_relaxed_int(&video_st->views_load_may))
      return false;
   retro_atomic_store_release_int(&video_st->views_load_wanted, 1);
   return true;
#else
   return false;
#endif
}
