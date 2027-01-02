/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Daniel De Matteis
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

#ifndef _WAYLAND_COMMON_H
#define _WAYLAND_COMMON_H

#include <stdint.h>
#include "../../frontend/clipboard.h"
#include <time.h>
#include <boolean.h>
#include <retro_inline.h>

/* Button and key codes (BTN_LEFT, KEY_ENTER, ...).  FreeBSD ships them in
 * base under dev/evdev/ - do not require the evdev-proto port for them. */
#if defined(__FreeBSD__)
#include <dev/evdev/input.h>
#else
#include <linux/input.h>
#endif

#ifdef HAVE_WAYLAND_BACKPORT
#include "../../gfx/common/wayland_common_backport.h"
#endif

#include <wayland-client.h>
#include <wayland-cursor.h>

/* Seat v5 headers from scanners that emit no event macros still have
 * the v5 pointer events; its release request gives them away. */
#if !defined(WL_POINTER_FRAME_SINCE_VERSION) && defined(WL_SEAT_RELEASE_SINCE_VERSION)
#define WL_POINTER_FRAME_SINCE_VERSION 5
#endif

/* Highest version of each core global whose events the listeners here
 * handle, limited to what the libwayland headers declare. The bind
 * also caps at the runtime library's own interface version. */
#if defined(WL_POINTER_AXIS_RELATIVE_DIRECTION_SINCE_VERSION)
#define WL_SEAT_VERSION_MAX       9
#elif defined(WL_POINTER_AXIS_VALUE120_SINCE_VERSION)
#define WL_SEAT_VERSION_MAX       8
#elif defined(WL_TOUCH_SHAPE_SINCE_VERSION)
#define WL_SEAT_VERSION_MAX       7
#elif defined(WL_POINTER_FRAME_SINCE_VERSION)
#define WL_SEAT_VERSION_MAX       5
#else
#define WL_SEAT_VERSION_MAX       4
#endif

#if defined(WL_OUTPUT_NAME_SINCE_VERSION)
#define WL_OUTPUT_VERSION_MAX     4
#elif defined(WL_OUTPUT_RELEASE_SINCE_VERSION)
#define WL_OUTPUT_VERSION_MAX     3
#else
#define WL_OUTPUT_VERSION_MAX     2
#endif

#if defined(WL_SURFACE_PREFERRED_BUFFER_SCALE_SINCE_VERSION)
#define WL_COMPOSITOR_VERSION_MAX 6
#elif defined(WL_SURFACE_OFFSET_SINCE_VERSION)
#define WL_COMPOSITOR_VERSION_MAX 5
#elif defined(WL_SURFACE_DAMAGE_BUFFER_SINCE_VERSION)
#define WL_COMPOSITOR_VERSION_MAX 4
#else
#define WL_COMPOSITOR_VERSION_MAX 3
#endif

/* Release where the bound version has it, so the compositor frees its
 * side too; destroy otherwise. */
static INLINE void wayland_pointer_release(struct wl_pointer *p)
{
   if (wl_pointer_get_version(p) >= WL_POINTER_RELEASE_SINCE_VERSION)
      wl_pointer_release(p);
   else
      wl_pointer_destroy(p);
}

static INLINE void wayland_keyboard_release(struct wl_keyboard *k)
{
   if (wl_keyboard_get_version(k) >= WL_KEYBOARD_RELEASE_SINCE_VERSION)
      wl_keyboard_release(k);
   else
      wl_keyboard_destroy(k);
}

static INLINE void wayland_touch_release(struct wl_touch *t)
{
   if (wl_touch_get_version(t) >= WL_TOUCH_RELEASE_SINCE_VERSION)
      wl_touch_release(t);
   else
      wl_touch_destroy(t);
}

static INLINE void wayland_output_release(struct wl_output *o)
{
#ifdef WL_OUTPUT_RELEASE_SINCE_VERSION
   if (wl_output_get_version(o) >= WL_OUTPUT_RELEASE_SINCE_VERSION)
      wl_output_release(o);
   else
#endif
      wl_output_destroy(o);
}

static INLINE void wayland_seat_release(struct wl_seat *s)
{
#ifdef WL_SEAT_RELEASE_SINCE_VERSION
   if (wl_seat_get_version(s) >= WL_SEAT_RELEASE_SINCE_VERSION)
      wl_seat_release(s);
   else
#endif
      wl_seat_destroy(s);
}

#include "../input_driver.h"

#ifdef HAVE_EGL
#include "../../gfx/common/egl_common.h"
#endif

#ifdef HAVE_VULKAN
#include "../../gfx/common/vulkan_common.h"
#endif

/* Generated from wayland protocol files by generate_wayland_protos.sh */
#include "../../gfx/common/wayland/content-type-v1.h"
#include "../../gfx/common/wayland/cursor-shape-v1.h"
#include "../../gfx/common/wayland/fractional-scale-v1.h"
#include "../../gfx/common/wayland/xdg-output-unstable-v1.h"
#include "../../gfx/common/wayland/idle-inhibit-unstable-v1.h"
#include "../../gfx/common/wayland/pointer-constraints-unstable-v1.h"
#include "../../gfx/common/wayland/relative-pointer-unstable-v1.h"
#include "../../gfx/common/wayland/presentation-time.h"
#include "../../gfx/common/wayland/single-pixel-buffer-v1.h"
#include "../../gfx/common/wayland/tearing-control-v1.h"
#include "../../gfx/common/wayland_color.h"
#include "../../gfx/common/wayland_present.h"
#include "../../gfx/video_defines.h"

#include "../../gfx/common/wayland/viewporter.h"
#include "../../gfx/common/wayland/xdg-decoration-unstable-v1.h"
#include "../../gfx/common/wayland/xdg-shell.h"
#include "../../gfx/common/wayland/xdg-toplevel-icon-v1.h"
#include "../../gfx/common/wayland/xdg-toplevel-tag-v1.h"

#ifdef WEBOS
#include "wayland_common_webos.h"
#endif

#define WL_SURFACE_SET_BUFFER_SCALE_SINCE_VERSION 3

#define FRACTIONAL_SCALE_V1_DEN 120
#define FRACTIONAL_SCALE_MULT(v, scale_num) \
   (((v) * (scale_num) + FRACTIONAL_SCALE_V1_DEN / 2) / FRACTIONAL_SCALE_V1_DEN)

#define UDEV_KEY_MAX            0x2ff
#define UDEV_MAX_KEYS           (UDEV_KEY_MAX + 7) / 8

#define MAX_TOUCHES             16

#define WL_ARRAY_FOR_EACH(pos, array, type) \
	for (pos = (type)(array)->data; \
	     (const char *) pos < ((const char *) (array)->data + (array)->size); \
	     (pos)++)

#ifdef HAVE_LIBDECOR_H
#include <libdecor.h>
#endif

typedef struct touch_pos
{
   /* The surface it went down on: a screen's own window's, or NULL */
   struct wl_surface *surface;
   int32_t id;
   unsigned x;
   unsigned y;
   /* The screen's own window it is in; 0 for the main window */
   unsigned window;
   unsigned generation;
   bool active;
} touch_pos_t;

typedef struct output_info
{
   struct wl_output *output;
   int refresh_rate;
   uint32_t global_id;
   /* The mode the output is running, packed. */
   unsigned dims;
   /* Logical size from xdg_output, packed; 0 if unavailable. */
   unsigned logical_dims;
   struct zxdg_output_v1 *xdg_output;
   unsigned scale;
   /* Turned 90 or 270: the mode's width is the logical height */
   bool rotated;
   /* wl_output v4's name, as gfx_ctx_wl_connector_code() has it */
   unsigned connector;
   char *make;
   char *model;
#ifdef HAVE_VIDEO_WINDOWS
   struct gfx_ctx_wayland_data *wl;
   /* wl_output v4's, e.g. "DP-2"; NULL below it */
   char *name;
#endif
} output_info_t;

typedef struct display_output
{
   output_info_t *output;
   struct wl_list link;
} display_output_t;

typedef struct surface_output
{
   output_info_t *output;
   struct wl_list link;
} surface_output_t;

struct gfx_ctx_wayland_data;

#if defined(HAVE_MENU) && defined(HAVE_RQR)
#include <retro_atomic.h>
struct wl_qr_send
{
   int fd;
   unsigned pos;
   int64_t deadline;
};

struct wl_qr_drag
{
   unsigned ticket;
   uint32_t press, serial;
   bool text, shift, core;
   struct wl_data_source *source;
   const struct menu_qr_transfer *transfer;
   int64_t deadline;
   struct wl_qr_send sends[4];
   unsigned count;
   /* The default queue also sees our own offer on drag enter. */
   retro_atomic_int_t outgoing;
};
#endif

typedef struct input_ctx_wayland_data
{
   struct wl_display *dpy;
#if defined(HAVE_MENU) && defined(HAVE_RQR)
   struct wl_qr_drag qr;
#endif
   const input_device_driver_t *joypad;
   struct gfx_ctx_wayland_data *gfx;
   /* The event queue of the seat and of what comes from it - the
    * keyboard, the pointer, touch, relative motion. Only the input
    * driver's poll dispatches it (wayland_input_dispatch()), so those
    * events reach their handlers on the frontend's thread, whichever
    * thread read them off the connection. NULL: the seat is on the
    * default queue with everything else, as it used to be. */
   struct wl_event_queue *queue;
   /* events handled, and how many of them on a thread that is not the
    * frontend's; logged when the connection is closed */
   unsigned events;
   unsigned events_elsewhere;

   int fd;

   /* Wayland uses Linux keysyms. */
   uint8_t key_state[UDEV_MAX_KEYS];

   struct
   {
      struct wl_surface *surface;
      /* The screen's own window it is in; 0 for the main window */
      unsigned window;
      unsigned generation;
      uint32_t last_pos;   /* VIDEO_POS_PACK */
      uint32_t pos;        /* VIDEO_POS_PACK */
      uint32_t delta;      /* VIDEO_POS_PACK */
      /* Raw motion not yet a whole pixel, in 1/256 of one, as
       * wl_fixed_t keeps it (VIDEO_POS_PACK; each half under 256) */
      uint32_t delta_rem;
      /* What is left over of a buffer pixel from locked motion, in
       * 1/(256 * FRACTIONAL_SCALE_V1_DEN) of one (VIDEO_POS_PACK;
       * each half stays under 30720) */
      uint32_t locked_rem;
      /* Scroll of the current wl_pointer frame (seat v5+) */
      int axis_120[2];
      int axis_ticks[2];
      wl_fixed_t axis_value[2];
      uint32_t axis_source;
      bool axis_discrete;
      bool last_valid;
      bool focus;
      /* Its place and wheel not taken, decided at enter: what is in
       * flight for a window that has gone stays out */
      bool gated;
      bool left, right, middle, side, extra;
      bool wu, wd, wl, wr;
   } mouse;

   bool keyboard_focus;
   bool blocked;
} input_ctx_wayland_data_t;

typedef struct data_offer_ctx
{
  struct wl_data_offer *offer;
  struct wl_data_device *data_device;
  struct wl_surface *surface;
  wl_fixed_t x, y;
  const char *text_mime;  /* Preferred plain text format offered by the source. */
  const char *accepted_mime;
  bool is_file_mime_type;
  const char *image_mime;
  char binary_mime[128];
  bool is_gnome_files;
  bool dropped;
  enum wl_data_device_manager_dnd_action supported_actions;
} data_offer_ctx;

/* Per-backend hook invoked from the common shell-surface configure
 * handlers, between the shared configure processing and the clearing
 * of 'configured'.  EGL uses it to resize/create the wl_egl_window;
 * Vulkan needs no additional action and passes NULL. */
/* Not on webOS, whose Wayland library is an older one, without proxy
 * wrappers or wl_display_roundtrip_queue(): its own code puts the seat
 * on the input queue with what it has (wayland_common_webos.c), and
 * the input driver's poll dispatches it the same way
 * (WAYLAND_HAVE_QUEUE_DISPATCH, which needs only reads of one queue -
 * and the backport, where it is built, falls back to the default queue
 * on a library without them). */
#ifndef WEBOS
#define WAYLAND_HAVE_INPUT_QUEUE 1
#endif
#define WAYLAND_HAVE_QUEUE_DISPATCH 1

/* The input driver's poll: dispatch the input queue, reading the
 * connection if nothing else has. Where there is no input queue it is
 * flush_wayland_fd(), which dispatches everything. */
void wayland_input_dispatch(input_ctx_wayland_data_t *wl);

typedef void (*driver_configure_handler_t)(struct gfx_ctx_wayland_data *wl);

typedef struct gfx_ctx_wayland_data
{
#ifdef HAVE_EGL
   egl_ctx_data_t egl;
   struct wl_egl_window *win;
#endif
   struct wl_registry *registry;
   struct wl_compositor *compositor;
   struct wp_viewporter *viewporter;
   struct wp_fractional_scale_manager_v1 *fractional_scale_manager;
   struct zxdg_output_manager_v1 *xdg_output_manager;
   uint32_t xdg_output_manager_id;
   struct wl_surface *surface;
   struct xdg_surface *xdg_surface;
   struct wp_viewport *viewport;
   struct wp_fractional_scale_v1 *fractional_scale;
   struct xdg_wm_base *xdg_shell;
   struct xdg_toplevel *xdg_toplevel;
   struct xdg_toplevel_icon_manager_v1 *xdg_toplevel_icon_manager;
   struct xdg_toplevel_tag_manager_v1 *xdg_toplevel_tag_manager;
   struct wp_tearing_control_manager_v1 *tearing_control_manager;
   struct wp_tearing_control_v1 *tearing_control;
   /* The compositor's colour management, for an HDR GL surface */
   wl_color_t color;
   wl_present_t present;
   wl_frame_t frame;
   /* Skip Late Frames, for the EGL swap */
   video_late_wait_t late;
   bool skip_late_frames;
   /* The GPUs the GL GPU index chooses from, as published to the menu */
   struct gfx_gpu_names *gl_gpu_list;
   struct wl_keyboard *wl_keyboard;
   struct wl_pointer  *wl_pointer;
   struct zwp_relative_pointer_v1 *wl_relative_pointer;
   struct zwp_locked_pointer_v1 *locked_pointer;
   struct wl_touch *wl_touch;
   struct wl_seat *seat;
   struct wl_shm *shm;
   struct wl_data_device_manager *data_device_manager;
   struct wl_data_device *data_device;
#ifdef WEBOS
   struct wl_shell *shell;
   struct wl_shell_surface *shell_surface;
   struct wl_webos_shell *webos_shell;
   struct wl_webos_shell_surface *webos_shell_surface;
#ifdef HAVE_WEBOS_EXTRA_PROTOS
   struct wl_webos_foreign *webos_foreign;
   struct wl_webos_surface_group_compositor *webos_surface_group_compositor;
   struct wl_webos_input_manager *webos_input_manager;
#endif
#endif
   data_offer_ctx *current_drag_offer;
   data_offer_ctx *clipboard_offer;
   struct wl_data_source *clipboard_source;
   const char *clipboard_text;
   void *clipboard_owner;
   frontend_clipboard_release_t clipboard_release;
   uint32_t clipboard_serial;
#ifdef HAVE_LIBDECOR_H
   struct libdecor *libdecor_context;
   struct libdecor_frame *libdecor_frame;
#ifdef HAVE_DYLIB
   dylib_t libdecor;
#define RA_WAYLAND_SYM(rc,fn,params) rc (*fn) params;
#include "../../gfx/common/wayland/libdecor_sym.h"
#endif
#endif
   struct zxdg_decoration_manager_v1 *deco_manager;
   struct zxdg_toplevel_decoration_v1 *deco;
   struct zwp_idle_inhibit_manager_v1 *idle_inhibit_manager;
   struct zwp_idle_inhibitor_v1 *idle_inhibitor;
   struct zwp_pointer_constraints_v1 *pointer_constraints;
   struct zwp_relative_pointer_manager_v1 *relative_pointer_manager;
   struct wp_cursor_shape_manager_v1 *cursor_shape_manager;
   struct wp_cursor_shape_device_v1 *cursor_shape_device;
   struct wp_content_type_manager_v1 *content_type_manager;
   struct wp_content_type_v1 *content_type;
   struct wp_single_pixel_buffer_manager_v1 *single_pixel_manager;
   output_info_t *current_output;
#ifdef HAVE_VULKAN
   gfx_ctx_vulkan_data_t vk;
#endif
   input_ctx_wayland_data_t input; /* ptr alignment */
   struct wl_list all_outputs;
   struct wl_list current_outputs;

#ifdef WEBOS
   struct wl_list all_seats;
#endif
   struct
   {
      struct wl_cursor *default_cursor;
      struct wl_cursor_theme *theme;
      struct wl_surface *surface;
      uint32_t serial;
      unsigned scale;   /* the scale the theme was loaded at */
      bool visible;
   } cursor;

   int num_active_touches;
   int swap_interval;
   touch_pos_t active_touch_positions[MAX_TOUCHES]; /* int32_t alignment */
   /* The surface's size, the buffer behind it, and the size to go
    * back to when the compositor lets the window float again, each
    * packed. */
   unsigned dims;
   unsigned buffer_dims;
   unsigned floating_dims;
   /* Taken when the context is made, which a change of the setting
    * redoes: swap_buffers runs on the thread that draws */
   unsigned max_swapchain_images;
   unsigned last_buffer_scale;
   unsigned pending_buffer_scale;
   unsigned buffer_scale;
   unsigned preferred_buffer_scale; /* wl_surface v6; 0 until sent */
   unsigned last_fractional_scale_num;
   unsigned pending_fractional_scale_num;
   unsigned fractional_scale_num;
#ifdef WEBOS
   uint32_t webos_surface_state;
#endif
   bool core_hw_context_enable;
   bool fullscreen;
   bool fullscreen_requested;
   bool fullscreen_pending;
   bool maximized;
   bool resize;
   bool configured;
   bool suspended;
   bool ignore_configuration;
   /* See wl_configure_names_splash() */
   bool splash_recorded;
   driver_configure_handler_t driver_configure_handler;
   /* State from xdg_toplevel.configure, held until the compositor's
    * xdg_surface.configure marks it current (xdg-shell latching). */
   struct
   {
      /* The size asked for, packed; a zero axis leaves the choice
       * to us. */
      unsigned dims;
      bool fullscreen;
      bool maximized;
      bool resizing;
      bool activated;
      bool floating;
      bool suspended;
      bool pending;
   } cfg_pending;
   bool activated;
   bool reported_display_size;
#ifdef HAVE_VIDEO_WINDOWS
   /* The outputs to publish again: one changed, or the main window
    * went to another */
   bool video_monitors_dirty;
   bool video_monitors_own_dirty;
#endif
} gfx_ctx_wayland_data_t;

#ifdef HAVE_XKBCOMMON
/* FIXME: Move this into a header? */
int init_xkb(int fd, size_t len);
int handle_xkb(int code, int value);
void handle_xkb_state_mask(uint32_t depressed,
      uint32_t latched, uint32_t locked, uint32_t group);
void free_xkb(void);
#endif

void gfx_ctx_wl_show_mouse(void *data, bool state);

/* Loads the cursor theme at the scale the surface is drawn at; does
 * nothing while the loaded one still fits. */
void gfx_ctx_wl_cursor_load(gfx_ctx_wayland_data_t *wl);

void flush_wayland_fd(void *data);

#ifdef HAVE_VIDEO_WINDOWS
/* A keyboard enter or leave: one of a secondary screen's surfaces goes
 * to its window (gfx/common/wayland_common.c), on the thread that runs
 * the context. Called on whichever thread handles the seat's events. */
void wl_video_window_keyboard(gfx_ctx_wayland_data_t *wl,
      struct wl_surface *surface, bool focused);
/* Whether a secondary screen's window is open and the surface is not
 * the main window's: a screen's, or a decoration's. Any thread. */
bool wl_video_windows_not_main(gfx_ctx_wayland_data_t *wl,
      struct wl_surface *surface);
/* The screen whose window @surface is, with its generation, and the
 * place @sx,@sy on it as one in the window; 0 for none. Any thread. */
unsigned wl_video_window_point(gfx_ctx_wayland_data_t *wl,
      struct wl_surface *surface, wl_fixed_t sx, wl_fixed_t sy,
      unsigned *generation, uint32_t *pos);
/* An output's properties changed: secondary screens' windows on it
 * take its scale again. On the thread that runs the context. */
void wl_video_windows_rescale(void);
/* An output changed or went away: what the compositor does to secondary
 * screens' windows then is not the user's. On the thread that runs the
 * context. */
void wl_video_windows_unsettled(void);
#endif

extern const struct wl_keyboard_listener keyboard_listener;

extern const struct wl_pointer_listener pointer_listener;

extern const struct zwp_relative_pointer_v1_listener relative_pointer_listener;

extern const struct zwp_locked_pointer_v1_listener locked_pointer_listener;

extern const struct wl_touch_listener touch_listener;

extern const struct wl_seat_listener seat_listener;

extern const struct wp_fractional_scale_v1_listener wp_fractional_scale_v1_listener;

/* A connector's name as compositors give it for a wl_output ("DP-2",
 * "HDMI-A-1", Mutter's "HDMI-1"), as the kind and number DRM has for
 * it (DRM_VBLANK_CONNECTOR_CODE); 0 for a name that is not one. */
unsigned gfx_ctx_wl_connector_code(const char *name);

/* The connector of the output the window is on, 0 for none or one
 * with no name, for the display server's vblank clock, which keeps
 * it. Set by the thread that runs the surface's events, read by any. */
void gfx_ctx_wl_window_connector_set(unsigned code);
unsigned gfx_ctx_wl_window_connector(void);

extern const struct wl_surface_listener wl_surface_listener;

extern const struct xdg_wm_base_listener xdg_shell_listener;


extern const struct wl_output_listener output_listener;

extern const struct wl_registry_listener registry_listener;

extern const struct wl_buffer_listener shm_buffer_listener;

void wayland_clipboard_destroy(gfx_ctx_wayland_data_t *wl);
extern const struct wl_data_device_listener data_device_listener;

extern const struct wl_data_offer_listener data_offer_listener;

#ifdef WEBOS
extern void wl_keyboard_handle_key_webos(void *data, struct wl_keyboard *keyboard, uint32_t serial,
   uint32_t time, uint32_t key, uint32_t state);
#endif

#endif
