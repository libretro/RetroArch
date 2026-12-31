/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2012-2015 - Michael Lelli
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
#include <malloc.h>
#include <stdlib.h>
#include <string.h>

#include <gccore.h>
#include <ogcsys.h>

#include <libretro.h>
#include <retro_atomic.h>
#include <verbosity.h>
#include <encodings/utf.h>
#include <formats/image.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#endif

#ifdef HW_RVL
#include <memory/mem2_manager.h>
#endif

#include <defines/gx_defines.h>

#include "../bitmapfont.h"
#include "../video_views.h"
#include "../video_frame_held.h"
#include "../display_servers/dispserv_gx.h"
#include "../../configuration.h"
#include "../../driver.h"

#ifndef _CPU_ISR_Disable
#define _CPU_ISR_Disable( _isr_cookie ) \
  { register u32 _disable_mask = 0; \
	_isr_cookie = 0; \
    __asm__ __volatile__ ( \
	  "mfmsr %0\n" \
	  "rlwinm %1,%0,0,17,15\n" \
	  "mtmsr %1\n" \
	  "extrwi %0,%0,1,16" \
	  : "=&r" ((_isr_cookie)), "=&r" ((_disable_mask)) \
	  : "0" ((_isr_cookie)), "1" ((_disable_mask)) \
	); \
  }
#endif

#ifndef _CPU_ISR_Restore
#define _CPU_ISR_Restore( _isr_cookie )  \
  { register u32 _enable_mask = 0; \
	__asm__ __volatile__ ( \
    "    cmpwi %0,0\n" \
	"    beq 1f\n" \
	"    mfmsr %1\n" \
	"    ori %1,%1,0x8000\n" \
	"    mtmsr %1\n" \
	"1:" \
	: "=r"((_isr_cookie)),"=&r" ((_enable_mask)) \
	: "0"((_isr_cookie)),"1" ((_enable_mask)) \
	); \
  }
#endif

void VIDEO_SetTrapFilter(bool enable);
void VIDEO_SetGamma(int gamma);

struct gx_overlay_data
{
   GXTexObj tex;
   /* The tiles tex samples when they are the overlay's own (load);
    * NULL for a texture of the pack's (load_textures) */
   uint16_t *tiles;
   float tex_coord[8];
   float vertex_coord[8];
   float alpha_mod;
   /* No image: nothing is drawn */
   bool empty;
};

/* A texture of load_texture: its texels as GX RGBA8 tiles, which the
 * GPU samples where they lie */
typedef struct gx_texture
{
   GXTexObj obj;
   uint16_t *tiles;
   size_t    size;
   unsigned  dims;
} gx_texture_t;

typedef struct gx_video
{
   video_viewport_t vp;
   void *framebuf[2];
   uint32_t *menu_data; /* FIXME: Should be const uint16_t*. */
   unsigned menu_dims;
   /* What menu_tex was last made for */
   unsigned menu_tex_dims;
#ifdef HAVE_OVERLAY
   struct gx_overlay_data *overlay;
#endif

   unsigned scale;
   unsigned overscan_correction_top;
   unsigned overscan_correction_bottom;
   unsigned old_width;
   unsigned old_height;
   unsigned current_framebuf;
#ifdef HAVE_OVERLAY
   unsigned overlays;
#endif
   uint32_t orientation;
   /* The size the frontend lays views out at: the XFB's lines, as wide
    * as the display's aspect makes them in square pixels */
   unsigned out_dims;
   /* For get_flags: a map is drawn whole: the last frame's, or with
    * none what one would get */
   retro_atomic_int_t views_fallback;
   uint16_t xOrigin;
   uint16_t yOrigin;
   int8_t system_xOrigin;
   int8_t used_system_xOrigin;
   int8_t xOriginNeg;
   int8_t xOriginPos;
   int8_t yOriginNeg;
   int8_t yOriginPos;

   bool should_resize;
   bool keep_aspect;
   bool views_active;
   bool views_seen;
   bool double_strike;
   bool rgb32;
   bool menu_texture_enable;
   bool vsync;
#ifdef HAVE_OVERLAY
   bool overlay_enable;
   /* The page's textures are the pack's (load_textures) */
   bool overlay_borrowed;
   bool overlay_full_screen;
#endif
   /* The frame g_tex holds, for its redraws */
   video_frame_held_t frame_held;
   uint8_t font_rows[BITMAPFONT_ROWS];
} gx_video_t;

static struct
{
   uint32_t *data; /* needs to be resizable. */
   unsigned width;
   unsigned height;
   GXTexObj obj;
} g_tex;

/* GX_TF_RGB5A3 stores 16 bpp in 4x4 tiles; convert_texture16
 * writes two pixels per uint32_t store, so the buffer needs
 * (max_width * max_height) / 2 uint32_t entries. The largest
 * RGUI surface gx_set_video_mode hands to convert_texture16
 * is 560 x 240 (RGUI_ASPECT_RATIO_21_9 cases). The previous
 * 240*212 sizing overflowed by ~64 KB on 21:9. */
#define GX_MENU_TEX_MAX_WIDTH  560
#define GX_MENU_TEX_MAX_HEIGHT 240
static struct
{
   uint32_t data[(GX_MENU_TEX_MAX_WIDTH * GX_MENU_TEX_MAX_HEIGHT) / 2];
   GXTexObj obj;
} menu_tex ATTRIBUTE_ALIGN(32);

static OSCond g_video_cond;
/* Process-lifetime XFBs, see setup_video_mode / gx_free. */
static void *g_framebuf[2];

static volatile bool g_draw_done       = false;

static uint8_t gx_fifo[256 * 1024] ATTRIBUTE_ALIGN(32);
static uint8_t display_list[1024]  ATTRIBUTE_ALIGN(32);

static uint32_t retraceCount           = 0;
static uint32_t referenceRetraceCount  = 0;

static unsigned max_height             = 0;

static size_t display_list_size        = 0;

static GXRModeObj gx_mode;

/* All three vertex/colour arrays below are read-only after init.
 * Move them to .rodata and give them internal linkage. */
static const float verts[16] ATTRIBUTE_ALIGN(32) = {
   -1,  1, -0.5,
    1,  1, -0.5,
   -1, -1, -0.5,
    1, -1, -0.5,
};

static const float vertex_ptr[8] ATTRIBUTE_ALIGN(32) = {
   0, 0,
   1, 0,
   0, 1,
   1, 1,
};

static const u8 color_ptr[16] ATTRIBUTE_ALIGN(32) = {
   0xFF, 0xFF, 0xFF, 0xFF,
   0xFF, 0xFF, 0xFF, 0xFF,
   0xFF, 0xFF, 0xFF, 0xFF,
   0xFF, 0xFF, 0xFF, 0xFF,
};

/*
 * FORWARD DECLARATIONS
 */
extern syssram* __SYS_LockSram(void);
extern u32 __SYS_UnlockSram(u32 write);

static void retrace_callback(u32 retrace_count)
{
   uint32_t level = 0;

   g_draw_done    = true;
   OSSignalCond(g_video_cond);
   _CPU_ISR_Disable(level);
   retraceCount = retrace_count;
   _CPU_ISR_Restore(level);
}

static bool gx_is_valid_xorigin(gx_video_t *gx, int origin)
{
   if (!gx)
      return false;
   if (     (origin < 0)
         || (origin + gx->used_system_xOrigin < 0)
         || (gx_mode.viWidth + origin + gx->used_system_xOrigin > 720))
      return false;
   return true;
}

static bool gx_is_valid_yorigin(int origin)
{
	if (origin < 0 || gx_mode.viHeight + origin > max_height)
	   return false;
	return true;
}

/* The aspect the TV shows the EFB at */
static float gx_device_aspect(void)
{
#ifdef HW_RVL
   return CONF_GetAspectRatio() == CONF_ASPECT_4_3
      ? 4.0f / 3.0f : 16.0f / 9.0f;
#else
   return 4.0f / 3.0f;
#endif
}

static void gx_set_video_mode(void *data, unsigned dims,
      bool fullscreen)
{
   int tmpOrigin;
   float refresh_rate;
   bool vfilter;
   gx_vi_standard_t std;
   gx_vi_mode_t vi;
   unsigned fbWidth, lines, modetype, tvmode, max_width, i, viWidth,
            rgui_aspect_ratio;
   GXColor color               = { 0, 0, 0, 0xff };
   unsigned viHeightMultiplier = 1;
   size_t new_fb_pitch         = 0;
   unsigned new_fb_width       = 0;
   unsigned new_fb_height      = 0;
   float y_scale               = 0.0f;
   uint16_t xfbWidth           = 0;
   uint16_t xfbHeight          = 0;
   settings_t *settings        = config_get_ptr();
   gx_video_t *gx              = (gx_video_t*)data;
   if (!gx || !settings)
      return;
   vfilter                     = settings->bools.video_vfilter;
   viWidth                     = settings->uints.video_viwidth;
   rgui_aspect_ratio           = settings->uints.menu_rgui_aspect_ratio;

   /* stop vsync callback */
   VIDEO_SetPostRetraceCallback(NULL);
   g_draw_done                 = false;
   /* wait for next even field */
   /* this prevents screen artifacts when switching
    * between interlaced & non-interlaced modes.
    *
    * But move on if it takes over 3 frames as sometimes under dolphin
    * this stays at constant value.
    */
   for (i = 0; i < 3; i++)
   {
     VIDEO_WaitVSync();
     if (VIDEO_GetNextField())
       break;
   }

   VIDEO_SetBlack(true);
   VIDEO_Flush();

   /* The display server's mode list is worked out by the same
    * rules, so what it offers is what this programs */
   gx_display_server_query(&std, &tvmode);
   gx_modes_resolve(&std, dims, &vi);
   max_width  = std.max_width;
   max_height = std.max_height;
   fbWidth    = vi.width;
   lines      = vi.lines;

   if (vi.double_strike)
   {
      modetype           = VI_NON_INTERLACE;
      viHeightMultiplier = 2;
   }
   else
      modetype = vi.interlaced ? VI_INTERLACE : VI_PROGRESSIVE;

   gx_mode.viTVMode     = VI_TVMODE(tvmode, modetype);
   gx_mode.fbWidth      = fbWidth;
   gx_mode.efbHeight    = MIN(lines, 480);

   if (modetype == VI_NON_INTERLACE && lines > max_height / 2)
      gx_mode.xfbHeight    = max_height / 2;
   else if (modetype != VI_NON_INTERLACE && lines > max_height)
      gx_mode.xfbHeight    = max_height;
   else
      gx_mode.xfbHeight    = lines;

   gx_mode.viWidth         = viWidth;
   gx_mode.viHeight        = gx_mode.xfbHeight * viHeightMultiplier;

   gx->used_system_xOrigin = gx->system_xOrigin;

   if (gx->used_system_xOrigin > 0)
   {
      while (viWidth + gx->used_system_xOrigin > 720)
         gx->used_system_xOrigin--;
   }
   else if (gx->used_system_xOrigin < 0)
   {
      while (viWidth + gx->used_system_xOrigin > 720)
         gx->used_system_xOrigin++;
   }

   tmpOrigin = (max_width - gx_mode.viWidth) / 2;

   if (gx->system_xOrigin > 0)
   {
      while (!gx_is_valid_xorigin(gx, tmpOrigin))
         tmpOrigin--;
   }
   else if (gx->system_xOrigin < 0)
   {
      while (!gx_is_valid_xorigin(gx, tmpOrigin))
         tmpOrigin++;
   }

   gx_mode.viXOrigin = gx->xOrigin = tmpOrigin;
   gx_mode.viYOrigin = gx->yOrigin =
      (max_height - gx_mode.viHeight) / (2 * viHeightMultiplier);

   gx->xOriginNeg = 0;
   gx->xOriginPos = 0;

   while (gx_is_valid_xorigin(gx, gx_mode.viXOrigin+(gx->xOriginNeg-1)))
      gx->xOriginNeg--;
   while (gx_is_valid_xorigin(gx, gx_mode.viXOrigin+(gx->xOriginPos+1)))
      gx->xOriginPos++;
   gx->yOriginNeg = 0;
   gx->yOriginPos = 0;
   while (gx_is_valid_yorigin(gx_mode.viYOrigin+(gx->yOriginNeg-1)))
      gx->yOriginNeg--;
   while (gx_is_valid_yorigin(gx_mode.viYOrigin+(gx->yOriginPos+1)))
      gx->yOriginPos++;

   gx_mode.xfbMode         = (modetype == VI_INTERLACE)
      ? VI_XFBMODE_DF
      : VI_XFBMODE_SF;
   gx_mode.field_rendering = GX_FALSE;
   gx_mode.aa              = GX_FALSE;

   for (i = 0; i < 12; i++)
      gx_mode.sample_pattern[i][0] = gx_mode.sample_pattern[i][1] = 6;

   if (modetype != VI_NON_INTERLACE && vfilter)
   {
      gx_mode.vfilter[0] = 8;
      gx_mode.vfilter[1] = 8;
      gx_mode.vfilter[2] = 10;
      gx_mode.vfilter[3] = 12;
      gx_mode.vfilter[4] = 10;
      gx_mode.vfilter[5] = 8;
      gx_mode.vfilter[6] = 8;
   }
   else
   {
      gx_mode.vfilter[0] = 0;
      gx_mode.vfilter[1] = 0;
      gx_mode.vfilter[2] = 21;
      gx_mode.vfilter[3] = 22;
      gx_mode.vfilter[4] = 21;
      gx_mode.vfilter[5] = 0;
      gx_mode.vfilter[6] = 0;
   }

   gx->vp.full_dims   = VIDEO_SCALE_PACK(gx_mode.fbWidth, gx_mode.xfbHeight);
   gx->double_strike  = (modetype == VI_NON_INTERLACE);
   gx->should_resize  = true;
   /* Views are laid out in square pixels; below 192 lines is a custom
    * mode, shown as it is */
   gx->out_dims       = gx->vp.full_dims;
   if (gx_mode.efbHeight >= 192)
      gx->out_dims    = VIDEO_SCALE_PACK((unsigned)((float)gx_mode.xfbHeight
               * gx_device_aspect() + 0.5f), gx_mode.xfbHeight);
   video_driver_set_output_dims(gx->out_dims);

   /* Calculate menu dimensions
    * > Height is set as large as possible, limited to
    *   maximum of 240 (standard RGUI framebuffer height) */
   new_fb_height    = (gx_mode.efbHeight / (gx->double_strike ? 1 : 2)) & ~3;
   if (new_fb_height > 240)
      new_fb_height = 240;
   /* > Width is dertermined by current RGUI aspect ratio
    *   (note that width is in principal limited by hardware
    *    constraints to 640, but we impose a lower limit of
    *    424 since this is the nearest to the RGUI 'standard'
    *    for 16:9 aspect ratios which is supported by the Wii
    *    - i.e. last two bits of value must be zero, so 426->424) */
   switch (rgui_aspect_ratio)
   {
      case RGUI_ASPECT_RATIO_16_9:
      case RGUI_ASPECT_RATIO_16_9_CENTRE:
         if (new_fb_height == 240)
            new_fb_width = 424;
         else
            new_fb_width = (unsigned)((16.0f / 9.0f) * (float)new_fb_height) & ~3;
         break;
      case RGUI_ASPECT_RATIO_16_10:
      case RGUI_ASPECT_RATIO_16_10_CENTRE:
         if (new_fb_height == 240)
            new_fb_width = 384;
         else
            new_fb_width = (unsigned)((16.0f / 10.0f) * (float)new_fb_height) & ~3;
         break;
      case RGUI_ASPECT_RATIO_21_9:
      case RGUI_ASPECT_RATIO_21_9_CENTRE:
         if (new_fb_height == 240)
            new_fb_width = 560;
         else
            new_fb_width = (unsigned)((21.0f / 9.0f) * (float)new_fb_height) & ~3;
         break;
      default:
         /* 4:3 */
         if (new_fb_height == 240)
            new_fb_width = 320;
         else
            new_fb_width = (unsigned)((4.0f / 3.0f) * (float)new_fb_height) & ~3;
         break;
   }
   if (new_fb_width > 560)
      new_fb_width = 560;

   new_fb_pitch = new_fb_width * 2;

   {
      gfx_display_t *p_disp   = disp_get_ptr();
      p_disp->framebuf_dims   = VIDEO_SCALE_PACK(new_fb_width, new_fb_height);
      p_disp->framebuf_pitch  = new_fb_pitch;
   }

   GX_SetViewportJitter(0, 0, gx_mode.fbWidth, gx_mode.efbHeight, 0, 1, 1);
   GX_SetDispCopySrc(0, 0, gx_mode.fbWidth, gx_mode.efbHeight);

   y_scale   = GX_GetYScaleFactor(gx_mode.efbHeight, gx_mode.xfbHeight);
   xfbWidth  = VIDEO_PadFramebufferWidth(gx_mode.fbWidth);
   xfbHeight = GX_SetDispCopyYScale((f32)y_scale);
   GX_SetDispCopyDst((u16)xfbWidth, (u16)xfbHeight);

   GX_SetCopyFilter(gx_mode.aa, gx_mode.sample_pattern,
         GX_TRUE, gx_mode.vfilter);
   GX_SetCopyClear(color, GX_MAX_Z24);
   GX_SetFieldMode(gx_mode.field_rendering,
         (gx_mode.viHeight == 2 * gx_mode.xfbHeight) ? GX_ENABLE : GX_DISABLE);
   GX_SetPixelFmt(GX_PF_RGB8_Z24, GX_ZC_LINEAR);
   GX_InvalidateTexAll();
   GX_Flush();

   /* Now apply all the configuration to the screen */
   VIDEO_Configure(&gx_mode);
   VIDEO_ClearFrameBuffer(&gx_mode, gx->framebuf[0], COLOR_BLACK);
   VIDEO_ClearFrameBuffer(&gx_mode, gx->framebuf[1], COLOR_BLACK);
   VIDEO_SetNextFramebuffer(gx->framebuf[0]);
   gx->current_framebuf = 0;
   /* re-activate the Vsync callback */
   VIDEO_SetPostRetraceCallback(retrace_callback);
   VIDEO_SetBlack(false);
   VIDEO_Flush();
   VIDEO_WaitVSync();

   RARCH_LOG("[GX] Resolution: %dx%d (%s).\n", gx_mode.fbWidth,
         gx_mode.efbHeight, (gx_mode.viTVMode & 3) == VI_INTERLACE
         ? "interlaced" : "progressive");

   refresh_rate = vi.hz;
   driver_ctl(RARCH_DRIVER_CTL_SET_REFRESH_RATE, &refresh_rate);
}

static void gx_set_aspect_ratio(void *data, unsigned aspect_ratio_idx)
{
   gx_video_t *gx = (gx_video_t*)data;

   if (!gx)
      return;

   gx->keep_aspect   = true;
   gx->should_resize = true;
}

static void setup_video_mode(gx_video_t *gx)
{
   /* The two XFBs are sized for the largest mode and live for the
    * whole process: they are allocated once and handed to every
    * gx_video_t after a free/init cycle (content load, mode change).
    * See gx_free for why they must outlive the driver instance. */
   if (!g_framebuf[0])
   {
      unsigned i;
      for (i = 0; i < 2; i++)
         g_framebuf[i] = MEM_K0_TO_K1(
               memalign(32, 640 * 576 * VI_DISPLAY_PIX_SZ));
   }
   gx->framebuf[0] = g_framebuf[0];
   gx->framebuf[1] = g_framebuf[1];

   gx->orientation = ORIENTATION_NORMAL;
   OSInitThreadQueue(&g_video_cond);

   gx_set_video_mode(gx,
         gx_modes_dims(gx_display_server_current_id()), true);
}

static void init_menu_texture(gx_video_t *gx, unsigned width,
      unsigned height, unsigned g_filter)
{
   GX_InitTexObj(&menu_tex.obj, menu_tex.data, width, height,
         GX_TF_RGB5A3, GX_CLAMP, GX_CLAMP, GX_FALSE);
   GX_InitTexObjFilterMode(&menu_tex.obj, g_filter, g_filter);
   gx->menu_tex_dims = VIDEO_SCALE_PACK(width, height);
}

static void init_texture(gx_video_t *gx, unsigned width, unsigned height,
      unsigned g_filter)
{
   unsigned fb_width, fb_height;
   GXTexObj *fb_ptr   	   = (GXTexObj*)&g_tex.obj;
   gfx_display_t *p_disp   = disp_get_ptr();

   if (!gx)
      return;

   width                  &= ~3;
   height                 &= ~3;

   fb_width                = VIDEO_SCALE_W(p_disp->framebuf_dims);
   fb_height               = VIDEO_SCALE_H(p_disp->framebuf_dims);

   GX_InitTexObj(fb_ptr, g_tex.data, width, height,
         (gx->rgb32)
         ? GX_TF_RGBA8
         : gx->menu_texture_enable
         ? GX_TF_RGB5A3
         : GX_TF_RGB565,
         GX_CLAMP, GX_CLAMP, GX_FALSE);
   GX_InitTexObjFilterMode(fb_ptr, g_filter, g_filter);
   init_menu_texture(gx, fb_width, fb_height, g_filter);
   GX_InvalidateTexAll();
}

static void init_vtx(gx_video_t *gx, const video_info_t *video,
      bool video_smooth)
{
   Mtx44 m;
   uint32_t level      = 0;
   if (!gx || !video)
      return;

   _CPU_ISR_Disable(level);
   referenceRetraceCount = retraceCount;
   _CPU_ISR_Restore(level);

   GX_SetCullMode(GX_CULL_NONE);
   GX_SetClipMode(GX_CLIP_DISABLE);
   GX_SetZMode(GX_ENABLE, GX_ALWAYS, GX_ENABLE);
   GX_SetColorUpdate(GX_TRUE);
   GX_SetAlphaUpdate(GX_FALSE);

   guOrtho(m, 1, -1, -1, 1, 0.4, 0.6);
   GX_LoadProjectionMtx(m, GX_ORTHOGRAPHIC);

   GX_ClearVtxDesc();
   GX_SetVtxDesc(GX_VA_POS, GX_INDEX8);
   GX_SetVtxDesc(GX_VA_TEX0, GX_INDEX8);
   GX_SetVtxDesc(GX_VA_CLR0, GX_INDEX8);

   GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
   GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
   GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
   /* GX_SetArray takes void* rather than const void*; the arrays are
    * read-only from our side, the GP just streams them, so the cast
    * is well-defined. */
   GX_SetArray(GX_VA_POS,  (void*)verts,      3 * sizeof(float));
   GX_SetArray(GX_VA_TEX0, (void*)vertex_ptr, 2 * sizeof(float));
   GX_SetArray(GX_VA_CLR0, (void*)color_ptr,  4 * sizeof(u8));

   GX_SetNumTexGens(1);
   GX_SetNumChans(1);
   GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG,
         GX_SRC_VTX, GX_LIGHTNULL, GX_DF_NONE, GX_AF_NONE);
   GX_SetTevOp(GX_TEVSTAGE0, GX_MODULATE);
   GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
   GX_InvVtxCache();

   GX_SetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA,
         GX_BL_INVSRCALPHA, GX_LO_CLEAR);

   if (gx->scale != video->input_scale || gx->rgb32 != video->rgb32)
   {
      RARCH_LOG("[GX] Reallocate texture.\n");
      free(g_tex.data);
      g_tex.data = memalign(32,
            RARCH_SCALE_BASE * RARCH_SCALE_BASE * video->input_scale *
            video->input_scale * (video->rgb32 ? 4 : 2));
      g_tex.width = g_tex.height = RARCH_SCALE_BASE * video->input_scale;

      if (!g_tex.data)
      {
         RARCH_ERR("[GX] Error allocating video texture.\n");
         exit(1);
      }
   }

   DCFlushRange(g_tex.data, g_tex.width * g_tex.height *
            (video->rgb32 ? 4 : 2));

   gx->frame_held.held_src = NULL;
   gx->rgb32 = video->rgb32;
   gx->scale = video->input_scale;
   gx->should_resize = true;

   init_texture(gx, g_tex.width, g_tex.height,
         video_smooth ? GX_LINEAR : GX_NEAR);
   GX_Flush();
}

static void build_disp_list(void)
{
   unsigned i;

   DCInvalidateRange(display_list, sizeof(display_list));
   GX_BeginDispList(display_list, sizeof(display_list));
   GX_Begin(GX_TRIANGLESTRIP, GX_VTXFMT0, 4);

   for (i = 0; i < 4; i++)
   {
      GX_Position1x8(i);
      GX_Color1x8(i);
      GX_TexCoord1x8(i);
   }
   GX_End();
   display_list_size = GX_EndDispList();
}

static bool gx_views_whole(unsigned stereo);

static void *gx_init(const video_info_t *video)
{
   settings_t *settings            = config_get_ptr();
   gx_video_t *gx                  = (gx_video_t*)calloc(1, sizeof(gx_video_t));
   bool video_smooth               = settings->bools.video_smooth;
   if (!gx)
      return NULL;

   bitmapfont_generate_builtin(gx->font_rows);

   /* no input driver of this driver's own: the frontend starts the
    * platform's */
   input_driver_video_window(INPUT_WINDOW_PLATFORM, NULL);

   VIDEO_Init();
   GX_Init(gx_fifo, sizeof(gx_fifo));
   gx->vsync = video->vsync;

   setup_video_mode(gx);
   init_vtx(gx, video, video_smooth);
   build_disp_list();

   gx->vp.full_dims   = VIDEO_SCALE_PACK(gx_mode.fbWidth, gx_mode.xfbHeight);
   gx->should_resize  = true;
   gx->old_width      = 0;
   gx->old_height     = 0;

   gx->system_xOrigin = 0;

#ifdef HW_RVL
   {
      int8_t offset;
      if (CONF_GetDisplayOffsetH(&offset) == 0)
         gx->system_xOrigin = offset;
   }
#else
   {
      syssram *sram      = __SYS_LockSram();
      gx->system_xOrigin = sram->display_offsetH;
      __SYS_UnlockSram(0);
   }
#endif
   /* Read before the first frame */
   retro_atomic_store_release_int(&gx->views_fallback,
         gx_views_whole(settings->uints.video_stereo_mode) ? 1 : 0);
   video_driver_views_publish_caps(VIDEO_VIEWS_CAP_ROTATION);
   return gx;
}

static void update_texture_asm(const uint32_t *src, const uint32_t *dst,
      unsigned width, unsigned height, unsigned pitch)
{
   register uint32_t tmp0, tmp1, tmp2, tmp3, line2, line2b,
            line3, line3b, line4, line4b, line5;

   __asm__ volatile (
      "     srwi     %[width],   %[width],   2           \n"
      "     srwi     %[height],  %[height],  2           \n"
      "     subi     %[tmp3],    %[dst],     4           \n"
      "     mr       %[dst],     %[tmp3]                 \n"
      "     subi     %[dst],     %[dst],     4           \n"
      "     mr       %[line2],   %[pitch]                \n"
      "     addi     %[line2b],  %[line2],   4           \n"
      "     mulli    %[line3],   %[pitch],   2           \n"
      "     addi     %[line3b],  %[line3],   4           \n"
      "     mulli    %[line4],   %[pitch],   3           \n"
      "     addi     %[line4b],  %[line4],   4           \n"
      "     mulli    %[line5],   %[pitch],   4           \n"

      "2:   mtctr    %[width]                            \n"
      "     mr       %[tmp0],    %[src]                  \n"

      "1:   lwz      %[tmp1],    0(%[src])               \n"
      "     stwu     %[tmp1],    8(%[dst])               \n"
      "     lwz      %[tmp2],    4(%[src])               \n"
      "     stwu     %[tmp2],    8(%[tmp3])              \n"

      "     lwzx     %[tmp1],    %[line2],   %[src]      \n"
      "     stwu     %[tmp1],    8(%[dst])               \n"
      "     lwzx     %[tmp2],    %[line2b],  %[src]      \n"
      "     stwu     %[tmp2],    8(%[tmp3])              \n"

      "     lwzx     %[tmp1],    %[line3],   %[src]      \n"
      "     stwu     %[tmp1],    8(%[dst])               \n"
      "     lwzx     %[tmp2],    %[line3b],  %[src]      \n"
      "     stwu     %[tmp2],    8(%[tmp3])              \n"

      "     lwzx     %[tmp1],    %[line4],   %[src]      \n"
      "     stwu     %[tmp1],    8(%[dst])               \n"
      "     lwzx     %[tmp2],    %[line4b],  %[src]      \n"
      "     stwu     %[tmp2],    8(%[tmp3])              \n"

      "     addi     %[src],     %[src],     8           \n"
      "     bdnz     1b                                  \n"

      "     add      %[src],     %[tmp0],    %[line5]    \n"
      "     subic.   %[height],  %[height],  1           \n"
      "     bne      2b                                  \n"
      :  [tmp0]   "=&b" (tmp0),
         [tmp1]   "=&b" (tmp1),
         [tmp2]   "=&b" (tmp2),
         [tmp3]   "=&b" (tmp3),
         [line2]  "=&b" (line2),
         [line2b] "=&b" (line2b),
         [line3]  "=&b" (line3),
         [line3b] "=&b" (line3b),
         [line4]  "=&b" (line4),
         [line4b] "=&b" (line4b),
         [line5]  "=&b" (line5),
         [dst]    "+&b"  (dst)
      :  [src]    "b"   (src),
         [width]  "b"   (width),
         [height] "b"   (height),
         [pitch]  "b"   (pitch)
      :  "cc"
   );
}

static void convert_texture16(const uint32_t *_src, uint32_t *_dst,
      unsigned width, unsigned height, unsigned pitch)
{
   width &= ~3;
   height &= ~3;
   update_texture_asm(_src, _dst, width, height, pitch);
}

static void convert_texture16_conv(const uint32_t *_src, uint32_t *_dst,
      unsigned width, unsigned height, unsigned pitch)
{
   unsigned i, tmp_pitch, width2;
   const uint32_t *src = (const uint32_t*)_src;
   uint32_t       *dst = (uint32_t*)_dst;

   width              &= ~3;
   height             &= ~3;
   tmp_pitch           = pitch >> 2;
   width2              = width >> 1;

   for (i = 0; i < height; i += 4, dst += 4 * width2)
   {
#define BLIT_LINE_16_CONV(x) (0x80008000 | (((x) & 0xFFC0FFC0) >> 1) | ((x) & 0x001F001F))
         BLIT_LINE_16(0)
         BLIT_LINE_16(2)
         BLIT_LINE_16(4)
         BLIT_LINE_16(6)
#undef BLIT_LINE_16_CONV
   }
}

static void convert_texture32(const uint32_t *_src, uint32_t *_dst,
      unsigned width, unsigned height, unsigned pitch)
{
   unsigned i, tmp_pitch, width2;
   const uint16_t *src = (uint16_t *) _src;
   uint16_t *dst       = (uint16_t *) _dst;

   width              &= ~3;
   height             &= ~3;
   tmp_pitch           = pitch >> 1;
   width2              = width << 1;

   for (i = 0; i < height; i += 4, dst += 4 * width2)
   {
      BLIT_LINE_32(0)
      BLIT_LINE_32(4)
      BLIT_LINE_32(8)
      BLIT_LINE_32(12)
   }
}

/* Called from frame(): the settings it applies come with the frame,
 * not from config_get_ptr(), which the main thread may be writing. */
static void gx_resize(gx_video_t *gx,
      bool video_smooth,
      unsigned aspect_ratio_idx,
      unsigned overscan_corr_top,
      unsigned overscan_corr_bottom,
      unsigned video_gamma,
      bool video_soft_filter)
{
   int gamma;
   Mtx44 m1;
   float top = 1, bottom = -1, left = -1, right = 1;
   int x = 0, y = 0;
   unsigned width                   = VIDEO_SCALE_W(gx->vp.full_dims);
   unsigned height                  = VIDEO_SCALE_H(gx->vp.full_dims);

   if (!gx)
      return;

#ifdef HW_RVL
   VIDEO_SetTrapFilter(video_soft_filter);
   gamma = video_gamma;
   if (gamma == 0)
      gamma = 10; /* default 1.0 gamma value */
   VIDEO_SetGamma(gamma);
#else
	gamma = video_gamma;
	GX_SetDispCopyGamma(MAX(0,MIN(2,gamma)));
#endif

   /* Ignore this for custom resolutions; while views draw, the
    * viewport is the whole EFB */
   if (gx->keep_aspect && gx_mode.efbHeight >= 192 && !gx->views_active)
   {
      float device_aspect  = gx_device_aspect();
      float desired_aspect = video_driver_get_aspect_ratio();
      if (desired_aspect == 0.0)
         desired_aspect    = 1.0;
      if (     (gx->orientation == ORIENTATION_VERTICAL)
            || (gx->orientation == ORIENTATION_FLIPPED_ROTATED))
         desired_aspect    = 1.0 / desired_aspect;
      video_viewport_get_scaled_aspect2(&gx->vp, gx->vp.full_dims, true, device_aspect, desired_aspect);
      x      = VIDEO_POS_X(gx->vp.pos);
      y      = VIDEO_POS_Y(gx->vp.pos);
      width  = VIDEO_SCALE_W(gx->vp.dims);
      height = VIDEO_SCALE_H(gx->vp.dims);
   }

   /* Overscan correction */
   if (     !gx->views_active
         && (  (overscan_corr_top    > 0)
            || (overscan_corr_bottom > 0)))
   {
      float current_aspect = (float)width / (float)height;
      int new_height       = height -
         (overscan_corr_top +
          overscan_corr_bottom);
      int new_width        = (int)((new_height * current_aspect) + 0.5f);

      if ((new_height > 0) && (new_width > 0))
      {
         x      += (int)((float)(width - new_width) * 0.5f);
         y      += (int)overscan_corr_top;
         width   = (unsigned)new_width;
         height  = (unsigned)new_height;
      }
   }

   if (gx_is_valid_xorigin(gx, gx->xOrigin + x))
   {
      gx_mode.viXOrigin = gx->xOrigin + x;
      x = 0;
   }
   else if (x < 0)
   {
      gx_mode.viXOrigin = gx->xOrigin + gx->xOriginNeg;
      x -= gx->xOriginNeg;
   }
   else if (x > 0)
   {
      gx_mode.viXOrigin = gx->xOrigin + gx->xOriginPos;
      x -= gx->xOriginPos;
   }

   if (gx_is_valid_yorigin(gx->yOrigin + y))
   {
      gx_mode.viYOrigin = gx->yOrigin + y;
      y = 0;
   }
   else if (y < 0)
   {
      gx_mode.viYOrigin = gx->yOrigin + gx->yOriginNeg;
      y -= gx->yOriginNeg;
   }
   else if (y > 0)
   {
      gx_mode.viYOrigin = gx->yOrigin + gx->yOriginPos;
      y -= gx->yOriginPos;
   }

   VIDEO_Configure(&gx_mode);

   gx->vp.pos    = VIDEO_POS_PACK(x, y);
   gx->vp.dims   = VIDEO_SCALE_PACK(width, height);

   GX_SetViewportJitter(x, y, width, height, 0, 1, 1);

   guOrtho(m1, top, bottom, left, right, 0, 1);
   GX_LoadPosMtxImm(m1, GX_PNMTX1);

   /* Post-multiply the diagonal XY scales by the screen turn.
    * Translation and depth are unchanged. */
   switch (gx->orientation)
   {
      case ORIENTATION_VERTICAL:
      case ORIENTATION_FLIPPED_ROTATED:
         m1[0][1] = gx->orientation == ORIENTATION_VERTICAL ? -m1[0][0] : m1[0][0];
         m1[1][0] = gx->orientation == ORIENTATION_VERTICAL ? m1[1][1] : -m1[1][1];
         m1[0][0] = m1[1][1] = 0;
         break;
      case ORIENTATION_FLIPPED:
         m1[0][0] = -m1[0][0];
         m1[1][1] = -m1[1][1];
         break;
   }
   GX_LoadPosMtxImm(m1, GX_PNMTX0);

   init_texture(gx, 4, 4,
         video_smooth ? GX_LINEAR : GX_NEAR);
   gx->old_width     = 0;
   gx->old_height    = 0;
   gx->should_resize = false;
}

static void gx_blit_line(gx_video_t *gx,
      unsigned x, unsigned y, const char *message)
{
   /* Null-check before any deref through gx, so the const
    * initialisers below are safe. */
   if (!gx || !*message)
      return;
   {
      const GXColor  b            = { 0x00, 0x00, 0x00, 0xFF };
      const GXColor  w            = { 0xFF, 0xFF, 0xFF, 0xFF };
      const bool     double_width = gx_mode.fbWidth > 400;
      const unsigned width        = double_width ? 2 : 1;
      const unsigned height       = FONT_HEIGHT * (gx->double_strike ? 1 : 2);
      unsigned       h;

      for (h = 0; h < height; h++)
      {
         GX_PokeARGB(x, y + h, b);
         if (double_width)
            GX_PokeARGB(x + 1, y + h, b);
      }

      x += width;

   while (*message)
   {
      unsigned i, j;
      /* The bitmap font holds the 256 codepoints of extended ASCII; the
       * message is UTF-8, so one is decoded per glyph, the 'oe'
       * ligatures moved to where the font has them and anything past
       * it drawn as '?' */
      uint32_t code = utf8_walk(&message);
      if (code == 339)      /* Latin small ligature oe */
         code = 156;
      else if (code == 338) /* Latin capital ligature oe */
         code = 140;
      else if (code > 255)
         code = '?';
      for (j = 0; j < FONT_HEIGHT; j++)
      {
         for (i = 0; i < FONT_WIDTH; i++)
         {
            bool col = (gx->font_rows[code * FONT_HEIGHT + j]
                  & (1u << i)) != 0;
            GXColor       c = b;

            if (col)
               c = w;

            if (!gx->double_strike)
            {
               GX_PokeARGB(x + (i * width),     y + (j * 2),     c);
               if (double_width)
               {
                  GX_PokeARGB(x + (i * width) + 1, y + (j * 2),     c);
                  GX_PokeARGB(x + (i * width) + 1, y + (j * 2) + 1, c);
               }
               GX_PokeARGB(x + (i * width),     y + (j * 2) + 1, c);
            }
            else
            {
               GX_PokeARGB(x + (i * width),     y + j, c);
               if (double_width)
                  GX_PokeARGB(x + (i * width) + 1, y + j, c);
            }
         }
      }

      for (h = 0; h < height; h++)
      {
         GX_PokeARGB(x + (FONT_WIDTH * width), y + h, b);
         if (double_width)
            GX_PokeARGB(x + (FONT_WIDTH * width) + 1, y + h, b);
      }

      x += FONT_WIDTH_STRIDE * width;
   }
   }
}

static void gx_set_nonblock_state(void *data, bool state,
      bool adaptive_vsync_enabled, unsigned swap_interval)
{
   gx_video_t *gx  = (gx_video_t*)data;
   if (gx)
      gx->vsync       = !state;
}

static bool gx_alive(void *data) { return true; }
static bool gx_focus(void *data) { return true; }
static bool gx_suppress_screensaver(void *data, bool enable) { return false; }

static void gx_set_rotation(void *data, unsigned orientation)
{
   gx_video_t *gx    = (gx_video_t*)data;

   if (!gx)
      return;

   gx->orientation   = orientation;
   gx->should_resize = true;
}

static void gx_set_texture_frame(void *data, const void *frame,
      bool rgb32, unsigned dims, float alpha)
{
   gx_video_t *gx = (gx_video_t*)data;
   if (gx)
   {
      gx->menu_data = (uint32_t*)frame;
      gx->menu_dims = dims;
   }
}

static void gx_set_texture_enable(void *data, bool enable, bool full_screen)
{
   gx_video_t *gx = (gx_video_t*)data;

   if (!gx)
      return;

   gx->menu_texture_enable = enable;
   /* A 16-bit frame is tiled in another format under the menu */
   gx->frame_held.held_src = NULL;
   /* Need to make sure the game texture is the right pixel
    * format for menu overlay. */
   gx->should_resize       = true;
}

static void gx_apply_state_changes(void *data)
{
   gx_video_t *gx = (gx_video_t*)data;

   if (gx)
      gx->should_resize = true;
}

static void gx_viewport_info(void *data, struct video_viewport *vp)
{
   gx_video_t *gx = (gx_video_t*)data;
   if (gx)
      *vp = gx->vp;
}

static uint32_t gx_get_flags(void *data)
{
   uint32_t             flags   = 0;
   gx_video_t           *gx     = (gx_video_t*)data;

   BIT32_SET(flags, GFX_CTX_FLAGS_SCREENSHOTS_SUPPORTED);
   if (gx)
   {
      BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS);
      if (retro_atomic_load_acquire_int(&gx->views_fallback))
         BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK);
   }

   return flags;
}

/* The GPU is done drawing (GX_DrawDone) before a frame returns, so
 * tiles written between frames are never being read */
static void gx_texture_fill(gx_texture_t *t, const struct texture_image *ti)
{
   image_texture_tile_gx_copy(t->tiles, ti->pixels, ti->width,
         ti->height, ti->supports_rgba);
   DCFlushRange(t->tiles, t->size);
   GX_InvalidateTexAll();
}

static uintptr_t gx_load_texture(void *video_data, void *data,
      bool threaded, enum texture_filter_type filter_type)
{
   u8 filter;
   gx_texture_t *t;
   const struct texture_image *ti = (const struct texture_image*)data;

   if (     !ti || !ti->pixels || ti->pix10 || ti->fp16
         || !ti->width  || ti->width  > 1024
         || !ti->height || ti->height > 1024
         || !(t = (gx_texture_t*)calloc(1, sizeof(*t))))
      return 0;
   t->size = image_texture_tile_gx_size(ti->width, ti->height);
   if (!(t->tiles = (uint16_t*)memalign(32, t->size)))
   {
      free(t);
      return 0;
   }
   t->dims = VIDEO_SCALE_PACK(ti->width, ti->height);
   gx_texture_fill(t, ti);
   GX_InitTexObj(&t->obj, t->tiles, ti->width, ti->height,
         GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, GX_FALSE);
   filter = (     filter_type == TEXTURE_FILTER_LINEAR
               || filter_type == TEXTURE_FILTER_MIPMAP_LINEAR)
      ? GX_LINEAR : GX_NEAR;
   GX_InitTexObjFilterMode(&t->obj, filter, filter);
   return (uintptr_t)t;
}

static void gx_unload_texture(void *data, bool threaded, uintptr_t id)
{
   gx_texture_t *t = (gx_texture_t*)id;
   if (t)
   {
      free(t->tiles);
      free(t);
   }
}

static enum video_texture_update gx_update_texture(void *video_data,
      uintptr_t id, const struct texture_image *ti, bool threaded)
{
   gx_texture_t *t = (gx_texture_t*)id;
   if (     !t || !ti || !ti->pixels || ti->pix10 || ti->fp16
         || t->dims != VIDEO_SCALE_PACK(ti->width, ti->height))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   gx_texture_fill(t, ti);
   return VIDEO_TEXTURE_UPDATE_DONE;
}

static const video_poke_interface_t gx_poke_interface = {
   gx_get_flags,
   gx_load_texture,
   gx_unload_texture,
   gx_set_video_mode,
   NULL, /* get_refresh_rate */
   NULL, /* set_filtering */
   NULL, /* get_video_output_size: dispserv_gx */
   NULL, /* get_video_output_prev */
   NULL, /* get_video_output_next */
   NULL, /* get_current_framebuffer */
   NULL, /* get_proc_address */
   gx_set_aspect_ratio,
   gx_apply_state_changes,
   gx_set_texture_frame,
   gx_set_texture_enable,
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
   gx_update_texture
};

static void gx_get_poke_interface(void *data,
      const video_poke_interface_t **iface)
{
   *iface = &gx_poke_interface;
}

#ifdef HAVE_OVERLAY
static void gx_overlay_tex_geom(void *data, unsigned image,
      float x, float y, float w, float h)
{
   gx_video_t            *gx = (gx_video_t*)data;
   struct gx_overlay_data *o = NULL;

   if (gx && gx->overlay && image < gx->overlays)
      o = (struct gx_overlay_data*)&gx->overlay[image];

   if (!o)
      return;

   o->tex_coord[0] = x;
   o->tex_coord[1] = y;
   o->tex_coord[2] = x + w;
   o->tex_coord[3] = y;
   o->tex_coord[4] = x;
   o->tex_coord[5] = y + h;
   o->tex_coord[6] = x + w;
   o->tex_coord[7] = y + h;
}

static void gx_overlay_vertex_geom(void *data, unsigned image,
         float x, float y, float w, float h)
{
   gx_video_t            *gx = (gx_video_t*)data;
   struct gx_overlay_data *o = NULL;

   /* Flipped, so we preserve top-down semantics. */
   y                         = 1.0f - y;
   h                         = -h;

   /* Expand from 0 - 1 to -1 - 1 */
   x                         = (x * 2.0f) - 1.0f;
   y                         = (y * 2.0f) - 1.0f;
   w                         = (w * 2.0f);
   h                         = (h * 2.0f);

   if (gx && gx->overlay && image < gx->overlays)
      o = (struct gx_overlay_data*)&gx->overlay[image];

   if (!o)
      return;

   o->vertex_coord[0] = x;
   o->vertex_coord[1] = y;
   o->vertex_coord[2] = x + w;
   o->vertex_coord[3] = y;
   o->vertex_coord[4] = x;
   o->vertex_coord[5] = y + h;
   o->vertex_coord[6] = x + w;
   o->vertex_coord[7] = y + h;
}

static void gx_free_overlay(gx_video_t *gx)
{
   if (gx)
   {
      unsigned i;
      if (!gx->overlay_borrowed)
         for (i = 0; gx->overlay && i < gx->overlays; i++)
            free(gx->overlay[i].tiles);
      free(gx->overlay);
      gx->overlay = NULL;
      gx->overlays = 0;
   }
   GX_InvalidateTexAll();
}

static bool gx_overlay_load(void *data,
      const void *image_data, unsigned num_images)
{
   unsigned i;
   gx_video_t *gx = (gx_video_t*)data;
   const struct texture_image *images = (const struct texture_image*)image_data;
   if (!gx)
      return false;

   gx_free_overlay(gx);
   gx->overlay = (struct gx_overlay_data*)calloc(num_images, sizeof(*gx->overlay));
   if (!gx->overlay)
      return false;

   gx->overlays         = num_images;
   gx->overlay_borrowed = false;

   for (i = 0; i < num_images; i++)
   {
      struct gx_overlay_data *o = (struct gx_overlay_data*)&gx->overlay[i];
      size_t sz = image_texture_tile_gx_size(images[i].width,
            images[i].height);

      if (!images[i].pixels || !images[i].width || !images[i].height)
         o->empty = true;
      else if (!(o->tiles = (uint16_t*)memalign(32, sz)))
      {
         gx_free_overlay(gx);
         return false;
      }
      else
      {
         image_texture_tile_gx_copy(o->tiles, images[i].pixels,
               images[i].width, images[i].height,
               images[i].supports_rgba);
         DCFlushRange(o->tiles, sz);
         GX_InitTexObj(&o->tex, o->tiles, images[i].width,
               images[i].height,
               GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, GX_FALSE);
         GX_InitTexObjFilterMode(&o->tex, GX_LINEAR, GX_LINEAR);
      }

      /* Default. Stretch to whole screen. */
      gx_overlay_tex_geom(gx, i, 0, 0, 1, 1);
      gx_overlay_vertex_geom(gx, i, 0, 0, 1, 1);
      gx->overlay[i].alpha_mod = 1.0f;
   }

   GX_InvalidateTexAll();
   return true;
}

/* A page of the pack's textures: gx_load_texture's, whose tiles an
 * update rewrites where they are, so a copy of the object stays good */
static bool gx_overlay_load_textures(void *data,
      const uintptr_t *textures, unsigned num_textures)
{
   unsigned i;
   gx_video_t *gx = (gx_video_t*)data;
   if (!gx)
      return false;

   gx_free_overlay(gx);
   if (!num_textures)
      return true;
   if (!(gx->overlay = (struct gx_overlay_data*)calloc(num_textures,
               sizeof(*gx->overlay))))
      return false;
   gx->overlays         = num_textures;
   gx->overlay_borrowed = true;

   for (i = 0; i < num_textures; i++)
   {
      const gx_texture_t *t = (const gx_texture_t*)textures[i];
      if (t)
         gx->overlay[i].tex   = t->obj;
      else
         gx->overlay[i].empty = true;
      gx_overlay_tex_geom(gx, i, 0, 0, 1, 1);
      gx_overlay_vertex_geom(gx, i, 0, 0, 1, 1);
      gx->overlay[i].alpha_mod = 1.0f;
   }
   return true;
}

static void gx_overlay_enable(void *data, bool state)
{
   gx_video_t *gx = (gx_video_t*)data;

   if (gx)
      gx->overlay_enable = state;
}

static void gx_overlay_full_screen(void *data, bool enable)
{
   gx_video_t *gx = (gx_video_t*)data;

   if (gx)
      gx->overlay_full_screen = enable;
}

static void gx_overlay_set_alpha(void *data, unsigned image, float mod)
{
   gx_video_t *gx = (gx_video_t*)data;

   /* Called whenever the frontend likes, not only after a load that
    * worked: no page is a NULL array, and an index off the end of the
    * page is off the end of the allocation. */
   if (gx && gx->overlay && image < gx->overlays)
      gx->overlay[image].alpha_mod = mod;
}

static void gx_render_overlay(void *data)
{
   unsigned i;
   gx_video_t *gx = (gx_video_t*)data;
   if (!gx)
      return;

   GX_SetCurrentMtx(GX_PNMTX1);
   GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
   GX_SetVtxDesc(GX_VA_TEX0, GX_DIRECT);
   GX_SetVtxDesc(GX_VA_CLR0, GX_DIRECT);

   for (i = 0; i < gx->overlays; i++)
   {
      if (gx->overlay[i].empty)
         continue;
      GX_LoadTexObj(&gx->overlay[i].tex, GX_TEXMAP0);

      GX_Begin(GX_TRIANGLESTRIP, GX_VTXFMT0, 4);
      GX_Position3f32(gx->overlay[i].vertex_coord[0],
            gx->overlay[i].vertex_coord[1],  -0.5);
      GX_Color4u8(255, 255, 255, (u8)VIDEO_ALPHA_BYTE(gx->overlay[i].alpha_mod));
      GX_TexCoord2f32(gx->overlay[i].tex_coord[0],
            gx->overlay[i].tex_coord[1]);

      GX_Position3f32(gx->overlay[i].vertex_coord[2],
            gx->overlay[i].vertex_coord[3],  -0.5);
      GX_Color4u8(255, 255, 255, (u8)VIDEO_ALPHA_BYTE(gx->overlay[i].alpha_mod));
      GX_TexCoord2f32(gx->overlay[i].tex_coord[2],
            gx->overlay[i].tex_coord[3]);

      GX_Position3f32(gx->overlay[i].vertex_coord[4],
            gx->overlay[i].vertex_coord[5],  -0.5);
      GX_Color4u8(255, 255, 255, (u8)VIDEO_ALPHA_BYTE(gx->overlay[i].alpha_mod));
      GX_TexCoord2f32(gx->overlay[i].tex_coord[4],
            gx->overlay[i].tex_coord[5]);

      GX_Position3f32(gx->overlay[i].vertex_coord[6],
            gx->overlay[i].vertex_coord[7],  -0.5);
      GX_Color4u8(255, 255, 255, (u8)VIDEO_ALPHA_BYTE(gx->overlay[i].alpha_mod));
      GX_TexCoord2f32(gx->overlay[i].tex_coord[6],
            gx->overlay[i].tex_coord[7]);
      GX_End();
   }

   GX_SetVtxDesc(GX_VA_POS, GX_INDEX8);
   GX_SetVtxDesc(GX_VA_TEX0, GX_INDEX8);
   GX_SetVtxDesc(GX_VA_CLR0, GX_INDEX8);
}

static const video_overlay_interface_t gx_overlay_interface = {
   gx_overlay_enable,
   gx_overlay_load,
   gx_overlay_load_textures,
   gx_overlay_tex_geom,
   gx_overlay_vertex_geom,
   gx_overlay_full_screen,
   gx_overlay_set_alpha,
};

static void gx_get_overlay_interface(void *data,
      const video_overlay_interface_t **iface)
{
   (void)data;
   *iface = &gx_overlay_interface;
}
#endif

static void gx_free(void *data)
{
   gx_video_t *gx = (gx_video_t*)data;

#ifdef HAVE_OVERLAY
   gx_free_overlay(gx);
#endif

   GX_DrawDone();
   GX_AbortFrame();
   GX_Flush();

   /* Leave VI scanning out a black XFB instead of blanking it.
    * The driver is freed and re-initialised around every content
    * load, so anything that faults in between (the core's
    * retro_load_game, driver re-init) hits libogc's exception
    * handler while the display is blanked. That handler only swaps
    * the framebuffer to its own console; it never clears the VI
    * black flag, so the registers and stack trace it prints are
    * invisible and every GameCube crash gets reported as "black
    * screen, then reboot" (RetroArch #19637). A black framebuffer
    * looks the same to the user and lets the exception screen show.
    * This is also why the XFBs are process-lifetime (g_framebuf)
    * rather than freed here: VI keeps reading framebuf[0] after
    * this returns. */
   if (gx && gx->framebuf[0])
   {
      VIDEO_ClearFrameBuffer(&gx_mode, gx->framebuf[0], COLOR_BLACK);
      VIDEO_SetNextFramebuffer(gx->framebuf[0]);
      VIDEO_SetBlack(false);
   }
   else
      VIDEO_SetBlack(true);
   VIDEO_Flush();
   VIDEO_WaitVSync();

   if (g_video_cond)
      OSCloseThreadQueue(g_video_cond);
   /* OSCond is lwpq_t, an unsigned handle rather than a pointer.  Zero
    * is what the static starts as and what the test above reads as
    * closed, so that is the value to put back - not libogc's
    * LWP_TQUEUE_NULL, which is 0xffffffff and would make the test above
    * try to close the queue a second time. */
   g_video_cond = 0;

   /* g_tex.data is allocated in init_vtx via memalign(32, ...) and was
    * previously leaked on every gx_free / re-init pair. */
   if (g_tex.data)
   {
      free(g_tex.data);
      g_tex.data = NULL;
   }

   /* The XFBs are not freed: they are g_framebuf, shared by every
    * driver instance, and VI is still displaying framebuf[0]. */
   free(data);
}

/*
 * VIEWS
 *
 * Each placement is a quad of its part of the frame's texture, drawn
 * through a viewport over it in the EFB; the frontend lays them out in
 * square pixels (out_dims), which the EFB's width stretches to the TV's
 * aspect. Anaglyph and interlaced, which need a canvas, draw the frame
 * whole.
 */

/* The EFB's pixels a pixel of the views' layout is wide */
static float gx_views_sx(const gx_video_t *gx)
{
   return (float)VIDEO_SCALE_W(gx->vp.full_dims)
      / (float)VIDEO_SCALE_W(gx->out_dims);
}

/* Without a map, whether one would be drawn whole: anaglyph and
 * interlaced need a canvas */
static bool gx_views_whole(unsigned stereo)
{
   return stereo == VIDEO_STEREO_MODE_ANAGLYPH
      || stereo == VIDEO_STEREO_MODE_INTERLACED;
}

/* Whether this frame draws its views: a map that fits @frame_dims, the
 * part of the frame the texture holds */
static bool gx_views_setup(gx_video_t *gx, const video_frame_info_t *info,
      unsigned frame_dims)
{
   unsigned stereo = info->views_settings.stereo_mode;
   bool views = info->views.num_views && !info->views_layout.offscreen
      && video_views_fit_frame(&info->views, frame_dims);
   if (views != gx->views_active)
   {
      gx->views_active  = views;
      gx->should_resize = true;
   }
   /* Without a map, what one would get */
   retro_atomic_store_release_int(&gx->views_fallback,
         (info->views.num_views ? !views : gx_views_whole(stereo)) ? 1 : 0);
   if (views && !gx->views_seen)
   {
      gx->views_seen = true;
      RARCH_LOG("[GX] Views drawn straight from the frame.\n");
   }
   return views;
}

/* The viewport over the layout's rectangle @r */
static void gx_views_viewport(const gx_video_t *gx,
      const video_views_rect_t *r)
{
   float sx = gx_views_sx(gx);
   GX_SetViewportJitter((float)VIDEO_POS_X(r->pos) * sx,
         (float)VIDEO_POS_Y(r->pos),
         (float)VIDEO_SCALE_W(r->dims) * sx,
         (float)VIDEO_SCALE_H(r->dims), 0, 1, 1);
}

static void gx_views_draw(gx_video_t *gx, const video_frame_info_t *info,
      unsigned frame_dims)
{
   unsigned i;
   float tw = (float)VIDEO_SCALE_W(frame_dims);
   float th = (float)VIDEO_SCALE_H(frame_dims);
   const video_views_layout_t *layout = &info->views_layout;

   /* GX_PNMTX1 is unrotated; turn each view's UVs by orientation + layout turn */
   GX_SetCurrentMtx(GX_PNMTX1);
   GX_SetVtxDesc(GX_VA_POS,  GX_DIRECT);
   GX_SetVtxDesc(GX_VA_TEX0, GX_DIRECT);
   GX_SetVtxDesc(GX_VA_CLR0, GX_DIRECT);
   for (i = 0; i < layout->num_placements; i++)
   {
      const video_views_placement_t *p  = &layout->placements[i];
      const struct retro_video_view *rv = &info->views.views[p->view];
      float u0 = (float)rv->x / tw;
      float v0 = (float)rv->y / th;
      float u1 = (float)(rv->x + rv->width)  / tw;
      float v1 = (float)(rv->y + rv->height) / th;
      float cu[4], cv[4], u[4], v[4];
      unsigned c_idx, eff_rot;
      u8 a     = (u8)VIDEO_VIEWS_PLACEMENT_ALPHA(p->flags);
      u8 c     = (p->flags & VIDEO_VIEWS_PLACEMENT_BLANK) ? 0 : 255;
      if (!c)
      {
         if (!(p->flags & VIDEO_VIEWS_PLACEMENT_INSET))
            continue;
         /* A blank inset: black over its base, the colour alone */
         GX_SetTevOp(GX_TEVSTAGE0, GX_PASSCLR);
      }
      cu[0]   = u0; cu[1] = u1; cu[2] = u1; cu[3] = u0;
      cv[0]   = v0; cv[1] = v0; cv[2] = v1; cv[3] = v1;
      eff_rot = (gx->orientation + layout->turn) & 3u;
      for (c_idx = 0; c_idx < 4; c_idx++)
      {
         u[c_idx] = cu[(c_idx + eff_rot) & 3u];
         v[c_idx] = cv[(c_idx + eff_rot) & 3u];
      }
      gx_views_viewport(gx, &p->dst);
      GX_Begin(GX_TRIANGLESTRIP, GX_VTXFMT0, 4);
      GX_Position3f32(-1,  1, -0.5);
      GX_Color4u8(c, c, c, a);
      GX_TexCoord2f32(u[0], v[0]);
      GX_Position3f32( 1,  1, -0.5);
      GX_Color4u8(c, c, c, a);
      GX_TexCoord2f32(u[1], v[1]);
      GX_Position3f32(-1, -1, -0.5);
      GX_Color4u8(c, c, c, a);
      GX_TexCoord2f32(u[3], v[3]);
      GX_Position3f32( 1, -1, -0.5);
      GX_Color4u8(c, c, c, a);
      GX_TexCoord2f32(u[2], v[2]);
      GX_End();
      if (!c)
         GX_SetTevOp(GX_TEVSTAGE0, GX_MODULATE);
   }
   GX_SetCurrentMtx(GX_PNMTX0);
   GX_SetVtxDesc(GX_VA_POS,  GX_INDEX8);
   GX_SetVtxDesc(GX_VA_TEX0, GX_INDEX8);
   GX_SetVtxDesc(GX_VA_CLR0, GX_INDEX8);
   GX_SetViewportJitter(VIDEO_POS_X(gx->vp.pos), VIDEO_POS_Y(gx->vp.pos),
         VIDEO_SCALE_W(gx->vp.dims), VIDEO_SCALE_H(gx->vp.dims), 0, 1, 1);
}

static bool gx_frame(void *data, const void *frame,
      unsigned dims,
      uint64_t frame_count, unsigned pitch,
      const char *msg,
      video_frame_info_t *video_info)
{
   unsigned width = VIDEO_SCALE_W(dims);
   unsigned height = VIDEO_SCALE_H(dims);
   char fps_text_buf[128];
   unsigned a;
   unsigned frame_dims                = 0;
   bool views                         = false;
   bool per_eye                       = false;
   gx_video_t *gx                     = (gx_video_t*)data;
   u8                       clear_efb = GX_FALSE;
   uint32_t level                     = 0;
   unsigned overscan_corr_top         = video_info->overscan_correction_top;
   unsigned overscan_corr_bottom      = video_info->overscan_correction_bottom;
   bool video_smooth                  = video_info->video_smooth;
   unsigned video_aspect_ratio_idx    = video_info->aspect_ratio_idx;
#ifdef HAVE_MENU
   bool menu_is_alive = (video_info->menu_st_flags & MENU_ST_FLAG_ALIVE) ? true : false;
#endif
   bool fps_show                      = video_info->fps_show;

   fps_text_buf[0]                    = '\0';

   if (!gx || (!frame && !gx->menu_texture_enable))
      return true;

   if (!frame)
      width = height = 4; /* draw a black square in the background */

   /* The part of the frame the texture takes, whole tiles */
   frame_dims = VIDEO_SCALE_PACK(MIN(g_tex.width, width) & ~3u,
         MIN(g_tex.height, height) & ~3u);
   views      = frame && gx_views_setup(gx, video_info, frame_dims);
   per_eye    = views && video_views_ui_per_eye(&video_info->views,
         &video_info->views_layout, true);

   if (   (gx->overscan_correction_top    != overscan_corr_top)
       || (gx->overscan_correction_bottom != overscan_corr_bottom))
   {
      gx->overscan_correction_top    = overscan_corr_top;
      gx->overscan_correction_bottom = overscan_corr_bottom;
      gx->should_resize              = true;
   }

   if (gx->should_resize)
   {
      gx_resize(gx,
            video_smooth,
            video_aspect_ratio_idx,
            overscan_corr_top,
            overscan_corr_bottom,
            video_info->video_gamma,
            video_info->video_soft_filter);
      clear_efb = GX_TRUE;
   }

   while (((gx->vsync || gx->menu_texture_enable)) && !g_draw_done)
      OSSleepThread(g_video_cond);

   width  = MIN(g_tex.width, width);
   height = MIN(g_tex.height, height);

   if (width != gx->old_width || height != gx->old_height)
   {
      init_texture(gx, width, height,
            video_smooth ? GX_LINEAR : GX_NEAR);
      gx->old_width  = width;
      gx->old_height = height;
   }

   g_draw_done           = false;
   gx->current_framebuf ^= 1;

   if (frame && !video_frame_held_is(&gx->frame_held, frame, dims, pitch,
            video_info))
   {
      if (gx->rgb32)
         convert_texture32(frame, g_tex.data, width, height, pitch);
      else if (gx->menu_texture_enable)
         convert_texture16_conv(frame, g_tex.data, width, height, pitch);
      else
         convert_texture16(frame, g_tex.data, width, height, pitch);
      DCFlushRange(g_tex.data, height * (width << (gx->rgb32 ? 2 : 1)));
      video_frame_held_set(&gx->frame_held, frame, dims, pitch, video_info);
   }

   if (gx->menu_texture_enable && gx->menu_data)
   {
      /* As it was published: RGUI may be at another size already */
      unsigned fb_width       = MIN(VIDEO_SCALE_W(gx->menu_dims),
            GX_MENU_TEX_MAX_WIDTH)  & ~3u;
      unsigned fb_height      = MIN(VIDEO_SCALE_H(gx->menu_dims),
            GX_MENU_TEX_MAX_HEIGHT) & ~3u;
      unsigned fb_pitch       = VIDEO_SCALE_W(gx->menu_dims) * 2;

      if (gx->menu_tex_dims != VIDEO_SCALE_PACK(fb_width, fb_height))
         init_menu_texture(gx, fb_width, fb_height,
               video_smooth ? GX_LINEAR : GX_NEAR);

      convert_texture16(
            gx->menu_data,
            menu_tex.data,
            fb_width,
            fb_height,
            fb_pitch);
      /* Flush exactly the bytes we wrote: rows * bytes_per_row.
       * Pre-patch used fb_width * fb_pitch, conflating width and
       * height and flushing fb_width^2 * 2 bytes, which overshot
       * by hundreds of KB on 21:9 menus. */
      DCFlushRange(
            menu_tex.data,
            fb_height * fb_pitch);
   }

#ifdef HAVE_MENU
   menu_driver_frame(menu_is_alive, video_info);
#endif

   GX_InvalidateTexAll();

   GX_SetCurrentMtx(GX_PNMTX0);
   GX_LoadTexObj(&g_tex.obj, GX_TEXMAP0);
   if (views)
   {
      gx_views_draw(gx, video_info, frame_dims);
      /* The placements need not cover what the last frame drew */
      clear_efb = GX_TRUE;
   }
   else
      GX_CallDispList(display_list, display_list_size);

   if (gx->menu_texture_enable)
   {
      GX_SetCurrentMtx(GX_PNMTX1);
      GX_LoadTexObj(&menu_tex.obj, GX_TEXMAP0);
      if (per_eye)
      {
         /* In each eye's area */
         for (a = 0; a < video_info->views_layout.num_areas; a++)
         {
            gx_views_viewport(gx, &video_info->views_layout.areas[a]);
            GX_CallDispList(display_list, display_list_size);
         }
         GX_SetViewportJitter(VIDEO_POS_X(gx->vp.pos),
               VIDEO_POS_Y(gx->vp.pos), VIDEO_SCALE_W(gx->vp.dims),
               VIDEO_SCALE_H(gx->vp.dims), 0, 1, 1);
      }
      else
         GX_CallDispList(display_list, display_list_size);
   }

#ifdef HAVE_OVERLAY
   if (gx->overlay_enable)
      gx_render_overlay(gx);
#endif

   _CPU_ISR_Disable(level);
   if (referenceRetraceCount > retraceCount)
   {
      if (gx->vsync)
         VIDEO_WaitVSync();
   }

   referenceRetraceCount = retraceCount;
   _CPU_ISR_Restore(level);

   GX_DrawDone();

   if (fps_show)
   {
      char mem1_txt[128];
      char mem2_txt[128];
      unsigned x         = 15;
      unsigned y         = 35;

      mem1_txt[0] = mem2_txt[0] = '\0';

      gx_blit_line(gx, x, y, fps_text_buf);
      y += FONT_HEIGHT * (gx->double_strike ? 1 : 2);
      snprintf(mem1_txt, sizeof(mem1_txt), "MEM1: %8d / %8d",
            SYSMEM1_SIZE - SYS_GetArena1Size(), SYSMEM1_SIZE);
      gx_blit_line(gx, x, y, mem1_txt);
#ifdef HW_RVL
      y += FONT_HEIGHT * (gx->double_strike ? 1 : 2);
      snprintf(mem2_txt, sizeof(mem2_txt), "MEM2: %8d / %8d",
            gx_mem2_used(), gx_mem2_total());
      gx_blit_line(gx, x, y, mem2_txt);
#endif
   }

   if (msg && !gx->menu_texture_enable)
   {
      unsigned x = 7 * (gx->double_strike ? 1 : 2);
      unsigned y = VIDEO_SCALE_H(gx->vp.full_dims) - (35 * (gx->double_strike ? 1 : 2));

      if (per_eye)
      {
         /* In each eye's area */
         float sx = gx_views_sx(gx);
         for (a = 0; a < video_info->views_layout.num_areas; a++)
         {
            const video_views_rect_t *r = &video_info->views_layout.areas[a];
            int ax = (int)((float)VIDEO_POS_X(r->pos) * sx);
            int ay = VIDEO_POS_Y(r->pos) + (int)VIDEO_SCALE_H(r->dims);
            if (ax >= 0 && ay >= (int)(35 * (gx->double_strike ? 1 : 2)))
               gx_blit_line(gx, (unsigned)ax + x,
                     (unsigned)ay - (35 * (gx->double_strike ? 1 : 2)), msg);
         }
      }
      else
         gx_blit_line(gx, x, y, msg);
      clear_efb = GX_TRUE;
   }

   GX_CopyDisp(gx->framebuf[gx->current_framebuf], clear_efb);
   GX_Flush();
   VIDEO_SetNextFramebuffer(gx->framebuf[gx->current_framebuf]);
   VIDEO_Flush();

   _CPU_ISR_Disable(level);
   ++referenceRetraceCount;
   _CPU_ISR_Restore(level);

   return true;
}

static bool gx_set_shader(void *data,
      enum rarch_shader_type type, const char *path) { return false; }

video_driver_t video_gx = {
   gx_init,
   gx_frame,
   gx_set_nonblock_state,
   gx_alive,
   gx_focus,
   gx_suppress_screensaver,
   NULL, /* has_windowed */
   gx_set_shader,
   gx_free,
   "gx",
   NULL, /* set_viewport */
   gx_set_rotation,
   gx_viewport_info,
   NULL, /* read_viewport  */
#ifdef HAVE_OVERLAY
   gx_get_overlay_interface,
#endif
   gx_get_poke_interface,
   NULL, /* wrap_type_to_enum */
   NULL, /* shader_load_begin */
   NULL, /* shader_load_step */
#ifdef HAVE_GFX_WIDGETS
   NULL  /* gfx_widgets_enabled */
#endif
};
