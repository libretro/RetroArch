/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2013-2014 - Tobias Jakobi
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
#include <string.h>

#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/sysmacros.h>
#include <fcntl.h>
#include <unistd.h>
#include <ctype.h>

#include <sys/mman.h>
#include <linux/omapfb.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#endif

#include <math.h>

#include <retro_atomic.h>
#include <retro_inline.h>
#include <gfx/scaler/pixconv.h>
#include <gfx/scaler/scaler.h>
#include <gfx/video_frame.h>
#include <string/stdstring.h>

#include <encodings/utf.h>

#include "../font_driver.h"
#include "../video_views.h"
#include "../video_views_cpu.h"
#include "../video_views_held.h"
#include "../../verbosity.h"

#include "../../configuration.h"
#include "../../driver.h"
#include "../../retroarch.h"

typedef struct omapfb_page
{
  unsigned yoffset;
  void *buf;
  bool used;
} omapfb_page_t;

typedef struct omapfb_state
{
  struct omapfb_plane_info pi;
  struct omapfb_mem_info mi;
  struct fb_var_screeninfo si;
  void* mem;
} omapfb_state_t;

typedef struct omapfb_data
{
  omapfb_page_t *pages;
  const char* fbname;
  void *fb_mem;
  omapfb_page_t *cur_page;
  omapfb_page_t *old_page;
  /* current and saved (for later restore) states */
  omapfb_state_t* current_state;
  omapfb_state_t* saved_state;

  int fd;
  int num_pages;
  unsigned fb_framesize;
  /* native screen size, VIDEO_SCALE_PACK's layout */
  unsigned nat_dims;
  /* bytes per pixel */
  unsigned bpp;
  bool sync;
} omapfb_data_t;

static const char *omapfb_get_fb_device(void)
{
   static char fbname[24] = {0};
   settings_t   *settings = config_get_ptr();
   const int        fbidx = settings->uints.video_monitor_index;

   if (fbidx == 0)
      return "/dev/fb0";

   snprintf(fbname, sizeof(fbname), "/dev/fb%d", fbidx - 1);
   RARCH_LOG("[Omap] Using %s as framebuffer device.\n", fbname);
   return fbname;
}

static omapfb_page_t *omapfb_get_page(omapfb_data_t *pdata)
{
   int i;
   omapfb_page_t *page = NULL;

   for (i = 0; i < pdata->num_pages; ++i)
   {
      if (&pdata->pages[i] == pdata->cur_page)
         continue;
      if (&pdata->pages[i] == pdata->old_page)
         continue;

      if (!pdata->pages[i].used)
      {
         page = &pdata->pages[i];
         break;
      }
   }

   return page;
}

static void omapfb_page_flip(omapfb_data_t *pdata)
{
   if (pdata->sync)
      ioctl(pdata->fd, OMAPFB_WAITFORGO);

   /* TODO: should we use the manual update feature of the OMAP here? */

   pdata->current_state->si.yoffset = pdata->cur_page->yoffset;
   ioctl(pdata->fd, FBIOPAN_DISPLAY, &pdata->current_state->si);

   if (pdata->old_page)
      pdata->old_page->used = false;
}

static int omapfb_read_sysfs(const char *fname, char *s, size_t len)
{
   int ret;
   FILE *f = fopen(fname, "r");
   if (!f)
      return -1;
   ret = fread(s, 1, len - 1, f);
   fclose(f);
   if (ret <= 0)
      return -1;
   s[ret] = 0;
   for (ret--; ret >= 0 && isspace(s[ret]); ret--)
      s[ret] = 0;
   return 0;
}

static INLINE void omapfb_put_pixel_rgb565(
      uint16_t *p, unsigned r, unsigned g, unsigned b)
{
   *p = (((r  >> 3) & 0x1f) << 11) | (((g >> 2) & 0x3f) << 5) | ((b  >> 3) & 0x1f);
}

static INLINE void omapfb_put_pixel_argb8888(
      uint32_t *p, unsigned r, unsigned g, unsigned b)
{
   *p = ((r << 16) & 0xff0000) | ((g << 8) & 0x00ff00) | ((b << 0) & 0x0000ff);
}

static int omapfb_detect_screen(omapfb_data_t *pdata)
{
   struct stat status;
   int i, ret;
   int w, h;
   FILE *f;
   char buff[64];
   char manager_name[64];
   char display_name[64];
   int fb_id, overlay_id = -1, display_id      = -1;

   buff[0] = manager_name[0] = display_name[0] = '\0';

   /* Find out the native screen resolution, which is needed to
    * properly center the scaled image data. */
   ret = stat(pdata->fbname, &status);

   if (ret != 0)
   {
      RARCH_ERR("[Omap] Can't stat \"%s\".\n", pdata->fbname);
      return -1;
   }
   fb_id = minor(status.st_rdev);

   snprintf(buff, sizeof(buff), "/sys/class/graphics/fb%d/overlays", fb_id);
   f = fopen(buff, "r");
   if (!f)
   {
      RARCH_ERR("[Omap] Can't open \"%s\".\n", buff);
      return -1;
   }

   ret = fscanf(f, "%d", &overlay_id);
   fclose(f);
   if (ret != 1)
   {
      RARCH_ERR("[Omap] Can't parse \"%s\".\n", buff);
      return -1;
   }

   snprintf(buff, sizeof(buff), "/sys/devices/platform/omapdss/overlay%d/manager", overlay_id);
   ret = omapfb_read_sysfs(buff, manager_name, sizeof(manager_name));
   if (ret < 0)
   {
      RARCH_ERR("[Omap] Can't read manager name.\n");
      return -1;
   }

   for (i = 0; ; i++)
   {
      snprintf(buff, sizeof(buff), "/sys/devices/platform/omapdss/manager%d/name", i);
      ret = omapfb_read_sysfs(buff, buff, sizeof(buff));

      if (ret < 0)
         break;

      if (string_is_equal(manager_name, buff))
      {
         snprintf(buff, sizeof(buff), "/sys/devices/platform/omapdss/manager%d/display", i);
         ret = omapfb_read_sysfs(buff, display_name, sizeof(display_name));

         if (ret < 0)
         {
            RARCH_ERR("[Omap] Can't read display name.\n");
            return -1;
         }

         break;
      }
   }

   if (ret < 0)
   {
      RARCH_ERR("[Omap] Couldn't find manager.\n");
      return -1;
   }

   for (i = 0; ; i++)
   {
      snprintf(buff, sizeof(buff), "/sys/devices/platform/omapdss/display%d/name", i);
      ret = omapfb_read_sysfs(buff, buff, sizeof(buff));

      if (ret < 0)
         break;

      if (string_is_equal(display_name, buff))
      {
         display_id = i;
         break;
      }
   }

   if (display_id < 0)
   {
      RARCH_ERR("[Omap] Couldn't find display.\n");
      return -1;
   }

   snprintf(buff, sizeof(buff), "/sys/devices/platform/omapdss/display%d/timings", display_id);
   f = fopen(buff, "r");
   if (!f)
   {
      RARCH_ERR("[Omap] Can't open \"%s\".\n", buff);
      return -1;
   }

   ret = fscanf(f, "%*d,%d/%*d/%*d/%*d,%d/%*d/%*d/%*d", &w, &h);
   fclose(f);
   if (ret != 2)
   {
      RARCH_ERR("[Omap] Can't parse \"%s\" (%d).\n", buff, ret);
      return -1;
   }

   if (w <= 0 || h <= 0)
   {
      RARCH_ERR("[Omap] Unsane dimensions detected (%dx%d).\n", w, h);
      return -1;
   }

   RARCH_LOG("[Omap] Detected %dx%d '%s' (%d) display attached to fb %d and overlay %d.\n",
         w, h, display_name, display_id, fb_id, overlay_id);

   pdata->nat_dims = VIDEO_SCALE_PACK(w, h);

   return 0;
}

static int omapfb_setup_pages(omapfb_data_t *pdata)
{
   int i;

   if (!pdata->pages)
   {
      pdata->pages = (omapfb_page_t*)calloc(pdata->num_pages, sizeof(omapfb_page_t));

      if (!pdata->pages)
      {
         RARCH_ERR("[Omap] Pages allocation failed.\n");
         return -1;
      }
   }

   for (i = 0; i < pdata->num_pages; ++i)
   {
      pdata->pages[i].yoffset = i * pdata->current_state->si.yres;
      pdata->pages[i].buf     = (void*)((uint8_t*)pdata->fb_mem + (i * pdata->fb_framesize));
      pdata->pages[i].used    = false;
   }

   pdata->old_page = NULL;
   pdata->cur_page = &pdata->pages[0];

   memset(pdata->cur_page->buf, 0, pdata->fb_framesize);

   omapfb_page_flip(pdata);
   pdata->cur_page->used = true;

   return 0;
}

static int omapfb_mmap(omapfb_data_t *pdata)
{
   pdata->fb_mem = mmap(NULL, pdata->current_state->mi.size, PROT_WRITE,
         MAP_SHARED, pdata->fd, 0);

   if (pdata->fb_mem == MAP_FAILED)
   {
      pdata->fb_mem = NULL;
      RARCH_ERR("[Omap] Framebuffer mmap failed.\n");

      return -1;
   }

   return 0;
}

static int omapfb_backup_state(omapfb_data_t *pdata)
{
   void* mem = NULL;

   pdata->saved_state = calloc(1, sizeof(omapfb_state_t));
   if (!pdata->saved_state) return -1;

   if (ioctl(pdata->fd, OMAPFB_QUERY_PLANE, &pdata->saved_state->pi) != 0)
   {
      RARCH_ERR("[Omap] Backup layer (plane) failed.\n");
      return -1;
   }

   if (ioctl(pdata->fd, OMAPFB_QUERY_MEM, &pdata->saved_state->mi) != 0)
   {
      RARCH_ERR("[Omap] Backup layer (mem) failed.\n");
      return -1;
   }

   if (ioctl(pdata->fd, FBIOGET_VSCREENINFO, &pdata->saved_state->si) != 0)
   {
      RARCH_ERR("[Omap] Backup layer (screeninfo) failed.\n");
      return -1;
   }

   pdata->saved_state->mem = malloc(pdata->saved_state->mi.size);
   mem = mmap(NULL, pdata->saved_state->mi.size, PROT_WRITE|PROT_READ,
         MAP_SHARED, pdata->fd, 0);
   if (!pdata->saved_state->mem || mem == MAP_FAILED)
   {
      RARCH_ERR("[Omap] Backup layer (mem backup) failed.\n");
      /* Only munmap if mmap actually succeeded.  munmap(MAP_FAILED, ...)
       * is undefined per POSIX - MAP_FAILED is (void*)-1 and any
       * implementation-specific behaviour it triggers is no guarantee
       * against a future libc flagging it as an error or crashing.
       * The malloc failure path separately leaves saved_state->mem
       * as NULL; it gets cleaned up by omapfb_free() via the caller's
       * fail_omapfb goto. */
      if (mem != MAP_FAILED)
         munmap(mem, pdata->saved_state->mi.size);
      return -1;
   }
   memcpy(pdata->saved_state->mem, mem, pdata->saved_state->mi.size);
   munmap(mem, pdata->saved_state->mi.size);

   return 0;
}

static int omapfb_alloc_mem(omapfb_data_t *pdata)
{
   unsigned mem_size;
   struct omapfb_plane_info pi;
   struct omapfb_mem_info mi;
   void                              *mem = NULL;
   const struct retro_game_geometry *geom = NULL;
   video_driver_state_t *video_st         = video_state_get_ptr();
   struct retro_system_av_info *av_info   = &video_st->av_info;

   pdata->current_state = (omapfb_state_t*)calloc(1, sizeof(omapfb_state_t));

   if (!pdata->current_state)
      goto error;

   if (ioctl(pdata->fd, OMAPFB_QUERY_PLANE, &pi) != 0)
   {
      RARCH_ERR("[Omap] Alloc mem (query plane) failed.\n");
      goto error;
   }

   if (ioctl(pdata->fd, OMAPFB_QUERY_MEM, &mi) != 0)
   {
      RARCH_ERR("[Omap] Alloc mem (query mem) failed.\n");
      goto error;
   }

   /* disable plane when changing memory allocation */
   if (pi.enabled)
   {
      pi.enabled = 0;
      if (ioctl(pdata->fd, OMAPFB_SETUP_PLANE, &pi) != 0)
      {
         RARCH_ERR("[Omap] Alloc mem (disable plane) failed.\n");
         goto error;
      }
   }

   if (!av_info)
      goto error;

   if (!(geom = &av_info->geometry))
      goto error;

   mem_size = geom->max_width * geom->max_height *
      pdata->bpp * pdata->num_pages;

   if (mi.size < mem_size)
   {
      mi.size = mem_size;

      if (ioctl(pdata->fd, OMAPFB_SETUP_MEM, &mi) != 0)
      {
         RARCH_ERR("[Omap] Allocation of %u bytes of VRAM failed.\n", mem_size);
         goto error;
      }
   }

   mem = mmap(NULL, mi.size, PROT_WRITE|PROT_READ, MAP_SHARED, pdata->fd, 0);
   if (mem == MAP_FAILED)
   {
      RARCH_ERR("[Omap] Zeroing framebuffer failed.\n");
      goto error;
   }
   memset(mem, 0, mi.size);
   munmap(mem, mi.size);

   pdata->current_state->mi = mi;

   /* Don't re-enable the plane here (setup not yet complete) */

   return 0;

error:
   if (pdata->current_state)
      free(pdata->current_state);
   return -1;
}

static int omapfb_setup_screeninfo(omapfb_data_t *pdata, int width, int height)
{
   omapfb_state_t* state    = pdata->current_state;

   state->si.xres           = width;
   state->si.yres           = height;
   state->si.xres_virtual   = width;
   state->si.yres_virtual   = height * pdata->num_pages;
   state->si.xoffset        = 0;
   state->si.yoffset        = 0;
   state->si.bits_per_pixel = pdata->bpp * 8;

   /* OMAPFB_COLOR_ARGB32 for bpp=4, OMAPFB_COLOR_RGB565 for bpp=2 */
   state->si.nonstd         = 0;

   if (ioctl(pdata->fd, FBIOPUT_VSCREENINFO, &state->si) != 0)
   {
      RARCH_ERR("[Omap] Setup screeninfo failed.\n");
      return -1;
   }

   pdata->fb_framesize      = width * height * pdata->bpp;

   return 0;
}

static float omapfb_scaling(omapfb_data_t *pdata, int width, int height)
{
   const float w_factor = (float)VIDEO_SCALE_W(pdata->nat_dims)
      / (float)width;
   const float h_factor = (float)VIDEO_SCALE_H(pdata->nat_dims)
      / (float)height;

   return (w_factor < h_factor ? w_factor : h_factor);
}

static int omapfb_setup_plane(omapfb_data_t *pdata, int width, int height)
{
   int x, y;
   struct omapfb_plane_info pi = {0};
   float scale = omapfb_scaling(pdata, width, height);
   int w = (int)(scale * width);
   int h = (int)(scale * height);

   RARCH_LOG("[Omap] Scaling %dx%d to %dx%d.\n", width, height, w, h);

   x = (int)VIDEO_SCALE_W(pdata->nat_dims) / 2 - w / 2;
   y = (int)VIDEO_SCALE_H(pdata->nat_dims) / 2 - h / 2;

   if (width * height * pdata->bpp * pdata->num_pages > pdata->current_state->mi.size)
   {
      RARCH_ERR("[Omap] Dimensions too large for allocated buffer.\n");
      return -1;
   }

   if (ioctl(pdata->fd, OMAPFB_QUERY_PLANE, &pi) != 0)
   {
      RARCH_ERR("[Omap] Setup plane (query) failed.\n");
      return -1;
   }

   /* Disable the plane during setup to avoid garbage on screen. */
   pi.pos_x      = x;
   pi.pos_y      = y;
   pi.out_width  = w;
   pi.out_height = h;
   pi.enabled    = 0;

   if (ioctl(pdata->fd, OMAPFB_SETUP_PLANE, &pi) != 0)
   {
      RARCH_ERR("[Omap] Setup plane (param = %d %d %d %d) failed.\n", x, y, w, h);
      return -1;
   }

   pdata->current_state->pi = pi;

   return 0;
}

static int omapfb_enable_plane(omapfb_data_t *pdata)
{
   struct omapfb_plane_info pi = {0};

   if (ioctl(pdata->fd, OMAPFB_QUERY_PLANE, &pi) != 0)
   {
      RARCH_ERR("[Omap] Enable plane (query) failed.\n");
      return -1;
   }

   pi.enabled = 1;

   if (ioctl(pdata->fd, OMAPFB_SETUP_PLANE, &pi) != 0)
   {
      RARCH_ERR("[Omap] Enable plane failed.\n");
      return -1;
   }

   return 0;
}

static int omapfb_init(omapfb_data_t *pdata, unsigned bpp)
{
   const char *fbname   = omapfb_get_fb_device();
   int             fd   = open(fbname, O_RDWR);
   settings_t *settings = config_get_ptr();
   bool video_vsync     = settings->bools.video_vsync;

   if (fd == -1)
   {
      RARCH_ERR("[Omap] Can't open framebuffer device.\n");
      return -1;
   }

   pdata->fbname        = fbname;
   pdata->fd            = fd;

   if (omapfb_detect_screen(pdata))
   {
      close(fd);

      pdata->fbname      = NULL;
      pdata->fd          = -1;

      return -1;
   }

   /* always use triple buffering to reduce chance of tearing */
   pdata->bpp           = bpp;
   pdata->num_pages     = 3;
   pdata->sync          = video_vsync;

   return 0;
}

void omapfb_free(omapfb_data_t *pdata)
{
   if (pdata->sync)
      ioctl(pdata->fd, OMAPFB_WAITFORGO);

   /* unmap the framebuffer memory */
   if (pdata->fb_mem)
   {
      munmap(pdata->fb_mem, pdata->current_state->mi.size);
      pdata->fb_mem = NULL;
   }

   /* restore the framebuffer state (OMAP plane state, screen info) */
   if (pdata->saved_state)
   {
      void *mem;
      int enabled = pdata->saved_state->pi.enabled;

      /* be sure to disable while setting up */
      pdata->saved_state->pi.enabled = 0;
      ioctl(pdata->fd, OMAPFB_SETUP_PLANE, &pdata->saved_state->pi);
      ioctl(pdata->fd, OMAPFB_SETUP_MEM, &pdata->saved_state->mi);

      if (enabled)
      {
         pdata->saved_state->pi.enabled = enabled;
         ioctl(pdata->fd, OMAPFB_SETUP_PLANE, &pdata->saved_state->pi);
      }

      /* restore framebuffer content */
      mem = mmap(0, pdata->saved_state->mi.size, PROT_WRITE|PROT_READ,
            MAP_SHARED, pdata->fd, 0);

      if (mem != MAP_FAILED)
      {
         memcpy(mem, pdata->saved_state->mem, pdata->saved_state->mi.size);
         munmap(mem, pdata->saved_state->mi.size);
      }

      /* restore screen info */
      ioctl(pdata->fd, FBIOPUT_VSCREENINFO, &pdata->saved_state->si);

      free(pdata->saved_state->mem);
      pdata->saved_state->mem = NULL;

      free(pdata->saved_state);
      pdata->saved_state = NULL;
   }

   free(pdata->current_state);
   pdata->current_state = NULL;

   close(pdata->fd);
   pdata->fd = -1;
}

static int omapfb_set_mode(omapfb_data_t *pdata, int width, int height)
{
   if (pdata->sync)
      ioctl(pdata->fd, OMAPFB_WAITFORGO);

   if (omapfb_setup_plane(pdata, width, height) != 0)
      return -1;

   if (omapfb_setup_screeninfo(pdata, width, height) != 0 ||
         omapfb_setup_pages(pdata) != 0 ||
         omapfb_enable_plane(pdata) != 0)
      return -1;

   return 0;
}

static void omapfb_prepare(omapfb_data_t *pdata)
{
   omapfb_page_t *page = NULL;

   /* issue flip before getting free page */
   omapfb_page_flip(pdata);

   page                  = omapfb_get_page(pdata);
   pdata->old_page       = pdata->cur_page;
   pdata->cur_page       = page;
   pdata->cur_page->used = true;
}

static void omapfb_blend_glyph_rgb565(omapfb_data_t *pdata,
      const uint8_t *src, uint8_t *f_rgb,
      unsigned g_width, unsigned g_height, unsigned g_pitch,
      unsigned dst_x, unsigned dst_y)
{
   unsigned x, y;
   unsigned r, g, b;
   unsigned dst_pitch = (pdata->current_state->si.xres * pdata->bpp) >> 1;
   uint16_t *dst      = (uint16_t*)pdata->cur_page->buf + dst_y * dst_pitch + dst_x;

   for (y = 0; y < g_height; ++y, src += g_pitch, dst += dst_pitch)
   {
      for (x = 0; x < g_width; ++x)
      {
         const uint8_t blend = src[x];
         const uint16_t out  = dst[x];

         if (blend == 0)
            continue;

         if (blend == 255)
         {
            omapfb_put_pixel_rgb565(&dst[x], f_rgb[0], f_rgb[1], f_rgb[2]);
            continue;
         }

         r = (out & 0xf800) >> 11;
         g = (out & 0x07e0) >> 5;
         b = (out & 0x001f) >> 0;

         r = (r << 3) | (r >> 2);
         g = (g << 2) | (g >> 4);
         b = (b << 3) | (b >> 2);

         omapfb_put_pixel_rgb565(&dst[x], (r * (256 - blend) + f_rgb[0] * blend) >> 8,
               (g * (256 - blend) + f_rgb[1] * blend) >> 8,
               (b * (256 - blend) + f_rgb[2] * blend) >> 8);
      }
   }
}

static void omapfb_blend_glyph_argb8888(omapfb_data_t *pdata,
      const uint8_t *src, uint8_t *f_rgb,
      unsigned g_width, unsigned g_height, unsigned g_pitch,
      unsigned dst_x, unsigned dst_y)
{
   unsigned x, y;
   unsigned r, g, b;
   unsigned dst_pitch = (pdata->current_state->si.xres * pdata->bpp) >> 2;
   uint32_t *dst      = (uint32_t*)pdata->cur_page->buf + dst_y * dst_pitch + dst_x;

   for (y = 0; y < g_height; ++y, src += g_pitch, dst += dst_pitch)
   {
      for (x = 0; x < g_width; ++x)
      {
         const uint8_t blend = src[x];
         const uint32_t out = dst[x];

         if (blend == 0)
            continue;
         if (blend == 255)
         {
            omapfb_put_pixel_argb8888(&dst[x], f_rgb[0], f_rgb[1], f_rgb[2]);
            continue;
         }

         r = (out & 0xff0000) >> 16;
         g = (out & 0x00ff00) >> 8;
         b = (out & 0x0000ff) >> 0;

         omapfb_put_pixel_argb8888(&dst[x], (r * (256 - blend) + f_rgb[0] * blend) >> 8,
               (g * (256 - blend) + f_rgb[1] * blend) >> 8,
               (b * (256 - blend) + f_rgb[2] * blend) >> 8);
      }
   }
}

static void omapfb_blit_frame(omapfb_data_t *pdata, const void *src,
      unsigned width, unsigned height, unsigned src_pitch)
{
   unsigned i;
   uint8_t *dst = (uint8_t*)pdata->cur_page->buf;
   unsigned page_width = pdata->current_state->si.xres;
   unsigned page_height = pdata->current_state->si.yres;
   unsigned dst_pitch = page_width * pdata->bpp;
   unsigned row_bytes = (width < page_width ? width : page_width) * pdata->bpp;

   if (!dst_pitch)
      return;
   if ((uint64_t)page_height * dst_pitch > pdata->fb_framesize)
      page_height = pdata->fb_framesize / dst_pitch;
   if (height > page_height)
      height = page_height;
   if (row_bytes > src_pitch)
      row_bytes = src_pitch;
   if (height == page_height && row_bytes == dst_pitch && src_pitch == dst_pitch)
   {
      memcpy(dst, src, (size_t)height * dst_pitch);
      return;
   }
   /* Very small frames keep the previous display mode. Clear the
    * uncovered part of the page and read only this frame's pixels. */
   if (height < page_height || row_bytes < dst_pitch)
      memset(dst, 0, (size_t)page_height * dst_pitch);
   for (i = 0; i < height; i++)
      memcpy(dst + (size_t)dst_pitch * i,
            (const uint8_t*)src + (size_t)src_pitch * i, row_bytes);
}

typedef struct omap_video
{
   omapfb_data_t *omap;

   void *font;
   const font_renderer_driver_t *font_driver;
   uint8_t font_rgb[4];

   unsigned bytes_per_pixel;

   /* current dimensions, VIDEO_SCALE_PACK's layout */
   unsigned dims;

   struct
   {
      bool active;
      void *frame;
      size_t frame_size;
      struct scaler_ctx scaler;
   } menu;

   /* A core's views, composed into the page the plane scales to the
    * screen: straight in at 32 bits a pixel, through a buffer at 16 */
   video_views_held_t views_held;   /* what cur_page holds */
   video_views_cpu_t views_cpu;
   uint32_t *views_pixels;
   size_t views_pixels_size;
   /* For get_flags: a map is drawn whole: the last frame's, or with
    * none what one would get */
   retro_atomic_int_t views_fallback;
   bool views_seen;
   bool views_on;
} omap_video_t;

static void omap_free(void *data)
{
   omap_video_t *vid = data;
   if (!vid)
      return;

   omapfb_free(vid->omap);
   free(vid->omap);

   if (vid->font)
      vid->font_driver->free(vid->font);

   scaler_ctx_gen_reset(&vid->menu.scaler);
   free(vid->menu.frame);
   video_views_cpu_free(&vid->views_cpu);
   free(vid->views_pixels);

   free(vid);
}

static void omap_init_font(omap_video_t *vid)
{
   int r, g, b;
   settings_t *settings   = config_get_ptr();
   bool video_font_enable = settings->bools.video_font_enable;
   const char *path_font  = settings->paths.path_font;
   float video_font_size  = settings->floats.video_font_size;
   float msg_color_r      = settings->floats.video_msg_color_r;
   float msg_color_g      = settings->floats.video_msg_color_g;
   float msg_color_b      = settings->floats.video_msg_color_b;

   if (!video_font_enable)
      return;

   if (!(font_renderer_create_with_preload(&vid->font_driver, &vid->font,
               *path_font ? path_font : NULL, video_font_size, FONT_ATLAS_FORMAT_A8, false)))
   {
      RARCH_ERR("[Omap] Font init failed.\n");
      return;
   }
   /* The atlas may grow when a message needs more glyphs than it holds;
    * the glyphs are blitted from it in memory, so there is no texture
    * to make again */
   {
      struct font_atlas *grow = vid->font_driver->get_atlas(vid->font);
      grow->max_dims = VIDEO_SCALE_PACK(2048, 2048);
   }

   r = msg_color_r * 255;
   g = msg_color_g * 255;
   b = msg_color_b * 255;

   r = (r < 0) ? 0 : (r > 255 ? 255 : r);
   g = (g < 0) ? 0 : (g > 255 ? 255 : g);
   b = (b < 0) ? 0 : (b > 255 ? 255 : b);

   vid->font_rgb[0] = r;
   vid->font_rgb[1] = g;
   vid->font_rgb[2] = b;
}

static void omap_render_msg(omap_video_t *vid, const char *msg)
{
   const struct font_atlas *atlas = NULL;
   settings_t *settings = config_get_ptr();
   float msg_pos_x      = settings->floats.video_msg_pos_x;
   float msg_pos_y      = settings->floats.video_msg_pos_y;
   unsigned vid_width   = VIDEO_SCALE_W(vid->dims);
   unsigned vid_height  = VIDEO_SCALE_H(vid->dims);
   int msg_base_x       = msg_pos_x * vid_width;
   int msg_base_y       = (1.0 - msg_pos_y) * vid_height;

   if (!vid->font)
      return;

   atlas = vid->font_driver->get_atlas(vid->font);

   {
      const struct font_glyph* (*get_glyph)(void*, uint32_t)
                                             = vid->font_driver->get_glyph;
      void *font_data                        = vid->font;
      const struct font_glyph *glyph_q       = get_glyph(font_data, '?');
      struct font_line_metrics *line_metrics = NULL;
      size_t msg_len                         = strlen(msg);
      int line_h                             = 0;
      int line_x                             = msg_base_x;
      int line_y                             = msg_base_y;

      vid->font_driver->get_line_metrics(font_data, &line_metrics);
      if (line_metrics)
         line_h = (int)line_metrics->height;

      /* UTF-8, each line one line height below the last */
#define FONT_LAYOUT_ALIGNED 0
#define FONT_LAYOUT_LINE(line, line_width, count, bytes) \
      do \
      { \
         (void)(line_width); \
         (void)(count); \
         (void)(bytes); \
         line_x = msg_base_x; \
         line_y = msg_base_y + (line) * line_h; \
      } while (0)
#define FONT_LAYOUT_GLYPH(glyph, pen_x, pen_y) \
      do \
      { \
         int base_x, base_y; \
         int glyph_width, glyph_height; \
         int max_width, max_height; \
         const uint8_t *src = NULL; \
         base_x               = (line_x + (pen_x)) + glyph->draw_offset_x; \
         base_y               = (line_y + (pen_y)) + glyph->draw_offset_y; \
         glyph_width          = VIDEO_SCALE_W(glyph->dims); \
         glyph_height         = VIDEO_SCALE_H(glyph->dims); \
         src                  = atlas->buffer + VIDEO_SCALE_W(glyph->atlas_pos) + \
            VIDEO_SCALE_H(glyph->atlas_pos) * atlas->width; \
         if (base_x < 0) \
         { \
            src         -= base_x; \
            glyph_width += base_x; \
            base_x       = 0; \
         } \
         if (base_y < 0) \
         { \
            src          -= base_y * (int)atlas->width; \
            glyph_height += base_y; \
            base_y        = 0; \
         } \
         /* Clipped to nothing: wholly off the page's left or top, or \
          * past its right or bottom */ \
         max_width            = vid_width  - base_x; \
         max_height           = vid_height - base_y; \
         if (     glyph_width <= 0 || glyph_height <= 0 \
               || max_width   <= 0 || max_height   <= 0) \
            break; \
         if (glyph_width > max_width) \
            glyph_width = max_width; \
         if (glyph_height > max_height) \
            glyph_height = max_height; \
         if (vid->bytes_per_pixel == 2) \
         { \
            omapfb_blend_glyph_rgb565(vid->omap, src, vid->font_rgb, \
                  glyph_width, glyph_height, \
                  atlas->width, base_x, base_y); \
         } \
         else \
         { \
            omapfb_blend_glyph_argb8888(vid->omap, src, vid->font_rgb, \
                  glyph_width, glyph_height, \
                  atlas->width, base_x, base_y); \
         } \
      } while (0)
#include "../font_layout.h"
   }
}

static bool omap_views_whole(const omap_video_t *vid, unsigned stereo,
      unsigned dims);

/* FIXME/TODO: Filters not supported. */
static void *omap_init(const video_info_t *video)
{
   omap_video_t *vid    = (omap_video_t*)calloc(1, sizeof(omap_video_t));
   if (!vid)
      return NULL;

   vid->omap = (omapfb_data_t*)calloc(1, sizeof(omapfb_data_t));
   if (!vid->omap)
      goto fail;

   vid->bytes_per_pixel = video->rgb32 ? 4 : 2;

   if (omapfb_init(vid->omap, vid->bytes_per_pixel) != 0)
      goto fail_omapfb;

   if (omapfb_backup_state(vid->omap) != 0 ||
         omapfb_alloc_mem(vid->omap) != 0 ||
         omapfb_mmap(vid->omap) != 0)
      goto fail_omapfb;

   /* set some initial mode for the menu */
   vid->dims   = VIDEO_SCALE_PACK(320, 240);

   if (omapfb_set_mode(vid->omap, 320, 240) != 0)
      goto fail_omapfb;


   omap_init_font(vid);

   vid->menu.frame_size = (size_t)VIDEO_SCALE_AREA(vid->dims)
      * vid->bytes_per_pixel;
   vid->menu.frame = calloc(1, vid->menu.frame_size);
   if (!vid->menu.frame)
      goto fail_omapfb;
   /* What views are laid out on */
   video_driver_set_output_dims(vid->omap->nat_dims);

   vid->menu.scaler.scaler_type = SCALER_TYPE_BILINEAR;
   vid->menu.scaler.out_fmt = (vid->bytes_per_pixel == 4)
      ? SCALER_FMT_ARGB8888 : SCALER_FMT_RGB565;

   /* Read before the first frame */
   retro_atomic_store_release_int(&vid->views_fallback,
         omap_views_whole(vid, config_get_ptr()->uints.video_stereo_mode,
            vid->omap->nat_dims) ? 1 : 0);
   video_driver_views_publish_caps(VIDEO_VIEWS_CAP_ROTATION);
   return vid;

fail_omapfb:
   omapfb_free(vid->omap);
   free(vid->omap);
fail:
   free(vid);
   RARCH_ERR("[Omap] Initialization failed.\n");
   return NULL;
}

/* Grows *@buf to at least @size bytes */
static bool omap_views_grow(uint32_t **buf, size_t *have, size_t size)
{
   uint32_t *grown;
   if (size <= *have)
      return true;
   if (!(grown = (uint32_t*)realloc(*buf, size)))
      return false;
   *buf  = grown;
   *have = size;
   return true;
}

/* Without a map, whether one would be drawn whole: interlaced composes
 * at the screen's size @dims, which the plane's memory may not hold */
static bool omap_views_whole(const omap_video_t *vid, unsigned stereo,
      unsigned dims)
{
   const omapfb_data_t *omap = vid->omap;
   return stereo == VIDEO_STEREO_MODE_INTERLACED
      && (   VIDEO_SCALE_W(dims) <= 4 || VIDEO_SCALE_H(dims) <= 4
          || (double)VIDEO_SCALE_AREA(dims) * omap->bpp
             * omap->num_pages > omap->current_state->mi.size);
}

/* Whether a core's views draw, and the scale and size they are composed
 * at: the scale that draws no view larger than it is, lowered as far as
 * the plane's memory needs, laid out on the screen so the plane fills
 * it. */
static bool omap_views_dims(omap_video_t *vid, const void *frame,
      unsigned dims, const video_frame_info_t *info,
      float *scale, unsigned *cdims, unsigned *rot)
{
   omapfb_data_t *omap = vid->omap;
   bool whole          = false;
   bool views          = info && frame && info->views.num_views
      && video_views_fit_frame(&info->views, dims);

   if (views)
   {
      const video_views_layout_t *layout = &info->views_layout;
      double room = (double)omap->current_state->mi.size
         / ((double)omap->num_pages * omap->bpp
               * VIDEO_SCALE_AREA(info->dims));
      *rot        = (video_driver_get_rotation_snapshot()
            + layout->turn) & 3u;
      *scale      = video_views_cpu_scale_rot(&info->views, layout, *rot);
      if (     layout->stereo_mode != VIDEO_STEREO_MODE_INTERLACED
            && (double)*scale * *scale > room)
         *scale   = (float)sqrt(room) * 0.999f;
      *cdims      = video_views_cpu_dims(info->dims, *scale);
      if (     VIDEO_SCALE_W(*cdims) <= 4 || VIDEO_SCALE_H(*cdims) <= 4
            || (double)VIDEO_SCALE_AREA(*cdims) * omap->bpp
               * omap->num_pages > omap->current_state->mi.size)
         views    = false;
      else if (vid->bytes_per_pixel == 2
            && !omap_views_grow(&vid->views_pixels, &vid->views_pixels_size,
               (size_t)VIDEO_SCALE_AREA(*cdims) * sizeof(uint32_t)))
         views    = false;
      else if (!video_views_cpu_ready(&vid->views_cpu, layout, *cdims))
         views    = false;
   }
   else if (info && !info->views.num_views)
      whole = omap_views_whole(vid, info->views_settings.stereo_mode,
            info->dims);
   retro_atomic_store_release_int(&vid->views_fallback,
         (info && (info->views.num_views ? !views : whole)) ? 1 : 0);
   return views;
}

/* The views composed into the page, straight from the frame */
static void omap_views_draw(omap_video_t *vid, const void *frame,
      unsigned pitch, const video_frame_info_t *info, float scale,
      unsigned rot)
{
   const video_views_layout_t *layout = &info->views_layout;
   unsigned w     = VIDEO_SCALE_W(vid->dims);
   bool direct    = vid->bytes_per_pixel == 4;
   uint32_t *out  = direct ? (uint32_t*)vid->omap->cur_page->buf
      : vid->views_pixels;

   if (!vid->views_seen)
   {
      vid->views_seen = true;
      RARCH_LOG("[Omap] Views drawn straight from the frame.\n");
   }
   /* Each view turned in its own place, as the layout laid them out */
   vid->views_cpu.rot = rot;
   video_views_cpu_compose(&vid->views_cpu, &info->views, layout,
         frame, pitch, direct ? SCALER_FMT_ARGB8888 : SCALER_FMT_RGB565,
         info->video_smooth ? SCALER_TYPE_BILINEAR : SCALER_TYPE_POINT,
         scale, vid->dims, out, w);
   if (!direct)
      conv_argb8888_rgb565(vid->omap->cur_page->buf, out, w,
            VIDEO_SCALE_H(vid->dims), w * sizeof(uint16_t),
            w * sizeof(uint32_t));
}

static bool omap_frame(void *data, const void *frame,
      unsigned dims, uint64_t frame_count, unsigned pitch, const char *msg,
      video_frame_info_t *video_info)
{
   unsigned width, height;
   float views_scale   = 1.0f;
   unsigned views_dims = 0;
   unsigned views_rot  = 0;
   omap_video_t  *vid = (omap_video_t*)data;
   unsigned core_dims  = dims;
   bool views, held;
#ifdef HAVE_MENU
   bool menu_is_alive = (video_info->menu_st_flags & MENU_ST_FLAG_ALIVE) ? true : false;
#endif

   if (!frame)
      return true;

   /* The plane's mode is the views' while they draw */
   views  = omap_views_dims(vid, frame, dims, video_info,
         &views_scale, &views_dims, &views_rot);
   if (views)
      dims = views_dims;
   width  = VIDEO_SCALE_W(dims);
   height = VIDEO_SCALE_H(dims);

   if (     (width  > 4)
         && (height > 4)
         && (dims != vid->dims))
   {
      vid->views_held.frame.held_src = NULL;
      RARCH_LOG("[Omap] Mode set (resolution changed by core).\n");

      if (omapfb_set_mode(vid->omap, width, height) != 0)
      {
         RARCH_ERR("[Omap] Mode set failed.\n");
         return false;
      }

      vid->dims   = dims;
   }

   vid->views_on = views;
   /* The frame drawn again with nothing over it: the page holds its
    * views, and goes up */
   held = views && !vid->menu.active && !msg
      && video_views_held_is(&vid->views_held, vid->omap->cur_page,
         vid->dims, views_rot, video_info->video_smooth, frame, core_dims,
         pitch, video_info);
   if (held)
      omapfb_page_flip(vid->omap);
   else
   {
      omapfb_prepare(vid->omap);
      if (views)
         omap_views_draw(vid, frame, pitch, video_info, views_scale,
               views_rot);
      else
         omapfb_blit_frame(vid->omap, frame, width, height, pitch);
      video_views_held_set(&vid->views_held, vid->omap->cur_page, vid->dims,
            views_rot, video_info->video_smooth,
            (views && !vid->menu.active && !msg) ? frame : NULL, core_dims,
            pitch, video_info);
   }

#ifdef HAVE_MENU
   menu_driver_frame(menu_is_alive, video_info);

   if (vid->menu.active)
      omapfb_blit_frame(vid->omap, vid->menu.frame,
            vid->menu.scaler.out_width, vid->menu.scaler.out_height,
            vid->menu.scaler.out_stride);
#endif

   if (msg)
      omap_render_msg(vid, msg);

   return true;
}

static void omap_set_nonblock_state(void *data, bool state,
      bool adaptive_vsync_enabled, unsigned swap_interval)
{
   omap_video_t *vid;

   if (!data)
      return;

   vid             = data;
   vid->omap->sync = !state;
}

static bool omap_alive(void *data) { return true; /* always alive */ }
static bool omap_focus(void *data) { return true; /* fb device always has focus */ }

static void omap_viewport_info(void *data, struct video_viewport *vp)
{
   omap_video_t *vid = (omap_video_t*)data;

   if (!vid)
      return;

   vp->pos = VIDEO_POS_PACK(0, 0);

   /* The whole screen while views draw */
   vp->dims          = vp->full_dims   = vid->views_on
      ? vid->omap->nat_dims : vid->dims;
}

static bool omap_suppress_screensaver(void *data, bool enable) { return false; }
static bool omap_has_windowed(void *data) { return true; }

static bool omap_set_shader(void *data,
      enum rarch_shader_type type, const char *path) { return false; }

static void omap_set_texture_frame(void *data, const void *frame, bool rgb32,
      unsigned dims, float alpha)
{
   omap_video_t          *vid = (omap_video_t*)data;
   enum scaler_pix_fmt format = rgb32 ? SCALER_FMT_ARGB8888 : SCALER_FMT_RGBA4444;
   unsigned        vid_width  = VIDEO_SCALE_W(vid->dims);
   size_t                size = (size_t)VIDEO_SCALE_AREA(vid->dims)
      * vid->bytes_per_pixel;

   /* The menu is scaled to the mode, which the core's frame or views
    * may have made larger than it was */
   if (size > vid->menu.frame_size)
   {
      void *grown = realloc(vid->menu.frame, size);
      if (!grown)
         return;
      vid->menu.frame      = grown;
      vid->menu.frame_size = size;
   }

   video_frame_scale(
         &vid->menu.scaler,
         vid->menu.frame,
         frame,
         format,
         vid_width,
         VIDEO_SCALE_H(vid->dims),
         vid_width * vid->bytes_per_pixel,
         VIDEO_SCALE_W(dims),
         VIDEO_SCALE_H(dims),
         VIDEO_SCALE_W(dims) * (rgb32 ? sizeof(uint32_t) : sizeof(uint16_t)));
}

static void omap_set_texture_enable(void *data, bool state, bool full_screen)
{
   omap_video_t *vid = (omap_video_t*)data;
   vid->menu.active  = state;
}

static float omap_get_refresh_rate(void *data)
{
   omap_video_t *vid = (omap_video_t*)data;
   struct fb_var_screeninfo *s = &vid->omap->current_state->si;

   return 1000000.0f / s->pixclock /
          (s->xres + s->left_margin + s->right_margin + s->hsync_len) * 1000000.0f /
          (s->yres + s->upper_margin + s->lower_margin + s->vsync_len);
}

static uint32_t omap_get_flags(void *data)
{
   uint32_t flags    = 0;
   omap_video_t *vid = (omap_video_t*)data;
   if (vid)
   {
      BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS);
      if (retro_atomic_load_acquire_int(&vid->views_fallback))
         BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK);
   }
   return flags;
}

static const video_poke_interface_t omap_poke_interface = {
   omap_get_flags,
   NULL, /* load_texture */
   NULL, /* unload_texture */
   NULL, /* set_video_mode */
   omap_get_refresh_rate,
   NULL, /* set_filtering */
   NULL, /* get_video_output_size */
   NULL, /* get_video_output_prev */
   NULL, /* get_video_output_next */
   NULL, /* get_current_framebuffer */
   NULL, /* get_proc_address */
   NULL, /* set_aspect_ratio */
   NULL, /* apply_state_changes */
   omap_set_texture_frame,
   omap_set_texture_enable,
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
   NULL  /* set_hdr_subpixel_layout */
};

static void omap_get_poke_interface(void *data,
      const video_poke_interface_t **iface)
{
   *iface = &omap_poke_interface;
}

video_driver_t video_omap = {
   omap_init,
   omap_frame,
   omap_set_nonblock_state,
   omap_alive,
   omap_focus,
   omap_suppress_screensaver,
   omap_has_windowed,
   omap_set_shader,
   omap_free,
   "omap",
   NULL, /* set_viewport */
   NULL, /* set_rotation */
   omap_viewport_info,
   NULL, /* read_viewport  */
#ifdef HAVE_OVERLAY
   NULL, /* get_overlay_interface */
#endif
   omap_get_poke_interface,
   NULL, /* wrap_type_to_enum */
   NULL, /* shader_load_begin */
   NULL, /* shader_load_step */
#ifdef HAVE_GFX_WIDGETS
   NULL, /* gfx_widgets_enabled */
#endif
   .unpadded_tail_alignment = 4
};
