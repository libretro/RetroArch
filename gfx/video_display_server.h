/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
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

#ifndef __VIDEO_DISPLAY_SERVER__H
#define __VIDEO_DISPLAY_SERVER__H

#include <stddef.h>
#include <stdint.h>

#include <retro_common_api.h>
#include <boolean.h>

#include <retro_inline.h>
#include <libretro.h>

#include "video_defines.h"
#include "modeline/modeline_core.h"

RETRO_BEGIN_DECLS

enum display_server_flags
{
   DISPSERV_CTX_FLAGS_NONE = 0,
   /* The server can apply a video_modeline_t through its modeline_*
    * ops (the bit the CRT consumer and the menu look for). */
   DISPSERV_CTX_MODELINE,
   /* The server has resolution list callbacks but nothing to list them
    * from right now (the Wayland server away from GNOME): the menu and
    * the refresh rate autoswitch treat it as having none. */
   DISPSERV_CTX_NO_RESOLUTION_LIST
};

/* One-cycle alias for the bit's previous name. */
#define DISPSERV_CTX_CRT_SWITCHRES DISPSERV_CTX_MODELINE

/* One physical output as the display server sees it, for the
 * monitor-index mapping and a future per-head selection. */
typedef struct video_output_info
{
   int  id;             /* server-specific handle (XRandR output index,
                           EnumDisplayMonitors index, DRM connector id) */
   int  x, y;           /* placement in desktop coordinates */
   unsigned dims;
   bool primary;
   char name[64];       /* connector name (DVI-0, \\.\DISPLAY1, HDMI-A-1) */
} video_output_info_t;

typedef struct video_display_config
{
   unsigned dims;
   unsigned bpp;
   unsigned refreshrate;
   unsigned idx;
   bool current;
   bool interlaced;
   bool dblscan;
   float refreshrate_float;
} video_display_config_t;

typedef struct video_display_server
{
   void *(*init)(void);
   void (*destroy)(void *data);
   bool (*set_window_opacity)(void *data, unsigned opacity);
   bool (*set_window_progress)(void *data, int progress, bool finished);
   bool (*set_window_decorations)(void *data, bool on);
   bool (*set_resolution)(void *data, unsigned dims,
         int int_hz, float hz, int center, int monitor_index, int xoffset, int padjust);
   void *(*get_resolution_list)(void *data,
         unsigned *size);
   const char *(*get_output_options)(void *data);
   void (*set_screen_orientation)(void *data, enum rotation rotation);
   enum rotation (*get_screen_orientation)(void *data);
   float (*get_refresh_rate)(void *data);
   void (*get_video_output_size)(void *data,
         unsigned *dims, char *s, size_t len);
   void (*get_video_output_prev)(void *data);
   void (*get_video_output_next)(void *data);
   bool (*get_metrics)(void *data, enum display_metric_types type,
         float *value);
   uint32_t (*get_flags)(void *data);
   /* Display scanout timing, for Scanline Sync.
    *
    * get_scanline returns the current beam position in scanlines,
    * blanking included, or a negative value if unavailable.
    * wait_vblank returns the display's vblank count and, in @at, when
    * the latest one was (cpu_features_get_time_usec's clock), after
    * waiting @timeout_us at most for the count to pass @seen. It
    * returns 0, without waiting, while it has no vblank events to
    * count. For one calling thread.
    *
    * Both are optional and a server may implement one without the
    * other, but Scanline Sync needs get_scanline: it targets a specific
    * line, and takes the line count from DISPLAY_METRIC_TOTAL_LINES
    * where the server knows it. A server offering only wait_vblank
    * cannot drive it. A server may refresh what its beam depends on,
    * such as VRR, only when asked for DISPLAY_METRIC_TOTAL_LINES,
    * outside Scanline Sync's wait, so a caller asks for that first.
    *
    * win32 implements both through D3DKMT; KMS implements get_scanline
    * from DRM's vblank timestamps. X11's glXWaitForMscOML and Wayland's
    * presentation-time are not wired up. */
   int  (*get_scanline)(void *data);
   unsigned (*wait_vblank)(void *data, unsigned seen,
         unsigned timeout_us, retro_time_t *at);

   /* Video modeline application. The engine in gfx/modeline/ generates
    * a full video_modeline_t; these ops put it on the wire. A server
    * that cannot program timings leaves them NULL and the consumer
    * generates only.
    *
    * open picks the screen and the vendor path (win32: PowerStrip if
    * asked, else ATI legacy or ADL from the PCI id; x11: XRandR
    * output). close restores the desktop and releases it. caps
    * reports MODELINE_CAPS_* for what the path can do: XRandR adds
    * modes, ADL and PowerStrip rewrite listed ones. enum fills the
    * OS's mode list with the desktop entry tagged MODELINE_DESKTOP
    * and returns the count, or -1. add/update/delete stage a change
    * to one mode and may store a handle in platform_data; flush
    * commits what was staged (ADL's list refresh and monitor resync
    * happen once here rather than per mode). set switches to a mode
    * that is already in the list.
    *
    * list_outputs enumerates the heads the server can drive and
    * returns the count (or -1); open binds one of them through
    * ds->screen ("auto", an index, or a connector name), which is
    * where the RetroArch monitor index lands. */
   int      (*modeline_list_outputs)(void *data, video_output_info_t *out, int max);
   bool     (*modeline_open)(void *data, const video_modeline_disp_t *ds);
   void     (*modeline_close)(void *data);
   unsigned (*modeline_caps)(void *data);
   int      (*modeline_enum)(void *data, video_modeline_t *modes, int max);
   bool     (*modeline_add)(void *data, video_modeline_t *mode);
   bool     (*modeline_update)(void *data, video_modeline_t *mode);
   bool     (*modeline_delete)(void *data, video_modeline_t *mode);
   bool     (*modeline_set)(void *data, video_modeline_t *mode);
   bool     (*modeline_flush)(void *data);

   /* The EDID of the display the RetroArch window is on, copied into
    * out (at most max bytes, whole 128-byte blocks) and its length
    * returned, or -1 when the server has no way to read one: KMS
    * reads the connector's EDID property, X11 the XRandR output
    * property with the DRM sysfs node as fallback, Wayland the sysfs
    * node for the wl_output name, Win32 the PnP monitor's registry
    * key, VideoCore the HDMI DDC through tvservice. Optional; the menu shows "not available" for NULL. */
   int      (*get_edid)(void *data, uint8_t *out, size_t max);
   /* Block the calling thread until the windowing system's event
    * transport has something readable, or @ms milliseconds pass,
    * whichever comes first - and dispatch nothing: the next input
    * poll consumes as it always did. Returns false when this server
    * has no waitable source, and the caller sleeps instead. A server
    * whose host drives the main loop itself (an OS run loop calling
    * into us) returns true without waiting; the host's loop is the
    * wait. */
   bool     (*idle_wait)(void *data, unsigned ms);
   const char *ident;
   /* The refresh rate of the output the RetroArch window is on, or 0
    * when the server cannot tell: on a desktop of several monitors at
    * different rates, get_refresh_rate answers for one of them, not
    * necessarily this one. Optional, and after ident so a server
    * without it needs no entry; video_driver_get_window_refresh_rate()
    * falls back to get_refresh_rate. */
   float    (*get_window_refresh_rate)(void *data);
   /* Optional temporary refresh ownership. Begin selects an advertised
    * progressive mode at the current geometry. End conditionally restores
    * the captured output and frees the opaque lease. Cold transitions only. */
   void    *(*begin_media_refresh)(void *data, unsigned num, unsigned den);
   void     (*end_media_refresh)(void *data, void *lease);
   bool     (*media_refresh_current)(void *data, void *lease,
         unsigned num, unsigned den);
   /* Whether the output lists a mode of size dims (packed) at hz, read
    * from the server's own mode state in place - what
    * video_display_server_has_refresh_rate() would otherwise build the
    * whole resolution list for. Optional; NULL takes that route. */
   bool     (*has_refresh_rate)(void *data, unsigned dims, float hz);
} video_display_server_t;

void* video_display_server_init(enum rarch_display_type type);

void video_display_server_destroy(void);

void video_display_server_media_refresh(unsigned num, unsigned den);

bool video_display_server_get_flags(gfx_ctx_flags_t *flags);

int  video_display_server_get_scanline(void);
unsigned video_display_server_wait_vblank(unsigned seen,
      unsigned timeout_us, retro_time_t *at);

/* The beam's line elapsed_ns after line 0 of a frame frame_ns long
 * and total_lines tall, blanking included. elapsed_ns may be
 * negative or span frames; -1 without a frame. */
static INLINE int video_display_server_scanline_from_time(
      int64_t elapsed_ns, uint64_t frame_ns, unsigned total_lines)
{
   int64_t phase;

   if (!frame_ns || !total_lines)
      return -1;

   /* A negative elapsed leaves a negative remainder */
   phase = elapsed_ns % (int64_t)frame_ns;
   if (phase < 0)
      phase += (int64_t)frame_ns;

   return (int)(((uint64_t)phase * total_lines) / frame_ns);
}

bool video_display_server_set_window_opacity(unsigned opacity);

/* The idle wait through the current display server; false when
 * there is none or it has no waitable source. */
bool video_display_server_idle_wait(unsigned ms);

bool video_display_server_set_window_progress(int progress, bool finished);

bool video_display_server_set_window_decorations(bool on);

bool video_display_server_set_resolution(
      unsigned dims,
      int int_hz, float hz, int center, int monitor_index, int xoffset, int padjust);

void *video_display_server_get_resolution_list(unsigned *size);

const char *video_display_server_get_output_options(void);

const char *video_display_server_get_ident(void);

void video_display_server_set_screen_orientation(enum rotation rotation);

float video_display_server_get_refresh_rate(void);

unsigned video_display_server_get_swap_interval_cap(void);

bool video_display_server_get_video_output_size(
      unsigned *dims, char *s, size_t len);

bool video_display_server_get_video_output_prev(void);

bool video_display_server_get_video_output_next(void);

bool video_display_server_get_metrics(
      enum display_metric_types type, float *value);

bool video_display_server_can_set_screen_orientation(void);

bool video_display_server_has_resolution_list(void);

bool video_display_server_has_scanline(void);

void video_switch_refresh_rate_maybe(float *refresh_rate, bool *video_switch_refresh_rate);

bool video_display_server_set_refresh_rate(float hz);

bool video_display_server_has_refresh_rate(float hz);

void video_display_server_restore_refresh_rate(void);

/* The refresh rate to save: the configured one while the display is
 * switched to another for the running content. */
float video_display_server_get_saved_refresh_rate(void);

enum rotation video_display_server_get_screen_orientation(void);

/* The current server's modeline ops as an engine ops table, with data
 * bound. Returns false and leaves ops untouched when the server has
 * no modeline application path. */
struct video_modeline_ops;
bool video_display_server_get_modeline_ops(struct video_modeline_ops *ops);

/* True when an SDL2 or SDL3 video driver or context owns the window,
 * so the matching SDL display server can switch among its listed
 * modes. */
bool video_display_server_sdl_available(void);

/* The heads the mode server can drive; count, or -1 without a list. */
int video_display_server_list_outputs(video_output_info_t *out, int max);

/* The active display's EDID through the current server's get_edid;
 * length copied, or -1 when unsupported or unreadable. */
int video_display_server_get_edid(uint8_t *out, size_t max);

extern const video_display_server_t dispserv_win32;
extern const video_display_server_t dispserv_uwp;
extern const video_display_server_t dispserv_x11;
extern const video_display_server_t dispserv_wl;
/* Starts the Wayland display server's DRM lease report - a log line,
 * worked out on a thread of its own - once per instance. Called where
 * the log is on to show it. */
void wl_display_server_report_lease(void *data);
extern const video_display_server_t dispserv_kms;
extern const video_display_server_t dispserv_videocore;
extern const video_display_server_t dispserv_android;
extern const video_display_server_t dispserv_apple;
extern const video_display_server_t dispserv_sdl2;
extern const video_display_server_t dispserv_sdl3;
extern const video_display_server_t dispserv_gx;
extern const video_display_server_t dispserv_ps3;

RETRO_END_DECLS

#endif
