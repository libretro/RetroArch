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

#include <stdlib.h>

#include <retro_miscellaneous.h>
#include <string/stdstring.h>
#include <string/rstrtod.h>

#include <sixel.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#endif

#include "../font_driver.h"
#include "../common/cpu_frame_xrgb.h"
#include "../common/cpu_menu_memory.h"
#include "../video_frame_held.h"

#include "../../driver.h"
#include "../../configuration.h"
#include "../../retroarch.h"
#include "../../verbosity.h"
#include "../../frontend/frontend_driver.h"

#ifndef _WIN32
#define HAVE_SYS_IOCTL_H
#include <sys/ioctl.h>
#endif

#ifdef HAVE_TERMIOS_H
#include <termios.h>
#endif

#define HAVE_SYS_SELECT_H

#ifdef _WIN32
#include <winsock2.h>
#else
#include <unistd.h>
#include <sys/select.h>
#endif

#ifndef SIXEL_PIXELFORMAT_BGRA8888
#error "Old version of libsixel detected, please upgrade to at least 1.6.0."
#endif

#define SIXEL_COLORS 256

typedef struct sixel
{
   /* The menu's frame, a copy where it is not in menu_mem */
   const void *menu_source;
   void *menu_frame;
   size_t menu_frame_cap;
   cpu_frame_xrgb_t xrgb;
   gfx_cpu_menu_memory_t menu_mem;
   double scale;
   /* The frame in the terminal, or the one the menu shown was over */
   video_frame_held_t frame_held;
   SIXELSTATUS sixel_status;
   enum scaler_pix_fmt video_fmt;
   enum scaler_pix_fmt menu_fmt;
   unsigned menu_dims;
   unsigned menu_pitch;
   /* What was last drawn, and the size it was drawn at: the core's by
    * SIXEL_SCALE, or without a core the menu's */
   unsigned frame_dims;
   unsigned screen_dims;
   bool held_menu;
   bool menu_changed;
} sixel_t;

typedef struct
{
   const font_renderer_driver_t *font_driver;
   void *font_data;
   sixel_t *sixel;
} sixel_raster_t;

static void *sixel_font_init(void *data,
      const char *font_path, float font_size,
      bool is_threaded)
{
   sixel_raster_t *font  = (sixel_raster_t*)calloc(1, sizeof(*font));

   if (!font)
      return NULL;

   font->sixel = (sixel_t*)data;

   if (!font_renderer_create_default(
            &font->font_driver,
            &font->font_data, font_path, font_size, FONT_ATLAS_FORMAT_A8))
   {
      free(font);
      return NULL;
   }

   return font;
}

static void sixel_font_free(void *data, bool is_threaded)
{
  sixel_raster_t *font  = (sixel_raster_t*)data;
  if (!font)
     return;

  if (font->font_driver && font->font_data && font->font_driver->free)
     font->font_driver->free(font->font_data);

  free(font);
}

static int sixel_font_get_message_width(void *data, const char *msg,
      size_t msg_len, float scale) { return 0; }
static const struct font_glyph *sixel_font_get_glyph(
      void *data, uint32_t code) { return NULL; }
/* TODO/FIXME: add text drawing support */
static void sixel_font_render_msg(
      void *userdata,
      void *data,
      const char *msg, size_t msg_len,
      const struct font_params *_params) { }

/*
 * VIDEO DRIVER
 */

static int sixel_write(char *data, int size, void *priv)
{
   return fwrite(data, 1, size, (FILE*)priv);
}

static SIXELSTATUS output_sixel(unsigned char *pixbuf, int width, int height,
      int ncolors, int pixelformat)
{
   sixel_output_t *context = sixel_output_create(sixel_write, stdout);
   sixel_dither_t *dither  = sixel_dither_create(ncolors);
   SIXELSTATUS      status = SIXEL_BAD_ALLOCATION;

   if (context && dither)
   {
      status = sixel_dither_initialize(dither, pixbuf,
            width, height,
            pixelformat,
            SIXEL_LARGE_AUTO,
            SIXEL_REP_AUTO,
            SIXEL_QUALITY_AUTO);

      if (!SIXEL_FAILED(status))
         status = sixel_encode(pixbuf, width, height,
               pixelformat, dither, context);
   }

   if (context)
      sixel_output_unref(context);
   if (dither)
      sixel_dither_unref(dither);

   return status;
}

#ifdef HAVE_SYS_IOCTL_H
#ifdef HAVE_TERMIOS_H
static int wait_stdin(int usec)
{
#ifdef HAVE_SYS_SELECT_H
   fd_set rfds;
   struct timeval tv;
#endif  /* HAVE_SYS_SELECT_H */
   int ret = 0;

#ifdef HAVE_SYS_SELECT_H
   tv.tv_sec  = usec / 1000000;
   tv.tv_usec = usec % 1000000;
   FD_ZERO(&rfds);
   FD_SET(STDIN_FILENO, &rfds);
   ret = select(STDIN_FILENO + 1, &rfds, NULL, NULL, &tv);
#else
   (void) usec;
#endif  /* HAVE_SYS_SELECT_H */

   return ret;
}
#endif
#endif

static void scroll_on_demand(int pixelheight)
{
#ifdef HAVE_SYS_IOCTL_H
   struct winsize size = {0, 0, 0, 0};
#endif
#ifdef HAVE_TERMIOS_H
   struct termios old_termios;
   struct termios new_termios;
#endif
   int row = 0;
   int col = 0;
   int cellheight;
   int scroll;

#ifdef HAVE_SYS_IOCTL_H
   ioctl(STDOUT_FILENO, TIOCGWINSZ, &size);
   if (size.ws_ypixel <= 0)
   {
      printf("\033[H\0337");
      return;
   }
#ifdef HAVE_TERMIOS_H
   /* set the terminal to cbreak mode */
   tcgetattr(STDIN_FILENO, &old_termios);
   memcpy(&new_termios, &old_termios, sizeof(old_termios));
   new_termios.c_lflag &= ~(ECHO | ICANON);
   new_termios.c_cc[VMIN] = 1;
   new_termios.c_cc[VTIME] = 0;
   tcsetattr(STDIN_FILENO, TCSAFLUSH, &new_termios);

   /* request cursor position report */
   printf("\033[6n");

   if (wait_stdin(1000 * 1000) != (-1))
   {
      /* wait 1 sec */
      if (scanf("\033[%d;%dR", &row, &col) == 2)
      {
         cellheight = pixelheight * size.ws_row / size.ws_ypixel + 1;
         scroll = cellheight + row - size.ws_row + 1;
         printf("\033[%dS\033[%dA", scroll, scroll);
         printf("\0337");
      }
      else
      {
         printf("\033[H\0337");
      }
   }

   tcsetattr(STDIN_FILENO, TCSAFLUSH, &old_termios);
#else
   printf("\033[H\0337");
#endif  /* HAVE_TERMIOS_H */
#else
   printf("\033[H\0337");
#endif  /* HAVE_SYS_IOCTL_H */
}

static void *sixel_gfx_init(const video_info_t *video)
{
   const char *scale_str                = NULL;
   sixel_t *sixel                       = (sixel_t*)calloc(1, sizeof(*sixel));

   if (!sixel)
      return NULL;


   sixel->video_fmt = video->rgb32 ? SCALER_FMT_ARGB8888 : SCALER_FMT_RGB565;
   sixel->scale     = 1.0;

   if ((scale_str = getenv("SIXEL_SCALE")))
   {
      sixel->scale  = rstrtod(scale_str, NULL);

      /* just in case the conversion fails, pick something sane */
      if (!(sixel->scale > 0.0))
         sixel->scale = 1.0;
   }

   /* no input driver of this driver's own: there is no window system
    * here, and the frontend starts the one that goes with that */
   input_driver_video_window(INPUT_WINDOW_KMS, NULL);

   return sixel;
}

static bool sixel_gfx_frame(void *data, const void *frame,
      unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info)
{
   const void *source        = frame;
   unsigned source_dims      = dims;
   unsigned source_pitch     = pitch;
   const uint32_t *out       = NULL;
   sixel_t *sixel            = (sixel_t*)data;
   enum scaler_pix_fmt fmt   = sixel->video_fmt;
   bool menu                 = false;
   /* The 4x4 frame stands in for a core's where there is none */
   bool core                 = VIDEO_SCALE_W(dims) > 4
      && VIDEO_SCALE_H(dims) > 4;
#ifdef HAVE_MENU
   bool menu_is_alive        = (video_info->menu_st_flags & MENU_ST_FLAG_ALIVE) ? true : false;
#endif

   if (!frame || !VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims))
      return true;

#ifdef HAVE_MENU
   menu_driver_frame(menu_is_alive, video_info);

   if ((menu = menu_is_alive))
   {
      source       = sixel->menu_source;
      source_dims  = sixel->menu_dims;
      source_pitch = sixel->menu_pitch;
      fmt          = sixel->menu_fmt;
   }
#endif

   if (core || (menu && !sixel->screen_dims))
   {
      unsigned of        = core ? dims : source_dims;
      sixel->screen_dims = VIDEO_SCALE_PACK(
            (unsigned)(VIDEO_SCALE_W(of) * sixel->scale),
            (unsigned)(VIDEO_SCALE_H(of) * sixel->scale));
   }

   /* Encoding is slow and the terminal keeps its picture, so one it
    * shows already is not sent again */
   if (     menu == sixel->held_menu && !(menu && sixel->menu_changed)
         && video_frame_held_is(&sixel->frame_held, frame, dims, pitch,
            video_info))
      return true;

   if (menu || core)
      out = cpu_frame_xrgb(&sixel->xrgb, sixel->screen_dims,
            source, source_dims, source_pitch, fmt);

   if (out)
   {
      if (sixel->frame_dims != source_dims)
      {
         scroll_on_demand(VIDEO_SCALE_H(sixel->screen_dims));
         sixel->frame_dims = source_dims;
      }

      printf("\0338");

      sixel->sixel_status = output_sixel((unsigned char*)out,
            VIDEO_SCALE_W(sixel->screen_dims),
            VIDEO_SCALE_H(sixel->screen_dims),
            SIXEL_COLORS, SIXEL_PIXELFORMAT_BGRA8888);
      fflush(stdout);

      if (SIXEL_FAILED(sixel->sixel_status))
      {
         RARCH_ERR("%s\n%s\n",
               sixel_helper_format_error(sixel->sixel_status),
               sixel_helper_get_additional_message());
         out = NULL;
      }
   }
   video_frame_held_set(&sixel->frame_held, out ? frame : NULL, dims, pitch,
         video_info);
   sixel->held_menu    = menu;
   sixel->menu_changed = false;

   if (msg)
      font_driver_render_msg(sixel, msg, strlen(msg), NULL, NULL);

   return true;
}

static bool sixel_gfx_alive(void *data)
{
   /* The video_driver_get_output_dims + conditional set_size dance that
    * used to live here was a copy-paste from d3d8_alive, where the
    * intermediate win32_check_window call mutates the fetched
    * size on window resize.  sixel has no equivalent windowing
    * step, so the get/set was reading and writing back the same
    * values -- a pure no-op.  Drop it. */
   (void)data;
   return true;
}

static void sixel_gfx_set_nonblock_state(void *a, bool b, bool c, unsigned d) { }
static bool sixel_gfx_focus(void *data) { return true; }
static bool sixel_gfx_suppress_screensaver(void *data, bool enable) { return false; }
static bool sixel_gfx_has_windowed(void *data) { return true; }

static void sixel_gfx_free(void *data)
{
   sixel_t *sixel = (sixel_t*)data;

   printf("\033\\");

   if (!sixel)
      return;

   gfx_cpu_menu_memory_destroy(&sixel->menu_mem);
   cpu_frame_xrgb_free(&sixel->xrgb);
   free(sixel->menu_frame);
   free(sixel);
}

static bool sixel_gfx_set_shader(void *data,
      enum rarch_shader_type type, const char *path)
{
   (void)data;
   (void)type;
   (void)path;

   return false;
}

static void sixel_gfx_set_rotation(void *data,
      unsigned rotation)
{
   (void)data;
   (void)rotation;
}

#ifdef HAVE_THREADS
/* The menu's frames are composed here when the threaded wrapper asks, and
 * drawn from where they lie */
static void *sixel_menu_mem_alloc(void *data, size_t size, uintptr_t *id)
{
   sixel_t *vid = (sixel_t*)data;
   return gfx_cpu_menu_memory_alloc(vid ? &vid->menu_mem : NULL, size, id);
}

/* The one shown is drawn with every frame */
static bool sixel_menu_mem_ready(void *data, uintptr_t id)
{
   const sixel_t *vid = (const sixel_t*)data;
   return !vid || (uintptr_t)vid->menu_source != id;
}

static void sixel_menu_mem_free(void *data, uintptr_t id)
{
   sixel_t *vid = (sixel_t*)data;
   if (!vid)
      return;
   if ((uintptr_t)vid->menu_source == id)
      vid->menu_source = NULL;
   gfx_cpu_menu_memory_free(&vid->menu_mem, id);
}
#endif

static void sixel_set_texture_frame(void *data,
      const void *frame, bool rgb32, unsigned dims,
      float alpha)
{
   sixel_t *vid = (sixel_t*)data;
   unsigned pitch = VIDEO_SCALE_W(dims) * (rgb32 ? 4 : 2);
   size_t required = (size_t)pitch * VIDEO_SCALE_H(dims);

   if (!vid || !frame || !required)
      return;

   if (!gfx_cpu_menu_memory_holds(&vid->menu_mem, frame))
   {
      if (required > vid->menu_frame_cap)
      {
         void *tmp = realloc(vid->menu_frame, required);
         if (!tmp)
            return;                     /* keep previous frame intact */
         vid->menu_frame     = tmp;
         vid->menu_frame_cap = required;
      }
      memcpy(vid->menu_frame, frame, required);
      frame = vid->menu_frame;
   }
   vid->menu_source  = frame;
   vid->menu_dims    = dims;
   vid->menu_pitch   = pitch;
   vid->menu_fmt     = rgb32 ? SCALER_FMT_ARGB8888 : SCALER_FMT_RGBA4444;
   vid->menu_changed = true;
}

static void sixel_get_video_output_size(void *data,
      unsigned *dims, char *desc, size_t desc_len) { }
static void sixel_get_video_output_prev(void *data) { }
static void sixel_get_video_output_next(void *data) { }
static void sixel_set_video_mode(void *data, unsigned dims,
      bool fullscreen) { }

static const video_poke_interface_t sixel_poke_interface = {
   NULL, /* get_flags */
   NULL, /* load_texture */
   NULL, /* unload_texture */
   sixel_set_video_mode,
   NULL, /* get_refresh_rate */
   NULL, /* set_filtering */
   sixel_get_video_output_size,
   sixel_get_video_output_prev,
   sixel_get_video_output_next,
   NULL, /* get_current_framebuffer */
   NULL, /* get_proc_address */
   NULL, /* set_aspect_ratio */
   NULL, /* apply_state_changes */
#ifdef HAVE_MENU
   sixel_set_texture_frame,
   NULL, /* set_texture_enable */
   font_driver_render_msg,
   NULL, /* show_mouse */
#else
   NULL, /* set_texture_frame */
   NULL, /* set_texture_enable */
   NULL, /* set_osd_msg */
   NULL, /* show_mouse */
#endif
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
   NULL, /* present_last */
   NULL, /* get_last_present_time */
   NULL, /* hw_ring_install */
   NULL, /* hw_ring_fence_new */
   NULL, /* hw_ring_fence_free */
   NULL, /* hw_ring_fence_signal */
   NULL, /* hw_ring_fence_wait */
   NULL, /* hw_ring_capture */
   NULL, /* hw_ring_present_slot */
   NULL, /* hw_ring_context_new */
   NULL, /* hw_ring_context_free */
   NULL, /* hw_ring_framebuffer */
   NULL, /* update_texture */
   NULL, /* get_swap_interval_cap */
   NULL, /* texture_lend */
   NULL, /* texture_lend_ready */
   NULL, /* get_last_present_wait */
   NULL, /* set_view_count */
   NULL, /* hw_context_destroying */
   NULL, /* get_headset_refresh */
   NULL, /* set_frame_format */
   NULL, /* frame_mem_alloc */
#ifdef HAVE_THREADS
   sixel_menu_mem_ready,
   sixel_menu_mem_free,
#else
   NULL, /* frame_mem_ready */
   NULL, /* frame_mem_free */
#endif
   NULL, /* get_device */
   NULL, /* import_texture */
   NULL, /* get_last_present_sync */
   NULL, /* record_read */
   NULL, /* import_movie_frame */
   NULL, /* get_menu_framebuffer */
#ifdef HAVE_THREADS
   sixel_menu_mem_alloc,
#else
   NULL, /* menu_mem_alloc */
#endif
   0 /* menu_mem_pitch_align */
};

static void sixel_gfx_get_poke_interface(void *data,
      const video_poke_interface_t **iface)
{
   (void)data;
   *iface = &sixel_poke_interface;
}

static void sixel_gfx_set_viewport(void *data, unsigned dims,
      bool force_full, bool allow_rotate) { }

static font_renderer_t sixel_font = {
   sixel_font_init,
   sixel_font_free,
   sixel_font_render_msg,
   "sixel",
   sixel_font_get_glyph,
   NULL,                       /* bind_block */
   NULL,                       /* flush */
   sixel_font_get_message_width,
   NULL                        /* get_line_metrics */
};


video_driver_t video_sixel = {
   sixel_gfx_init,
   sixel_gfx_frame,
   sixel_gfx_set_nonblock_state,
   sixel_gfx_alive,
   sixel_gfx_focus,
   sixel_gfx_suppress_screensaver,
   sixel_gfx_has_windowed,
   sixel_gfx_set_shader,
   sixel_gfx_free,
   "sixel",
   sixel_gfx_set_viewport,
   sixel_gfx_set_rotation,
   NULL, /* viewport_info */
   NULL, /* read_viewport */
#ifdef HAVE_OVERLAY
   NULL, /* get_overlay_interface */
#endif
   sixel_gfx_get_poke_interface,
   NULL, /* wrap_type_to_enum */
   NULL, /* shader_load_begin */
   NULL, /* shader_load_step */
#ifdef HAVE_GFX_WIDGETS
   NULL  /* gfx_widgets_enabled */,
#endif
   NULL, /* invalidate_hw_render_cache */
   NULL, /* read_viewport_hdr */
   &sixel_font
};
