/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2012-2014 - OV2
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

/* Direct3D 8 driver.
 *
 * Minimum version : Direct3D 8.0 (2000)
 * Minimum OS      : Windows 95 (8.0a), Windows 98 and XP after 8.0a
 * Recommended OS  : Windows 98/ME and/or Windows XP
 */

#define CINTERFACE

#ifdef _XBOX
#include <xtl.h>
#include <xgraphics.h>
#endif

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>
#include "../common/video_mvp.h"

#include <formats/image.h>
#include <compat/strl.h>
#include <compat/posix_string.h>
#include <file/file_path.h>
#include <string/stdstring.h>
#include <retro_math.h>
#include <encodings/utf.h>
#include <gfx/math/matrix_types.h>

#include <d3d8.h>

#include <defines/d3d_defines.h>
#include "../common/d3d_common.h"

#include "../../configuration.h"
#include "../../retroarch.h"
#include "../../dynamic.h"
#include "../../frontend/frontend_driver.h"

#ifdef HAVE_THREADS
#include "../video_thread_wrapper.h"
#endif

#include "../common/win32_common.h"

#ifdef _XBOX
#define D3D8_PRESENTATIONINTERVAL D3DRS_PRESENTATIONINTERVAL
#endif

#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#endif

#include "../font_driver.h"
#include "../gfx_display.h"
#include "../gfx_instrument.h"
#include "../video_frame_held.h"
#ifdef HAVE_GFX_WIDGETS
#include "../gfx_widgets.h"
#endif

#include "../../core.h"
#include "../../retroarch.h"
#include "../../verbosity.h"

/* Views on the PC: Xbox cores have none */
#ifndef _XBOX
#define D3D8_VIEWS
#include <retro_atomic.h>
#include "../video_views.h"
/* What the UI blends with its colour: the UI layer's sources are
 * premultiplied by a second texture stage, so its alpha, blended the
 * same, comes out as a layer's */
#define D3D8_BLEND_SRC(d3d) \
   ((d3d)->views.ui_pass ? D3DBLEND_ONE : D3DBLEND_SRCALPHA)
#else
#define D3D8_BLEND_SRC(d3d) D3DBLEND_SRCALPHA
#endif

#ifdef __WINRT__
#error "UWP does not support D3D8"
#endif

#ifdef _XBOX
#define D3D8_RGB565_FORMAT D3DFMT_LIN_R5G6B5
#define D3D8_XRGB8888_FORMAT D3DFMT_LIN_X8R8G8B8
#define D3D8_ARGB8888_FORMAT D3DFMT_LIN_A8R8G8B8
#define D3D8_ARGB4444_FORMAT D3DFMT_LIN_A4R4G4B4
#else
#define D3D8_RGB565_FORMAT D3DFMT_R5G6B5
#define D3D8_XRGB8888_FORMAT D3DFMT_X8R8G8B8
#define D3D8_ARGB8888_FORMAT D3DFMT_A8R8G8B8
#define D3D8_ARGB4444_FORMAT D3DFMT_A4R4G4B4
#endif

#ifdef HAVE_THREADS
#include "../common/cpu_menu_memory.h"
#endif

typedef struct d3d8_video
{
   overlay_t *menu;
   void *renderchain_data;
   void *kept_chain;            /* renderchain_data, while a reset runs */

   struct video_viewport vp;
   struct video_shader shader;
   video_info_t video_info;
#ifdef HAVE_WINDOW
   WNDCLASSEX windowClass;
#endif
   LPDIRECT3DDEVICE8 dev;
   LPDIRECT3D8 d3d8;
   D3DVIEWPORT8 out_vp;
#ifndef _XBOX
   LPDIRECT3DSURFACE8 read_surface;
   unsigned read_width, read_height;
   bool read_recording;
   D3DFORMAT read_format;
#endif

   char *shader_path;

   struct
   {
      void *buffer;
      void *decl;
      int size;
      int offset;
      /* Soft scissor for D3D8 (no SetScissorRect available).
       * scissor_begin stores the requested rect here, and
       * gfx_display_d3d8_draw skips any quad whose screen-space
       * bounding box lies entirely outside the rect.  Partial
       * overlaps still draw in full — true geometry clipping
       * would require modifying vertex/UV arrays per draw and is
       * not worth the complexity here.  Skip-only is enough to
       * stop entry lists from spilling on top of header/footer
       * regions in Ozone, which is the only place the visual
       * gap with d3d9+ was noticeable. */
      unsigned scissor_pos;
      unsigned scissor_dims;
      bool scissor_active;
      /* Scratch UV array for clipped quads.  Layout matches
       * d3d8_tex_coords: BL, BR, TL, TR (8 floats).  Reused
       * across draws — only valid until the next clipped
       * draw. */
      float scissor_uv[8];
   }menu_display;

   overlay_t *overlays;
   size_t overlays_size;
   unsigned cur_mon_id;
   unsigned dev_rotation;
   math_matrix_4x4 mvp_rotate; /* float alignment */

   bool keep_aspect;
   bool should_resize;
   bool quitting;
   bool needs_restore;
   bool overlays_enabled;
   /* overlays[].tex are the overlay pack's (load_textures) */
   bool overlays_borrowed;
   /* Only used for Xbox */
   bool widescreen_mode;

   /* Bit-depth of the data most recently uploaded to `menu->tex`.
    * The menu texture is created with a fixed pixel format (16bpp
    * ARGB4444 for the RGUI fast path, 32bpp ARGB8888 otherwise),
    * so we must recreate it when set_menu_texture_frame is called
    * with a different `rgb32` value.  Defaults to false; the first
    * call will see a NULL tex and create one regardless. */
   bool menu_tex_rgb32;
#ifdef HAVE_THREADS
   gfx_cpu_menu_memory_t menu_mem;
#endif

#ifdef D3D8_VIEWS
   struct
   {
      video_views_chains_t chains;
      video_views_target_t canvas_target;
      /* Each view of the frame, written straight into its own texture */
      LPDIRECT3DTEXTURE8   tex[RETRO_VIDEO_VIEWS_MAX];
      unsigned             tex_dims[RETRO_VIDEO_VIEWS_MAX];
      bool                 tex_rgb32[RETRO_VIDEO_VIEWS_MAX];
      LPDIRECT3DTEXTURE8   canvas;
      video_views_target_t ui_target;
      video_views_ui_dims_t saved;
      LPDIRECT3DTEXTURE8   ui;
      /* The render target the UI layer was entered from */
      LPDIRECT3DSURFACE8   back;
      LPDIRECT3DSURFACE8   depth;
      /* What the last frame drew, kept for the viewport readback to
       * draw again: its map, layout, chains, picks, the window's size,
       * and whether through the canvas */
      video_views_map_t    map;
      video_views_layout_t layout;
      void                *drawn[RETRO_VIDEO_VIEWS_MAX];
      video_views_picks_t  picks;
      unsigned             dims;
      bool                 blend;
      unsigned             frame_dims;
      /* For get_flags on the main thread: whether views may be drawn,
       * and whether a map is drawn whole: the last frame's, or with
       * none what one would get */
      retro_atomic_int_t   allowed;
      retro_atomic_int_t   fallback;
      /* The diffuse alpha views are drawn at, d3d8_views_alpha's */
      unsigned             alpha;
      bool                 active;
      bool                 direct_seen;
      /* A second texture stage, for the UI layer, and whether the UI
       * is being drawn into it */
      bool                 tried;
      bool                 layer;
      bool                 ui_pass;
   } views;
#endif
} d3d8_video_t;

typedef struct d3d8_renderchain
{
   unsigned pixel_size;
   LPDIRECT3DDEVICE8 dev;
   const video_info_t *video_info;
   LPDIRECT3DTEXTURE8 tex;
   LPDIRECT3DVERTEXBUFFER8 vertex_buf;
   /* The frame texture lent to the core (get_current_software_framebuffer):
    * locked from the loan to the frame that reads it out */
   uint8_t *lent;
   /* The frame the texture holds as the core wrote it there, so a redraw
    * of it uploads nothing; NULL once anything else is written */
   const uint8_t *held;
   /* Where in the texture it lies: its corner at lent_pitch, but for a
    * window the views read where the core pushed it */
   size_t held_off;
   unsigned held_pitch;
   /* The frame last copied in, for its redraws */
   video_frame_held_t copied;
   unsigned last_dims;
   void *vertex_decl;
   unsigned tex_dims;
   unsigned lent_pitch;
   unsigned lent_dims;
   /* The size of the frame the texture was last cleared around */
   unsigned content_dims;
   uint64_t frame_count;
} d3d8_renderchain_t;

struct d3d8_texture_info
{
   void *userdata;
   void *data;
   enum texture_filter_type type;
};

static const float d3d8_vertexes[8] = {
   0, 0,
   1, 0,
   0, 1,
   1, 1
};

static const float d3d8_tex_coords[8] = {
   0, 1,
   1, 1,
   0, 0,
   1, 0
};

void *dinput;

/*
 * D3D8 COMMON
 */

/* For Xbox we will just link statically
 * to Direct3D libraries instead. */

#if !defined(_XBOX) && defined(HAVE_DYLIB)
#define HAVE_DYNAMIC_D3D
#endif

#ifdef HAVE_DYNAMIC_D3D
#include <dynamic/dylib.h>
#endif

/* TODO/FIXME - static globals */
#ifdef HAVE_DYNAMIC_D3D
static dylib_t g_d3d8_dll;
static bool dylib_initialized = false;
#endif

typedef IDirect3D8 *(__stdcall *D3DCreate_t)(UINT);

static D3DCreate_t D3DCreate;

#ifdef HAVE_DYNAMIC_D3D
static void d3d8_deinitialize_symbols(void)
{
   if (g_d3d8_dll)
      dylib_close(g_d3d8_dll);
   g_d3d8_dll         = NULL;
   dylib_initialized = false;
}
#endif

static bool d3d8_initialize_symbols(enum gfx_ctx_api api)
{
#ifdef HAVE_DYNAMIC_D3D
   if (dylib_initialized)
      return true;

#if defined(DEBUG) || defined(_DEBUG)
   if (!(g_d3d8_dll = dylib_load("d3d8d.dll")))
#endif
      g_d3d8_dll            = dylib_load("d3d8.dll");

   if (!g_d3d8_dll)
   {
      /* On modern Windows the legacy D3D8 user-mode runtime is not
       * installed by default (only d3d8thk.dll, the kernel thunk
       * layer, ships with the OS). Tell the user explicitly --
       * otherwise the only message they see is the generic
       * "Cannot open video driver" from video_driver_init_internal. */
      RARCH_ERR("[D3D8] Failed to load d3d8.dll: %s\n",
            dylib_error() ? dylib_error() : "(no error reported)");
      RARCH_ERR("[D3D8] The legacy DirectX 8 runtime is not present "
            "on this system. Drop a matching d3d8.dll and d3d9.dll"
            "(e.g. from DXVK) next to retroarch.exe, or pick a different "
            "video driver.\n");
      return false;
   }
   if (!(D3DCreate = (D3DCreate_t)dylib_proc(g_d3d8_dll, "Direct3DCreate8")))
   {
      RARCH_ERR("[D3D8] d3d8.dll does not export Direct3DCreate8: %s\n",
            dylib_error() ? dylib_error() : "(no error reported)");
   }
#else
   D3DCreate                = Direct3DCreate8;
#endif

   if (!D3DCreate)
      goto error;

#ifdef HAVE_DYNAMIC_D3D
   dylib_initialized        = true;
#endif

   return true;

error:
#ifdef HAVE_DYNAMIC_D3D
   d3d8_deinitialize_symbols();
#endif
   return false;
}


static INLINE void *
d3d8_vertex_buffer_lock(LPDIRECT3DVERTEXBUFFER8 vertbuf)
{
   void *buf = NULL;
   IDirect3DVertexBuffer8_Lock(vertbuf, 0, 0, (BYTE**)&buf, 0);
   return buf;
}

/* The menu's vertices: a ring, each draw's after the last one's. What the
 * GPU may still read is never written, so no lock waits for it, and a full
 * ring goes on in memory the driver gives it anew. The Xbox has one
 * memory and no such locks: there the lock waits. */
#ifdef _XBOX
#define D3D8_MENU_VERTICES   1024
#define D3D8_MENU_VBO_USAGE  D3DUSAGE_WRITEONLY
#define D3D8_MENU_LOCK_NEXT  0
#define D3D8_MENU_LOCK_FIRST 0
#else
#define D3D8_MENU_VERTICES   4096
#define D3D8_MENU_VBO_USAGE  (D3DUSAGE_WRITEONLY | D3DUSAGE_DYNAMIC)
#define D3D8_MENU_LOCK_NEXT  (D3DLOCK_NOOVERWRITE | D3DLOCK_NOSYSLOCK)
#define D3D8_MENU_LOCK_FIRST (D3DLOCK_DISCARD | D3DLOCK_NOSYSLOCK)
#endif

/* Room for @count vertices, locked, the first of them the buffer's
 * *@start: NULL where the ring is smaller than that. */
static Vertex *d3d8_menu_vertices_lock(LPDIRECT3DVERTEXBUFFER8 vbo,
      int size, int *offset, unsigned count, unsigned *start)
{
   BYTE *verts    = NULL;
   DWORD flags    = D3D8_MENU_LOCK_NEXT;
   unsigned first = (unsigned)*offset;

   if (!vbo || !count || count > (unsigned)size)
      return NULL;
   if (first + count > (unsigned)size)
   {
      first       = 0;
      flags       = D3D8_MENU_LOCK_FIRST;
   }
   /* Nothing moves where the lock fails: the next one is as this was */
   if (FAILED(IDirect3DVertexBuffer8_Lock(vbo,
               first * sizeof(Vertex), count * sizeof(Vertex),
               &verts, flags)) || !verts)
      return NULL;
   *start         = first;
   *offset        = (int)(first + count);
   return (Vertex*)verts;
}

bool d3d8_reset(void *data, void *d3dpp)
{
   const char       *err = NULL;
   LPDIRECT3DDEVICE8 dev = (LPDIRECT3DDEVICE8)data;
   if (dev && IDirect3DDevice8_Reset(dev, (D3DPRESENT_PARAMETERS*)d3dpp) ==
         D3D_OK)
      return true;
#ifndef _XBOX
   RARCH_WARN("[D3D8] Attempting to recover from dead state...\n");
   /* Try to recreate the device completely. */
   switch (IDirect3DDevice8_TestCooperativeLevel(dev))
   {
      case D3DERR_DEVICELOST:
         err = "DEVICELOST";
         break;

      case D3DERR_DEVICENOTRESET:
         err = "DEVICENOTRESET";
         break;

      case D3DERR_DRIVERINTERNALERROR:
         err = "DRIVERINTERNALERROR";
         break;

      default:
         err = "Unknown";
   }
   RARCH_WARN("[D3D8] Recovering from dead state: (%s).\n", err);
#endif
   return false;
}

static bool d3d8_create_device_internal(
      LPDIRECT3DDEVICE8 dev,
      D3DPRESENT_PARAMETERS *d3dpp,
      LPDIRECT3D8 d3d,
      HWND focus_window,
      unsigned cur_mon_id,
      DWORD behavior_flags)
{
   if (dev &&
         SUCCEEDED(IDirect3D8_CreateDevice(d3d,
               cur_mon_id,
               D3DDEVTYPE_HAL,
               focus_window,
               behavior_flags,
               d3dpp,
               (IDirect3DDevice8**)dev)))
      return true;

   return false;
}

static bool d3d8_create_device(void *dev,
      void *d3dpp,
      LPDIRECT3D8 d3d,
      HWND focus_window,
      unsigned cur_mon_id)
{
   if (!d3d8_create_device_internal(dev,
            (D3DPRESENT_PARAMETERS*)d3dpp,
            d3d,
            focus_window,
            cur_mon_id,
            D3DCREATE_HARDWARE_VERTEXPROCESSING))
      if (!d3d8_create_device_internal(
               dev,
               (D3DPRESENT_PARAMETERS*)d3dpp, d3d, focus_window,
               cur_mon_id,
               D3DCREATE_SOFTWARE_VERTEXPROCESSING))
         return false;
   return true;
}

static void *d3d8_texture_new(LPDIRECT3DDEVICE8 dev,
      unsigned width, unsigned height,
      unsigned miplevels, unsigned usage, INT32 format,
      INT32 pool, unsigned filter, unsigned mipfilter,
      INT32 color_key, void *src_info_data,
      PALETTEENTRY *palette, bool want_mipmap)
{
   void *buf             = NULL;
   if (SUCCEEDED(IDirect3DDevice8_CreateTexture(dev,
               width, height, miplevels, usage,
               (D3DFORMAT)format, (D3DPOOL)pool,
               (struct IDirect3DTexture8**)&buf)))
      return buf;
   return NULL;
}

static const math_matrix_4x4 d3d8_ortho = {{
   2,0,0,0, 0,2,0,0, 0,0,1,0, -1,-1,0,1
}};

static void d3d8_set_world(LPDIRECT3DDEVICE8 dev, const D3DMATRIX *world)
{
   static const math_matrix_4x4 identity = VIDEO_MVP_IDENTITY;
   IDirect3DDevice8_SetTransform(dev, D3DTS_PROJECTION, (const D3DMATRIX*)&identity);
   IDirect3DDevice8_SetTransform(dev, D3DTS_VIEW, (const D3DMATRIX*)&identity);
   IDirect3DDevice8_SetTransform(dev, D3DTS_WORLD, world);
}

static void d3d8_set_vertices(
      d3d8_video_t *d3d,
      d3d8_renderchain_t *chain,
      unsigned pass,
      unsigned vert_width, unsigned vert_height, uint64_t frame_count)
{
   unsigned vert_dims    = VIDEO_SCALE_PACK(vert_width, vert_height);

   if (chain->last_dims != vert_dims)
   {
      Vertex vert[4];
      void *verts        = NULL;
      float tex_w        = vert_width;
      float tex_h        = vert_height;

      chain->last_dims   = vert_dims;

      if (chain->vertex_buf)
      {
         LPDIRECT3DVERTEXBUFFER8 vbo;
         vert[0].x        =  0.0f;
         vert[0].y        =  1.0f;
         vert[0].z        =  1.0f;

         vert[1].x        =  1.0f;
         vert[1].y        =  1.0f;
         vert[1].z        =  1.0f;

         vert[2].x        =  0.0f;
         vert[2].y        =  0.0f;
         vert[2].z        =  1.0f;

         vert[3].x        =  1.0f;
         vert[3].y        =  0.0f;
         vert[3].z        =  1.0f;

         vert[0].u        = 0.0f;
         vert[0].v        = 0.0f;
         vert[1].v        = 0.0f;
         vert[2].u        = 0.0f;
         vert[1].u        = tex_w;
         vert[2].v        = tex_h;
         vert[3].u        = tex_w;
         vert[3].v        = tex_h;
#ifndef _XBOX
         vert[1].u       /= VIDEO_SCALE_W(chain->tex_dims);
         vert[2].v       /= VIDEO_SCALE_H(chain->tex_dims);
         vert[3].u       /= VIDEO_SCALE_W(chain->tex_dims);
         vert[3].v       /= VIDEO_SCALE_H(chain->tex_dims);
#endif

         vert[0].color    = 0xFFFFFFFF;
         vert[1].color    = 0xFFFFFFFF;
         vert[2].color    = 0xFFFFFFFF;
         vert[3].color    = 0xFFFFFFFF;

         vbo              = (LPDIRECT3DVERTEXBUFFER8)chain->vertex_buf;
         verts            = d3d8_vertex_buffer_lock(vbo);
         memcpy(verts, vert, sizeof(vert));
         IDirect3DVertexBuffer8_Unlock(vbo);
      }
   }
}

/* The loan back: unlocked, what the core wrote going up with the texture */
static void d3d8_sw_fb_unlock(d3d8_renderchain_t *chain)
{
   if (!chain->lent)
      return;
   IDirect3DTexture8_UnlockRect((LPDIRECT3DTEXTURE8)chain->tex, 0);
   chain->lent = NULL;
}

/* Past @dims cleared, after a frame of another size: the whole texture
 * locked once, its frame left as it is */
static void d3d8_clear_past(d3d8_renderchain_t *chain, unsigned dims)
{
   D3DLOCKED_RECT lr;
   unsigned y;
   size_t row     = (size_t)VIDEO_SCALE_W(dims) * chain->pixel_size;
   size_t tex_row = (size_t)VIDEO_SCALE_W(chain->tex_dims)
      * chain->pixel_size;
   if (IDirect3DTexture8_LockRect((LPDIRECT3DTEXTURE8)chain->tex, 0, &lr,
            NULL, D3DLOCK_NOSYSLOCK) != D3D_OK || !lr.pBits)
      return;
   if (row < tex_row)
      for (y = 0; y < VIDEO_SCALE_H(dims); y++)
         memset((uint8_t*)lr.pBits + (size_t)y * lr.Pitch + row, 0,
               tex_row - row);
   for (y = VIDEO_SCALE_H(dims); y < VIDEO_SCALE_H(chain->tex_dims); y++)
      memset((uint8_t*)lr.pBits + (size_t)y * lr.Pitch, 0, tex_row);
   IDirect3DTexture8_UnlockRect((LPDIRECT3DTEXTURE8)chain->tex, 0);
}

/* Whether @frame lies in the loan */
static bool d3d8_sw_fb_lies_in(const d3d8_renderchain_t *chain,
      const void *frame, unsigned width, unsigned height, unsigned pitch)
{
   const uint8_t *src = (const uint8_t*)frame;
   size_t row         = (size_t)width * chain->pixel_size;
   return chain->lent && src >= chain->lent && height && row <= pitch
      && width  <= VIDEO_SCALE_W(chain->lent_dims)
      && height <= VIDEO_SCALE_H(chain->lent_dims)
      && (size_t)(src - chain->lent) + (size_t)(height - 1) * pitch + row
         <= (size_t)(VIDEO_SCALE_H(chain->lent_dims) - 1) * chain->lent_pitch
          + (size_t)VIDEO_SCALE_W(chain->lent_dims) * chain->pixel_size;
}

/* A frame that lies in the loan, @off into it, to the texture's corner,
 * and what the core drew past it cleared, all under the loan's lock */
static void d3d8_sw_fb_settle(d3d8_renderchain_t *chain, size_t off,
      unsigned width, unsigned height, unsigned pitch)
{
   uint8_t *bits      = chain->lent;
   size_t dst_pitch   = chain->lent_pitch;
   size_t row         = (size_t)width * chain->pixel_size;
   size_t lent_row    = (size_t)VIDEO_SCALE_W(chain->lent_dims)
      * chain->pixel_size;
   unsigned lent_h    = VIDEO_SCALE_H(chain->lent_dims);
   unsigned dims      = VIDEO_SCALE_PACK(width, height);
   bool past          = chain->content_dims != dims
      && (  !chain->content_dims
         || VIDEO_SCALE_W(chain->content_dims) > VIDEO_SCALE_W(chain->lent_dims)
         || VIDEO_SCALE_H(chain->content_dims) > lent_h);
   unsigned y;

   /* Rows at a pitch of their own may run past the loan's
    * right edge */
   if (pitch % dst_pitch)
      past = true;
   if (off || pitch != dst_pitch)
   {
      unsigned split = height;
      /* Rows closer together than the texture's: from the split on each
       * lands past where it is read, and the last goes first */
      if (pitch < dst_pitch && off / (dst_pitch - pitch) + 1 < height)
         split = (unsigned)(off / (dst_pitch - pitch)) + 1;
      for (y = 0; y < split; y++)
         memmove(bits + y * dst_pitch, bits + off + (size_t)y * pitch, row);
      for (y = height; y-- > split;)
         memmove(bits + y * dst_pitch, bits + off + (size_t)y * pitch, row);
   }
   if (row < lent_row)
      for (y = 0; y < height; y++)
         memset(bits + y * dst_pitch + row, 0, lent_row - row);
   for (y = height; y < lent_h; y++)
      memset(bits + y * dst_pitch, 0, lent_row);

   d3d8_sw_fb_unlock(chain);
   if (past)
      d3d8_clear_past(chain, dims);
   chain->content_dims = dims;
   chain->held_off     = 0;
   chain->held_pitch   = chain->lent_pitch;
}

static void d3d8_blit_to_texture(
      d3d8_renderchain_t *chain,
      const void *frame,
      unsigned width, unsigned height, unsigned pitch,
      const video_frame_info_t *info)
{
   D3DLOCKED_RECT lr;
   RECT r;
   unsigned dims              = VIDEO_SCALE_PACK(width, height);
   LPDIRECT3DDEVICE8 d3dr     = (LPDIRECT3DDEVICE8)chain->dev;
   LPDIRECT3DTEXTURE8 tex     = (LPDIRECT3DTEXTURE8)chain->tex;
#ifdef _XBOX
   settings_t      *settings  = config_get_ptr();
   D3DDevice_SetFlickerFilter(settings->uints.video_flicker_filter);
   D3DDevice_SetSoftDisplayFilter(settings->bools.video_soft_filter);
#endif

   /* Set the texture to NULL so D3D doesn't complain about it being in use... */
   IDirect3DDevice8_SetTexture(d3dr, 0, NULL);

   /* Written into the texture by the core: nothing to upload from */
   if (d3d8_sw_fb_lies_in(chain, frame, width, height, pitch))
   {
      GFX_INSTR_INC(GFX_INSTR_FRAME_LENT_WINDOW);
      d3d8_sw_fb_settle(chain, (size_t)((const uint8_t*)frame - chain->lent),
            width, height, pitch);
      chain->held   = (const uint8_t*)frame;
      chain->copied.held_src = NULL;
      return;
   }
   /* The frame the texture already holds, drawn again */
   if (!chain->lent && chain->held && (const uint8_t*)frame == chain->held)
   {
      if (     chain->content_dims == dims && !chain->held_off
            && chain->held_pitch == chain->lent_pitch)
         return;
      /* As the views left it: settled now */
      lr.pBits = NULL;
      if (IDirect3DTexture8_LockRect(tex, 0, &lr, NULL,
               D3DLOCK_NOSYSLOCK) == D3D_OK && lr.pBits)
      {
         chain->lent = (uint8_t*)lr.pBits;
         d3d8_sw_fb_settle(chain, chain->held_off, width, height,
               chain->held_pitch);
      }
      return;
   }
   if (     !chain->lent && chain->content_dims == dims
         && video_frame_held_is(&chain->copied, frame, dims, pitch, info))
      return;
   /* A loan the core did not push: what it left is overwritten below */
   if (chain->lent)
   {
      d3d8_sw_fb_unlock(chain);
      chain->content_dims = 0;
   }
   chain->held   = NULL;
   chain->copied.held_src = NULL;

   if (chain->content_dims != dims)
   {
      if (IDirect3DTexture8_LockRect(tex, 0, &lr,
               NULL, D3DLOCK_NOSYSLOCK) == D3D_OK)
      {
         memset(lr.pBits, 0,
               VIDEO_SCALE_H(chain->tex_dims) * lr.Pitch);
         IDirect3DTexture8_UnlockRect((LPDIRECT3DTEXTURE8)tex, 0);
      }
      chain->content_dims = dims;
   }

   GFX_INSTR_INC(GFX_INSTR_FRAME_COPY_HOST);
   /* Only the frame's rectangle: a managed texture sends what was locked */
   r.left   = 0;
   r.top    = 0;
   r.right  = (LONG)width;
   r.bottom = (LONG)height;
   if (IDirect3DTexture8_LockRect(tex, 0, &lr, &r, 0) == D3D_OK)
   {
      unsigned y;
      size_t row = (size_t)width * chain->pixel_size;

      for (y = 0; y < height; y++)
         memcpy((uint8_t*)lr.pBits + (size_t)y * lr.Pitch,
               (const uint8_t*)frame + (size_t)y * pitch, row);
      IDirect3DTexture8_UnlockRect(tex, 0);
      video_frame_held_set(&chain->copied, frame, dims, pitch, info);
   }
}

#ifdef D3D8_VIEWS
/* Where the views read @frame: in the texture, locked until
 * d3d8_sw_fb_read_end, where it holds a frame the core wrote there */
static const uint8_t *d3d8_sw_fb_read_begin(d3d8_renderchain_t *chain,
      const void *frame, unsigned *pitch, bool *locked)
{
   D3DLOCKED_RECT lr;
   *locked = false;
   if (chain->lent || !chain->held || (const uint8_t*)frame != chain->held)
      return (const uint8_t*)frame;
   lr.pBits = NULL;
   if (IDirect3DTexture8_LockRect((LPDIRECT3DTEXTURE8)chain->tex, 0, &lr,
            NULL, D3DLOCK_READONLY | D3DLOCK_NOSYSLOCK) != D3D_OK
         || !lr.pBits)
      return (const uint8_t*)frame;
   *locked = true;
   *pitch  = chain->held_pitch;
   return (const uint8_t*)lr.pBits + chain->held_off;
}

/* Past the views' read of @frame, NULL for none, @pitch as pushed. One
 * in the loan stays as the core left it, for its redraws. */
static void d3d8_sw_fb_read_end(d3d8_renderchain_t *chain,
      const void *frame, unsigned width, unsigned height, unsigned pitch,
      bool locked)
{
   if (locked)
   {
      IDirect3DTexture8_UnlockRect((LPDIRECT3DTEXTURE8)chain->tex, 0);
      return;
   }
   if (frame)
   {
      chain->copied.held_src = NULL;
      chain->held   = NULL;
      if (d3d8_sw_fb_lies_in(chain, frame, width, height, pitch))
      {
         chain->held       = (const uint8_t*)frame;
         chain->held_off   = (size_t)(chain->held - chain->lent);
         chain->held_pitch = pitch;
      }
   }
   if (chain->lent)
   {
      d3d8_sw_fb_unlock(chain);
      chain->content_dims = 0;
   }
}
#endif

static void d3d8_draw_frame(d3d8_video_t *d3d, LPDIRECT3DDEVICE8 d3dr,
      d3d8_renderchain_t *chain);

static void d3d8_render(
      d3d8_video_t *d3d,
      LPDIRECT3DDEVICE8 d3dr,
      d3d8_renderchain_t *chain,
      const void *frame,
      unsigned frame_width, unsigned frame_height,
      unsigned pitch, unsigned rotation, const video_frame_info_t *info)
{
   /* A frame past the size the core declared grows the texture rather
    * than run past it, or is cut to it when it can't grow. */
   if (     frame_width  > VIDEO_SCALE_W(chain->tex_dims)
         || frame_height > VIDEO_SCALE_H(chain->tex_dims))
   {
      LPDIRECT3DTEXTURE8 tex = (LPDIRECT3DTEXTURE8)d3d8_texture_new(d3dr,
            next_pow2(MAX(frame_width,  VIDEO_SCALE_W(chain->tex_dims))),
            next_pow2(MAX(frame_height, VIDEO_SCALE_H(chain->tex_dims))),
            1, 0, (chain->pixel_size == 4)
            ? D3D8_XRGB8888_FORMAT : D3D8_RGB565_FORMAT,
            D3DPOOL_MANAGED, 0, 0, 0, NULL, NULL, false);
      if (tex)
      {
         D3DSURFACE_DESC desc;
         IDirect3DTexture8_GetLevelDesc(tex, 0, &desc);
         IDirect3DDevice8_SetTexture(d3dr, 0, NULL);
         d3d8_sw_fb_unlock(chain);
         IDirect3DTexture8_Release(chain->tex);
         chain->tex          = tex;
         chain->tex_dims     = VIDEO_SCALE_PACK(desc.Width, desc.Height);
         chain->last_dims    = 0;
         chain->content_dims = 0;
         chain->held         = NULL;
      }
      else
      {
         frame_width  = MIN(frame_width,  VIDEO_SCALE_W(chain->tex_dims));
         frame_height = MIN(frame_height, VIDEO_SCALE_H(chain->tex_dims));
      }
   }
   if (frame)
      d3d8_blit_to_texture(chain, frame, frame_width, frame_height, pitch,
            info);
   d3d8_set_vertices(d3d, chain, 1, frame_width, frame_height, chain->frame_count);
   d3d8_draw_frame(d3d, d3dr, chain);
   chain->frame_count++;
}

/* The frame in @chain's texture into the out viewport */
static void d3d8_draw_frame(d3d8_video_t *d3d, LPDIRECT3DDEVICE8 d3dr,
      d3d8_renderchain_t *chain)
{
   settings_t *settings      = config_get_ptr();
   bool video_smooth         = settings->bools.video_smooth;

   IDirect3DDevice8_SetTexture(d3dr, 0,
         (IDirect3DBaseTexture8*)chain->tex);
   IDirect3DDevice8_SetTextureStageState(d3dr, 0,
         (D3DTEXTURESTAGESTATETYPE)D3DTSS_MAGFILTER,
         video_smooth ?
         D3DTEXF_LINEAR : D3DTEXF_POINT);
   IDirect3DDevice8_SetTextureStageState(d3dr, 0,
         (D3DTEXTURESTAGESTATETYPE)D3DTSS_MINFILTER,
         video_smooth ?
         D3DTEXF_LINEAR : D3DTEXF_POINT);

   IDirect3DDevice8_SetViewport(chain->dev, (D3DVIEWPORT8*)&d3d->out_vp);
   IDirect3DDevice8_SetVertexShader(d3dr,
         D3DFVF_XYZ | D3DFVF_TEX1 | D3DFVF_DIFFUSE);
   IDirect3DDevice8_SetStreamSource(d3dr,
         0, chain->vertex_buf, sizeof(Vertex));
   d3d8_set_world(d3d->dev, (const D3DMATRIX*)&d3d->mvp_rotate);
   IDirect3DDevice8_BeginScene(d3dr);
   IDirect3DDevice8_DrawPrimitive(d3dr, D3DPT_TRIANGLESTRIP, 0, 2);
   IDirect3DDevice8_EndScene(d3dr);
}

static INLINE void *d3d8_vertex_buffer_new(
      LPDIRECT3DDEVICE8 dev,
      unsigned length, unsigned usage,
      unsigned fvf, D3DPOOL pool)
{
   void              *buf = NULL;
   if (FAILED(IDirect3DDevice8_CreateVertexBuffer(
               dev, length, usage, fvf,
               pool,
               (struct IDirect3DVertexBuffer8**)&buf)))
      return NULL;
   return buf;
}

static void d3d8_setup_states(LPDIRECT3DDEVICE8 d3dr)
{
   IDirect3DDevice8_SetTextureStageState(d3dr, 0,
         (D3DTEXTURESTAGESTATETYPE)D3DTSS_ADDRESSU, D3DTADDRESS_BORDER);
   IDirect3DDevice8_SetTextureStageState(d3dr, 0,
         (D3DTEXTURESTAGESTATETYPE)D3DTSS_ADDRESSV, D3DTADDRESS_BORDER);
   IDirect3DDevice8_SetRenderState(d3dr, D3DRS_LIGHTING, 0);
   IDirect3DDevice8_SetRenderState(d3dr, D3DRS_CULLMODE, D3DCULL_NONE);
   IDirect3DDevice8_SetRenderState(d3dr, D3DRS_ZENABLE,  FALSE);
}

static bool d3d8_setup_init(void *data,
      const video_info_t *video_info,
      void *dev_data,
      const struct LinkInfo *link_info,
      bool rgb32
      )
{
   d3d8_video_t *d3d                      = (d3d8_video_t*)data;
   settings_t *settings                   = config_get_ptr();
   LPDIRECT3DDEVICE8 d3dr                 = (LPDIRECT3DDEVICE8)d3d->dev;
   d3d8_renderchain_t *chain              = (d3d8_renderchain_t*)d3d->renderchain_data;
   unsigned fmt                           = (rgb32) ? RETRO_PIXEL_FORMAT_XRGB8888 : RETRO_PIXEL_FORMAT_RGB565;
   video_viewport_settings_t *custom_vp            = &settings->video_vp_custom;
   unsigned width                         = VIDEO_SCALE_W(d3d->vp.full_dims);
   unsigned height                        = VIDEO_SCALE_H(d3d->vp.full_dims);

   chain->dev                             = dev_data;
   chain->pixel_size                      = (fmt == RETRO_PIXEL_FORMAT_RGB565)
      ? 2
      : 4;
   chain->tex_dims                        = link_info->tex_dims;

   chain->vertex_buf                      = (LPDIRECT3DVERTEXBUFFER8)d3d8_vertex_buffer_new(d3dr, 4 * sizeof(Vertex),
         D3DUSAGE_WRITEONLY,
         D3DFVF_XYZ | D3DFVF_TEX1 | D3DFVF_DIFFUSE,
         D3DPOOL_MANAGED);

   if (!chain->vertex_buf)
      return false;

   chain->tex = (LPDIRECT3DTEXTURE8)d3d8_texture_new(d3dr,
         VIDEO_SCALE_W(chain->tex_dims),
         VIDEO_SCALE_H(chain->tex_dims), 1, 0,
         video_info->rgb32
         ?
         D3D8_XRGB8888_FORMAT : D3D8_RGB565_FORMAT,
         D3DPOOL_MANAGED, 0, 0, 0, NULL, NULL,
         false);

   if (!chain->tex)
      return false;

   /* FIXME */
   if (!VIDEO_SCALE_W(custom_vp->dims))
      VIDEO_SCALE_PUT_W(custom_vp->dims, width);

   if (!VIDEO_SCALE_H(custom_vp->dims))
      VIDEO_SCALE_PUT_H(custom_vp->dims, height);

   return true;
}

static void *d3d8_renderchain_new(void)
{
   d3d8_renderchain_t *renderchain = (d3d8_renderchain_t*)calloc(1, sizeof(*renderchain));
   if (!renderchain)
      return NULL;

   return renderchain;
}

/*
 * DISPLAY DRIVER
 */

static const float *gfx_display_d3d8_get_default_vertices(void)
{
   return &d3d8_vertexes[0];
}

static const float *gfx_display_d3d8_get_default_tex_coords(void)
{
   return &d3d8_tex_coords[0];
}

static void *gfx_display_d3d8_get_default_mvp(void *data)
{
   static float id[16] =       { 1.0f, 0.0f, 0.0f, 0.0f,
                                 0.0f, 1.0f, 0.0f, 0.0f,
                                 0.0f, 0.0f, 1.0f, 0.0f,
                                 0.0f, 0.0f, 0.0f, 1.0f
                               };
   return &id;
}

static void gfx_display_d3d8_blend_begin(void *data)
{
   d3d8_video_t *d3d             = (d3d8_video_t*)data;

   if (!d3d)
      return;

   IDirect3DDevice8_SetRenderState(d3d->dev, D3DRS_SRCBLEND,  D3D8_BLEND_SRC(d3d));
   IDirect3DDevice8_SetRenderState(d3d->dev, D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
   IDirect3DDevice8_SetRenderState(d3d->dev, D3DRS_ALPHABLENDENABLE, true);
}

static void gfx_display_d3d8_blend_end(void *data)
{
   d3d8_video_t *d3d             = (d3d8_video_t*)data;

   if (!d3d)
      return;

   IDirect3DDevice8_SetRenderState(d3d->dev, D3DRS_ALPHABLENDENABLE, false);
}

static void gfx_display_d3d8_draw(gfx_display_ctx_draw_t *draw,
      void *data,
      unsigned video_dims)
{
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   unsigned i;
   math_matrix_4x4 world;
   LPDIRECT3DVERTEXBUFFER8 vbo;
   LPDIRECT3DDEVICE8 dev;
   unsigned start                = 0;
   unsigned count                = 0;
   d3d8_video_t *d3d             = (d3d8_video_t*)data;
   Vertex * pv                   = NULL;
   const float *vertex           = NULL;
   const float *tex_coord        = NULL;
   const float *color            = NULL;
   /* When the soft-scissor clipping path remaps UVs, it points
    * this at d3d->menu_display.scissor_uv and the per-vertex
    * read below uses it instead of draw->coords->tex_coord. */
   const float *clipped_uv       = NULL;

   if (!d3d || !draw)
      return;
   if (!draw->coords)
      return;

   /* Soft scissor.
    *
    * D3D8 has no SetScissorRect, so we approximate scissoring in
    * software inside the draw function itself.  Two strategies
    * depending on what the caller supplies:
    *
    *   - Default-vertex path (draw->coords->vertex == NULL, i.e.
    *     gfx_display_draw_quad): we have an axis-aligned screen
    *     rect from the origin in draw->pos and the size in draw->dims,
    *     plus a 4-element UV
    *     array (either the caller's tex_coord or the default
    *     [0..1] one).  We clip the rect against the scissor and
    *     remap the UVs proportionally so the visible portion of
    *     the texture still lands on the visible portion of the
    *     screen rect.  This is what Ozone's entry icons,
    *     selection borders and dividers use, and the fully
    *     correct path for the cases that overflow.
    *
    *   - Explicit-vertex path (draw->coords->vertex != NULL, i.e.
    *     gfx_display_draw_texture_slice with its 9 sub-quads):
    *     the geometry is already in normalised [0,1] screen
    *     space and clipping each of the 9 sub-quads with UV
    *     remap is too invasive.  Fall back to skip-only — only
    *     drop sub-quads whose bounding box lies entirely outside
    *     the scissor rect.
    *
    * Note that gfx_display_draw_quad converts the caller's
    * top-down Y into bottom-up before it packs the origin.  We
    * convert back to top-down here for the comparison and back
    * again on the way out, so callers don't notice. */
   if (d3d->menu_display.scissor_active)
   {
      int sx  = VIDEO_POS_X(d3d->menu_display.scissor_pos);
      int sy  = VIDEO_POS_Y(d3d->menu_display.scissor_pos);
      int sx2 = sx + (int)VIDEO_SCALE_W(d3d->menu_display.scissor_dims);
      int sy2 = sy + (int)VIDEO_SCALE_H(d3d->menu_display.scissor_dims);

      if (draw->coords->vertex)
      {
         /* Skip-only path for explicit-vertex draws.  Build a
          * bounding box from the vertex array (normalised
          * [0,1] screen space, Y bottom-up) and skip if it's
          * entirely outside the scissor. */
         float vmin_x = draw->coords->vertex[0];
         float vmin_y = draw->coords->vertex[1];
         float vmax_x = vmin_x;
         float vmax_y = vmin_y;
         int qx, qy, qx2, qy2;
         unsigned vi;
         for (vi = 1; vi < draw->coords->vertices; vi++)
         {
            float vx = draw->coords->vertex[vi * 2 + 0];
            float vy = draw->coords->vertex[vi * 2 + 1];
            if (vx < vmin_x) vmin_x = vx;
            if (vx > vmax_x) vmax_x = vx;
            if (vy < vmin_y) vmin_y = vy;
            if (vy > vmax_y) vmax_y = vy;
         }
         qx  = (int)(vmin_x * (float)video_width);
         qx2 = (int)(vmax_x * (float)video_width);
         qy2 = (int)((1.0f - vmin_y) * (float)video_height);
         qy  = (int)((1.0f - vmax_y) * (float)video_height);

         if (qx2 <= sx || qx >= sx2 || qy2 <= sy || qy >= sy2)
            return;
      }
      else
      {
         /* Geometry-clipping path for default-vertex draws.
          * Clip the screen rect against the scissor and remap
          * the UVs proportionally; we mutate draw->pos, draw->dims and
          * a local UV copy in place, then fall through to the
          * normal rendering code with the clipped values. */
         int qx_left  = VIDEO_POS_X(draw->pos);
         int qx_right = VIDEO_POS_X(draw->pos) + (int)VIDEO_SCALE_W(draw->dims);
         int qy_bot   = (int)video_height - VIDEO_POS_Y(draw->pos);             /* top-down */
         int qy_top   = qy_bot - (int)VIDEO_SCALE_H(draw->dims);              /* top-down */
         int new_left  = qx_left  > sx  ? qx_left  : sx;
         int new_right = qx_right < sx2 ? qx_right : sx2;
         int new_top   = qy_top   > sy  ? qy_top   : sy;
         int new_bot   = qy_bot   < sy2 ? qy_bot   : sy2;

         if (new_left >= new_right || new_top >= new_bot)
            return;

         /* Only mutate if the rect actually clips, to keep the
          * common (no overlap with scissor edges) path free of
          * UV remapping noise and to avoid the float roundtrip. */
         if (   new_left != qx_left || new_right != qx_right
             || new_top  != qy_top  || new_bot   != qy_bot)
         {
            const float *src_uv = draw->coords->tex_coord
               ? draw->coords->tex_coord
               : &d3d8_tex_coords[0];
            float w_orig = (float)VIDEO_SCALE_W(draw->dims);
            float h_orig = (float)VIDEO_SCALE_H(draw->dims);
            float fx_l   = (float)(new_left  - qx_left) / w_orig;
            float fx_r   = (float)(new_right - qx_left) / w_orig;
            float fy_t   = (float)(new_top   - qy_top)  / h_orig;
            float fy_b   = (float)(new_bot   - qy_top)  / h_orig;
            /* Source UVs in BL,BR,TL,TR order match d3d8_tex_coords:
             *   src_uv[0,1] = BL    src_uv[2,3] = BR
             *   src_uv[4,5] = TL    src_uv[6,7] = TR
             * The four corners share U-left/U-right and V-top/V-bot,
             * so derive those from BL/BR (U) and TL/BL (V). */
            float u_l_orig = src_uv[0];                           /* BL.u */
            float u_r_orig = src_uv[2];                           /* BR.u */
            float v_t_orig = src_uv[5];                           /* TL.v */
            float v_b_orig = src_uv[1];                           /* BL.v */
            float u_l_new  = u_l_orig + fx_l * (u_r_orig - u_l_orig);
            float u_r_new  = u_l_orig + fx_r * (u_r_orig - u_l_orig);
            /* V interpolates from v_t_orig (top, fy=0) to v_b_orig
             * (bot, fy=1), i.e. fy_t/fy_b are along the top->bot
             * axis.  The default tex coord array has TL.v=0 and
             * BL.v=1 so V grows downward, matching D3D convention. */
            float v_t_new  = v_t_orig + fy_t * (v_b_orig - v_t_orig);
            float v_b_new  = v_t_orig + fy_b * (v_b_orig - v_t_orig);

            /* Write clipped UVs into a local 4-corner array and
             * point the local tex_coord pointer at it.  Layout
             * matches d3d8_tex_coords: BL, BR, TL, TR. */
            d3d->menu_display.scissor_uv[0] = u_l_new;
            d3d->menu_display.scissor_uv[1] = v_b_new;
            d3d->menu_display.scissor_uv[2] = u_r_new;
            d3d->menu_display.scissor_uv[3] = v_b_new;
            d3d->menu_display.scissor_uv[4] = u_l_new;
            d3d->menu_display.scissor_uv[5] = v_t_new;
            d3d->menu_display.scissor_uv[6] = u_r_new;
            d3d->menu_display.scissor_uv[7] = v_t_new;
            clipped_uv = d3d->menu_display.scissor_uv;

            /* Now mutate the screen rect to the clipped one.
             * Convert new_bot back to bottom-up Y for the origin. */
            draw->pos    = VIDEO_POS_PACK(new_left,
                  (int)video_height - new_bot);
            draw->dims   = VIDEO_SCALE_PACK((unsigned)(new_right - new_left), (unsigned)(new_bot - new_top));
         }
      }
   }

   /* Triangle strips. A mesh is the ribbon's, which is nothing without
    * its shader. */
   if (     draw->coords->vertices < 3
         || (draw->effect
            && (((const gfx_display_effect_desc_t*)draw->effect)->flags
               & GFX_EFFECT_MESH)))
      return;
   vbo                           = (LPDIRECT3DVERTEXBUFFER8)d3d->menu_display.buffer;
   dev                           = d3d->dev;
   if (!(pv = d3d8_menu_vertices_lock(vbo, d3d->menu_display.size,
               &d3d->menu_display.offset, draw->coords->vertices, &start)))
      return;

   vertex       = draw->coords->vertex;
   tex_coord    = clipped_uv ? clipped_uv : draw->coords->tex_coord;
   color        = draw->coords->color;

   if (!vertex)
      vertex    = &d3d8_vertexes[0];
   if (!tex_coord)
      tex_coord = &d3d8_tex_coords[0];
   if (!color)
   {
      /* Default to opaque white when caller provides no color
       * array — matches the behaviour of the d3d9/d3d10/d3d11
       * gfx_display drivers and avoids dereferencing NULL on
       * pipeline-driven draws over the effect coordinates. */
      static const float default_color[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
      color     = &default_color[0];
   }

   for (i = 0; i < draw->coords->vertices; i++)
   {
      int colors[4];
      const float *cp = color;

      colors[0]   = *cp++ * 0xFF;
      colors[1]   = *cp++ * 0xFF;
      colors[2]   = *cp++ * 0xFF;
      colors[3]   = *cp++ * 0xFF;

      /* Advance the color pointer only when the caller actually
       * provided a per-vertex color array; if we fell back to the
       * static default above, reuse that single RGBA for every
       * vertex. */
      if (draw->coords->color)
         color = cp;

      pv[i].x     = *vertex++;
      pv[i].y     = *vertex++;
      pv[i].z     = 0.5f;
      pv[i].u     = *tex_coord++;
      pv[i].v     = *tex_coord++;

      pv[i].color =
         D3DCOLOR_ARGB(
               colors[3], /* A */
               colors[0], /* R */
               colors[1], /* G */
               colors[2]  /* B */
               );
   }
   IDirect3DVertexBuffer8_Unlock(vbo);

   if (!draw->matrix_data)
      draw->matrix_data = gfx_display_d3d8_get_default_mvp(data);

   /* Fold the unit quad, viewport and orthographic transforms into
    * the world matrix in the order SetTransform consumes it. */
   {
      const float *m = (const float*)draw->matrix_data;
      float sx = (VIDEO_SCALE_W(draw->dims) / 2.0) / video_width;
      float sy = (VIDEO_SCALE_H(draw->dims) / 2.0) / video_height;
      float tx = (VIDEO_POS_X(draw->pos) + VIDEO_SCALE_W(draw->dims) / 2.0) / video_width;
      float ty = (VIDEO_POS_Y(draw->pos) + VIDEO_SCALE_H(draw->dims) / 2.0) / video_height;
      for (i = 0; i < 4; i++)
      {
         float *col = world.data + 4 * i;
         float x, y, w;
         if (i == 2)
         {
            col[0] = col[1] = col[2] = col[3] = 0.0f;
            continue;
         }
         if (i == 3)
         {
            x = -m[0] - m[4] + m[12];
            y = -m[1] - m[5] + m[13];
            w = -m[3] - m[7] + m[15];
         }
         else
         {
            x = 2.0f * m[4 * i];
            y = 2.0f * m[4 * i + 1];
            w = 2.0f * m[4 * i + 3];
         }
         col[0] = 2.0f * (sx * x + tx * w) - w;
         col[1] = 2.0f * (sy * y + ty * w) - w;
         col[2] = 0.0f;
         col[3] = w;
      }
   }
   d3d8_set_world(dev, (const D3DMATRIX*)&world);

   if (draw->texture)
   {
      IDirect3DDevice8_SetTexture(dev, 0,
            (IDirect3DBaseTexture8*)draw->texture);
      IDirect3DDevice8_SetTextureStageState(dev, 0,
            (D3DTEXTURESTAGESTATETYPE)D3DTSS_ADDRESSU, D3DTADDRESS_CLAMP);
      IDirect3DDevice8_SetTextureStageState(dev, 0,
            (D3DTEXTURESTAGESTATETYPE)D3DTSS_ADDRESSV, D3DTADDRESS_CLAMP);
      IDirect3DDevice8_SetTextureStageState(dev, 0,
            (D3DTEXTURESTAGESTATETYPE)D3DTSS_MINFILTER, D3DTEXF_LINEAR);
      IDirect3DDevice8_SetTextureStageState(dev, 0,
            (D3DTEXTURESTAGESTATETYPE)D3DTSS_MAGFILTER, D3DTEXF_LINEAR);
   }
   else
   {
      /* Untextured draw — clear any stale texture binding (the
       * font atlas left bound after font_driver_render_msg, the
       * libretro frame texture from d3d8_render, etc.) so the
       * default texture-stage MODULATE doesn't multiply the
       * per-vertex DIFFUSE colour against an unrelated sample.
       * Without this, divider lines and selection highlights in
       * Ozone/XMB/MaterialUI would pick up whatever texture was
       * last bound and render as garbage or invisibly. */
      IDirect3DDevice8_SetTexture(dev, 0, NULL);
   }

   /* Force the alpha pipeline to MODULATE(TEXTURE, DIFFUSE).
    *
    * The fixed-function default for stage 0 is
    *   COLOROP = MODULATE,   COLORARG1 = TEXTURE, COLORARG2 = CURRENT
    *   ALPHAOP = SELECTARG1, ALPHAARG1 = TEXTURE
    * which means the colour channel correctly multiplies the
    * texture sample by the per-vertex DIFFUSE colour, but the
    * alpha channel ignores DIFFUSE entirely and just selects the
    * texture's alpha.  For an opaque texture (the common case —
    * icon atlases, the Ozone cursor texture)
    * that means a draw whose only opacity comes from per-vertex
    * alpha (e.g. a fading-out "old" cursor at alpha=0, or a
    * semi-transparent footer fill) renders fully opaque instead
    * of fading.
    *
    * Switching ALPHAOP to MODULATE makes the alpha output equal
    * texture.alpha * diffuse.alpha, which is what every menu
    * caller expects (and what the d3d9/d3d10/d3d11 stock shaders
    * compute explicitly).  COLOROP stays at its default. */
   IDirect3DDevice8_SetTextureStageState(dev, 0,
         (D3DTEXTURESTAGESTATETYPE)D3DTSS_ALPHAOP,   D3DTOP_MODULATE);
   IDirect3DDevice8_SetTextureStageState(dev, 0,
         (D3DTEXTURESTAGESTATETYPE)D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
   IDirect3DDevice8_SetTextureStageState(dev, 0,
         (D3DTEXTURESTAGESTATETYPE)D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);

   /* D3D8 is told primitives, not vertices */
   count = draw->coords->vertices - 2;

   IDirect3DDevice8_BeginScene(dev);
   IDirect3DDevice8_DrawPrimitive(dev, D3DPT_TRIANGLESTRIP, start, count);
   IDirect3DDevice8_EndScene(dev);
}

/* Set up render state for one of the menu pipeline draws (XMB
 * ribbon backgrounds, snow/bokeh particle effects, etc.).
 *
 * D3D8 has no programmable shader path here — the actual menu
 * shaders the other backends compile (ribbon_sm3, simple_snow_sm3,
 * snowflake_sm3, bokeh_sm3) need at minimum pixel shader 2.0 to
 * fit; PS 1.x cannot represent the per-fragment noise math. So
 * for d3d8 we deliberately skip programmable shading entirely and
 * only do the work that *can* be done in fixed function:
 *
 *   - Hand the effect mesh's coordinates to the caller via
 *     draw->coords so the subsequent gfx_display_d3d8_draw call
 *     has geometry to render.
 *   - Set the per-pipeline blend mode so the geometry composites
 *     against the background the way XMB expects (ribbon uses
 *     multiplicative DESTCOLOR+ONE, particle effects use the
 *     usual SRCALPHA / INVSRCALPHA premultiplied path).
 *
 * The result is that the ribbon and particle layers render as
 * static geometry rather than the animated shader effect — the
 * menu still composes correctly, just without the eye-candy.
 */
static void gfx_display_d3d8_draw_pipeline(
      gfx_display_ctx_draw_t *draw,
      gfx_display_t *p_disp,
      void *data, unsigned video_dims)
{
   struct video_coords *ca;
   d3d8_video_t *d3d = (d3d8_video_t*)data;

   if (!d3d || !draw || !p_disp)
      return;

   ca                = gfx_display_effect_coords(p_disp);

   if (!ca)

      return;

   /* Position the geometry at the origin and clear any inherited
    * MVP — gfx_display_d3d8_draw will fall back to identity. */
   draw->pos         = VIDEO_POS_PACK(0, 0);
   draw->matrix_data = NULL;

   if (ca)
      draw->coords   = ca;

   if (!draw->effect)
      return;

   switch ((((const gfx_display_effect_desc_t*)draw->effect)->flags
            & GFX_EFFECT_MESH) ? 1 : 0)
   {
      case 1:
         /* XMB ribbon: multiplicative blend so the ribbon mesh
          * darkens / tints whatever is behind it. Matches the
          * blend setup d3d10/d3d11 use for the ribbon pass. */
         IDirect3DDevice8_SetRenderState(d3d->dev,
               D3DRS_SRCBLEND,         D3DBLEND_DESTCOLOR);
         IDirect3DDevice8_SetRenderState(d3d->dev,
               D3DRS_DESTBLEND,        D3DBLEND_ONE);
         IDirect3DDevice8_SetRenderState(d3d->dev,
               D3DRS_ALPHABLENDENABLE, TRUE);
         break;

      default:
         /* Snow / bokeh / snowflake: standard alpha blend. The
          * the effect geometry alone won't produce a particle effect
          * without the pixel shader, but at least the blend mode
          * is consistent so any text/icons drawn afterwards don't
          * inherit a stale state. */
         IDirect3DDevice8_SetRenderState(d3d->dev,
               D3DRS_SRCBLEND,         D3D8_BLEND_SRC(d3d));
         IDirect3DDevice8_SetRenderState(d3d->dev,
               D3DRS_DESTBLEND,        D3DBLEND_INVSRCALPHA);
         IDirect3DDevice8_SetRenderState(d3d->dev,
               D3DRS_ALPHABLENDENABLE, TRUE);
         break;
   }
}

/* Without shaders an effect is its geometry and its blend, which its
 * description carries: the description is the program */
static void *gfx_display_d3d8_effect_install(void *data,
      const gfx_display_effect_desc_t *desc)
{
   (void)data;
   return (void*)desc;
}

/* Soft scissor for D3D8.
 *
 * D3D8 has no SetScissorRect (added in D3D9) and no
 * D3DRS_SCISSORTESTENABLE.  Two workarounds are possible:
 *
 *   1. Shrink the viewport to the requested rect.  This does not
 *      clip — it transforms full-screen geometry into the smaller
 *      rect — so it produces visibly squashed text/icons when
 *      callers (e.g. Ozone's sidebar pass) draw at full-screen
 *      coordinates expecting clipping.
 *
 *   2. Software clipping in gfx_display_d3d8_draw — skip any draw
 *      whose screen-space bounding box lies entirely outside the
 *      requested rect.  This is partial — partially-overlapping
 *      draws still render in full — but it stops fully-outside
 *      draws (the entry-list overflow that spills onto Ozone's
 *      footer) which is the visible artifact users actually
 *      notice.  True geometry clipping (per-vertex remap with UV
 *      adjustment) would be invasive to do for every quad and is
 *      not worth the complexity for a fallback-quality backend.
 *
 * scissor_begin stores the rect; scissor_end clears it; the draw
 * function consults the rect when active. */
static void gfx_display_d3d8_scissor_begin(void *data, unsigned video_dims,
      int x, int y, unsigned dims)
{
   d3d8_video_t *d3d = (d3d8_video_t*)data;

   if (!d3d)
      return;

   d3d->menu_display.scissor_pos    = VIDEO_POS_PACK(x, y);
   d3d->menu_display.scissor_dims   = dims;
   d3d->menu_display.scissor_active = true;
}

static void gfx_display_d3d8_scissor_end(void *data, unsigned video_dims)
{
   d3d8_video_t *d3d = (d3d8_video_t*)data;

   if (!d3d)
      return;

   d3d->menu_display.scissor_active = false;
}

/*
 * FONT DRIVER
 *
 * Fixed-function font renderer for D3D8.  Mirrors the structure of
 * d3d9_font in d3d9hlsl.c but uses the D3D8 texture-stage-state
 * APIs (D3D8 has no programmable shaders or sampler-state objects)
 * and an FVF instead of a vertex declaration.  The atlas is an A8
 * buffer that we expand to A8R8G8B8 with white RGB; the per-glyph
 * tint comes from the per-vertex DIFFUSE colour, modulated by the
 * texture sample in the default fixed-function combiner.
 */

typedef struct
{
   LPDIRECT3DTEXTURE8            texture;
   const font_renderer_driver_t *font_driver;
   void                         *font_data;
   struct font_atlas             *atlas;
   unsigned                      tex_dims;
   /* Scratch buffer to avoid per-line malloc/free in font rendering. */
   Vertex                       *scratch_verts;
   unsigned                      scratch_capacity; /* in Vertex count */
} d3d8_font_t;

/* Convert and lock only the given atlas rectangle; 'full' forces the
 * whole surface (required right after the texture is recreated, when
 * it has no previous contents). Managed pool textures track locked
 * sub-rects natively, so only that region is transferred. */
static void d3d8_font_upload_atlas(d3d8_font_t *font,
      unsigned xy0, unsigned xy1, bool full)
{
   D3DLOCKED_RECT lr;
   RECT rect;
   unsigned i, j;
   unsigned x0 = VIDEO_SCALE_W(xy0);
   unsigned y0 = VIDEO_SCALE_H(xy0);
   unsigned x1 = VIDEO_SCALE_W(xy1);
   unsigned y1 = VIDEO_SCALE_H(xy1);

   if (!font->texture)
      return;

   if (     full
         || x1 <= x0 || y1 <= y0
         || x1 > (unsigned)font->atlas->width
         || y1 > (unsigned)font->atlas->height)
   {
      x0 = 0;
      y0 = 0;
      x1 = font->atlas->width;
      y1 = font->atlas->height;
   }
   rect.left   = (LONG)x0;
   rect.top    = (LONG)y0;
   rect.right  = (LONG)x1;
   rect.bottom = (LONG)y1;

   if (FAILED(IDirect3DTexture8_LockRect(font->texture, 0, &lr, &rect, 0)))
      return;

   /* lr.pBits addresses the top-left of the locked rect */
   for (j = 0; j < y1 - y0; j++)
   {
      uint32_t      *dst = (uint32_t*)((uint8_t*)lr.pBits + j * lr.Pitch);
      const uint8_t *src = font->atlas->buffer
            + (size_t)(y0 + j) * font->atlas->width + x0;
      for (i = 0; i < x1 - x0; i++)
         dst[i] = D3DCOLOR_ARGB(src[i], 0xFF, 0xFF, 0xFF);
   }

   IDirect3DTexture8_UnlockRect(font->texture, 0);
}

static void *d3d8_font_init(void *data,
      const char *font_path, float font_size,
      bool is_threaded)
{
   d3d8_video_t *d3d = (d3d8_video_t*)data;
   d3d8_font_t  *font = (d3d8_font_t*)calloc(1, sizeof(*font));

   if (!font)
      return NULL;

   if (!font_renderer_create_default(
            &font->font_driver, &font->font_data,
            font_path, font_size, FONT_ATLAS_FORMAT_A8))
   {
      free(font);
      return NULL;
   }

   font->atlas      = font->font_driver->get_atlas(font->font_data);
   /* The atlas may grow, up to the largest texture the device takes;
    * the draw remakes the texture when the atlas's size has changed */
   {
      D3DCAPS8 caps;
      if (     SUCCEEDED(IDirect3DDevice8_GetDeviceCaps(d3d->dev, &caps))
            && caps.MaxTextureWidth  > 0
            && caps.MaxTextureHeight > 0)
         font->atlas->max_dims = VIDEO_SCALE_PACK(
               caps.MaxTextureWidth, caps.MaxTextureHeight);
   }
   font->tex_dims   = VIDEO_SCALE_PACK(font->atlas->width,
         font->atlas->height);

   /* D3D8 doesn't universally support D3DFMT_A8 as a texture format,
    * so expand the A8 atlas into A8R8G8B8 (white RGB, alpha = atlas
    * sample).  The colour modulation against the per-vertex diffuse
    * is done by the default fixed-function texture stage state. */
   font->texture = (LPDIRECT3DTEXTURE8)d3d8_texture_new(d3d->dev,
         VIDEO_SCALE_W(font->tex_dims),
         VIDEO_SCALE_H(font->tex_dims), 1,
         0, D3D8_ARGB8888_FORMAT,
         D3DPOOL_MANAGED, 0, 0, 0, NULL, NULL, false);

   if (font->texture)
      d3d8_font_upload_atlas(font, 0, 0, true);

   font->atlas->dirty = false;
   return font;
}

static void d3d8_font_free(void *data, bool is_threaded)
{
   d3d8_font_t *font = (d3d8_font_t*)data;

   if (!font)
      return;

   if (font->font_driver && font->font_data)
      font->font_driver->free(font->font_data);

   if (font->texture)
      IDirect3DTexture8_Release(font->texture);

   free(font->scratch_verts);
   free(font);
}

static int d3d8_font_get_message_width(void *data, const char *msg,
      size_t msg_len, float scale)
{
   d3d8_font_t *font = (d3d8_font_t*)data;
   if (!font)
      return 0;
   return font_renderer_get_message_width(font->font_driver,
         font->font_data, msg, msg_len, scale);
}

/* Emit a single glyph quad (6 vertices, two triangles) into pv.
 * Returns the number of vertices written (always 6). */
static INLINE unsigned d3d8_font_emit_quad(
      Vertex *pv,
      float x, float y, float w, float h,
      float tex_u, float tex_v, float tex_w, float tex_h,
      D3DCOLOR color)
{
   pv[0].x     = x;
   pv[0].y     = y;
   pv[0].z     = 0.5f;
   pv[0].u     = tex_u;
   pv[0].v     = tex_v;
   pv[0].color = color;

   pv[1].x     = x + w;
   pv[1].y     = y;
   pv[1].z     = 0.5f;
   pv[1].u     = tex_u + tex_w;
   pv[1].v     = tex_v;
   pv[1].color = color;

   pv[2].x     = x;
   pv[2].y     = y + h;
   pv[2].z     = 0.5f;
   pv[2].u     = tex_u;
   pv[2].v     = tex_v + tex_h;
   pv[2].color = color;

   pv[3].x     = x + w;
   pv[3].y     = y;
   pv[3].z     = 0.5f;
   pv[3].u     = tex_u + tex_w;
   pv[3].v     = tex_v;
   pv[3].color = color;

   pv[4].x     = x + w;
   pv[4].y     = y + h;
   pv[4].z     = 0.5f;
   pv[4].u     = tex_u + tex_w;
   pv[4].v     = tex_v + tex_h;
   pv[4].color = color;

   pv[5].x     = x;
   pv[5].y     = y + h;
   pv[5].z     = 0.5f;
   pv[5].u     = tex_u;
   pv[5].v     = tex_v + tex_h;
   pv[5].color = color;

   return 6;
}

static INLINE Vertex *d3d8_font_get_scratch(
      d3d8_font_t *font, unsigned needed)
{
   if (needed > font->scratch_capacity)
   {
      unsigned new_cap = needed > 1536 ? needed : 1536; /* 256 glyphs * 6 verts */
      Vertex *tmp      = (Vertex*)realloc(font->scratch_verts,
            new_cap * sizeof(Vertex));
      if (!tmp)
         return NULL;
      font->scratch_verts    = tmp;
      font->scratch_capacity = new_cap;
   }
   memset(font->scratch_verts, 0, needed * sizeof(Vertex));
   return font->scratch_verts;
}

/* Render a single line of glyphs from `m` of length `msg_len` at
 * (line_x, line_y) in [0..1] coords, with the supplied colour.
 * Used for both the drop-shadow pass and the main text pass. */
/* Draws @vert_count glyph vertices from @verts with the atlas bound and
 * the coverage modulated by the per-vertex colour. */
static void d3d8_font_draw_verts(d3d8_video_t *d3d, d3d8_font_t *font,
      Vertex *verts, unsigned vert_count)
{
   IDirect3DDevice8_SetTexture(d3d->dev, 0,
         (IDirect3DBaseTexture8*)font->texture);
   IDirect3DDevice8_SetTextureStageState(d3d->dev, 0,
         (D3DTEXTURESTAGESTATETYPE)D3DTSS_ADDRESSU, D3DTADDRESS_CLAMP);
   IDirect3DDevice8_SetTextureStageState(d3d->dev, 0,
         (D3DTEXTURESTAGESTATETYPE)D3DTSS_ADDRESSV, D3DTADDRESS_CLAMP);
   IDirect3DDevice8_SetTextureStageState(d3d->dev, 0,
         (D3DTEXTURESTAGESTATETYPE)D3DTSS_MINFILTER, D3DTEXF_LINEAR);
   IDirect3DDevice8_SetTextureStageState(d3d->dev, 0,
         (D3DTEXTURESTAGESTATETYPE)D3DTSS_MAGFILTER, D3DTEXF_LINEAR);

   /* MODULATE the atlas alpha with the per-vertex DIFFUSE alpha
    * so callers can fade glyphs in/out via the colour parameter
    * (drop-shadow alpha, animation fades, etc).  Without this the
    * default ALPHAOP=SELECTARG1+TEXTURE makes glyph alpha equal
    * the atlas coverage only, ignoring the requested fade. */
   IDirect3DDevice8_SetTextureStageState(d3d->dev, 0,
         (D3DTEXTURESTAGESTATETYPE)D3DTSS_ALPHAOP,   D3DTOP_MODULATE);
   IDirect3DDevice8_SetTextureStageState(d3d->dev, 0,
         (D3DTEXTURESTAGESTATETYPE)D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
   IDirect3DDevice8_SetTextureStageState(d3d->dev, 0,
         (D3DTEXTURESTAGESTATETYPE)D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);

   IDirect3DDevice8_BeginScene(d3d->dev);
   IDirect3DDevice8_DrawPrimitiveUP(d3d->dev,
         D3DPT_TRIANGLELIST,
         vert_count / 3,
         verts,
         sizeof(Vertex));
   IDirect3DDevice8_EndScene(d3d->dev);
}

static void d3d8_font_render_msg(
      void *userdata, void *data,
      const char *msg, size_t msg_len,
      const struct font_params *params)
{
   font_params_resolved_t rp;
   float x, y, scale, drop_mod, drop_alpha;
   enum text_alignment text_align;
   int drop_x, drop_y;
   unsigned r, g, b, alpha;
   D3DCOLOR color, color_dark = 0;
   struct font_line_metrics *line_metrics = NULL;
   float line_height;
   d3d8_font_t  *font  = (d3d8_font_t*)data;
   d3d8_video_t *d3d   = (d3d8_video_t*)userdata;
   float         width  = 0.0f;
   unsigned      height = 0;
   /* Top-down ortho mapping x[0..1]→[-1..1], y[0..1]→[1..-1] so
    * (0,0) is the top-left corner.  D3D uses row-vector convention
    * (v_clip = v · M) and stores D3DMATRIX in row-major order, so
    * we write the matrix below in its natural row layout and pass
    * it directly to SetTransform. */
   static const D3DMATRIX topdown_ortho_d3d = {
      {{
          2.0f,  0.0f, 0.0f, 0.0f,  /* row 0 */
          0.0f, -2.0f, 0.0f, 0.0f,  /* row 1 */
          0.0f,  0.0f, 1.0f, 0.0f,  /* row 2 */
         -1.0f,  1.0f, 0.0f, 1.0f   /* row 3 */
      }}
   };

   if (!font || !msg || !*msg)
      return;
   if (!d3d)
      return;

   width  = VIDEO_SCALE_W(d3d->vp.full_dims);
   height = VIDEO_SCALE_H(d3d->vp.full_dims);
   if (!width || !height)
      return;

   font_driver_resolve_params(params, &rp);
   width      = width / rp.x_scale;
   x          = rp.x;
   y          = rp.y;
   scale      = rp.scale;
   text_align = rp.text_align;
   drop_x     = rp.drop_x;
   drop_y     = rp.drop_y;
   drop_mod   = rp.drop_mod;
   drop_alpha = rp.drop_alpha;
   r          = rp.rgba[0];
   g          = rp.rgba[1];
   b          = rp.rgba[2];
   alpha           = rp.rgba[3];
   color      = D3DCOLOR_ARGB(alpha, r, g, b);


   font->font_driver->get_line_metrics(font->font_data, &line_metrics);
   line_height = line_metrics->height * scale / height;

   /* Standard premultiplied-alpha blend for glyph compositing. */
   IDirect3DDevice8_SetRenderState(d3d->dev,
         D3DRS_SRCBLEND,         D3D8_BLEND_SRC(d3d));
   IDirect3DDevice8_SetRenderState(d3d->dev,
         D3DRS_DESTBLEND,        D3DBLEND_INVSRCALPHA);
   IDirect3DDevice8_SetRenderState(d3d->dev,
         D3DRS_ALPHABLENDENABLE, TRUE);

   /* FVF is shared with the rest of the menu draw path. Set it
    * defensively in case a previous stage left a different format
    * bound (e.g. the renderchain's vertex format). */
   IDirect3DDevice8_SetVertexShader(d3d->dev,
         D3DFVF_XYZ | D3DFVF_TEX1 | D3DFVF_DIFFUSE);

   /* Apply top-down ortho. SetTransform consumes a row-major
    * D3DMATRIX directly. PROJ and VIEW are forced to identity so
    * the WORLD transform alone produces clip space. */
   d3d8_set_world(d3d->dev, &topdown_ortho_d3d);

   /* Refresh the atlas if the glyph cache has grown or new glyphs
    * have been emitted since the last frame. */
   /* Asked for before anything is laid out: it may have grown, which
    * marks it dirty, and the texture is remade below at its new size
    * before any texture coordinate is taken from it */
   if (font->font_driver && font->font_data)
      font->atlas = font->font_driver->get_atlas(font->font_data);

   if (font->atlas->dirty)
   {
      bool respecified = false;

      if (font->tex_dims != VIDEO_SCALE_PACK(font->atlas->width,
               font->atlas->height))
      {
         if (font->texture)
            IDirect3DTexture8_Release(font->texture);

         respecified      = true;
         font->tex_dims   = VIDEO_SCALE_PACK(font->atlas->width,
               font->atlas->height);
         font->texture    = (LPDIRECT3DTEXTURE8)d3d8_texture_new(d3d->dev,
               VIDEO_SCALE_W(font->tex_dims),
               VIDEO_SCALE_H(font->tex_dims), 1,
               0, D3D8_ARGB8888_FORMAT,
               D3DPOOL_MANAGED, 0, 0, 0, NULL, NULL, false);
      }

      if (respecified)
         d3d8_font_upload_atlas(font, 0, 0, true);
      else
      {
         unsigned r, xy0, xy1;
         for (r = 0; r < font_atlas_dirty_rects(font->atlas); r++)
         {
            font_atlas_dirty_rect(font->atlas, r, &xy0, &xy1);
            d3d8_font_upload_atlas(font, xy0, xy1, false);
         }
      }
      font->atlas->dirty = false;
   }

   {
      bool has_drop                    = drop_x || drop_y;
      bool line_ok                     = false;
      bool cull_s                      = false;
      bool cull_f                      = false;
      Vertex *verts_s                  = NULL;
      Vertex *verts_f                  = NULL;
      unsigned vs                      = 0;
      unsigned vf                      = 0;
      int lx_s                         = 0;
      int ly_s                         = 0;
      int lx_f                         = 0;
      int ly_f                         = 0;
      float inv_viewport_w             = 1.0f / (float)width;
      float inv_viewport_h             = 1.0f / (float)height;
      float inv_tex_w                  = 0.0f;
      float inv_tex_h                  = 0.0f;
      const struct font_glyph* (*get_glyph)(void*, uint32_t)
                                       = font->font_driver->get_glyph;
      void *font_data                  = font->font_data;
      const struct font_glyph *glyph_q = NULL;

      if (has_drop)
      {
         unsigned r_dark     = r * drop_mod;
         unsigned g_dark     = g * drop_mod;
         unsigned b_dark     = b * drop_mod;
         unsigned alpha_dark = alpha * drop_alpha;
         color_dark          = D3DCOLOR_ARGB(alpha_dark, r_dark, g_dark, b_dark);
      }

      /* One pass per line: each glyph is looked up once and written
       * to the line's shadow run and its foreground run, drawn in
       * that order, the shadow behind. A run whose baseline falls
       * outside the scissor is left out: the font path does not go
       * through gfx_display_d3d8_draw, so it applies the same
       * skip-only check - a baseline at or below the scissor's bottom
       * edge, or above its top, puts the whole line out (in Ozone, the
       * entry just scrolled past the footer or the header). */
      glyph_q = get_glyph(font_data, '?');
#define D3D8_FONT_QUAD(dst, px, py, glyph, col) \
      d3d8_font_emit_quad(dst, \
            ((px) + (glyph)->draw_offset_x * scale) * inv_viewport_w, \
            ((py) + (glyph)->draw_offset_y * scale) * inv_viewport_h, \
            VIDEO_SCALE_W((glyph)->dims) * scale * inv_viewport_w, \
            VIDEO_SCALE_H((glyph)->dims) * scale * inv_viewport_h, \
            VIDEO_SCALE_W((glyph)->atlas_pos) * inv_tex_w, \
            VIDEO_SCALE_H((glyph)->atlas_pos) * inv_tex_h, \
            VIDEO_SCALE_W((glyph)->dims) * inv_tex_w, \
            VIDEO_SCALE_H((glyph)->dims) * inv_tex_h, \
            col)
#define D3D8_FONT_CULLED(ly) \
      (d3d->menu_display.scissor_active \
       && (   (ly) >= (int)VIDEO_POS_Y(d3d->menu_display.scissor_pos) \
            + (int)VIDEO_SCALE_H(d3d->menu_display.scissor_dims) \
           || (ly) < (int)VIDEO_POS_Y(d3d->menu_display.scissor_pos)))
#define FONT_LAYOUT_ALIGNED (text_align == TEXT_ALIGN_RIGHT \
            || text_align == TEXT_ALIGN_CENTER)
      /* An empty line, or one with every run out of the scissor, is
       * not even looked up */
#define FONT_LAYOUT_SKIP(line, bytes) \
      (   (bytes) == 0 \
       || (   D3D8_FONT_CULLED((int)roundf((1.0f - (y \
                     - (float)(line) * line_height)) * height)) \
           && (!has_drop || D3D8_FONT_CULLED((int)roundf((1.0f - ((y \
                     - (float)(line) * line_height) + scale * drop_y \
                     / (float)height)) * height)))))
#define FONT_LAYOUT_LINE(line, line_width, count, bytes) \
      do \
      { \
         float line_y = y - (float)(line) * line_height; \
         float fx     = x; \
         (void)(count); \
         vs = vf = 0; \
         line_ok = ((bytes) > 0 \
               && (verts_s = d3d8_font_get_scratch(font, (bytes) * 12))); \
         if (!line_ok) \
            break; \
         verts_f   = verts_s + (bytes) * 6; \
         inv_tex_w = 1.0f / (float)VIDEO_SCALE_W(font->tex_dims); \
         inv_tex_h = 1.0f / (float)VIDEO_SCALE_H(font->tex_dims); \
         if (text_align == TEXT_ALIGN_RIGHT) \
            fx -= (float)((line_width) * scale) / (float)width; \
         else if (text_align == TEXT_ALIGN_CENTER) \
            fx -= (float)((line_width) * scale) / (float)width / 2.0f; \
         lx_f   = roundf(fx * width); \
         ly_f   = roundf((1.0f - line_y) * height); \
         cull_f = D3D8_FONT_CULLED(ly_f); \
         if (has_drop) \
         { \
            float sx = x + scale * drop_x / (float)width; \
            if (text_align == TEXT_ALIGN_RIGHT) \
               sx -= (float)((line_width) * scale) / (float)width; \
            else if (text_align == TEXT_ALIGN_CENTER) \
               sx -= (float)((line_width) * scale) / (float)width / 2.0f; \
            lx_s   = roundf(sx * width); \
            ly_s   = roundf((1.0f - (line_y + scale * drop_y \
                        / (float)height)) * height); \
            cull_s = D3D8_FONT_CULLED(ly_s); \
         } \
      } while (0)
#define FONT_LAYOUT_GLYPH(glyph, pen_x, pen_y) \
      do \
      { \
         /* This driver keeps its own truncating pens */ \
         (void)(pen_x); \
         (void)(pen_y); \
         if (!line_ok) \
            break; \
         if (has_drop && !cull_s) \
         { \
            vs   += D3D8_FONT_QUAD(&verts_s[vs], lx_s, ly_s, glyph, \
                  color_dark); \
            lx_s += (glyph)->advance_x * scale; \
            ly_s += (glyph)->advance_y * scale; \
         } \
         if (!cull_f) \
         { \
            vf   += D3D8_FONT_QUAD(&verts_f[vf], lx_f, ly_f, glyph, color); \
            lx_f += (glyph)->advance_x * scale; \
            ly_f += (glyph)->advance_y * scale; \
         } \
      } while (0)
#define FONT_LAYOUT_LINE_END() \
      do \
      { \
         if (vs) \
            d3d8_font_draw_verts(d3d, font, verts_s, vs); \
         if (vf) \
            d3d8_font_draw_verts(d3d, font, verts_f, vf); \
      } while (0)
#include "../font_layout.h"
#undef D3D8_FONT_QUAD
#undef D3D8_FONT_CULLED
   }

   /* Restore the menu vertex stream so subsequent gfx_display_d3d8_draw
    * calls see the correct buffer.  d3d9hlsl does this between every
    * DrawPrimitiveUP; on d3d8 we only need it once at the end since
    * the sole stream switch is to the UP path. */
   IDirect3DDevice8_SetStreamSource(d3d->dev, 0,
         (LPDIRECT3DVERTEXBUFFER8)d3d->menu_display.buffer,
         sizeof(Vertex));
}

static const struct font_glyph *d3d8_font_get_glyph(
      void *data, uint32_t code)
{
   d3d8_font_t *font = (d3d8_font_t*)data;
   if (font && font->font_driver)
      return font->font_driver->get_glyph(
            (void*)font->font_data, code);
   return NULL;
}

static bool d3d8_font_get_line_metrics(
      void *data, struct font_line_metrics **metrics)
{
   d3d8_font_t *font = (d3d8_font_t*)data;
   if (font && font->font_driver && font->font_data)
   {
      font->font_driver->get_line_metrics(font->font_data, metrics);
      return true;
   }
   return false;
}

/*
 * VIDEO DRIVER
 */

static void d3d8_viewport_info(void *data, struct video_viewport *vp)
{
   d3d8_video_t *d3d   = (d3d8_video_t*)data;

   if (!d3d || !vp)
      return;

   vp->pos          = VIDEO_POS_PACK(d3d->out_vp.X, d3d->out_vp.Y);
   vp->dims         = VIDEO_SCALE_PACK(d3d->out_vp.Width, d3d->out_vp.Height);

   vp->full_dims    = d3d->vp.full_dims;
}

static void d3d8_overlay_render(d3d8_video_t *d3d,
      unsigned width, unsigned height,
      overlay_t *overlay, bool force_linear)
{
   D3DVIEWPORT8 vp_full;
   struct video_viewport vp;
   unsigned i;
   Vertex vert[4];
   D3DTEXTUREFILTERTYPE filter_type        = D3DTEXF_LINEAR;

   if (!d3d || !overlay || !overlay->tex)
      return;

   if (!overlay->vert_buf)
   {
      overlay->vert_buf = d3d8_vertex_buffer_new(
      d3d->dev, sizeof(vert), D3DUSAGE_WRITEONLY,
      D3DFVF_XYZ | D3DFVF_TEX1 | D3DFVF_DIFFUSE,
      D3DPOOL_MANAGED);

	  if (!overlay->vert_buf)
		  return;
      overlay->vert_sent_ok = false;
   }

   for (i = 0; i < 4; i++)
   {
      vert[i].z    = 0.5f;
      vert[i].color   = (((uint32_t)VIDEO_ALPHA_BYTE(overlay->alpha_mod)) << 24) | 0xFFFFFF;
   }

   d3d8_viewport_info(d3d, &vp);

   vert[0].x      = overlay->vert_coords[0];
   vert[1].x      = overlay->vert_coords[0] + overlay->vert_coords[2];
   vert[2].x      = overlay->vert_coords[0];
   vert[3].x      = overlay->vert_coords[0] + overlay->vert_coords[2];
   vert[0].y      = overlay->vert_coords[1];
   vert[1].y      = overlay->vert_coords[1];
   vert[2].y      = overlay->vert_coords[1] + overlay->vert_coords[3];
   vert[3].y      = overlay->vert_coords[1] + overlay->vert_coords[3];

   vert[0].u      = overlay->tex_coords[0];
   vert[1].u      = overlay->tex_coords[0] + overlay->tex_coords[2];
   vert[2].u      = overlay->tex_coords[0];
   vert[3].u      = overlay->tex_coords[0] + overlay->tex_coords[2];
   vert[0].v      = overlay->tex_coords[1];
   vert[1].v      = overlay->tex_coords[1];
   vert[2].v      = overlay->tex_coords[1] + overlay->tex_coords[3];
   vert[3].v      = overlay->tex_coords[1] + overlay->tex_coords[3];

   /* A lock only when the quad changed: the page's quads are the same
    * from one frame to the next until the layout or an alpha moves. */
   if (     !overlay->vert_sent_ok
         || memcmp(overlay->vert_sent, vert, sizeof(vert)))
   {
      LPDIRECT3DVERTEXBUFFER8 vbo = (LPDIRECT3DVERTEXBUFFER8)overlay->vert_buf;
      void *verts = d3d8_vertex_buffer_lock(vbo);
      if (verts)
      {
         memcpy(verts, vert, sizeof(vert));
         IDirect3DVertexBuffer8_Unlock(vbo);
         memcpy(overlay->vert_sent, vert, sizeof(vert));
         overlay->vert_sent_ok = true;
      }
   }
   IDirect3DDevice8_SetRenderState(d3d->dev, D3DRS_SRCBLEND, D3D8_BLEND_SRC(d3d));
   IDirect3DDevice8_SetRenderState(d3d->dev, D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
   IDirect3DDevice8_SetRenderState(d3d->dev, D3DRS_ALPHABLENDENABLE, true);
   IDirect3DDevice8_SetVertexShader(d3d->dev,
         D3DFVF_XYZ | D3DFVF_TEX1 | D3DFVF_DIFFUSE);
   IDirect3DDevice8_SetStreamSource(d3d->dev,
         0, overlay->vert_buf, sizeof(*vert));

   if (overlay->fullscreen)
   {

      vp_full.X      = 0;
      vp_full.Y      = 0;
      vp_full.Width  = width;
      vp_full.Height = height;
      vp_full.MinZ   = 0.0f;
      vp_full.MaxZ   = 1.0f;
      IDirect3DDevice8_SetViewport(d3d->dev, &vp_full);
   }

   if (!force_linear)
   {
      settings_t *settings    = config_get_ptr();
      bool menu_linear_filter = settings->bools.menu_linear_filter;

      if (!menu_linear_filter)
         filter_type       = D3DTEXF_POINT;
   }

   /* Render overlay. */
   IDirect3DDevice8_SetTexture(d3d->dev, 0,
         (IDirect3DBaseTexture8*)overlay->tex);
   IDirect3DDevice8_SetTextureStageState(d3d->dev, 0,
         (D3DTEXTURESTAGESTATETYPE)D3DTSS_ADDRESSU, D3DTADDRESS_BORDER);
   IDirect3DDevice8_SetTextureStageState(d3d->dev, 0,
         (D3DTEXTURESTAGESTATETYPE)D3DTSS_ADDRESSV, D3DTADDRESS_BORDER);
   IDirect3DDevice8_SetTextureStageState(d3d->dev, 0,
         (D3DTEXTURESTAGESTATETYPE)D3DTSS_MAGFILTER, filter_type);
   IDirect3DDevice8_SetTextureStageState(d3d->dev, 0,
         (D3DTEXTURESTAGESTATETYPE)D3DTSS_MINFILTER, filter_type);
   IDirect3DDevice8_BeginScene(d3d->dev);
   IDirect3DDevice8_DrawPrimitive(d3d->dev, D3DPT_TRIANGLESTRIP, 0, 2);
   IDirect3DDevice8_EndScene(d3d->dev);

   /* Restore previous state. */
   IDirect3DDevice8_SetRenderState(d3d->dev, D3DRS_ALPHABLENDENABLE, false);
   IDirect3DDevice8_SetViewport(d3d->dev, (D3DVIEWPORT8*)&d3d->out_vp);
}

static void d3d8_free_overlay(d3d8_video_t *d3d, overlay_t *overlay)
{
   LPDIRECT3DTEXTURE8 tex      = overlay->tex;
   LPDIRECT3DVERTEXBUFFER8 vbo = (LPDIRECT3DVERTEXBUFFER8)overlay->vert_buf;
   if (tex)
      IDirect3DTexture8_Release(tex);
   if (vbo)
      IDirect3DVertexBuffer8_Release(vbo);
   overlay->vert_buf = NULL;
}

#ifdef D3D8_VIEWS
static void d3d8_views_release(d3d8_video_t *d3d);
#endif

static void d3d8_deinitialize(d3d8_video_t *d3d)
{
   LPDIRECT3DVERTEXBUFFER8 _vbo;
   d3d8_renderchain_t *chain = NULL;
   if (!d3d)
      return;
#ifndef _XBOX
   if (d3d->read_surface)
   {
      IDirect3DSurface8_Release(d3d->read_surface);
      d3d->read_surface = NULL;
   }
#endif
   chain                     = (d3d8_renderchain_t*)d3d->renderchain_data;
#ifdef D3D8_VIEWS
   /* The canvas is in the default pool, which a reset drops. */
   d3d8_views_release(d3d);
#endif

   if (chain)
   {
      LPDIRECT3DTEXTURE8      tex = (LPDIRECT3DTEXTURE8)chain->tex;
      LPDIRECT3DVERTEXBUFFER8 vbo = (LPDIRECT3DVERTEXBUFFER8)chain->vertex_buf;
      /* The cached frame may lie in the texture the core was lent */
      if (tex && (chain->lent || chain->held))
      {
         d3d8_sw_fb_unlock(chain);
         video_driver_cached_frame_retire();
      }
      if (tex)
         IDirect3DTexture8_Release(tex);
      if (vbo)
         IDirect3DVertexBuffer8_Release(vbo);
      chain->vertex_buf = NULL;
      chain->tex        = NULL;

      free(chain);
   }
   d3d->renderchain_data    = NULL;
   _vbo                     = (LPDIRECT3DVERTEXBUFFER8)d3d->menu_display.buffer;
   if (_vbo)
      IDirect3DVertexBuffer8_Release(_vbo);
   d3d->menu_display.buffer = NULL;
   d3d->menu_display.decl   = NULL;
}

#define FS_PRESENTINTERVAL(pp) ((pp)->FullScreen_PresentationInterval)

static INLINE bool d3d8_get_adapter_display_mode(
      LPDIRECT3D8 d3d,
      unsigned idx,
      void *display_mode)
{
   if (d3d &&
         SUCCEEDED(IDirect3D8_GetAdapterDisplayMode(
               d3d, idx, (D3DDISPLAYMODE*)display_mode)))
      return true;
   return false;
}

static D3DFORMAT d3d8_get_color_format_backbuffer(
      LPDIRECT3D8 d3d8, bool rgb32, bool windowed)
{
   D3DFORMAT fmt = D3DFMT_X8R8G8B8;
#ifdef _XBOX
   if (!rgb32)
      fmt        = D3D8_RGB565_FORMAT;
#else
   if (windowed)
   {
      D3DDISPLAYMODE display_mode;
      if (d3d8_get_adapter_display_mode(d3d8, 0, &display_mode))
         fmt = display_mode.Format;
   }
#endif
   return fmt;
}

static bool d3d8_is_windowed_enable(bool info_fullscreen)
{
#ifndef _XBOX
   settings_t *settings = config_get_ptr();
   if (!info_fullscreen)
      return true;
   if (settings)
      return settings->bools.video_windowed_fullscreen;
#endif
   return false;
}

#ifdef _XBOX
static void d3d8_get_video_size(d3d8_video_t *d3d,
      unsigned *dims)
{
   DWORD video_mode      = XGetVideoFlags();

   *dims = VIDEO_SCALE_PACK(640, 480);

   d3d->widescreen_mode  = false;

   /* Only valid in PAL mode, not valid for HDTV modes! */

   if (XGetVideoStandard() == XC_VIDEO_STANDARD_PAL_I)
   {
      /* Check for 16:9 mode (PAL REGION) */
      if (video_mode & XC_VIDEO_FLAGS_WIDESCREEN)
      {
         /* 60 Hz is 720x480i, 50 Hz 720x576i */
         *dims = VIDEO_SCALE_PACK(720,
               (video_mode & XC_VIDEO_FLAGS_PAL_60Hz) ? 480 : 576);
         d3d->widescreen_mode = true;
      }
   }
   else
   {
      /* Check for 16:9 mode (NTSC REGIONS) */
      if (video_mode & XC_VIDEO_FLAGS_WIDESCREEN)
      {
         *dims = VIDEO_SCALE_PACK(720, 480);
         d3d->widescreen_mode      = true;
      }
   }

   if (XGetAVPack() == XC_AV_PACK_HDTV)
   {
      if (video_mode & XC_VIDEO_FLAGS_HDTV_480p)
      {
         *dims = VIDEO_SCALE_PACK(640, 480);
         d3d->widescreen_mode      = false;
      }
      else if (video_mode & XC_VIDEO_FLAGS_HDTV_720p)
      {
         *dims = VIDEO_SCALE_PACK(1280, 720);
         d3d->widescreen_mode      = true;
      }
      else if (video_mode & XC_VIDEO_FLAGS_HDTV_1080i)
      {
         *dims = VIDEO_SCALE_PACK(1920, 1080);
         d3d->widescreen_mode      = true;
      }
   }
}
#endif

static void d3d8_make_d3dpp(void *data,
      const video_info_t *info, void *_d3dpp)
{
   d3d8_video_t *d3d               = (d3d8_video_t*)data;
   D3DPRESENT_PARAMETERS *d3dpp   = (D3DPRESENT_PARAMETERS*)_d3dpp;
   bool windowed_enable           = d3d8_is_windowed_enable(info->fullscreen);

   memset(d3dpp, 0, sizeof(*d3dpp));

   d3dpp->Windowed                = windowed_enable;
   FS_PRESENTINTERVAL(d3dpp)      = D3DPRESENT_INTERVAL_IMMEDIATE;

   if (info->vsync)
   {
      settings_t *settings         = config_get_ptr();
      unsigned video_swap_interval = runloop_get_video_swap_interval(
            settings->uints.video_swap_interval);

      /* Four is the largest interval the presentation parameter can
       * carry, so anything above it presents at four. */
      switch (video_swap_interval)
      {
         case 1:
            FS_PRESENTINTERVAL(d3dpp) = D3DPRESENT_INTERVAL_ONE;
            break;
         case 2:
            FS_PRESENTINTERVAL(d3dpp) = D3DPRESENT_INTERVAL_TWO;
            break;
         case 3:
            FS_PRESENTINTERVAL(d3dpp) = D3DPRESENT_INTERVAL_THREE;
            break;
         default:
         case 4:
            FS_PRESENTINTERVAL(d3dpp) = D3DPRESENT_INTERVAL_FOUR;
            break;
      }
   }

   /* PresentationInterval must be zero for windowed mode on DX8. */
   if (d3dpp->Windowed)
      FS_PRESENTINTERVAL(d3dpp)   = D3DPRESENT_INTERVAL_DEFAULT;

   d3dpp->SwapEffect              = D3DSWAPEFFECT_DISCARD;
   d3dpp->BackBufferCount         = 2;
   d3dpp->BackBufferFormat        = d3d8_get_color_format_backbuffer(
         d3d->d3d8, info->rgb32, windowed_enable);
#ifndef _XBOX
   d3dpp->hDeviceWindow           = win32_get_window();
#endif

   if (!windowed_enable)
   {
#ifdef _XBOX
      /* Xbox: query the actual display size, publish it to video_st
       * and track it in d3d->vp.full_width/full_height so subsequent
       * read sites (font_render_msg, viewport_info, etc.) can pull
       * from the local field instead of locking video_st. */
      unsigned dims               = 0;

      d3d8_get_video_size(d3d, &dims);
      video_driver_set_output_dims(dims);
      d3d->vp.full_dims           = dims;
      d3dpp->BackBufferWidth      = VIDEO_SCALE_W(dims);
      d3dpp->BackBufferHeight     = VIDEO_SCALE_H(dims);
#else
      /* Non-Xbox: by the time make_d3dpp runs, d3d8_init_internal
       * has already published the size and written d3d->vp.
       * full_width/full_height; read from there. */
      d3dpp->BackBufferWidth      = VIDEO_SCALE_W(d3d->vp.full_dims);
      d3dpp->BackBufferHeight     = VIDEO_SCALE_H(d3d->vp.full_dims);
#endif
   }

#ifdef _XBOX
   d3dpp->MultiSampleType         = D3DMULTISAMPLE_NONE;
   d3dpp->EnableAutoDepthStencil  = FALSE;
   {
      /* Get the "video mode" */
      DWORD video_mode            = XGetVideoFlags();

      /* Check if we are able to use progressive mode. */
      if (video_mode & XC_VIDEO_FLAGS_HDTV_480p)
         d3dpp->Flags = D3DPRESENTFLAG_PROGRESSIVE;
      else
         d3dpp->Flags = D3DPRESENTFLAG_INTERLACED;

      /* Only valid in PAL mode, not valid for HDTV modes. */
      if (XGetVideoStandard() == XC_VIDEO_STANDARD_PAL_I)
      {
         if (video_mode & XC_VIDEO_FLAGS_PAL_60Hz)
            d3dpp->FullScreen_RefreshRateInHz = 60;
         else
            d3dpp->FullScreen_RefreshRateInHz = 50;
      }

      if (XGetAVPack() == XC_AV_PACK_HDTV)
      {
         if (video_mode & XC_VIDEO_FLAGS_HDTV_480p)
            d3dpp->Flags = D3DPRESENTFLAG_PROGRESSIVE;
         else if (video_mode & XC_VIDEO_FLAGS_HDTV_720p)
            d3dpp->Flags = D3DPRESENTFLAG_PROGRESSIVE;
         else if (video_mode & XC_VIDEO_FLAGS_HDTV_1080i)
            d3dpp->Flags = D3DPRESENTFLAG_INTERLACED;
      }

#if 0
      if (d3d->widescreen_mode)
         d3dpp->Flags |= D3DPRESENTFLAG_WIDESCREEN;
#endif
   }
#endif
}

static bool d3d8_init_base(void *data, const video_info_t *info)
{
   D3DPRESENT_PARAMETERS d3dpp;
#ifdef _XBOX
   HWND focus_window = NULL;
#else
   HWND focus_window = win32_get_window();
#endif
   d3d8_video_t *d3d = (d3d8_video_t*)data;

#ifdef _XBOX
   d3d->d3d8           = (LPDIRECT3D8)D3DCreate(0);
#else
   d3d->d3d8           = (LPDIRECT3D8)D3DCreate(220);
#endif

   /* this needs g_pD3D created first */
   d3d8_make_d3dpp(d3d, info, &d3dpp);

   if (!d3d->d3d8)
      return false;
   if (!d3d8_create_device(&d3d->dev, &d3dpp,
            d3d->d3d8,
            focus_window,
            d3d->cur_mon_id)
      )
      return false;
   return true;
}

static void d3d8_calculate_rect(void *data,
      unsigned *dims,
      int *x, int *y,
      bool force_full,
      bool allow_rotate)
{
   struct video_viewport vp;
   d3d8_video_t *d3d         = (d3d8_video_t*)data;

   vp.full_dims   = d3d->vp.full_dims;
   video_driver_update_viewport(&vp, force_full, d3d->keep_aspect, true);

   *x      = VIDEO_POS_X(vp.pos);
   *y      = VIDEO_POS_Y(vp.pos);
   *dims   = vp.dims;
}

static void d3d8_set_viewport(void *data,
      unsigned dims,
      bool force_full,
      bool allow_rotate)
{
   int x               = 0;
   int y               = 0;
   d3d8_video_t *d3d = (d3d8_video_t*)data;

   d3d8_calculate_rect(data, &dims, &x, &y,
         force_full, allow_rotate);

   /* D3D doesn't support negative X/Y viewports ... */
   if (x < 0)
      x = 0;
   if (y < 0)
      y = 0;

   d3d->out_vp.X      = x;
   d3d->out_vp.Y      = y;
   d3d->out_vp.Width  = VIDEO_SCALE_W(dims);
   d3d->out_vp.Height = VIDEO_SCALE_H(dims);
   d3d->out_vp.MinZ   = 0.0f;
   d3d->out_vp.MaxZ   = 0.0f;

   /* Store the rotated projection in SetTransform order. */
   {
      float angle = d3d->dev_rotation * (M_PI / 2.0);
      float c     = cosf(angle);
      float s     = sinf(angle);
      memset(&d3d->mvp_rotate, 0, sizeof(d3d->mvp_rotate));
      MAT_ELEM_4X4(d3d->mvp_rotate, 0, 0) =  2.0f * c;
      MAT_ELEM_4X4(d3d->mvp_rotate, 0, 1) = -2.0f * s;
      MAT_ELEM_4X4(d3d->mvp_rotate, 0, 3) = -c + s;
      MAT_ELEM_4X4(d3d->mvp_rotate, 1, 0) =  2.0f * s;
      MAT_ELEM_4X4(d3d->mvp_rotate, 1, 1) =  2.0f * c;
      MAT_ELEM_4X4(d3d->mvp_rotate, 1, 3) = -s - c;
      MAT_ELEM_4X4(d3d->mvp_rotate, 2, 2) =  1.0f;
      MAT_ELEM_4X4(d3d->mvp_rotate, 3, 3) =  1.0f;
   }
}

static bool d3d8_initialize(d3d8_video_t *d3d, const video_info_t *info)
{
   struct LinkInfo link_info;
   bool ret             = true;

   if (!d3d)
      return false;

   if (!d3d->d3d8)
      ret = d3d8_init_base(d3d, info);
   else if (d3d->needs_restore)
   {
      D3DPRESENT_PARAMETERS d3dpp;
      d3d8_make_d3dpp(d3d, info, &d3dpp);
      if (!d3d8_reset(d3d->dev, &d3dpp))
      {
         /* Another device: nothing of the old one's is any use */
         d3d->renderchain_data = d3d->kept_chain;
         d3d->kept_chain       = NULL;
         d3d8_deinitialize(d3d);
         IDirect3D8_Release(d3d->d3d8);
         d3d->d3d8 = NULL;

         if ((ret = d3d8_init_base(d3d, info)))
            RARCH_LOG("[D3D8] Recovered from dead state.\n");

#ifdef HAVE_MENU
         /* Its textures went with the old device; a reset leaves them,
          * managed as they are. With threaded video this runs on the
          * video thread, beside the main thread's own menu init: two at
          * once overran the settings list. */
         if (!info->is_threaded)
            menu_driver_init(info->is_threaded);
#endif
      }
   }

   if (!ret)
      return ret;

   /* Setup information. */
   link_info.pass               = NULL;
   link_info.tex_dims           = VIDEO_SCALE_PACK(
         info->input_scale * RARCH_SCALE_BASE,
         info->input_scale * RARCH_SCALE_BASE);
   link_info.pass               = &d3d->shader.pass[0];

   if (d3d->kept_chain)
   {
      d3d->renderchain_data     = d3d->kept_chain;
      d3d->kept_chain           = NULL;
   }
   else
   {
      d3d->renderchain_data     = d3d8_renderchain_new();

      if (
            !d3d8_setup_init(
               d3d,
               &d3d->video_info,
               d3d->dev, &link_info,
               d3d->video_info.rgb32)
         )
         return false;
   }
   d3d8_setup_states(d3d->dev);

   /* d3d->vp.full_* was written by the caller (d3d8_init_internal
    * has already called set_size at this point). */
   d3d8_set_viewport(d3d,
	   d3d->vp.full_dims,
#ifdef D3D8_VIEWS
	   d3d->views.active,
#else
	   false,
#endif
	   true);


   d3d->menu_display.offset = 0;
   d3d->menu_display.size   = D3D8_MENU_VERTICES;
   d3d->menu_display.buffer = d3d8_vertex_buffer_new(
         d3d->dev, d3d->menu_display.size * sizeof(Vertex),
         D3D8_MENU_VBO_USAGE,
         D3DFVF_XYZ | D3DFVF_TEX1 | D3DFVF_DIFFUSE,
         D3DPOOL_DEFAULT);

   if (!d3d->menu_display.buffer)
      return false;

   IDirect3DDevice8_SetRenderState(d3d->dev, D3DRS_CULLMODE, D3DCULL_NONE);

   return true;
}

static bool d3d8_restore(void *data)
{
   d3d8_video_t            *d3d = (d3d8_video_t*)data;
   d3d8_renderchain_t    *chain = NULL;

   if (!d3d)
      return false;

   /* The frame's texture is managed, and comes through a reset with the
    * last frame in it: a dupe, or a redraw, may be all that follows */
   if ((chain = (d3d8_renderchain_t*)d3d->renderchain_data))
   {
      if (chain->lent)
      {
         /* The core may have written over it, and is to let go of it */
         d3d8_sw_fb_unlock(chain);
         chain->content_dims = 0;
         chain->held         = NULL;
         video_driver_cached_frame_retire();
      }
      IDirect3DDevice8_SetTexture(d3d->dev, 0, NULL);
      d3d->kept_chain       = chain;
      d3d->renderchain_data = NULL;
   }

   d3d8_deinitialize(d3d);

   if (!d3d8_initialize(d3d, &d3d->video_info))
   {
      RARCH_ERR("[D3D8] Restore error.\n");
      return false;
   }

   d3d->needs_restore = false;

   return true;
}

static void d3d8_set_nonblock_state(void *data, bool state,
      bool adaptive_vsync_enabled,
      unsigned swap_interval)
{
#ifdef _XBOX
   int interval      = 0;
#endif
   d3d8_video_t *d3d = (d3d8_video_t*)data;

   if (!d3d)
      return;

   d3d->video_info.vsync        = !state;

#ifdef _XBOX
   if (!state)
      interval                  = 1;

   IDirect3DDevice8_SetRenderState(d3d->dev,
         D3D8_PRESENTATIONINTERVAL,
         interval ?
         D3DPRESENT_INTERVAL_ONE : D3DPRESENT_INTERVAL_IMMEDIATE
         );
#else
   d3d->needs_restore           = true;
   d3d8_restore(d3d);
#endif
}

static void d3d8_set_resize(d3d8_video_t *d3d,
      unsigned dims)
{
   /* No changes? */
   if (d3d->video_info.dims == dims)
      return;

   d3d->video_info.dims   = dims;
   video_driver_set_output_dims(dims);
   d3d->vp.full_dims      = dims;
}

#ifndef _XBOX
/* Whether the window, @dims now, is not the size its back buffer was
 * made: Present stretches it until a reset */
static bool d3d8_backbuffer_outgrown(d3d8_video_t *d3d, unsigned dims)
{
   D3DSURFACE_DESC desc;
   LPDIRECT3DSURFACE8 surf = NULL;
   bool ret                = false;

   if (     !VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims)
         || !d3d->dev
         || !d3d8_is_windowed_enable(d3d->video_info.fullscreen)
         || IsIconic(win32_get_window())
         || FAILED(IDirect3DDevice8_GetBackBuffer(d3d->dev, 0,
               D3DBACKBUFFER_TYPE_MONO, &surf))
         || !surf)
      return false;
   if (SUCCEEDED(IDirect3DSurface8_GetDesc(surf, &desc)))
      ret = (VIDEO_SCALE_PACK(desc.Width, desc.Height) != dims);
   IDirect3DSurface8_Release(surf);
   return ret;
}
#endif

static bool d3d8_alive(void *data)
{
   unsigned temp_dims  = 0;
   bool ret             = false;
   d3d8_video_t *d3d    = (d3d8_video_t*)data;
   bool        quit     = false;
   bool        resize   = false;

   /* Read from local bookkeeping rather than video_st.
    * d3d->vp.full_* is written at every set_size call site in
    * this driver, so it stays in sync with the output size as
    * long as no other code path sets it.  In practice nothing
    * does -- see video_driver.c audit. */
   temp_dims  = d3d->vp.full_dims;

   win32_check_window(NULL, &quit, &resize, &temp_dims);

   if (quit)
      d3d->quitting = quit;

   if (resize)
   {
      d3d->should_resize = true;
      d3d8_set_resize(d3d, temp_dims);
#ifndef _XBOX
      if (d3d8_backbuffer_outgrown(d3d, temp_dims))
         d3d->needs_restore = true;
#endif
      d3d8_restore(d3d);
   }

   ret = !quit;

   if (VIDEO_SCALE_W(temp_dims) != 0 && VIDEO_SCALE_H(temp_dims) != 0)
   {
      video_driver_set_output_dims(temp_dims);
      d3d->vp.full_dims   = temp_dims;
   }

   return ret;
}

#ifdef _XBOX
static bool d3d8_suspend_screensaver(void *data, bool enable) { return true; }
#endif

static void d3d8_set_aspect_ratio(void *data, unsigned aspect_ratio_idx)
{
   d3d8_video_t *d3d = (d3d8_video_t*)data;

   if (!d3d)
      return;

   d3d->keep_aspect   = true;
   d3d->should_resize = true;
}

static void d3d8_apply_state_changes(void *data)
{
   d3d8_video_t *d3d = (d3d8_video_t*)data;
   if (d3d)
      d3d->should_resize = true;
}

static void d3d8_set_osd_msg(void *data, const char *msg, size_t msg_len,
      const struct font_params *params, void *font)
{
   d3d8_video_t          *d3d = (d3d8_video_t*)data;

   IDirect3DDevice8_BeginScene(d3d->dev);
   font_driver_render_msg(d3d, msg, msg_len, params, font);
   IDirect3DDevice8_EndScene(d3d->dev);
}

static bool d3d8_init_internal(d3d8_video_t *d3d,
      const video_info_t *info)
{
#ifdef HAVE_MONITOR
   bool windowed_full;
   RECT mon_rect;
   MONITORINFOEX current_mon;
   HMONITOR hm_to_use;
#endif
   struct video_shader_pass *pass = NULL;
   unsigned full_x           = 0;
   unsigned full_y           = 0;
   settings_t    *settings   = config_get_ptr();
   overlay_t *menu           = (overlay_t*)calloc(1, sizeof(*menu));

   if (!menu)
      return false;

   d3d->menu                 = menu;
   d3d->cur_mon_id           = 0;
   d3d->menu->tex_coords[0]  = 0;
   d3d->menu->tex_coords[1]  = 0;
   d3d->menu->tex_coords[2]  = 1;
   d3d->menu->tex_coords[3]  = 1;
   d3d->menu->vert_coords[0] = 0;
   d3d->menu->vert_coords[1] = 1;
   d3d->menu->vert_coords[2] = 1;
   d3d->menu->vert_coords[3] = -1;

#ifdef HAVE_WINDOW
   memset(&d3d->windowClass, 0, sizeof(d3d->windowClass));
   /* one window procedure for every video and input driver; the
    * family says what creating the window sets up */
   d3d->windowClass.lpfnWndProc = win32_window_proc;
   win32_window_proc_setup(WIN32_WINDOW_D3D);
   /* the window may be left up for the next d3d8 driver, and taken from
    * the last (win32_window_keep()) */
   win32_window_tag("d3d8");
   win32_window_init(&d3d->windowClass, true, NULL);
#endif

#ifdef HAVE_MONITOR
   win32_monitor_info(&current_mon, &hm_to_use, &d3d->cur_mon_id);

   mon_rect              = current_mon.rcMonitor;
   g_win32_resize_width  = VIDEO_SCALE_W(info->dims);
   g_win32_resize_height = VIDEO_SCALE_H(info->dims);

   windowed_full         = settings->bools.video_windowed_fullscreen;

   full_x                = (windowed_full || VIDEO_SCALE_W(info->dims)  == 0)
      ? (unsigned)(mon_rect.right  - mon_rect.left)
      : VIDEO_SCALE_W(info->dims);
   full_y                = (windowed_full || VIDEO_SCALE_H(info->dims) == 0)
      ? (unsigned)(mon_rect.bottom - mon_rect.top)
      : VIDEO_SCALE_H(info->dims);
#else
   {
      unsigned full_dims;
      d3d8_get_video_size(d3d, &full_dims);
      full_x             = VIDEO_SCALE_W(full_dims);
      full_y             = VIDEO_SCALE_H(full_dims);
   }
#endif
   {
      unsigned new_width  = info->fullscreen ? full_x : VIDEO_SCALE_W(info->dims);
      unsigned new_height = info->fullscreen ? full_y : VIDEO_SCALE_H(info->dims);
      video_driver_set_output_dims(VIDEO_SCALE_PACK(new_width, new_height));
      d3d->vp.full_dims   = VIDEO_SCALE_PACK(new_width, new_height);

#ifdef HAVE_WINDOW
      /* Use new_width / new_height directly rather than reading
       * them back via video_driver_get_output_dims: nothing in the
       * codebase sets the output size between the
       * set_size above and this call except us. */
      if (!win32_set_video_mode(d3d, VIDEO_SCALE_PACK(new_width, new_height),
            info->fullscreen))
      {
         RARCH_ERR("[D3D8] win32_set_video_mode failed.\n");
         return false;
      }
#endif
   }

   memset(&d3d->shader, 0, sizeof(d3d->shader));
   d3d->shader.passes                    = 1;

   pass                                  = (struct video_shader_pass*)
      &d3d->shader.pass[0];

   pass->fbo.scale_y                     = 1.0;
   pass->fbo.type_y                      = RARCH_SCALE_VIEWPORT;
   pass->fbo.scale_x                     = pass->fbo.scale_y;
   pass->fbo.type_x                      = pass->fbo.type_y;
   pass->fbo.flags                      |= FBO_SCALE_FLAG_VALID;

   if (d3d->shader_path && *d3d->shader_path)
      strlcpy(pass->source.path, d3d->shader_path,
            sizeof(pass->source.path));

   d3d->video_info                       = *info;
   if (!d3d8_initialize(d3d, &d3d->video_info))
   {
#if defined(HAVE_WINDOW) && defined(HAVE_MONITOR)
      /* No device on a window the last driver left up: a new window,
       * and once more */
      if (     d3d->dev
            || !win32_window_was_taken())
         return false;
      if (d3d->d3d8)
         IDirect3D8_Release(d3d->d3d8);
      d3d->d3d8 = NULL;
      if (     !win32_window_remake(d3d, d3d->vp.full_dims, info->fullscreen)
            || !d3d8_initialize(d3d, &d3d->video_info))
#endif
         return false;
   }

   /* no input driver of this driver's own: the frontend starts the
    * one that goes with a Windows window */
   input_driver_video_window(INPUT_WINDOW_WINDOWS, NULL);

   return true;
}

static void d3d8_set_rotation(void *data, unsigned rot)
{
   d3d8_video_t *d3d  = (d3d8_video_t*)data;

   if (!d3d)
      return;

   d3d->dev_rotation  = rot;
   d3d->should_resize = true;
}

#ifdef D3D8_VIEWS
static void d3d8_views_init(d3d8_video_t *d3d);
static bool d3d8_views_whole(const d3d8_video_t *d3d, unsigned stereo,
      bool ui);
#endif

static void *d3d8_init(const video_info_t *info)
{
   d3d8_video_t *d3d = (d3d8_video_t*)calloc(1, sizeof(*d3d));
#ifdef D3D8_VIEWS
   unsigned stereo;
#endif

   if (!d3d)
      return NULL;

   if (!d3d8_initialize_symbols(GFX_CTX_DIRECT3D8_API))
   {
      free(d3d);
      return NULL;
   }

#ifndef _XBOX
   win32_window_reset();
   win32_monitor_init();
#endif

   /* Default values */
   d3d->dev                  = NULL;
   d3d->dev_rotation         = 0;
   d3d->needs_restore        = false;
#ifdef HAVE_OVERLAY
   d3d->overlays_enabled     = false;
#endif
   d3d->should_resize        = false;
   d3d->menu                 = NULL;

   if (!d3d8_init_internal(d3d, info))
   {
      RARCH_ERR("[D3D8] Failed to init D3D.\n");
      free(d3d);
      return NULL;
   }

   d3d->keep_aspect       = info->force_aspect;
#ifdef D3D8_VIEWS
   /* Read before the first frame */
   stereo = config_get_ptr()->uints.video_stereo_mode;
   if (stereo != VIDEO_STEREO_MODE_2D)
      d3d8_views_init(d3d);
   retro_atomic_store_release_int(&d3d->views.fallback,
         d3d8_views_whole(d3d, stereo, false) ? 1 : 0);
   retro_atomic_store_release_int(&d3d->views.allowed, 1);
#endif

   return d3d;
}

#ifdef HAVE_OVERLAY
static void d3d8_free_overlays(d3d8_video_t *d3d)
{
   unsigned i;

   if (!d3d)
      return;

   for (i = 0; i < d3d->overlays_size; i++)
   {
      /* The pack's textures are the pack's: only the vertex buffer */
      if (!d3d->overlays_borrowed)
         d3d8_free_overlay(d3d, &d3d->overlays[i]);
      else if (d3d->overlays[i].vert_buf)
      {
         IDirect3DVertexBuffer8_Release(
               (LPDIRECT3DVERTEXBUFFER8)d3d->overlays[i].vert_buf);
         d3d->overlays[i].vert_buf = NULL;
      }
   }
   free(d3d->overlays);
   d3d->overlays          = NULL;
   d3d->overlays_size     = 0;
   d3d->overlays_borrowed = false;
}
#endif

#ifdef HAVE_THREADS
static void *d3d8_menu_mem_alloc(void *data, size_t size, uintptr_t *id)
{
   d3d8_video_t *vid = (d3d8_video_t*)data;
   return gfx_cpu_menu_memory_alloc(vid ? &vid->menu_mem : NULL, size, id);
}

static void d3d8_menu_mem_free(void *data, uintptr_t id)
{
   d3d8_video_t *vid = (d3d8_video_t*)data;
   if (vid)
      gfx_cpu_menu_memory_free(&vid->menu_mem, id);
}
#endif

static void d3d8_free(void *data)
{
   d3d8_video_t   *d3d = (d3d8_video_t*)data;

   if (!d3d)
      return;

#ifdef HAVE_OVERLAY
   d3d8_free_overlays(d3d);
   if (d3d->overlays)
      free(d3d->overlays);
   d3d->overlays      = NULL;
   d3d->overlays_size = 0;
#endif

   d3d8_free_overlay(d3d, d3d->menu);
   if (d3d->menu)
      free(d3d->menu);
   d3d->menu          = NULL;

   d3d8_deinitialize(d3d);

   if (d3d->shader_path && *d3d->shader_path)
      free(d3d->shader_path);

   IDirect3DDevice8_Release(d3d->dev);
   IDirect3D8_Release(d3d->d3d8);
   d3d->shader_path = NULL;
   d3d->dev         = NULL;
   d3d->d3d8          = NULL;

#ifdef HAVE_DYNAMIC_D3D
   d3d8_deinitialize_symbols();
#endif

#if defined(HAVE_WINDOW) && defined(HAVE_MONITOR)
   /* left up for the next d3d8 driver, where it can be: the device and
    * everything made on it are gone by now */
   if (!win32_window_keep())
#endif
   {
#ifndef _XBOX
      win32_monitor_from_window();
      win32_destroy_window();
#endif
   }
#ifdef HAVE_THREADS
   gfx_cpu_menu_memory_destroy(&d3d->menu_mem);
#endif
   free(d3d);
}

#ifdef HAVE_OVERLAY
static void d3d8_overlay_tex_geom(
      void *data,
      unsigned index,
      float x, float y,
      float w, float h)
{
   d3d8_video_t *d3d                   = (d3d8_video_t*)data;
   /* Called whenever the frontend likes, not only after a load that
    * worked: no page is a NULL array, and an index off the end of the
    * page is off the end of the allocation. */
   if (!d3d || !d3d->overlays || index >= d3d->overlays_size)
      return;

   d3d->overlays[index].tex_coords[0]  = x;
   d3d->overlays[index].tex_coords[1]  = y;
   d3d->overlays[index].tex_coords[2]  = w;
   d3d->overlays[index].tex_coords[3]  = h;
#ifdef _XBOX
   d3d->overlays[index].tex_coords[0] *=
      VIDEO_SCALE_W(d3d->overlays[index].tex_dims);
   d3d->overlays[index].tex_coords[1] *=
      VIDEO_SCALE_H(d3d->overlays[index].tex_dims);
   d3d->overlays[index].tex_coords[2] *=
      VIDEO_SCALE_W(d3d->overlays[index].tex_dims);
   d3d->overlays[index].tex_coords[3] *=
      VIDEO_SCALE_H(d3d->overlays[index].tex_dims);
#endif
}

static void d3d8_overlay_vertex_geom(
      void *data,
      unsigned index,
      float x, float y,
      float w, float h)
{
   d3d8_video_t *d3d = (d3d8_video_t*)data;
   if (!d3d || !d3d->overlays || index >= d3d->overlays_size)
      return;

   y                                   = 1.0f - y;
   h                                   = -h;
   d3d->overlays[index].vert_coords[0] = x;
   d3d->overlays[index].vert_coords[1] = y;
   d3d->overlays[index].vert_coords[2] = w;
   d3d->overlays[index].vert_coords[3] = h;
}

static bool d3d8_overlay_load(void *data,
      const void *image_data, unsigned num_images)
{
   unsigned i, y;
   d3d8_video_t *d3d                  = (d3d8_video_t*)data;
   const struct texture_image *images = (const struct texture_image*)image_data;

   if (!d3d)
      return false;

   d3d8_free_overlays(d3d);
   if (!num_images)
      return true;
   /* A size with no array behind it is a NULL the free, the draw and
    * the setters would all walk. */
   if (!(d3d->overlays = (overlay_t*)calloc(num_images,
               sizeof(*d3d->overlays))))
      return false;
   d3d->overlays_size = num_images;

   for (i = 0; i < num_images; i++)
   {
      D3DLOCKED_RECT d3dlr;
      unsigned width     = images[i].width;
      unsigned height    = images[i].height;
      overlay_t *overlay = (overlay_t*)&d3d->overlays[i];

      overlay->tex       = d3d8_texture_new(d3d->dev,
                  width, height, 1, 0,
                  D3D8_ARGB8888_FORMAT,
                  D3DPOOL_MANAGED, 0, 0, 0,
                  NULL, NULL, false);

      /* A page that cannot be built is no page. */
      if (!overlay->tex)
      {
         RARCH_ERR("[D3D8] Failed to create overlay texture.\n");
         d3d8_free_overlays(d3d);
         return false;
      }

      if (IDirect3DTexture8_LockRect(
               (LPDIRECT3DTEXTURE8)overlay->tex, 0,
               &d3dlr, NULL, D3DLOCK_NOSYSLOCK) == D3D_OK)
      {
         uint32_t       *dst    = (uint32_t*)(d3dlr.pBits);
         const uint32_t *src    = images[i].pixels;
         unsigned      pitch    = d3dlr.Pitch >> 2;
         LPDIRECT3DTEXTURE8 tex = overlay->tex;
         for (y = 0; y < height; y++, dst += pitch, src += width)
            memcpy(dst, src, width << 2);
         IDirect3DTexture8_UnlockRect(tex, 0);
      }

      overlay->tex_dims      = VIDEO_SCALE_PACK(width, height);

      /* Default. Stretch to whole screen. */
      d3d8_overlay_tex_geom(d3d, i, 0, 0, 1, 1);
      d3d8_overlay_vertex_geom(d3d, i, 0, 0, 1, 1);
   }

   return true;
}

/* A page of the pack's textures: d3d8_load_texture's, in the same
 * format and pool as load()'s own, uploaded once for every page */
static bool d3d8_overlay_load_textures(void *data,
      const uintptr_t *textures, unsigned num_textures)
{
   unsigned i;
   d3d8_video_t *d3d = (d3d8_video_t*)data;

   if (!d3d)
      return false;

   d3d8_free_overlays(d3d);
   if (!num_textures)
      return true;
   if (!(d3d->overlays = (overlay_t*)calloc(num_textures,
         sizeof(*d3d->overlays))))
      return false;
   d3d->overlays_size     = num_textures;
   d3d->overlays_borrowed = true;

   for (i = 0; i < num_textures; i++)
   {
      D3DSURFACE_DESC desc;
      LPDIRECT3DTEXTURE8 tex = (LPDIRECT3DTEXTURE8)textures[i];

      if (!tex || FAILED(IDirect3DTexture8_GetLevelDesc(tex, 0, &desc)))
         continue;
      d3d->overlays[i].tex      = tex;
      d3d->overlays[i].tex_dims = VIDEO_SCALE_PACK(desc.Width, desc.Height);

      /* Default. Stretch to whole screen. */
      d3d8_overlay_tex_geom(d3d, i, 0, 0, 1, 1);
      d3d8_overlay_vertex_geom(d3d, i, 0, 0, 1, 1);
   }

   return true;
}

static void d3d8_overlay_enable(void *data, bool state)
{
   d3d8_video_t            *d3d = (d3d8_video_t*)data;

   if (!d3d)
      return;

   d3d->overlays_enabled = state;

#ifndef _XBOX
   win32_show_cursor(d3d, state);
#endif
}

static void d3d8_overlay_full_screen(void *data, bool enable)
{
   unsigned i;
   d3d8_video_t *d3d = (d3d8_video_t*)data;

   if (!d3d || !d3d->overlays)
      return;

   for (i = 0; i < d3d->overlays_size; i++)
      d3d->overlays[i].fullscreen = enable;
}

static void d3d8_overlay_set_alpha(void *data, unsigned index, float mod)
{
   d3d8_video_t *d3d = (d3d8_video_t*)data;
   if (d3d && d3d->overlays && index < d3d->overlays_size)
      d3d->overlays[index].alpha_mod = mod;
}

static const video_overlay_interface_t d3d8_overlay_interface = {
   d3d8_overlay_enable,
   d3d8_overlay_load,
   d3d8_overlay_load_textures,
   d3d8_overlay_tex_geom,
   d3d8_overlay_vertex_geom,
   d3d8_overlay_full_screen,
   d3d8_overlay_set_alpha,
};

static void d3d8_get_overlay_interface(void *data,
      const video_overlay_interface_t **iface)
{
   (void)data;
   *iface = &d3d8_overlay_interface;
}
#endif

#ifdef D3D8_VIEWS
/* What a frame's placement draws read */
struct d3d8_views_draw
{
   const video_views_map_t *map;
   DWORD filter;
};

struct d3d8_views_vertex
{
   float x, y, z, rhw;
   DWORD color;
   float u, v;
};

static void d3d8_views_draw_direct(d3d8_video_t *d3d,
      const struct d3d8_views_draw *d, unsigned view,
      const video_views_rect_t *dst, const video_views_rect_t *cut);
static void d3d8_views_alpha(d3d8_video_t *d3d, unsigned alpha);
static void d3d8_views_fill(d3d8_video_t *d3d,
      const video_views_rect_t *cut, unsigned alpha);
static bool d3d8_views_target_make(d3d8_video_t *d3d,
      LPDIRECT3DTEXTURE8 *t, unsigned dims);
static bool d3d8_views_target_retire(d3d8_video_t *d3d,
      LPDIRECT3DTEXTURE8 *t);

/* The views compositor, with these calls bound in. D3D8 takes no
 * preset: every view is drawn straight from its texture, its chain the
 * driver itself. */
#define VV_FN(name)                     d3d8_vv_##name
#define VV_DRV                          d3d8_video_t
#define VV_CHAIN                        void
#define VV_CREATE_STOCK(drv, n)         ((void*)(drv))
#define VV_SYNC_PARAMS(drv, c)          ((void)0)
#define VV_DRAW                         struct d3d8_views_draw
#define VV_DIRECT(p, d, v, r, c, n)     d3d8_views_draw_direct(p, d, v, r, c)
#define VV_PASS(p, d, f, r, c, a)       ((void)0)
#define VV_ALPHA(p, d, a)               d3d8_views_alpha(p, a)
#define VV_FILL(p, d, c, a)             d3d8_views_fill(p, c, a)
#define VV_TARGET                       LPDIRECT3DTEXTURE8
#define VV_TARGET_MAKE(drv, t, dims)    d3d8_views_target_make(drv, t, dims)
#define VV_TARGET_RETIRE(drv, t)        d3d8_views_target_retire(drv, t)
#include "../video_views_draw.h"

static bool d3d8_views_target_retire(d3d8_video_t *d3d,
      LPDIRECT3DTEXTURE8 *t)
{
   if (*t)
      IDirect3DTexture8_Release(*t);
   *t = NULL;
   return true;
}

/* A render target of ARGB8 sized @dims */
static bool d3d8_views_target_make(d3d8_video_t *d3d,
      LPDIRECT3DTEXTURE8 *t, unsigned dims)
{
   if (SUCCEEDED(IDirect3DDevice8_CreateTexture(d3d->dev,
               VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), 1,
               D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, t)))
      return true;
   *t = NULL;
   RARCH_WARN("[D3D8] Views can't draw into a %ux%u image. "
         "Drawing without it.\n", VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims));
   return false;
}

/* Everything views made, let go before the device is reset or freed */
static void d3d8_views_release(d3d8_video_t *d3d)
{
   unsigned i;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      if (d3d->views.tex[i])
         IDirect3DTexture8_Release(d3d->views.tex[i]);
      d3d->views.tex[i]      = NULL;
      d3d->views.tex_dims[i] = 0;
   }
   d3d8_vv_target_drop(d3d, &d3d->views.canvas_target, &d3d->views.canvas);
   d3d8_vv_target_drop(d3d, &d3d->views.ui_target, &d3d->views.ui);
   d3d->views.tried = false;
}

/* @r's part @cut of a quad textured from @uv, left, top, right and
 * bottom, turned @rotation quarter turns as the frame is, its diffuse
 * @color. D3D8 has no scissor, so the quad itself is cut. Pixel centres
 * are a half pixel in from a pretransformed quad's edges. */
static void d3d8_views_quad(d3d8_video_t *d3d, const video_views_rect_t *r,
      const video_views_rect_t *cut, const float *uv, unsigned rotation,
      DWORD color)
{
   unsigned k;
   struct d3d8_views_vertex v[4];
   /* The texture's corners clockwise from its top left */
   float s[4][2];
   static const unsigned strip[4] = { 0, 1, 3, 2 };
   float rx = (float)VIDEO_POS_X(r->pos);
   float ry = (float)VIDEO_POS_Y(r->pos);
   float rw = (float)VIDEO_SCALE_W(r->dims);
   float rh = (float)VIDEO_SCALE_H(r->dims);
   float cx = (float)VIDEO_POS_X(cut->pos);
   float cy = (float)VIDEO_POS_Y(cut->pos);
   float cw = (float)VIDEO_SCALE_W(cut->dims);
   float ch = (float)VIDEO_SCALE_H(cut->dims);
   const float *tl, *tr, *bl;

   s[0][0] = uv[0]; s[0][1] = uv[1];
   s[1][0] = uv[2]; s[1][1] = uv[1];
   s[2][0] = uv[2]; s[2][1] = uv[3];
   s[3][0] = uv[0]; s[3][1] = uv[3];
   /* The texture coordinates at @r's top left, top right and bottom
    * left, turned; any point between is their affine mix. */
   tl = s[rotation & 3];
   tr = s[(1 + rotation) & 3];
   bl = s[(3 + rotation) & 3];
   for (k = 0; k < 4; k++)
   {
      unsigned c = strip[k];
      float px   = (c == 0 || c == 3) ? cx : cx + cw;
      float py   = (c < 2) ? cy : cy + ch;
      float fs   = (px - rx) / rw;
      float ft   = (py - ry) / rh;
      v[k].x     = px - 0.5f;
      v[k].y     = py - 0.5f;
      v[k].z     = 0.0f;
      v[k].rhw   = 1.0f;
      v[k].color = color;
      v[k].u     = tl[0] + fs * (tr[0] - tl[0]) + ft * (bl[0] - tl[0]);
      v[k].v     = tl[1] + fs * (tr[1] - tl[1]) + ft * (bl[1] - tl[1]);
   }
   IDirect3DDevice8_SetVertexShader(d3d->dev,
         D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1);
   IDirect3DDevice8_DrawPrimitiveUP(d3d->dev, D3DPT_TRIANGLESTRIP, 2, v,
         sizeof(v[0]));
}

/* @tex sampled with @filter, clamped, and drawn as it is */
static void d3d8_views_sample(d3d8_video_t *d3d, LPDIRECT3DTEXTURE8 tex,
      DWORD filter)
{
   LPDIRECT3DDEVICE8 dev = d3d->dev;
   IDirect3DDevice8_SetTexture(dev, 0, (IDirect3DBaseTexture8*)tex);
   IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_MINFILTER, filter);
   IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_MAGFILTER, filter);
   IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_ADDRESSU,
         D3DTADDRESS_CLAMP);
   IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_ADDRESSV,
         D3DTADDRESS_CLAMP);
   IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_COLOROP,
         D3DTOP_SELECTARG1);
   IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_COLORARG1,
         D3DTA_TEXTURE);
}

/* View @view over @dst, cut to @cut, from its texture */
static void d3d8_views_draw_direct(d3d8_video_t *d3d,
      const struct d3d8_views_draw *d, unsigned view,
      const video_views_rect_t *dst, const video_views_rect_t *cut)
{
   float uv[4];
   const struct retro_video_view *v = &d->map->views[view];
   if (!d3d->views.tex[view])
      return;
   uv[0] = 0.0f;
   uv[1] = 0.0f;
   uv[2] = (float)v->width  / (float)next_pow2(v->width);
   uv[3] = (float)v->height / (float)next_pow2(v->height);
   d3d8_views_sample(d3d, d3d->views.tex[view], d->filter);
   d3d8_views_quad(d3d, dst, cut, uv, d3d->dev_rotation,
         ((DWORD)d3d->views.alpha << 24) | 0xFFFFFF);
}

/* The views drawn after at @alpha: diffuse alpha, blended as the
 * overlay is; at 255 not blended. A view's texture has no alpha of its
 * own. */
static void d3d8_views_alpha(d3d8_video_t *d3d, unsigned alpha)
{
   LPDIRECT3DDEVICE8 dev = d3d->dev;
   d3d->views.alpha      = alpha;
   if (alpha < 255)
   {
      IDirect3DDevice8_SetRenderState(dev, D3DRS_SRCBLEND,
            D3DBLEND_SRCALPHA);
      IDirect3DDevice8_SetRenderState(dev, D3DRS_DESTBLEND,
            D3DBLEND_INVSRCALPHA);
      IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_ALPHAOP,
            D3DTOP_MODULATE);
      IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_ALPHAARG1,
            D3DTA_TEXTURE);
      IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_ALPHAARG2,
            D3DTA_DIFFUSE);
   }
   IDirect3DDevice8_SetRenderState(dev, D3DRS_ALPHABLENDENABLE,
         alpha < 255);
}

/* @cut black at @alpha, for a blank inset: cleared when solid, else a
 * quad of black diffuse under d3d8_views_alpha's blend */
static void d3d8_views_fill(d3d8_video_t *d3d,
      const video_views_rect_t *cut, unsigned alpha)
{
   LPDIRECT3DDEVICE8 dev = d3d->dev;
   if (alpha >= 255)
   {
      D3DRECT rect;
      rect.x1 = VIDEO_POS_X(cut->pos);
      rect.y1 = VIDEO_POS_Y(cut->pos);
      rect.x2 = rect.x1 + (LONG)VIDEO_SCALE_W(cut->dims);
      rect.y2 = rect.y1 + (LONG)VIDEO_SCALE_H(cut->dims);
      IDirect3DDevice8_Clear(dev, 1, &rect, D3DCLEAR_TARGET, 0, 1.0f, 0);
   }
   else
   {
      float uv[4];
      uv[0] = 0.0f;
      uv[1] = 0.0f;
      uv[2] = 0.0f;
      uv[3] = 0.0f;
      IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_COLOROP,
            D3DTOP_SELECTARG2);
      IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_COLORARG2,
            D3DTA_DIFFUSE);
      IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_ALPHAOP,
            D3DTOP_SELECTARG2);
      d3d8_views_quad(d3d, cut, cut, uv, 0, (DWORD)alpha << 24);
      /* As d3d8_views_sample and d3d8_views_alpha left them */
      IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_COLOROP,
            D3DTOP_SELECTARG1);
      IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_ALPHAOP,
            D3DTOP_MODULATE);
   }
}

/* Whether the UI is drawn this frame once, into the layer placed in
 * each eye: @per_eye, the layout puts it there */
static bool d3d8_views_ui_wanted(d3d8_video_t *d3d,
      video_frame_info_t *video_info, const char *msg, bool per_eye)
{
   bool ui;
   ui = VIDEO_VIEWS_UI_WANTED(per_eye, d3d->menu && d3d->menu->enabled,
         msg, video_info->statistics_show,
         video_info->widgets_visible);
#ifdef HAVE_MENU
   ui = ui || (per_eye
         && (video_info->menu_st_flags & MENU_ST_FLAG_ALIVE));
#endif
   return ui;
}

/* The second texture stage the UI layer takes, found on first use or
 * in a stereo mode: most sessions never draw views */
static void d3d8_views_init(d3d8_video_t *d3d)
{
   D3DCAPS8 caps;
   memset(&caps, 0, sizeof(caps));
   d3d->views.tried = true;
   d3d->views.layer =
         SUCCEEDED(IDirect3DDevice8_GetDeviceCaps(d3d->dev, &caps))
      && caps.MaxTextureBlendStages >= 2
      && (caps.TextureOpCaps & D3DTEXOPCAPS_MODULATE);
   if (!d3d->views.layer)
      RARCH_LOG("[D3D8] Views drawn without the UI layer: the device "
            "has one texture stage.\n");
}

/* Without a map, whether one would be drawn whole: in anaglyph, and
 * with @ui in each eye once the layer is known missing */
static bool d3d8_views_whole(const d3d8_video_t *d3d, unsigned stereo,
      bool ui)
{
   return stereo == VIDEO_STEREO_MODE_ANAGLYPH
      || (d3d->views.tried && !d3d->views.layer && ui);
}

/* Whether this frame draws its views, with each drawn view's chain
 * picked and the rectangle its first placement takes, in *blend
 * whether into the canvas, and in *fallback whether a map, sent or
 * not, is drawn whole. Drawn whole for anaglyph, whose colours a
 * fixed pipeline can't make, and while the UI would be drawn per eye
 * without the second texture stage its layer takes. */
static bool d3d8_views_setup(d3d8_video_t *d3d,
      video_frame_info_t *video_info, const char *msg, bool *blend,
      bool *fallback, void **chains, video_views_rect_t *rects,
      video_views_picks_t *picks)
{
   bool views, whole;
   const video_views_layout_t *layout = &video_info->views_layout;
   bool offscreen  = video_info->views.num_views && layout->offscreen;
   unsigned stereo = video_info->views_settings.stereo_mode;

   if (     (video_info->views.num_views || stereo != VIDEO_STEREO_MODE_2D)
         && !d3d->views.tried)
      d3d8_views_init(d3d);

   *blend = offscreen
      && layout->stereo_mode == VIDEO_STEREO_MODE_INTERLACED
      && d3d8_vv_target_ensure(d3d, &d3d->views.canvas_target,
            &d3d->views.canvas, layout->canvas_dims);
   /* A frame without the blend modes frees the canvas. */
   if (!offscreen)
      d3d8_vv_target_drop(d3d, &d3d->views.canvas_target,
            &d3d->views.canvas);
   views = video_info->views.num_views
      && (!offscreen || *blend)
      && (d3d->views.layer || !d3d8_views_ui_wanted(d3d, video_info, msg,
               layout->ui_per_eye))
      && video_views_fit_frame(&video_info->views, d3d->views.frame_dims)
      && d3d8_vv_pick_chains(d3d, &d3d->views.chains, &video_info->views,
            layout, true, *blend || !layout->offscreen,
            *blend ? layout->canvas_dims : video_info->dims, chains, rects,
            picks);
   *blend = views && *blend;
   /* Without a map, what one would get */
   whole  = d3d8_views_whole(d3d, stereo, d3d8_views_ui_wanted(d3d,
            video_info, msg,
               stereo == VIDEO_STEREO_MODE_SBS_HALF
            || stereo == VIDEO_STEREO_MODE_SBS_FULL
            || stereo == VIDEO_STEREO_MODE_TOP_BOTTOM));
   *fallback = video_info->views.num_views ? !views : whole;
   if (views && !d3d->views.direct_seen)
   {
      d3d->views.direct_seen = true;
      RARCH_LOG("[D3D8] Views drawn straight from the frame.\n");
   }
   return views;
}

/* Each drawn view of the frame at @frame, @pitch bytes a row, written
 * straight into its own texture: no copy */
static void d3d8_views_write(d3d8_video_t *d3d, const video_views_map_t *map,
      void *const *chains, const void *frame, unsigned pitch, bool rgb32)
{
   unsigned i;
   size_t bpp = rgb32 ? 4 : 2;
   for (i = 0; i < map->num_views; i++)
   {
      D3DLOCKED_RECT lr;
      unsigned y;
      const struct retro_video_view *v = &map->views[i];
      unsigned dims = VIDEO_SCALE_PACK(v->width, v->height);
      if (!chains[i])
         continue;
      if (     !d3d->views.tex[i] || d3d->views.tex_dims[i] != dims
            || d3d->views.tex_rgb32[i] != rgb32)
      {
         if (d3d->views.tex[i])
            IDirect3DTexture8_Release(d3d->views.tex[i]);
         d3d->views.tex[i]      = NULL;
         d3d->views.tex_dims[i] = 0;
         if (FAILED(IDirect3DDevice8_CreateTexture(d3d->dev,
                     next_pow2(v->width), next_pow2(v->height), 1, 0,
                     rgb32 ? D3D8_XRGB8888_FORMAT : D3D8_RGB565_FORMAT,
                     D3DPOOL_MANAGED, &d3d->views.tex[i])))
         {
            d3d->views.tex[i] = NULL;
            continue;
         }
         d3d->views.tex_dims[i]  = dims;
         d3d->views.tex_rgb32[i] = rgb32;
      }
      if (FAILED(IDirect3DTexture8_LockRect(d3d->views.tex[i], 0, &lr,
                  NULL, 0)))
         continue;
      for (y = 0; y < v->height; y++)
         memcpy((uint8_t*)lr.pBits + (size_t)y * lr.Pitch,
               (const uint8_t*)frame + (size_t)(v->y + y) * pitch
               + (size_t)v->x * bpp, (size_t)v->width * bpp);
      IDirect3DTexture8_UnlockRect(d3d->views.tex[i], 0);
   }
}

/* A viewport over @dims */
static void d3d8_views_viewport(d3d8_video_t *d3d, unsigned dims)
{
   D3DVIEWPORT8 vp;
   vp.X      = 0;
   vp.Y      = 0;
   vp.Width  = VIDEO_SCALE_W(dims);
   vp.Height = VIDEO_SCALE_H(dims);
   vp.MinZ   = 0.0f;
   vp.MaxZ   = 1.0f;
   IDirect3DDevice8_SetViewport(d3d->dev, &vp);
}

/* Draws the last frame's views into the back buffer, or through the
 * canvas, whose halves then go to the back buffer's even and odd rows.
 * Leaves the stage and vertex format as the driver's other draws take
 * them. */
static void d3d8_views_render(d3d8_video_t *d3d, DWORD filter)
{
   struct d3d8_views_draw d;
   video_views_rect_t whole;
   LPDIRECT3DSURFACE8 back            = NULL;
   LPDIRECT3DSURFACE8 depth           = NULL;
   LPDIRECT3DDEVICE8 dev              = d3d->dev;
   const video_views_layout_t *layout = &d3d->views.layout;
   bool blend                         = d3d->views.blend;
   unsigned win  = d3d->views.dims;
   unsigned dims = blend ? layout->canvas_dims : win;
   void **chains = d3d->views.drawn;

   d.map            = &d3d->views.map;
   d.filter         = filter;
   d3d->views.alpha = 255;
   IDirect3DDevice8_SetRenderState(dev, D3DRS_ALPHABLENDENABLE, FALSE);
   IDirect3DDevice8_SetRenderState(dev, D3DRS_ZENABLE, FALSE);
   if (blend)
   {
      LPDIRECT3DSURFACE8 surf = NULL;
      IDirect3DDevice8_GetRenderTarget(dev, &back);
      IDirect3DDevice8_GetDepthStencilSurface(dev, &depth);
      IDirect3DTexture8_GetSurfaceLevel(d3d->views.canvas, 0, &surf);
      IDirect3DDevice8_SetRenderTarget(dev, surf, NULL);
      if (surf)
         IDirect3DSurface8_Release(surf);
   }
   d3d8_views_viewport(d3d, dims);
   /* The back buffer was cleared for the frame. */
   if (blend)
      IDirect3DDevice8_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0, 1.0f, 0);

   IDirect3DDevice8_BeginScene(dev);
   d3d8_vv_draw_placements(d3d, &d, layout, chains,
         blend || !layout->offscreen, dims, &d3d->views.picks,
         d3d->views.picks.stocked);
   if (blend)
   {
      /* Even rows from the left half, odd from the right, from the top:
       * the left half whole, then the odd rows over it */
      unsigned y;
      float uv[4];
      int w = (int)VIDEO_SCALE_W(win);
      int h = (int)VIDEO_SCALE_H(win);
      float half = (float)w / (float)VIDEO_SCALE_W(layout->canvas_dims);
      IDirect3DDevice8_EndScene(dev);
      IDirect3DDevice8_SetRenderTarget(dev, back, depth);
      if (back)
         IDirect3DSurface8_Release(back);
      if (depth)
         IDirect3DSurface8_Release(depth);
      d3d8_views_viewport(d3d, win);
      IDirect3DDevice8_BeginScene(dev);
      whole.pos  = 0;
      whole.dims = win;
      uv[0]      = 0.0f;
      uv[1]      = 0.0f;
      uv[2]      = half;
      uv[3]      = 1.0f;
      d3d8_views_sample(d3d, d3d->views.canvas, D3DTEXF_POINT);
      d3d8_views_quad(d3d, &whole, &whole, uv, 0, 0xFFFFFFFF);
      uv[0]      = half;
      uv[2]      = 2.0f * half;
      for (y = 1; y < (unsigned)h; y += 2)
      {
         video_views_rect_t row;
         row.pos  = VIDEO_POS_PACK(0, y);
         row.dims = VIDEO_SCALE_PACK(w, 1);
         uv[1]    = (float)y / (float)h;
         uv[3]    = (float)(y + 1) / (float)h;
         d3d8_views_quad(d3d, &row, &row, uv, 0, 0xFFFFFFFF);
      }
   }
   IDirect3DDevice8_EndScene(dev);
   IDirect3DDevice8_SetTexture(dev, 0, NULL);
   IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_COLOROP,
         D3DTOP_MODULATE);
   IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_COLORARG2,
         D3DTA_DIFFUSE);
   IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_ADDRESSU,
         D3DTADDRESS_BORDER);
   IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_ADDRESSV,
         D3DTADDRESS_BORDER);
   IDirect3DDevice8_SetVertexShader(dev,
         D3DFVF_XYZ | D3DFVF_TEX1 | D3DFVF_DIFFUSE);
}

/* A menu not drawn full screen while views draw: the out viewport is
 * the whole window, so fitted to it here */
static void d3d8_views_menu_viewport(d3d8_video_t *d3d, unsigned dims)
{
   struct video_viewport vp;
   D3DVIEWPORT8 out;
   vp.pos       = 0;
   vp.dims      = 0;
   vp.full_dims = dims;
   video_driver_update_viewport(&vp, false, d3d->keep_aspect, true);
   out.X        = (VIDEO_POS_X(vp.pos) > 0) ? VIDEO_POS_X(vp.pos) : 0;
   out.Y        = (VIDEO_POS_Y(vp.pos) > 0) ? VIDEO_POS_Y(vp.pos) : 0;
   out.Width    = VIDEO_SCALE_W(vp.dims);
   out.Height   = VIDEO_SCALE_H(vp.dims);
   out.MinZ     = 0.0f;
   out.MaxZ     = 1.0f;
   IDirect3DDevice8_SetViewport(d3d->dev, &out);
}

/* Moves UI drawing into the UI layer, laid out at one eye's size, its
 * sources premultiplied by the second texture stage */
static void d3d8_views_ui_begin(d3d8_video_t *d3d,
      video_frame_info_t *video_info)
{
   LPDIRECT3DSURFACE8 surf = NULL;
   LPDIRECT3DDEVICE8 dev   = d3d->dev;
   unsigned ui_dims        = video_info->views_layout.ui_dims;

   IDirect3DDevice8_GetRenderTarget(dev, &d3d->views.back);
   IDirect3DDevice8_GetDepthStencilSurface(dev, &d3d->views.depth);
   IDirect3DTexture8_GetSurfaceLevel(d3d->views.ui, 0, &surf);
   IDirect3DDevice8_SetRenderTarget(dev, surf, NULL);
   if (surf)
      IDirect3DSurface8_Release(surf);
   d3d8_views_viewport(d3d, ui_dims);
   IDirect3DDevice8_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0, 1.0f, 0);
   /* Menus and widgets size from video_info->dims, fonts from
    * vp.full_dims. */
   video_views_ui_enter(&d3d->views.saved, &video_info->dims,
         &d3d->vp.full_dims, ui_dims);
   IDirect3DDevice8_SetTextureStageState(dev, 1, D3DTSS_COLOROP,
         D3DTOP_MODULATE);
   IDirect3DDevice8_SetTextureStageState(dev, 1, D3DTSS_COLORARG1,
         D3DTA_CURRENT);
   IDirect3DDevice8_SetTextureStageState(dev, 1, D3DTSS_COLORARG2,
         D3DTA_CURRENT | D3DTA_ALPHAREPLICATE);
   IDirect3DDevice8_SetTextureStageState(dev, 1, D3DTSS_ALPHAOP,
         D3DTOP_SELECTARG1);
   IDirect3DDevice8_SetTextureStageState(dev, 1, D3DTSS_ALPHAARG1,
         D3DTA_CURRENT);
   d3d->views.ui_pass = true;
}

/* Back onto the back buffer, and the UI layer into each eye's area */
static void d3d8_views_ui_end(d3d8_video_t *d3d,
      video_frame_info_t *video_info)
{
   unsigned a;
   float uv[4];
   LPDIRECT3DDEVICE8 dev              = d3d->dev;
   const video_views_layout_t *layout = &video_info->views_layout;
   /* Only full side by side places it unscaled. */
   DWORD filter = (layout->stereo_mode == VIDEO_STEREO_MODE_SBS_FULL)
      ? D3DTEXF_POINT : D3DTEXF_LINEAR;

   d3d->views.ui_pass = false;
   IDirect3DDevice8_SetTextureStageState(dev, 1, D3DTSS_COLOROP,
         D3DTOP_DISABLE);
   IDirect3DDevice8_SetTextureStageState(dev, 1, D3DTSS_ALPHAOP,
         D3DTOP_DISABLE);
   video_views_ui_leave(&d3d->views.saved, &video_info->dims,
         &d3d->vp.full_dims);
   IDirect3DDevice8_SetRenderTarget(dev, d3d->views.back, d3d->views.depth);
   if (d3d->views.back)
      IDirect3DSurface8_Release(d3d->views.back);
   if (d3d->views.depth)
      IDirect3DSurface8_Release(d3d->views.depth);
   d3d->views.back  = NULL;
   d3d->views.depth = NULL;

   d3d8_views_viewport(d3d, video_info->dims);
   IDirect3DDevice8_SetRenderState(dev, D3DRS_ZENABLE, FALSE);
   IDirect3DDevice8_SetRenderState(dev, D3DRS_ALPHABLENDENABLE, TRUE);
   IDirect3DDevice8_SetRenderState(dev, D3DRS_SRCBLEND, D3DBLEND_ONE);
   IDirect3DDevice8_SetRenderState(dev, D3DRS_DESTBLEND,
         D3DBLEND_INVSRCALPHA);
   d3d8_views_sample(d3d, d3d->views.ui, filter);
   IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_ALPHAOP,
         D3DTOP_SELECTARG1);
   IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_ALPHAARG1,
         D3DTA_TEXTURE);
   uv[0] = 0.0f;
   uv[1] = 0.0f;
   uv[2] = 1.0f;
   uv[3] = 1.0f;
   IDirect3DDevice8_BeginScene(dev);
   for (a = 0; a < layout->num_areas; a++)
      d3d8_views_quad(d3d, &layout->areas[a], &layout->areas[a], uv, 0,
            0xFFFFFFFF);
   IDirect3DDevice8_EndScene(dev);
   IDirect3DDevice8_SetRenderState(dev, D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
   IDirect3DDevice8_SetRenderState(dev, D3DRS_ALPHABLENDENABLE, FALSE);
   IDirect3DDevice8_SetTexture(dev, 0, NULL);
   IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_COLOROP,
         D3DTOP_MODULATE);
   IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_COLORARG2,
         D3DTA_DIFFUSE);
   IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_ADDRESSU,
         D3DTADDRESS_BORDER);
   IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_ADDRESSV,
         D3DTADDRESS_BORDER);
   IDirect3DDevice8_SetVertexShader(dev,
         D3DFVF_XYZ | D3DFVF_TEX1 | D3DFVF_DIFFUSE);
   IDirect3DDevice8_SetViewport(dev, &d3d->out_vp);
}

static void d3d8_set_view_count(void *data, unsigned count)
{
   unsigned i;
   d3d8_video_t *d3d = (d3d8_video_t*)data;
   if (!d3d)
      return;
   d3d->views.chains.count = MIN(count, RETRO_VIDEO_VIEWS_MAX);
   for (i = d3d->views.chains.count; i < RETRO_VIDEO_VIEWS_MAX; i++)
      d3d->views.chains.stock[i] = NULL;
}
#endif

static bool d3d8_frame(void *data, const void *frame,
      unsigned dims,
      uint64_t frame_count, unsigned pitch,
      const char *msg, video_frame_info_t *video_info)
{
   unsigned frame_width = VIDEO_SCALE_W(dims);
   unsigned frame_height = VIDEO_SCALE_H(dims);
   D3DVIEWPORT8 screen_vp;
#ifdef HAVE_OVERLAY
   unsigned i                          = 0;
#endif
   d3d8_video_t *d3d                    = (d3d8_video_t*)data;
   unsigned width                      = VIDEO_SCALE_W(video_info->dims);
   unsigned height                     = VIDEO_SCALE_H(video_info->dims);
   struct font_params *osd_params      = (struct font_params*)
      &video_info->osd_stat_params;
   const char *stat_text               = video_info->stat_text;
   bool statistics_show                = video_info->statistics_show;
   unsigned black_frame_insertion      = video_info->black_frame_insertion;
#ifdef HAVE_GFX_WIDGETS
   bool widgets_active                 = video_info->widgets_active;
#endif
#ifdef HAVE_MENU
   bool menu_is_alive                  = (video_info->menu_st_flags & MENU_ST_FLAG_ALIVE) ? true : false;
#endif
   bool views_per_eye                  = false;
   bool redraw                         = false;
   bool held                           = false;
#ifdef D3D8_VIEWS
   void *view_chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t view_rects[RETRO_VIDEO_VIEWS_MAX];
   video_views_picks_t view_picks;
   bool views                          = false;
   bool views_blend                    = false;
   bool views_fallback                 = false;
   bool views_ui                       = false;
#endif

#ifndef _XBOX
   d3d->read_recording = video_info->gpu_recording;
   if (!d3d->read_recording && d3d->read_surface)
   {
      IDirect3DSurface8_Release(d3d->read_surface);
      d3d->read_surface = NULL;
   }
#endif
#ifdef D3D8_VIEWS
   /* Drawn again from the views' textures when it moved them */
   redraw = !frame && d3d->views.active && !d3d->needs_restore
         && dims == d3d->views.frame_dims
         && !video_views_layout_same(&video_info->views_layout,
               &d3d->views.layout);
#endif
   if (!frame && !redraw && !video_info->frame_repeat)
      return true;

   /* We cannot recover in fullscreen. */
   if (d3d->needs_restore)
   {
#ifndef _XBOX
      HWND window = win32_get_window();
      if (IsIconic(window))
      {
         video_info->frame_not_consumed = true;
         return true;
      }
#endif

      if (!d3d8_restore(d3d))
      {
         RARCH_ERR("[D3D8] Failed to restore.\n");
         return false;
      }
   }

   /* No frame, but the last one asked for again: from the texture, unless
    * the core has it or the views left it where it was pushed */
   if (!frame && !redraw)
   {
      d3d8_renderchain_t *chain = (d3d8_renderchain_t*)d3d->renderchain_data;
      if (     !chain || !chain->content_dims || chain->lent
            || (chain->held && (chain->held_off
                  || chain->held_pitch != chain->lent_pitch)))
         return true;
      frame_width  = VIDEO_SCALE_W(chain->content_dims);
      frame_height = VIDEO_SCALE_H(chain->content_dims);
      held         = true;
   }

#ifdef D3D8_VIEWS
   d3d->views.frame_dims = dims;
   views = d3d8_views_setup(d3d, video_info, msg, &views_blend,
         &views_fallback, view_chains, view_rects, &view_picks);
   /* The out viewport is the whole window while views draw. */
   if (views != d3d->views.active)
   {
      d3d->views.active  = views;
      d3d->should_resize = true;
   }
   if (!video_views_chains_behind(&d3d->views.chains, &video_info->views))
      retro_atomic_store_release_int(&d3d->views.fallback,
            views_fallback ? 1 : 0);
   /* As the main thread laid the UI out: overlays are hidden. */
   views_per_eye = video_views_ui_per_eye(&video_info->views,
         &video_info->views_layout, true);
   /* Nothing to draw the frame whole from */
   if (!frame && !views && !held)
      return true;
#endif

   if (d3d->should_resize)
   {
      d3d8_set_viewport(d3d, VIDEO_SCALE_PACK(width, height),
#ifdef D3D8_VIEWS
            d3d->views.active,
#else
            false,
#endif
            true);
      d3d->should_resize = false;
   }

   /* render_chain() only clears out viewport,
    * clear out everything. */
   screen_vp.X      = 0;
   screen_vp.Y      = 0;
   screen_vp.MinZ   = 0;
   screen_vp.MaxZ   = 1;
   screen_vp.Width  = width;
   screen_vp.Height = height;
   IDirect3DDevice8_SetViewport(d3d->dev, (D3DVIEWPORT8*)&screen_vp);
   IDirect3DDevice8_Clear(d3d->dev, 0, 0, D3DCLEAR_TARGET, 0, 1, 0);

#ifdef D3D8_VIEWS
   /* Each view of the frame written straight into its own texture, the
    * frame itself not at all */
   if (views)
   {
      unsigned v;
      settings_t *settings = config_get_ptr();
      d3d->views.map       = video_info->views;
      video_views_layout_copy(&d3d->views.layout,
            &video_info->views_layout);
      d3d->views.dims      = video_info->dims;
      d3d->views.blend     = views_blend;
      for (v = 0; v < RETRO_VIDEO_VIEWS_MAX; v++)
         d3d->views.drawn[v] = view_chains[v];
      d3d->views.picks     = view_picks;
      if (d3d->renderchain_data)
      {
         d3d8_renderchain_t *chain =
            (d3d8_renderchain_t*)d3d->renderchain_data;
         bool locked        = false;
         unsigned src_pitch = pitch;
         if (frame)
         {
            const uint8_t *src = d3d8_sw_fb_read_begin(chain, frame,
                  &src_pitch, &locked);
            d3d8_views_write(d3d, &video_info->views, view_chains, src,
                  src_pitch, d3d->video_info.rgb32);
         }
         d3d8_sw_fb_read_end(chain, frame, frame_width, frame_height,
               pitch, locked);
      }
      d3d8_views_render(d3d,
            settings->bools.video_smooth ? D3DTEXF_LINEAR : D3DTEXF_POINT);
   }
   else
#endif
   d3d8_render(d3d, d3d->dev, (d3d8_renderchain_t*)d3d->renderchain_data, frame,
            frame_width, frame_height,
            pitch, d3d->dev_rotation, video_info);

   if (black_frame_insertion && !d3d->menu->enabled)
   {
      unsigned n;
      for (n = 0; n < video_info->black_frame_insertion; ++n)
      {
         if (IDirect3DDevice8_Present(d3d->dev, NULL, NULL, NULL, NULL)
               == D3DERR_DEVICELOST)
            return true;
         if (d3d->needs_restore)
            return true;
         IDirect3DDevice8_Clear(d3d->dev, 0, 0, D3DCLEAR_TARGET, 0, 1, 0);
      }
   }

#ifdef D3D8_VIEWS
   /* As the main thread laid the UI out, also in a frame drawn whole:
    * it lays out later frames whole once it reads the fallback. */
   if (!views_per_eye)
      d3d8_vv_target_drop(d3d, &d3d->views.ui_target, &d3d->views.ui);
   views_ui = d3d->views.layer
      && d3d8_views_ui_wanted(d3d, video_info, msg, views_per_eye)
      && d3d8_vv_target_ensure(d3d, &d3d->views.ui_target,
            &d3d->views.ui, video_info->views_layout.ui_dims);
   if (views_ui)
   {
      d3d8_views_ui_begin(d3d, video_info);
      width            = VIDEO_SCALE_W(video_info->dims);
      height           = VIDEO_SCALE_H(video_info->dims);
      screen_vp.Width  = width;
      screen_vp.Height = height;
   }
#endif

#ifdef HAVE_MENU
   if (d3d->menu && d3d->menu->enabled)
   {
      d3d8_set_world(d3d->dev, (const D3DMATRIX*)&d3d8_ortho);
#ifdef D3D8_VIEWS
      if (views || views_ui)
         d3d8_views_menu_viewport(d3d, video_info->dims);
#endif
      d3d8_overlay_render(d3d, width, height, d3d->menu, false);

      IDirect3DDevice8_SetStreamSource(d3d->dev,
            0, d3d->menu_display.buffer, sizeof(Vertex));

      IDirect3DDevice8_SetViewport(d3d->dev, (D3DVIEWPORT8*)&screen_vp);
      menu_driver_frame(menu_is_alive, video_info);
   }
   else if (statistics_show)
   {
      if (osd_params)
         font_driver_render_msg(d3d, stat_text, video_info->stat_text_len,
               (const struct font_params*)osd_params, NULL);
   }
#endif

#ifdef HAVE_OVERLAY
   /* Touch overlays would straddle both eyes. */
   if (d3d->overlays_enabled && !views_per_eye)
   {
      d3d8_set_world(d3d->dev, (const D3DMATRIX*)&d3d8_ortho);
      for (i = 0; i < d3d->overlays_size; i++)
         d3d8_overlay_render(d3d, width, height, &d3d->overlays[i], true);
   }
#endif

#ifdef HAVE_GFX_WIDGETS
   /* Widget overlay (notifications, FPS counter, fast-forward
    * indicator, achievement popups, load-progress bars, etc.).
    *
    * Widgets are drawn in screen-space using the same gfx_display
    * ctx the menu uses, so all the prep here mirrors the
    * pre-menu_driver_frame setup above:
    *   - bind the menu_display vertex buffer
    *   - full-screen viewport (widgets are positioned in screen
    *     pixels, not in the game viewport)
    *   - alpha blend on so semi-transparent widget panels
    *     composite over the framebuffer (overlay_render disables
    *     alpha blending on the way out, so we re-enable it here)
    *   - FVF reset defensively in case the overlay or renderchain
    *     left a different format bound
    *
    * gfx_widgets_frame ultimately calls gfx_display_d3d8_draw and
    * d3d8_font_render_line, both of which wrap their own
    * BeginScene/EndScene around each DrawPrimitiveUP, so we
    * deliberately don't add an outer scene-wrap here. */
   if (widgets_active)
   {
      IDirect3DDevice8_SetStreamSource(d3d->dev,
            0, d3d->menu_display.buffer, sizeof(Vertex));
      IDirect3DDevice8_SetViewport(d3d->dev, (D3DVIEWPORT8*)&screen_vp);
      IDirect3DDevice8_SetRenderState(d3d->dev,
            D3DRS_SRCBLEND,         D3D8_BLEND_SRC(d3d));
      IDirect3DDevice8_SetRenderState(d3d->dev,
            D3DRS_DESTBLEND,        D3DBLEND_INVSRCALPHA);
      IDirect3DDevice8_SetRenderState(d3d->dev,
            D3DRS_ALPHABLENDENABLE, TRUE);
      IDirect3DDevice8_SetVertexShader(d3d->dev,
            D3DFVF_XYZ | D3DFVF_TEX1 | D3DFVF_DIFFUSE);
      gfx_widgets_frame(video_info);
   }
#endif

   if (msg && *msg)
   {
      IDirect3DDevice8_SetViewport(d3d->dev, (D3DVIEWPORT8*)&screen_vp);
      /* d3d8_font_render_msg wraps its own BeginScene/EndScene
       * around each DrawPrimitiveUP, matching the per-draw scene
       * convention used by gfx_display_d3d8_draw. */
      font_driver_render_msg(d3d, msg, strlen(msg), NULL, NULL);
   }

#ifdef D3D8_VIEWS
   if (views_ui)
      d3d8_views_ui_end(d3d, video_info);
#endif

   video_driver_update_title(NULL);
   IDirect3DDevice8_Present(d3d->dev, NULL, NULL, NULL, NULL);

   return true;
}

static bool d3d8_set_shader(void *data,
      enum rarch_shader_type type, const char *path)
{
   return false;
}

#ifndef _XBOX
/* A presented back buffer holds nothing, so the last frame - or its
 * views - is drawn again to be read; the menu and messages are not.
 * Nothing is presented: the next frame clears it. */
static LPDIRECT3DSURFACE8 d3d8_read_draw(d3d8_video_t *d3d)
{
   LPDIRECT3DSURFACE8 back = NULL;
   d3d8_renderchain_t *chain;

   if (     !d3d || !d3d->dev
         || !(chain = (d3d8_renderchain_t*)d3d->renderchain_data)
         || FAILED(IDirect3DDevice8_GetBackBuffer(d3d->dev, 0,
               D3DBACKBUFFER_TYPE_MONO, &back)))
      return NULL;
   IDirect3DDevice8_Clear(d3d->dev, 0, NULL, D3DCLEAR_TARGET, 0, 1.0f, 0);
#ifdef D3D8_VIEWS
   if (d3d->views.active)
   {
      settings_t *settings = config_get_ptr();
      d3d8_views_render(d3d,
            settings->bools.video_smooth ? D3DTEXF_LINEAR : D3DTEXF_POINT);
   }
   else
#endif
   {
      d3d8_set_world(d3d->dev, (const D3DMATRIX*)&d3d->mvp_rotate);
      d3d8_draw_frame(d3d, d3d->dev, chain);
   }
   return back;
}

/* Read the output viewport for screenshots or recording: D3D8 reads back
 * no render target but by a copy into system memory. */
static bool d3d8_read_viewport_internal(void *data, uint8_t *buffer,
      bool is_idle, bool bgrx)
{
   D3DSURFACE_DESC desc;
   D3DLOCKED_RECT lr;
   LPDIRECT3DSURFACE8 back = NULL;
   LPDIRECT3DSURFACE8 surf = NULL;
   d3d8_video_t *d3d       = (d3d8_video_t*)data;
   bool ok                 = false;

   if (!(back = d3d8_read_draw(d3d)))
      return false;
   if (FAILED(IDirect3DSurface8_GetDesc(back, &desc)))
      goto end;
   /* Recording consumes one image per frame. Only its layout matters,
    * since LockRect supplies the current pitch. */
   surf = d3d->read_surface;
   if (!surf || d3d->read_width != desc.Width
         || d3d->read_height != desc.Height || d3d->read_format != desc.Format)
   {
      if (surf)
         IDirect3DSurface8_Release(surf);
      d3d->read_surface = NULL;
      if (FAILED(IDirect3DDevice8_CreateImageSurface(d3d->dev,
                  desc.Width, desc.Height, desc.Format, &surf)))
         goto end;
      d3d->read_surface = surf;
      d3d->read_width   = desc.Width;
      d3d->read_height  = desc.Height;
      d3d->read_format  = desc.Format;
   }
   if (     SUCCEEDED(IDirect3DDevice8_CopyRects(d3d->dev, back, NULL, 0,
               surf, NULL))
         && SUCCEEDED(IDirect3DSurface8_LockRect(surf, &lr, NULL,
               D3DLOCK_READONLY)))
   {
      unsigned w   = d3d->out_vp.Width;
      unsigned h   = d3d->out_vp.Height;
      bool wide    = desc.Format == D3DFMT_X8R8G8B8
                  || desc.Format == D3DFMT_A8R8G8B8;
      ok = d3d_read_locked_pixels(buffer, lr.pBits, lr.Pitch,
            desc.Width, desc.Height, d3d->out_vp.X, d3d->out_vp.Y,
            w, h, wide, bgrx);
      IDirect3DSurface8_UnlockRect(surf);
   }
end:
   if (d3d->read_surface && (!ok || !d3d->read_recording))
   {
      IDirect3DSurface8_Release(d3d->read_surface);
      d3d->read_surface = NULL;
   }
   IDirect3DSurface8_Release(back);
   return ok;
}

static bool d3d8_read_viewport(void *data, uint8_t *buffer, bool is_idle)
{
   return d3d8_read_viewport_internal(data, buffer, is_idle, false);
}

static bool d3d8_read_viewport_bgrx(void *data, uint8_t *buffer,
      bool is_idle, bool *bottom_up)
{
   *bottom_up = false;
   return d3d8_read_viewport_internal(data, buffer, is_idle, true);
}

/* A screenshot's rows, read where D3D8 put them. It has no query to ask
 * whether the GPU is there, so the copy waits for it. */
typedef struct
{
   LPDIRECT3DSURFACE8 surf;
   D3DLOCKED_RECT lock;
} d3d8_screenshot_t;

/* There from the start: this is for release() on the driver's thread */
static bool d3d8_screenshot_poll(void *handle, bool block)
{
   (void)handle;
   (void)block;
   return true;
}

static const void *d3d8_screenshot_wait(void *handle, ptrdiff_t *pitch)
{
   d3d8_screenshot_t *shot = (d3d8_screenshot_t*)handle;
   *pitch                  = (ptrdiff_t)shot->lock.Pitch;
   return shot->lock.pBits;
}

static void d3d8_screenshot_release(void *handle)
{
   d3d8_screenshot_t *shot = (d3d8_screenshot_t*)handle;
   if (shot->lock.pBits)
      IDirect3DSurface8_UnlockRect(shot->surf);
   if (shot->surf)
      IDirect3DSurface8_Release(shot->surf);
   free(shot);
}

static bool d3d8_read_viewport_begin(void *data, video_readback_t *rb,
      bool hdr)
{
   D3DSURFACE_DESC desc;
   RECT rect;
   POINT at;
   LPDIRECT3DSURFACE8 back = NULL;
   d3d8_video_t *d3d       = (d3d8_video_t*)data;
   d3d8_screenshot_t *shot = NULL;
   unsigned width          = 0;
   unsigned height         = 0;

   (void)hdr;
   if (     !d3d || !d3d->dev
         || FAILED(IDirect3DDevice8_GetBackBuffer(d3d->dev, 0,
               D3DBACKBUFFER_TYPE_MONO, &back)))
      return false;
   if (     SUCCEEDED(IDirect3DSurface8_GetDesc(back, &desc))
         && (  desc.Format == D3DFMT_X8R8G8B8
            || desc.Format == D3DFMT_A8R8G8B8))
   {
      rect.left   = (LONG)MIN(d3d->out_vp.X, desc.Width);
      rect.top    = (LONG)MIN(d3d->out_vp.Y, desc.Height);
      rect.right  = (LONG)MIN(d3d->out_vp.X + d3d->out_vp.Width, desc.Width);
      rect.bottom = (LONG)MIN(d3d->out_vp.Y + d3d->out_vp.Height,
            desc.Height);
      width       = (unsigned)(rect.right - rect.left);
      height      = (unsigned)(rect.bottom - rect.top);
   }
   IDirect3DSurface8_Release(back);
   if (     !width || !height
         || !(shot = (d3d8_screenshot_t*)calloc(1, sizeof(*shot))))
      return false;
   at.x = 0;
   at.y = 0;
   if (     SUCCEEDED(IDirect3DDevice8_CreateImageSurface(d3d->dev,
                  width, height, desc.Format, &shot->surf))
         && (back = d3d8_read_draw(d3d)))
   {
      if (     FAILED(IDirect3DDevice8_CopyRects(d3d->dev, back, &rect, 1,
                  shot->surf, &at))
            || FAILED(IDirect3DSurface8_LockRect(shot->surf, &shot->lock,
                  NULL, D3DLOCK_READONLY)))
         shot->lock.pBits = NULL;
      IDirect3DSurface8_Release(back);
   }
   if (!shot->lock.pBits)
   {
      d3d8_screenshot_release(shot);
      return false;
   }
   rb->handle       = shot;
   rb->poll         = d3d8_screenshot_poll;
   rb->wait         = d3d8_screenshot_wait;
   rb->wait_hdr     = NULL;
   rb->release      = d3d8_screenshot_release;
   rb->dims         = VIDEO_SCALE_PACK(width, height);
   rb->holds_driver = true;
   return true;
}
#endif

static void d3d8_set_menu_texture_frame(void *data,
      const void *frame, bool rgb32, unsigned dims,
      float alpha)
{
   D3DLOCKED_RECT d3dlr;
   d3d8_video_t *d3d = (d3d8_video_t*)data;

   if (!d3d || !d3d->menu)
      return;

   if (    !d3d->menu->tex                  ||
            d3d->menu->tex_dims != dims                  ||
            d3d->menu_tex_rgb32 != rgb32)
   {
      LPDIRECT3DTEXTURE8 tex = d3d->menu->tex;
      if (tex)
         IDirect3DTexture8_Release(tex);

      /* RGUI sends 16bpp ARGB4444 (the d3d8 case in RGUI's pixel
       * format dispatcher selects argb32_to_argb4444), so we can
       * upload it byte-for-byte into a D3DFMT_A4R4G4B4 texture and
       * skip the per-pixel CPU expansion to ARGB8888 the previous
       * implementation did every frame.  The rgb32 path is preserved
       * for callers that hand us 32bpp data; in current practice no
       * such caller exists, but the API contract supports it. */
      d3d->menu->tex = d3d8_texture_new(d3d->dev,
            VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), 1,
            0, rgb32 ? D3D8_ARGB8888_FORMAT : D3D8_ARGB4444_FORMAT,
            D3DPOOL_MANAGED, 0, 0, 0, NULL, NULL, false);

      if (!d3d->menu->tex)
         return;

      d3d->menu->tex_dims       = dims;
      d3d->menu_tex_rgb32       = rgb32;
#ifdef _XBOX
      d3d->menu->tex_coords [2] = VIDEO_SCALE_W(dims);
      d3d->menu->tex_coords[3]  = VIDEO_SCALE_H(dims);
#endif
   }

   d3d->menu->alpha_mod = alpha;

   {
      LPDIRECT3DTEXTURE8 tex = d3d->menu->tex;
      if (IDirect3DTexture8_LockRect(tex,
               0, &d3dlr, NULL, D3DLOCK_NOSYSLOCK) == D3D_OK)
      {
         unsigned h;

         if (rgb32)
         {
            uint8_t        *dst = (uint8_t*)d3dlr.pBits;
            const uint32_t *src = (const uint32_t*)frame;

            for (h = 0; h < VIDEO_SCALE_H(dims); h++, dst += d3dlr.Pitch, src += VIDEO_SCALE_W(dims))
            {
               memcpy(dst, src, VIDEO_SCALE_W(dims) * sizeof(uint32_t));
               memset(dst + VIDEO_SCALE_W(dims) * sizeof(uint32_t), 0,
                     d3dlr.Pitch - VIDEO_SCALE_W(dims) * sizeof(uint32_t));
            }
         }
         else
         {
            /* Direct ARGB4444 upload.  The bit layout produced by
             * argb32_to_argb4444 (host-endian uint16_t with A in bits
             * 15..12, R 11..8, G 7..4, B 3..0) matches D3DFMT_A4R4G4B4
             * exactly: D3D reads the locked memory as host-endian
             * 16-bit units with the same bit assignments, so the same
             * source bytes work on LE PC and LE Original Xbox (NV2A
             * via D3DFMT_LIN_*) without a byte swap. */
            uint8_t        *dst = (uint8_t*)d3dlr.pBits;
            const uint8_t  *src = (const uint8_t*)frame;
            unsigned src_pitch  = VIDEO_SCALE_W(dims) * sizeof(uint16_t);
            unsigned row_bytes  = VIDEO_SCALE_W(dims) * sizeof(uint16_t);

            for (h = 0; h < VIDEO_SCALE_H(dims); h++, dst += d3dlr.Pitch, src += src_pitch)
            {
               memcpy(dst, src, row_bytes);
               if (d3dlr.Pitch > (int)row_bytes)
                  memset(dst + row_bytes, 0, d3dlr.Pitch - row_bytes);
            }
         }

         IDirect3DTexture8_UnlockRect(tex, 0);
      }
   }
}

static void d3d8_set_menu_texture_enable(void *data,
      bool state, bool full_screen)
{
   d3d8_video_t *d3d = (d3d8_video_t*)data;

   if (!d3d || !d3d->menu)
      return;

   d3d->menu->enabled            = state;
   d3d->menu->fullscreen         = full_screen;
}

static void d3d8_video_texture_load_d3d(
      struct d3d8_texture_info *info,
      uintptr_t *id)
{
   D3DLOCKED_RECT d3dlr;
   unsigned usage            = 0;
   d3d8_video_t *d3d         = (d3d8_video_t*)info->userdata;
   struct texture_image *ti  = (struct texture_image*)info->data;
   LPDIRECT3DTEXTURE8 tex    = (LPDIRECT3DTEXTURE8)d3d8_texture_new(d3d->dev,
               ti->width, ti->height, 0,
               usage, D3D8_ARGB8888_FORMAT,
               D3DPOOL_MANAGED, 0, 0, 0,
               NULL, NULL, false);

   if (!tex)
      return;

   if (IDirect3DTexture8_LockRect(tex, 0, &d3dlr, NULL, D3DLOCK_NOSYSLOCK) ==
         D3D_OK)
   {
      unsigned i;
      uint32_t       *dst = (uint32_t*)(d3dlr.pBits);
      const uint32_t *src = ti->pixels;
      unsigned      pitch = d3dlr.Pitch >> 2;

      for (i = 0; i < ti->height; i++, dst += pitch, src += ti->width)
         memcpy(dst, src, ti->width << 2);
      IDirect3DTexture8_UnlockRect(tex, 0);
   }

   *id = (uintptr_t)tex;
}

#ifdef HAVE_THREADS
static uintptr_t d3d8_video_texture_load_wrap_d3d(void *data)
{
   uintptr_t id = 0;
   struct d3d8_texture_info *info = (struct d3d8_texture_info*)data;
   if (!info)
      return 0;
   d3d8_video_texture_load_d3d(info, &id);
   return id;
}
#endif

/* Same-size contents into a texture d3d8_load_texture made. The
 * texture is in the managed pool, so locking it writes the runtime's
 * system copy without waiting on the GPU and the runtime uploads it at
 * the next use: a streaming surface keeps one texture instead of
 * creating and releasing one a frame. */
static bool d3d8_update_texture_internal(uintptr_t id,
      const struct texture_image *ti)
{
   D3DLOCKED_RECT     d3dlr;
   D3DSURFACE_DESC    desc;
   LPDIRECT3DTEXTURE8 tex = (LPDIRECT3DTEXTURE8)id;
   unsigned i, pitch;
   uint32_t       *dst;
   const uint32_t *src;

   if (     !tex || !ti || !ti->pixels || ti->pix10
         || FAILED(IDirect3DTexture8_GetLevelDesc(tex, 0, &desc))
         || desc.Width != ti->width || desc.Height != ti->height
         || FAILED(IDirect3DTexture8_LockRect(tex, 0, &d3dlr, NULL,
               D3DLOCK_NOSYSLOCK)))
      return false;
   dst   = (uint32_t*)d3dlr.pBits;
   src   = ti->pixels;
   pitch = d3dlr.Pitch >> 2;
   for (i = 0; i < ti->height; i++, dst += pitch, src += ti->width)
      memcpy(dst, src, ti->width << 2);
   IDirect3DTexture8_UnlockRect(tex, 0);
   return true;
}

#ifdef HAVE_THREADS
struct d3d8_update_cmd
{
   const struct texture_image *ti;
   uintptr_t                   id;
};

static uintptr_t d3d8_update_texture_wrap(void *data)
{
   struct d3d8_update_cmd *cmd = (struct d3d8_update_cmd*)data;
   return d3d8_update_texture_internal(cmd->id, cmd->ti) ? cmd->id : 0;
}
#endif

static enum video_texture_update d3d8_update_texture(void *video_data,
      uintptr_t id, const struct texture_image *ti, bool threaded)
{
   (void)video_data;
#ifdef HAVE_THREADS
   if (threaded)
   {
      struct d3d8_update_cmd cmd;
      cmd.ti = ti;
      cmd.id = id;
      return (video_thread_texture_handle(&cmd,
            d3d8_update_texture_wrap) != 0)
            ? VIDEO_TEXTURE_UPDATE_DONE : VIDEO_TEXTURE_UPDATE_REFUSED;
   }
#endif
   return (d3d8_update_texture_internal(id, ti))
      ? VIDEO_TEXTURE_UPDATE_DONE : VIDEO_TEXTURE_UPDATE_REFUSED;
}

static uintptr_t d3d8_load_texture(void *video_data, void *data,
      bool threaded, enum texture_filter_type filter_type)
{
   struct d3d8_texture_info info;
   uintptr_t id  = 0;

   info.userdata = video_data;
   info.data     = data;
   info.type     = filter_type;

#ifdef HAVE_THREADS
   if (threaded)
      return video_thread_texture_handle(&info,
            d3d8_video_texture_load_wrap_d3d);
#endif

   d3d8_video_texture_load_d3d(&info, &id);
   return id;
}

#ifdef HAVE_THREADS
static uintptr_t d3d8_video_texture_unload_wrap_d3d(void *data)
{
   uintptr_t id = (uintptr_t)data;
   if (id)
   {
      LPDIRECT3DTEXTURE8 texid = (LPDIRECT3DTEXTURE8)id;
      IDirect3DTexture8_Release(texid);
   }
   return 0;
}
#endif

static void d3d8_unload_texture(void *data, bool threaded,
      uintptr_t id)
{
   LPDIRECT3DTEXTURE8 texid;
   if (!id)
	   return;

   /* Dispatch Release to the video thread when threaded video is
    * active, so it is serialised with any pending draw calls
    * that may still reference this texture.  Matches the
    * threading pattern already used by d3d8_load_texture
    * above. */
#ifdef HAVE_THREADS
   if (threaded)
   {
      video_thread_texture_handle((void*)id,
            d3d8_video_texture_unload_wrap_d3d);
      return;
   }
#endif

   texid = (LPDIRECT3DTEXTURE8)id;
   IDirect3DTexture8_Release(texid);
}

static void d3d8_set_video_mode(void *data,
      unsigned dims,
      bool fullscreen)
{
#ifndef _XBOX
   d3d8_video_t *d3d = (d3d8_video_t*)data;
   if (!win32_window_set_fullscreen(dims, fullscreen))
      video_driver_modify_disp_flags(VIDEO_FLAG_DRIVER_REINIT, 0);
   else
      d3d->video_info.fullscreen = fullscreen;
#endif
}

static uint32_t d3d8_get_flags(void *data)
{
   uint32_t             flags = 0;
#ifdef D3D8_VIEWS
   d3d8_video_t *d3d          = (d3d8_video_t*)data;
#endif

#ifndef _XBOX
   if (win32_fullscreen_in_place())
      BIT32_SET(flags, GFX_CTX_FLAGS_FULLSCREEN_IN_PLACE);
#endif
   BIT32_SET(flags, GFX_CTX_FLAGS_BLACK_FRAME_INSERTION);
   BIT32_SET(flags, GFX_CTX_FLAGS_MENU_FRAME_FILTERING);
#ifdef D3D8_VIEWS
   if (d3d && retro_atomic_load_acquire_int(&d3d->views.allowed))
      BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS);
   if (d3d && retro_atomic_load_acquire_int(&d3d->views.fallback))
      BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK);
#endif

   return flags;
}

/* --- GPU-native BCn compressed-texture upload --- */
/* Direct3D 8 samples DXT1/DXT3/DXT5 == BC1/BC2/BC3. */
static D3DFORMAT d3d8_bc_to_d3dfmt(enum texture_gpu_format fmt)
{
   switch (fmt)
   {
      case TEXTURE_GPU_FORMAT_BC1: return D3DFMT_DXT1;
      case TEXTURE_GPU_FORMAT_BC2: return D3DFMT_DXT3;
      case TEXTURE_GPU_FORMAT_BC3: return D3DFMT_DXT5;
      default:                     break;
   }
   return D3DFMT_UNKNOWN;
}

static bool d3d8_supports_texture_format(void *data,
      enum texture_gpu_format fmt)
{
   d3d8_video_t *d3d = (d3d8_video_t*)data;
   D3DFORMAT     f   = d3d8_bc_to_d3dfmt(fmt);
   if (!d3d || !d3d->d3d8 || f == D3DFMT_UNKNOWN)
      return false;
   return SUCCEEDED(IDirect3D8_CheckDeviceFormat(d3d->d3d8,
         D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8,
         0, D3DRTYPE_TEXTURE, f));
}

static uintptr_t d3d8_load_texture_compressed(void *data,
      const struct texture_compressed *tc, bool threaded,
      enum texture_filter_type filter_type)
{
   d3d8_video_t      *d3d   = (d3d8_video_t*)data;
   LPDIRECT3DTEXTURE8 tex   = NULL;
   D3DFORMAT          f;
   unsigned           i;
   unsigned           block_bytes;

   /* Regular texture loads on this driver marshal to the video thread;
    * the compressed path does not yet, so under threading decline here
    * and let the CPU-decode fallback go through the marshalled path. */
   if (threaded)
      return 0;
   (void)filter_type;

   if (!d3d || !d3d->dev || !tc || tc->num_mips == 0)
      return 0;
   if ((f = d3d8_bc_to_d3dfmt(tc->format)) == D3DFMT_UNKNOWN)
      return 0;
   block_bytes = (tc->format == TEXTURE_GPU_FORMAT_BC1) ? 8 : 16;

   if (FAILED(IDirect3DDevice8_CreateTexture(d3d->dev,
               tc->mips[0].width, tc->mips[0].height, tc->num_mips,
               0, f, D3DPOOL_MANAGED, &tex)))
      return 0;

   for (i = 0; i < tc->num_mips; i++)
   {
      D3DLOCKED_RECT lr;
      if (SUCCEEDED(IDirect3DTexture8_LockRect(tex, i, &lr, NULL, 0)))
      {
         unsigned       blocks_w  = (tc->mips[i].width  + 3) >> 2;
         unsigned       blocks_h  = (tc->mips[i].height + 3) >> 2;
         unsigned       row_bytes = blocks_w * block_bytes;
         const uint8_t *src       = (const uint8_t*)tc->mips[i].data;
         uint8_t       *dst       = (uint8_t*)lr.pBits;
         unsigned       r;
         for (r = 0; r < blocks_h; r++)
            memcpy(dst + r * lr.Pitch, src + r * row_bytes, row_bytes);
         IDirect3DTexture8_UnlockRect(tex, i);
      }
   }

   return (uintptr_t)tex;
}

/* The Direct3D 8 present interval is a presentation parameter whose
 * largest vsync-locked value is D3DPRESENT_INTERVAL_FOUR, so this
 * driver holds a frame for at most four display intervals. */
static unsigned d3d8_get_swap_interval_cap(void *data)
{
   (void)data;
   return 4;
}

/* The next frame's texture, lent to the core to write its frame into:
 * locked over the size asked for until the frame reads it out */
static bool d3d8_get_current_software_framebuffer(void *data,
      struct retro_framebuffer *fb)
{
   D3DLOCKED_RECT lr;
   RECT r;
   d3d8_video_t       *d3d   = (d3d8_video_t*)data;
   d3d8_renderchain_t *chain = d3d
      ? (d3d8_renderchain_t*)d3d->renderchain_data : NULL;

   if (     !chain || !chain->tex || !fb || d3d->needs_restore
         || !fb->width || !fb->height
         || fb->width  > VIDEO_SCALE_W(chain->tex_dims)
         || fb->height > VIDEO_SCALE_H(chain->tex_dims))
      return false;
#ifdef D3D8_VIEWS
   /* Views read the frame where the core left it */
   if (d3d->views.active)
      return false;
#endif
   if (     chain->lent
         && (     fb->width  > VIDEO_SCALE_W(chain->lent_dims)
               || fb->height > VIDEO_SCALE_H(chain->lent_dims)))
      d3d8_sw_fb_unlock(chain);
   if (!chain->lent)
   {
      IDirect3DDevice8_SetTexture(chain->dev, 0, NULL);
      r.left   = 0;
      r.top    = 0;
      r.right  = (LONG)fb->width;
      r.bottom = (LONG)fb->height;
      lr.pBits = NULL;
      if (     IDirect3DTexture8_LockRect(chain->tex, 0, &lr, &r,
                  D3DLOCK_NOSYSLOCK) != D3D_OK
            || !lr.pBits)
         return false;
      /* Rewritten from here: it no longer holds the frame it did */
      chain->held       = NULL;
      chain->lent       = (uint8_t*)lr.pBits;
      chain->lent_pitch = (unsigned)lr.Pitch;
      chain->lent_dims  = VIDEO_SCALE_PACK(fb->width, fb->height);
   }
   fb->data         = chain->lent;
   fb->pitch        = chain->lent_pitch;
   fb->format       = (chain->pixel_size == 4)
      ? RETRO_PIXEL_FORMAT_XRGB8888 : RETRO_PIXEL_FORMAT_RGB565;
#ifdef _XBOX
   fb->memory_flags = 0;
#else
   fb->memory_flags = RETRO_MEMORY_TYPE_CACHED;
#endif
   return true;
}

#ifndef _XBOX
/* On the wrapper's thread, of the frame it has just drawn */
static bool d3d8_record_read(void *data, uint8_t *buffer, bool bgrx,
      bool *bottom_up)
{
   d3d8_video_t *d3d = (d3d8_video_t*)data;
   *bottom_up = !bgrx;
   return d3d && d3d->read_recording
      && d3d8_read_viewport_internal(d3d, buffer, true, bgrx);
}
#endif

static const video_poke_interface_t d3d_poke_interface = {
   d3d8_get_flags,
   d3d8_load_texture,
   d3d8_unload_texture,
   d3d8_set_video_mode,
#if defined(_XBOX) || defined(__WINRT__)
   NULL, /* get_refresh_rate */
#else
   /* UWP does not expose this information easily */
   NULL, /* refresh_rate - handled by display server */
#endif
   NULL, /* set_filtering */
   NULL, /* get_video_output_size */
   NULL, /* get_video_output_prev */
   NULL, /* get_video_output_next */
   NULL, /* get_current_framebuffer */
   NULL, /* get_proc_address */
   d3d8_set_aspect_ratio,
   d3d8_apply_state_changes,
   d3d8_set_menu_texture_frame,
   d3d8_set_menu_texture_enable,
   d3d8_set_osd_msg,
   win32_show_cursor,
   NULL, /* grab_mouse_toggle */
   NULL, /* get_current_shader */
   d3d8_get_current_software_framebuffer,
   NULL, /* get_hw_render_interface */
   NULL, /* set_hdr_menu_nits */
   NULL, /* set_hdr_paper_white_nits */
   NULL, /* set_hdr_expand_gamut */
   NULL, /* set_hdr_scanlines */
   NULL, /* set_hdr_subpixel_layout */
   d3d8_supports_texture_format,
   d3d8_load_texture_compressed,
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
   d3d8_update_texture,
   d3d8_get_swap_interval_cap,
   NULL, /* texture_lend */
   NULL, /* texture_lend_ready */
   NULL, /* get_last_present_wait */
#ifdef D3D8_VIEWS
   d3d8_set_view_count,
#else
   NULL, /* set_view_count */
#endif
   NULL, /* hw_context_destroying */
   NULL, /* get_headset_refresh */
   NULL, /* set_frame_format */
   NULL, /* frame_mem_alloc */
#ifdef HAVE_THREADS
   gfx_cpu_menu_memory_ready,
   d3d8_menu_mem_free,
#else
   NULL, /* frame_mem_ready */
   NULL, /* frame_mem_free */
#endif
   NULL, /* get_device */
   NULL, /* import_texture */
   NULL, /* get_last_present_sync */
#ifdef _XBOX
   NULL, /* record_read */
#else
   d3d8_record_read,
#endif
   NULL, /* import_movie_frame */
   NULL, /* get_menu_framebuffer */
#ifdef HAVE_THREADS
   d3d8_menu_mem_alloc,
#else
   NULL, /* menu_mem_alloc */
#endif
   0, /* menu_mem_pitch_align */
   false, /* texture_lend_per_write */
   NULL, /* driver_pacing_set */
   NULL, /* driver_pacing_wait */
   NULL, /* driver_pacing_mark */
   NULL, /* prepare_import_texture */
   NULL, /* frame_mem_map */
   NULL, /* present_immediate */
   NULL, /* hw_context_destroyed */
   NULL, /* get_last_present_frame */
#ifdef _XBOX
   NULL, /* read_viewport_begin */
#else
   d3d8_read_viewport_begin,
#endif
   NULL, /* load_menu_masks */
   NULL, /* record_acquire */
   NULL, /* grow_view_count */
   false, /* shader_off_posts */
   true  /* views_grow_posts */
};

static void d3d8_get_poke_interface(void *data,
      const video_poke_interface_t **iface)
{
   *iface = &d3d_poke_interface;
}

#ifdef _XBOX
static bool d3d8_has_windowed(void *data) { return false; }
#else
static bool d3d8_has_windowed(void *data) { return true; }
#endif

#ifdef HAVE_GFX_WIDGETS
/* Required hook: gfx_widgets initialises only on backends that
 * advertise support via this callback.  When it returns true RA
 * routes things like the fast-forward indicator, FPS counter,
 * achievement popups and load-progress bars to the widget layer
 * (gfx_widgets_status_text + gfx_widgets_frame), bypassing the
 * runloop-msg → font_driver_render_msg fallback that would
 * otherwise fire for text-only notifications.  d3d8_frame calls
 * gfx_widgets_frame each frame after the overlay block, so all
 * the widget rendering (which goes through gfx_display_d3d8_draw
 * + d3d8_font_render_line) is wired up. */
static bool d3d8_gfx_widgets_enabled(void *data)
{
   (void)data;
   return true;
}
#endif

static font_renderer_t d3d8_font = {
   d3d8_font_init,
   d3d8_font_free,
   d3d8_font_render_msg,
   "d3d8",
   d3d8_font_get_glyph,
   NULL, /* bind_block */
   NULL, /* flush */
   d3d8_font_get_message_width,
   d3d8_font_get_line_metrics
};

video_driver_t video_d3d8 = {
   d3d8_init,
   d3d8_frame,
   d3d8_set_nonblock_state,
   d3d8_alive,
   NULL, /* focus */
#ifdef _XBOX
   d3d8_suspend_screensaver,
#else
   win32_suspend_screensaver,
#endif
   d3d8_has_windowed,
   d3d8_set_shader,
   d3d8_free,
   "d3d8",
   d3d8_set_viewport,
   d3d8_set_rotation,
   d3d8_viewport_info,
#ifdef _XBOX
   NULL, /* read_viewport  */
#else
   d3d8_read_viewport,
#endif
#ifdef HAVE_OVERLAY
   d3d8_get_overlay_interface,
#endif
   d3d8_get_poke_interface,
   NULL, /* wrap_type_to_enum */
   NULL, /* shader_load_begin */
   NULL, /* shader_load_step */
#ifdef HAVE_GFX_WIDGETS
   d3d8_gfx_widgets_enabled,
#endif
   NULL, /* invalidate_hw_render_cache */
   NULL, /* read_viewport_hdr */
   &d3d8_font,
#ifdef HAVE_OPENXR
   NULL, /* set_vr_content_info */
#endif
#ifndef _XBOX
   d3d8_read_viewport_bgrx,
#endif
};

gfx_display_ctx_driver_t gfx_display_ctx_d3d8 = {
   gfx_display_d3d8_draw,
   gfx_display_d3d8_draw_pipeline,
   gfx_display_d3d8_blend_begin,
   gfx_display_d3d8_blend_end,
   gfx_display_d3d8_get_default_mvp,
   gfx_display_d3d8_get_default_vertices,
   gfx_display_d3d8_get_default_tex_coords,
   &d3d8_font,
   GFX_VIDEO_DRIVER_DIRECT3D8,
   "d3d8",
   false,
   true,
   gfx_display_d3d8_scissor_begin,
   gfx_display_d3d8_scissor_end,
   NULL,                                     /* mesh_draw */
   NULL,                                     /* bloom_begin */
   NULL,                                     /* bloom_end */
   NULL,                                     /* bloom_composite */
   gfx_display_d3d8_effect_install,
   NULL /* music_upload_row */,
};

