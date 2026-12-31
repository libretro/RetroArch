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

/* Direct3D 9 driver with Cg runtime backend.
 *
 * Minimum version : Direct3D 9.0 (2002)
 * Minimum OS      : Windows 98, Windows 2000, Windows ME
 * Recommended OS  : Windows XP
 * Requirements    : Cg runtime
 */

#define CINTERFACE

#include <formats/image.h>
#include "../common/video_mvp.h"
#include <streams/image_texture_file.h>
#include <compat/strl.h>
#include <compat/posix_string.h>
#include <file/file_path.h>
#include <string/stdstring.h>
#include <retro_math.h>
#include <encodings/utf.h>

#define WIN32_LEAN_AND_MEAN
#include <d3d9.h>

#include <string.h>
#include "d3d_sm3_shaders/effects/xmb_plastic_sm3.h"
#include <math.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#ifdef HAVE_THREADS
#include "../video_thread_wrapper.h"
#endif

#include <retro_inline.h>
#include <retro_common_api.h>
#include <boolean.h>

#include <defines/d3d_defines.h>
#include <gfx/math/matrix_types.h>
#include "../common/d3d_common.h"

#include "../common/d3d9_common.h"
#include "../common/d3d9_hw.h"
#include "../include/Cg/cg.h"
#include "../include/Cg/cgD3D9.h"
#include "../video_driver.h"
#include "../gfx_instrument.h"
#include "../video_frame_held.h"
#include "../../configuration.h"
#include "../../dynamic.h"
#include "../../frontend/frontend_driver.h"

#include "../common/win32_common.h"

#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#endif
#ifdef HAVE_GFX_WIDGETS
#include "../gfx_widgets.h"
#endif

#include "../font_driver.h"

#include "../../core.h"
#include "../../verbosity.h"
#include "../../retroarch.h"

#ifdef __WINRT__
#error "UWP does not support D3D9"
#endif

#include "d3d_sm3_shaders/effects/shaders_common.h"

static const char *stock_cg_d3d9_program = CG(
    void main_vertex
    (
    	float4 position : POSITION,
    	float2 texCoord : TEXCOORD0,
      float4 color : COLOR,

      uniform float4x4 modelViewProj,

    	out float4 oPosition : POSITION,
    	out float2 otexCoord : TEXCOORD0,
      out float4 oColor : COLOR
    )
    {
    	oPosition = mul(modelViewProj, position);
    	otexCoord = texCoord;
      oColor = color;
    }

    float4 main_fragment(in float4 color : COLOR, float2 tex : TEXCOORD0, uniform sampler2D s0 : TEXUNIT0) : COLOR
    {
       return color * tex2D(s0, tex);
    }
);

#define D3D_FILTER_LINEAR           (3 << 0)
#define D3D_FILTER_POINT            (2 << 0)

/* Cg debug helper: checks and logs Cg runtime errors.
 * Only active in debug builds to avoid overhead in release. */
#ifdef DEBUG
#define CG_DEBUG_CHECK(ctx, msg) \
   do { \
      CGerror _cg_err = cgGetError(); \
      if (_cg_err != CG_NO_ERROR) \
         RARCH_WARN("[D3D9 Cg] %s: %s\n", msg, cgGetErrorString(_cg_err)); \
   } while(0)
#else
#define CG_DEBUG_CHECK(ctx, msg) ((void)0)
#endif

#define D3D9_DECL_FVF_TEXCOORD(stream, offset, index) \
   { (WORD)(stream), (WORD)(offset * sizeof(float)), D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, \
      D3DDECLUSAGE_TEXCOORD, (BYTE)(index) }

struct lut_info
{
   LPDIRECT3DTEXTURE9 tex;
   char id[64];
   bool smooth;
};

struct shader_pass
{
   /* The frame size the pass last built vertices for, packed. */
   unsigned last_dims;
   struct LinkInfo info;
   D3DPOOL pool;
   LPDIRECT3DTEXTURE9 tex;
   LPDIRECT3DVERTEXBUFFER9 vertex_buf;
   LPDIRECT3DVERTEXDECLARATION9 vertex_decl;
   unsigned char attrib_map[MAXD3DDECLLENGTH];
   void *vprg;
   void *fprg;
   void *vtable;
   void *ftable;
};

#define D3D_PI 3.14159265358979323846264338327

typedef struct d3d9_cg_renderchain
{
   unsigned pixel_size;
   uint64_t frame_count;
   struct
   {
      LPDIRECT3DTEXTURE9 tex[TEXTURES];
      LPDIRECT3DVERTEXBUFFER9 vertex_buf[TEXTURES];
      unsigned ptr;
      unsigned last_dims[TEXTURES];
      /* The frame last uploaded, for a redraw to draw it from its slot
       * again */
      video_frame_held_t kept;
      bool sampled; /* a pass reads the earlier frames */
   } prev;
   LPDIRECT3DDEVICE9 dev;
   D3DVIEWPORT9 *out_vp;
   /* The software framebuffer loan, on the main chain alone */
   d3d9_sw_fb_t *sw_fb;
   struct shader_pass *passes;
   struct lut_info *luts;
   unsigned pass_count;
   unsigned lut_count;
   struct d3d9_bound_slots bound_tex;
   struct d3d9_bound_slots bound_vert;
#ifdef D3D9_HW_RENDER
   /* What the first pass reads for this draw instead of its own: the
    * texture of a hardware core */
   LPDIRECT3DTEXTURE9 hw_tex;
   /* The first pass is sized for one */
   bool hw_sized;
#endif
} d3d9_cg_renderchain_t;

static INLINE bool d3d9_cg_renderchain_add_lut(d3d9_cg_renderchain_t *chain,
      const char *id, const char *path, bool smooth)
{
   struct lut_info info;
   struct texture_image image;
   LPDIRECT3DTEXTURE9 lut    = NULL;

   memset(&image, 0, sizeof(image));
   image.supports_rgba       = true;

   if (!image_texture_load(&image, path))
   {
      RARCH_ERR("[D3D9] Failed to load LUT image: %s.\n", path);
      return false;
   }

   {
      void *_tbuf = NULL;
      if (SUCCEEDED(d3d9_tex_create(chain->dev,
                  image.width, image.height, 1, 0,
                  D3DFMT_A8R8G8B8,
                  (LPDIRECT3DTEXTURE9*)&_tbuf)))
         lut = (LPDIRECT3DTEXTURE9)_tbuf;
   }

   if (!lut)
   {
      image_texture_free(&image);
      return false;
   }

   {
      D3DLOCKED_RECT lr;
      if (SUCCEEDED(d3d9_tex_lock(lut, 0, &lr, NULL, 0)))
      {
         unsigned y;
         uint32_t       *dst   = (uint32_t*)lr.pBits;
         const uint32_t *src   = image.pixels;
         unsigned        pitch = lr.Pitch >> 2;
         for (y = 0; y < image.height; y++, dst += pitch, src += image.width)
            memcpy(dst, src, image.width << 2);
         d3d9_tex_unlock(lut, 0, true);
      }
   }

   image_texture_free(&image);

   RARCH_LOG("[D3D9] LUT texture loaded: %s.\n", path);

   info.tex    = lut;
   info.smooth = smooth;
   strlcpy(info.id, id, sizeof(info.id));

   IDirect3DDevice9_SetTexture(chain->dev, 0, (IDirect3DBaseTexture9*)lut);
   IDirect3DDevice9_SetSamplerState(chain->dev, 0, D3DSAMP_ADDRESSU, D3DTADDRESS_BORDER);
   IDirect3DDevice9_SetSamplerState(chain->dev, 0, D3DSAMP_ADDRESSV, D3DTADDRESS_BORDER);
   IDirect3DDevice9_SetTexture(chain->dev, 0, (IDirect3DBaseTexture9*)NULL);

   chain->luts[chain->lut_count++] = info;

   return true;
}

static INLINE void d3d9_cg_renderchain_add_lut_internal(
      d3d9_cg_renderchain_t *chain,
      unsigned index, unsigned i)
{
   /* 2 = D3D_TEXTURE_FILTER_LINEAR, 1 = D3D_TEXTURE_FILTER_POINT */
   int32_t filter = chain->luts[i].smooth ? 2 : 1;
   IDirect3DDevice9_SetTexture(chain->dev, index, (IDirect3DBaseTexture9*)chain->luts[i].tex);
   IDirect3DDevice9_SetSamplerState(chain->dev, index, D3DSAMP_MAGFILTER, filter);
   IDirect3DDevice9_SetSamplerState(chain->dev, index, D3DSAMP_MINFILTER, filter);
   IDirect3DDevice9_SetSamplerState(chain->dev, index, D3DSAMP_ADDRESSU, D3DTADDRESS_BORDER);
   IDirect3DDevice9_SetSamplerState(chain->dev, index, D3DSAMP_ADDRESSV, D3DTADDRESS_BORDER);
   d3d9_note_bound_slot(&chain->bound_tex, index);
}

static INLINE bool d3d9_cg_renderchain_set_pass_size(
      LPDIRECT3DDEVICE9 dev,
      struct shader_pass *pass,
      struct shader_pass *pass2,
      unsigned dims)
{
   if (pass->info.tex_dims != dims)
   {
      IDirect3DTexture9_Release(pass->tex);

      pass->info.tex_dims = dims;
      pass->pool          = D3DPOOL_DEFAULT;
      pass->tex           = NULL;
      {
         void *_tbuf = NULL;
         if (SUCCEEDED(IDirect3DDevice9_CreateTexture(dev,
                     VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), 1,
                     D3DUSAGE_RENDERTARGET,
                     (pass2->info.pass->fbo.flags & FBO_SCALE_FLAG_FP_FBO)
                     ? D3DFMT_A32B32G32R32F
                     : D3DFMT_A8R8G8B8,
                     D3DPOOL_DEFAULT,
                     (struct IDirect3DTexture9**)&_tbuf, NULL)))
            pass->tex = (LPDIRECT3DTEXTURE9)_tbuf;
      }

      if (!pass->tex)
         return false;

      IDirect3DDevice9_SetTexture(dev, 0, (IDirect3DBaseTexture9*)pass->tex);
      IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_ADDRESSU, D3DTADDRESS_BORDER);
      IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_ADDRESSV, D3DTADDRESS_BORDER);
      IDirect3DDevice9_SetTexture(dev, 0, (IDirect3DBaseTexture9*)NULL);
   }

   return true;
}

static INLINE void d3d9_recompute_pass_sizes(
      LPDIRECT3DDEVICE9 dev,
      d3d9_cg_renderchain_t *chain,
      d3d9_video_t *d3d)
{
   int i;
   struct LinkInfo link_info;
   unsigned input_scale              = d3d->video_info.input_scale
      * RARCH_SCALE_BASE;
   /* Also the size an "original" pass is scaled from: the first
    * pass's texture holds the largest frame the core can send */
   unsigned current_width            = input_scale;
   unsigned current_height           = input_scale;
   unsigned out_width                = 0;
   unsigned out_height               = 0;

   /* The first pass's texture is the frame's, which
    * d3d9_cg_renderchain_fit_frame sizes. */
   link_info.pass                    = &d3d->shader.pass[0];

   for (i = 1; i < (int) d3d->shader.passes; i++)
   {
      switch (link_info.pass->fbo.type_x)
      {
         case RARCH_SCALE_VIEWPORT:
            out_width = link_info.pass->fbo.scale_x * d3d->out_vp.Width;
            break;
         case RARCH_SCALE_ABSOLUTE:
            out_width = link_info.pass->fbo.abs_x;
            break;
         case RARCH_SCALE_INPUT:
            out_width = link_info.pass->fbo.scale_x * current_width;
            break;
         case RARCH_SCALE_ORIGINAL:
            out_width = link_info.pass->fbo.scale_x * input_scale;
            break;
      }
      switch (link_info.pass->fbo.type_y)
      {
         case RARCH_SCALE_VIEWPORT:
            out_height = link_info.pass->fbo.scale_y * d3d->out_vp.Height;
            break;
         case RARCH_SCALE_ABSOLUTE:
            out_height = link_info.pass->fbo.abs_y;
            break;
         case RARCH_SCALE_INPUT:
            out_height = link_info.pass->fbo.scale_y * current_height;
            break;
         case RARCH_SCALE_ORIGINAL:
            out_height = link_info.pass->fbo.scale_y * input_scale;
            break;
      }

      link_info.tex_dims = VIDEO_SCALE_PACK(next_pow2(out_width),
            next_pow2(out_height));

      if (!d3d9_cg_renderchain_set_pass_size(dev,
               (struct shader_pass*)&chain->passes[i],
               (struct shader_pass*)&chain->passes[
               chain->pass_count - 1],
               link_info.tex_dims))
      {
         RARCH_ERR("[D3D9] Failed to set pass size.\n");
         return;
      }

      current_width  = out_width;
      current_height = out_height;

      link_info.pass = &d3d->shader.pass[i];
   }
}

/* The frame's textures grown to hold a frame of @width x @height, past
 * the size the core declared; false if they couldn't be, and the frame
 * is cut to them. */
static bool d3d9_cg_renderchain_fit_frame(d3d9_cg_renderchain_t *chain,
      unsigned width, unsigned height)
{
   unsigned i, tw, th;
   D3DSURFACE_DESC desc;
   struct shader_pass *first = (struct shader_pass*)&chain->passes[0];
   tw = VIDEO_SCALE_W(first->info.tex_dims);
   th = VIDEO_SCALE_H(first->info.tex_dims);
   if (width <= tw && height <= th)
      return true;
   if (FAILED(IDirect3DTexture9_GetLevelDesc(chain->prev.tex[0], 0, &desc)))
      return false;
   tw = next_pow2(MAX(width, tw));
   th = next_pow2(MAX(height, th));
   for (i = 0; i < TEXTURES; i++)
   {
      LPDIRECT3DTEXTURE9 tex = NULL;
      if (FAILED(d3d9_tex_create(chain->dev, tw, th, 1, 0,
                  desc.Format,
                  (LPDIRECT3DTEXTURE9*)&tex)))
         return false;
      d3d9_sw_fb_release(chain->sw_fb, chain->prev.tex[i]);
      chain->prev.tex[i]       = tex;
      chain->prev.last_dims[i] = 0;
      chain->prev.kept.held_src = NULL;
   }
   first->tex             = chain->prev.tex[chain->prev.ptr];
   first->last_dims       = 0;
   first->info.tex_dims   = VIDEO_SCALE_PACK(tw, th);
   return true;
}

#define DECL_FVF_COLOR(stream, offset, index) \
   { (WORD)(stream), (WORD)(offset * sizeof(float)), D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, \
      D3DDECLUSAGE_COLOR, (BYTE)(index) } \

struct D3D9CGVertex
{
   float x, y, z;
   float u, v;
   float lut_u, lut_v;
   float r, g, b, a;
};

#ifdef _MSC_VER
#pragma comment(lib, "cgd3d9")
#endif

struct d3d9_cg_effect_prog
{
   CGprogram vprg;
   CGprogram fprg;
   CGparameter mvp;
   CGparameter vtime;
   CGparameter ftime;
   CGparameter ribbon;
   CGparameter voutput;
   CGparameter foutput;
   CGparameter alpha;
};

typedef struct cg_renderchain
{
   struct d3d9_cg_renderchain chain;
   struct shader_pass stock_shader;
   CGprogram plastic_shader;
   CGprogram font_plastic_shader;
   CGcontext cgCtx;
   /* The installed menu effects' programs, in this chain's context,
    * with the parameters they read; by d3d9_cg_effects' index */
   struct d3d9_cg_effect_prog effects[16];
} cg_renderchain_t;

/* The preset fixes both row counts before any device resources are created. */
static cg_renderchain_t *d3d9_cg_alloc_chain(unsigned passes, unsigned luts)
{
   cg_renderchain_t *chain;
   if (passes > GFX_MAX_SHADERS || luts > GFX_MAX_TEXTURES)
      return NULL;
   if (!passes)
      passes = 1;
   chain = (cg_renderchain_t*)calloc(1, sizeof(*chain)
         + passes * sizeof(*chain->chain.passes) + luts * sizeof(*chain->chain.luts));
   if (chain)
   {
      chain->chain.passes = (struct shader_pass*)(chain + 1);
      chain->chain.luts = (struct lut_info*)(chain->chain.passes + passes);
   }
   return chain;
}


/* The installed menu effects: what each is, and, as its chain made it,
 * its program */
struct d3d9_cg_effect
{
   const gfx_display_effect_desc_t *desc;
   unsigned flags;
};
static struct d3d9_cg_effect d3d9_cg_effects[16];
static unsigned d3d9_cg_effect_count;

/* Whether @fx is an effect its chain has programs for */
static bool d3d9_cg_effect_drawable(const d3d9_video_t *d3d,
      const struct d3d9_cg_effect *fx)
{
   const cg_renderchain_t *chain;
   if (!fx || !d3d || !(chain = (const cg_renderchain_t*)d3d->renderchain_data))
      return false;
   return    chain->effects[fx - d3d9_cg_effects].vprg
          && chain->effects[fx - d3d9_cg_effects].fprg;
}

/* Vertex buffer for the menu's mesh effects.
 * Stored as a file-static since the d3d9 menu_display struct
 * does not have a pipeline_vbo member like d3d10_video_t does. */
static LPDIRECT3DVERTEXBUFFER9 d3d9_cg_menu_pipeline_vbo = NULL;
static uint32_t d3d9_cg_menu_pipeline_mesh_id;
static LPDIRECT3DVERTEXBUFFER9 d3d9_cg_menu_fullscreen_vbo = NULL;

static LPDIRECT3DTEXTURE9 d3d9_cg_white_texture = NULL;


static void d3d9_vertex_buffer_free(void *vertex_data, void *vertex_declaration)
{
   if (vertex_data)
   {
      LPDIRECT3DVERTEXBUFFER9 buf =
         (LPDIRECT3DVERTEXBUFFER9)vertex_data;
      IDirect3DVertexBuffer9_Release(buf);
      buf = NULL;
   }

   if (vertex_declaration)
   {
      LPDIRECT3DVERTEXDECLARATION9 vertex_decl =
         (LPDIRECT3DVERTEXDECLARATION9)vertex_declaration;
      IDirect3DVertexDeclaration9_Release(vertex_decl);
      vertex_decl = NULL;
   }
}



/* Set the modelViewProj matrix on the stock Cg vertex shader
 * via its named parameter. The Cg runtime assigns hardware
 * registers at compile time, so SetVertexShaderConstantF(0,...)
 * won't necessarily hit the right register — we must go through
 * cgD3D9SetUniformMatrix instead.
 *
 * NOTE: the matrix must already be in the column-major layout
 * expected by the Cg shader's mul(matrix, vector).  Callers
 * coming from D3D row-major matrices should use the _transposed
 * variant below instead. */
/*
 * DISPLAY DRIVER
 */

static const float d3d9_cg_vertexes[8] = {
   0, 0,
   1, 0,
   0, 1,
   1, 1
};

static const float d3d9_cg_tex_coords[8] = {
   0, 1,
   1, 1,
   0, 0,
   1, 0
};

static void gfx_display_d3d9_cg_blend_begin(void *data)
{
   d3d9_video_t *d3d = (d3d9_video_t*)data;

   if (!d3d)
      return;

   IDirect3DDevice9_SetRenderState(d3d->dev, D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
   IDirect3DDevice9_SetRenderState(d3d->dev, D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
   IDirect3DDevice9_SetRenderState(d3d->dev, D3DRS_ALPHABLENDENABLE, TRUE);
}

static void gfx_display_d3d9_cg_blend_end(void *data)
{
   d3d9_video_t *d3d = (d3d9_video_t*)data;

   if (!d3d)
      return;

   IDirect3DDevice9_SetRenderState(d3d->dev, D3DRS_ALPHABLENDENABLE, FALSE);
}

struct d3d9_texture_info
{
   void *userdata;
   void *data;
   enum texture_filter_type type;
};

static void d3d9_video_texture_load_d3d(
      struct d3d9_texture_info *info,
      uintptr_t *id)
{
   D3DLOCKED_RECT d3dlr;
   LPDIRECT3DTEXTURE9 tex   = NULL;
   unsigned usage           = 0;
   bool want_mipmap         = false;
   d3d9_video_t *d3d        = (d3d9_video_t*)info->userdata;
   struct texture_image *ti = (struct texture_image*)info->data;

   if (!ti)
      return;

   if (  (info->type == TEXTURE_FILTER_MIPMAP_LINEAR)
      || (info->type == TEXTURE_FILTER_MIPMAP_NEAREST))
      want_mipmap        = true;

   {
      void *_tbuf = NULL;
      if (want_mipmap)
         usage |= D3DUSAGE_AUTOGENMIPMAP;
      if (SUCCEEDED(d3d9_tex_create(d3d->dev,
                  ti->width, ti->height, 1,
                  usage, D3DFMT_A8R8G8B8,
                  (LPDIRECT3DTEXTURE9*)&_tbuf)))
         tex = (LPDIRECT3DTEXTURE9)_tbuf;
   }

   if (!tex)
      return;

   if (SUCCEEDED(d3d9_tex_lock(tex, 0, &d3dlr, NULL, D3DLOCK_NOSYSLOCK)))
   {
      unsigned i;
      uint32_t       *dst = (uint32_t*)(d3dlr.pBits);
      const uint32_t *src = ti->pixels;
      unsigned      pitch = d3dlr.Pitch >> 2;
      for (i = 0; i < ti->height; i++, dst += pitch, src += ti->width)
         memcpy(dst, src, ti->width << 2);
      d3d9_tex_unlock(tex, 0, true);
   }

   *id = (uintptr_t)tex;
}

#ifdef HAVE_THREADS
static uintptr_t d3d9_cg_video_texture_load_wrap_d3d(void *data)
{
   uintptr_t id = 0;
   struct d3d9_texture_info *info = (struct d3d9_texture_info*)data;
   if (!info)
      return 0;
   d3d9_device_begin((d3d9_video_t*)info->userdata);
   d3d9_video_texture_load_d3d(info, &id);
   d3d9_device_end((d3d9_video_t*)info->userdata);
   return id;
}
#endif

static uintptr_t d3d9_cg_load_texture(void *video_data, void *data,
      bool threaded, enum texture_filter_type filter_type)
{
   uintptr_t id = 0;
   struct d3d9_texture_info info;

   info.userdata = video_data;
   info.data     = data;
   info.type     = filter_type;

#ifdef HAVE_THREADS
   if (threaded)
      return video_thread_texture_handle(&info,
            d3d9_cg_video_texture_load_wrap_d3d);
#endif

   d3d9_device_begin((d3d9_video_t*)video_data);
   d3d9_video_texture_load_d3d(&info, &id);
   d3d9_device_end((d3d9_video_t*)video_data);
   return id;
}

static void d3d9_cg_unload_texture_internal(d3d9_video_t *d3d, uintptr_t id)
{
   d3d9_device_begin(d3d);
   d3d9_tex_release((LPDIRECT3DTEXTURE9)id);
   d3d9_device_end(d3d);
}

#ifdef HAVE_THREADS
struct d3d9_cg_unload_cmd
{
   d3d9_video_t *d3d;
   uintptr_t     id;
};

static uintptr_t d3d9_cg_video_texture_unload_wrap_d3d(void *data)
{
   struct d3d9_cg_unload_cmd *cmd = (struct d3d9_cg_unload_cmd*)data;
   d3d9_cg_unload_texture_internal(cmd->d3d, cmd->id);
   return 0;
}
#endif

/* Same-size contents into a texture d3d9_cg_load_texture made. The
 * texture is in the managed pool, so locking it writes the runtime's
 * system copy without waiting on the GPU and the runtime uploads it at
 * the next use: a streaming surface keeps one texture instead of
 * creating and releasing one a frame. */
static bool d3d9_cg_update_texture_internal(uintptr_t id,
      const struct texture_image *ti)
{
   D3DLOCKED_RECT     d3dlr;
   D3DSURFACE_DESC    desc;
   LPDIRECT3DTEXTURE9 tex = (LPDIRECT3DTEXTURE9)id;
   unsigned i, pitch;
   uint32_t       *dst;
   const uint32_t *src;

   if (     !tex || !ti || !ti->pixels || ti->pix10
         || FAILED(IDirect3DTexture9_GetLevelDesc(tex, 0, &desc))
         || desc.Width != ti->width || desc.Height != ti->height
         || FAILED(d3d9_tex_lock(tex, 0, &d3dlr, NULL,
               D3DLOCK_NOSYSLOCK)))
      return false;
   dst   = (uint32_t*)d3dlr.pBits;
   src   = ti->pixels;
   pitch = d3dlr.Pitch >> 2;
   for (i = 0; i < ti->height; i++, dst += pitch, src += ti->width)
      memcpy(dst, src, ti->width << 2);
   d3d9_tex_unlock(tex, 0, true);
   return true;
}

#ifdef HAVE_THREADS
struct d3d9_cg_update_cmd
{
   d3d9_video_t               *d3d;
   const struct texture_image *ti;
   uintptr_t                   id;
};

static uintptr_t d3d9_cg_update_texture_wrap(void *data)
{
   struct d3d9_cg_update_cmd *cmd = (struct d3d9_cg_update_cmd*)data;
   bool updated;
   d3d9_device_begin(cmd->d3d);
   updated = d3d9_cg_update_texture_internal(cmd->id, cmd->ti);
   d3d9_device_end(cmd->d3d);
   return updated ? cmd->id : 0;
}
#endif

static enum video_texture_update d3d9_cg_update_texture(void *video_data,
      uintptr_t id, const struct texture_image *ti, bool threaded)
{
   bool updated;
#ifdef HAVE_THREADS
   if (threaded)
   {
      struct d3d9_cg_update_cmd cmd;
      cmd.d3d = (d3d9_video_t*)video_data;
      cmd.ti = ti;
      cmd.id = id;
      return (video_thread_texture_handle(&cmd,
            d3d9_cg_update_texture_wrap) != 0)
            ? VIDEO_TEXTURE_UPDATE_DONE : VIDEO_TEXTURE_UPDATE_REFUSED;
   }
#endif
   d3d9_device_begin((d3d9_video_t*)video_data);
   updated = d3d9_cg_update_texture_internal(id, ti);
   d3d9_device_end((d3d9_video_t*)video_data);
   return updated
      ? VIDEO_TEXTURE_UPDATE_DONE : VIDEO_TEXTURE_UPDATE_REFUSED;
}

static void d3d9_cg_unload_texture(void *data,
      bool threaded, uintptr_t id)
{
   if (!id)
      return;

#ifdef HAVE_THREADS
   /* When threaded video is active, dispatch the Release to the
    * video thread so it is serialised with command buffer
    * recording.  IDirect3DTexture9_Release is refcount-safe on
    * its own, but the D3D9 driver on the video thread may have
    * queued draw calls (via d3d9cg_gfx_frame) that still
    * reference this texture.  Running Release on the video
    * thread guarantees any such draws have been submitted
    * before the refcount hits zero. */
   if (threaded)
   {
      struct d3d9_cg_unload_cmd cmd;
      cmd.d3d = (d3d9_video_t*)data;
      cmd.id  = id;
      video_thread_texture_handle(&cmd,
            d3d9_cg_video_texture_unload_wrap_d3d);
      return;
   }
#endif

   d3d9_cg_unload_texture_internal((d3d9_video_t*)data, id);
}

static void gfx_display_d3d9_cg_bind_texture(gfx_display_ctx_draw_t *draw,
      d3d9_video_t *d3d)
{
   LPDIRECT3DDEVICE9 dev = d3d->dev;

   if (draw->texture)
      IDirect3DDevice9_SetTexture(dev, 0,
            (IDirect3DBaseTexture9*)draw->texture);
   else if (d3d9_cg_white_texture)
      IDirect3DDevice9_SetTexture(dev, 0,
            (IDirect3DBaseTexture9*)d3d9_cg_white_texture);
   else
      IDirect3DDevice9_SetTexture(dev, 0, NULL);

   IDirect3DDevice9_SetSamplerState(dev,
         0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
   IDirect3DDevice9_SetSamplerState(dev,
         0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
   IDirect3DDevice9_SetSamplerState(dev,
         0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
   IDirect3DDevice9_SetSamplerState(dev,
         0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
   IDirect3DDevice9_SetSamplerState(dev, 0,
         D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);
}

static void gfx_display_d3d9_cg_draw(gfx_display_ctx_draw_t *draw,
      void *data, unsigned video_dims)
{
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   unsigned i;
   LPDIRECT3DDEVICE9 dev;
   bool has_vertex_data;
   unsigned start                = 0;
   unsigned count                = 0;
   d3d9_video_t *d3d             = (d3d9_video_t*)data;
   Vertex * pv                   = NULL;
   const float *vertex           = NULL;
   const float *tex_coord        = NULL;
   const float *color            = NULL;

   if (!d3d || !draw)
      return;

   dev                           = d3d->dev;

   /* An effect that would not compile is drawn as any quad is, with
    * the stock shader, in the colour the menu gives the effect: the
    * background under it, unchanged. draw_pipeline() left the draw
    * as the background's. */
   switch (d3d9_cg_effect_drawable(d3d,
            (const struct d3d9_cg_effect*)draw->effect) ? 1 : 0)
   {
      case 1:
      {
         cg_renderchain_t *_chain = (cg_renderchain_t*)d3d->renderchain_data;
         const struct d3d9_cg_effect *fx = (const struct d3d9_cg_effect*)draw->effect;
         const struct d3d9_cg_effect_prog *prog = _chain
            ? &_chain->effects[fx - d3d9_cg_effects] : NULL;

         if (!draw->coords || draw->coords->vertices < 3)
            return;

         if (prog && prog->vprg && prog->fprg)
         {
            cgD3D9BindProgram(prog->fprg);
            cgD3D9BindProgram(prog->vprg);
            IDirect3DDevice9_SetVertexDeclaration(dev,
                  (LPDIRECT3DVERTEXDECLARATION9)d3d->menu_display.decl);

            /* The quad effects take an MVP - identity, since the
             * fullscreen quad is already in clip space [-1,1]. */
            if (prog->mvp && !(fx->flags & GFX_EFFECT_MESH))
            {
               static const float identity_mvp[16] = {
                   1.0f,  0.0f, 0.0f, 0.0f,
                   0.0f,  1.0f, 0.0f, 0.0f,
                   0.0f,  0.0f, 1.0f, 0.0f,
                   0.0f,  0.0f, 0.0f, 1.0f
               };
               cgSetMatrixParameterfr(prog->mvp, identity_mvp);
            }

            CG_DEBUG_CHECK(_chain->cgCtx, "pipeline draw BindProgram");

            /* Set uniforms after binding: their parameters were found
             * when the programs were made */
            {
               float t = disp_get_ptr()->effect_time;
               if (prog->vtime)
                  cgSetParameter1f(prog->vtime, t);
               if (prog->ftime)
                  cgSetParameter1f(prog->ftime, t);

               if (prog->ribbon && (fx->flags & GFX_EFFECT_RIBBON))
                  cgSetParameterValuefr(prog->ribbon, 50 * 4,
                        gfx_display_ribbon_data(disp_get_ptr()));

               if (!(fx->flags & GFX_EFFECT_MESH))
               {
                  D3DVIEWPORT9 vp;
                  float output_size[2];
                  IDirect3DDevice9_GetViewport(dev, &vp);
                  output_size[0] = (float)vp.Width;
                  output_size[1] = (float)vp.Height;
                  if (prog->voutput)
                     cgSetParameter2fv(prog->voutput, output_size);
                  if (prog->foutput)
                     cgSetParameter2fv(prog->foutput, output_size);
               }
               else if (prog->alpha)
                  cgSetParameter1f(prog->alpha,
                        draw->color ? draw->color[3] : 1.0f);

               cgUpdateProgramParameters(prog->vprg);
               cgUpdateProgramParameters(prog->fprg);
            }

            IDirect3DDevice9_DrawPrimitive(dev, D3DPT_TRIANGLESTRIP,
                  0, draw->coords->vertices - 2);
         }

         /* Re-enable alpha blending after pipeline draw */
         IDirect3DDevice9_SetRenderState(dev,
               D3DRS_SRCBLEND,  D3DBLEND_SRCALPHA);
         IDirect3DDevice9_SetRenderState(dev,
               D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
         IDirect3DDevice9_SetRenderState(dev,
               D3DRS_ALPHABLENDENABLE, TRUE);

         /* Restore menu display vertex buffer and stock shader */
         IDirect3DDevice9_SetStreamSource(dev, 0,
               (LPDIRECT3DVERTEXBUFFER9)d3d->menu_display.buffer,
               0, sizeof(Vertex));
         IDirect3DDevice9_SetVertexDeclaration(dev,
               (LPDIRECT3DVERTEXDECLARATION9)d3d->menu_display.decl);
         if (_chain)
         {
            cgD3D9BindProgram((CGprogram)_chain->stock_shader.fprg);
            cgD3D9BindProgram((CGprogram)_chain->stock_shader.vprg);
         }
         return;
      }
      default:
         break;
   }

   has_vertex_data = draw->coords->vertex
      && draw->coords->tex_coord && draw->coords->color;

   if (!has_vertex_data)
   {
      /* Single-sprite path: build a quad from draw->pos and draw->dims
       * in normalized [0,1] space, using DrawPrimitiveUP.
       *
       * Callers like ozone_draw_icon pre-flip Y before packing it.
       * We undo that flip here so that the top-down ortho matrix produces
       * the correct screen position with correct texture orientation
       * (v=0 at screen top, v=1 at screen bottom). Written straight
       * into the menu's vertex buffer, or a stack copy for
       * DrawPrimitiveUP if it cannot be locked. */
      cg_renderchain_t *_chain = (cg_renderchain_t*)d3d->renderchain_data;
      D3DCOLOR col[4];
      Vertex quad_up[4];
      Vertex *quad;
      unsigned vb_start;
      float x1, y1, x2, y2;
      const float *c = draw->coords->color;

      if (c)
      {
         /* The color array is laid out for bottom-up coordinates
          * (vertex 0,1 = bottom, vertex 2,3 = top) as used by d3d10/d3d11.
          * Since this path un-flips Y (top-down ortho), swap the top and
          * bottom vertex color pairs so gradients render correctly. */
         col[0] = D3DCOLOR_ARGB((int)(c[11]*0xFF), (int)(c[ 8]*0xFF), (int)(c[ 9]*0xFF), (int)(c[10]*0xFF));
         col[1] = D3DCOLOR_ARGB((int)(c[15]*0xFF), (int)(c[12]*0xFF), (int)(c[13]*0xFF), (int)(c[14]*0xFF));
         col[2] = D3DCOLOR_ARGB((int)(c[ 3]*0xFF), (int)(c[ 0]*0xFF), (int)(c[ 1]*0xFF), (int)(c[ 2]*0xFF));
         col[3] = D3DCOLOR_ARGB((int)(c[ 7]*0xFF), (int)(c[ 4]*0xFF), (int)(c[ 5]*0xFF), (int)(c[ 6]*0xFF));
      }
      else
      {
         col[0] = col[1] = col[2] = col[3] = D3DCOLOR_ARGB(0xFF, 0xFF, 0xFF, 0xFF);
      }

      vb_start = 0;
      if (!(quad = d3d9_menu_vbuf_map(d3d, 4, &vb_start)))
         quad = quad_up;

      /* Undo the Y pre-flip, then let topdown_ortho handle the mapping.
       * This matches the HLSL driver's single-sprite coordinate path. */
      x1 = VIDEO_POS_X(draw->pos) / (float)video_width;
      y1 = (float)VIDEO_POS_FLIP_Y(video_height, draw->pos, draw->dims) / (float)video_height;
      x2 = (VIDEO_POS_X(draw->pos) + VIDEO_SCALE_W(draw->dims))  / (float)video_width;
      y2 = ((float)video_height - VIDEO_POS_Y(draw->pos)) / (float)video_height;

      if (draw->scale_factor && draw->scale_factor != 1.0f)
      {
         float cx = (x1 + x2) * 0.5f;
         float cy = (y1 + y2) * 0.5f;
         float hw = (x2 - x1) * 0.5f * draw->scale_factor;
         float hh = (y2 - y1) * 0.5f * draw->scale_factor;
         x1 = cx - hw;
         y1 = cy - hh;
         x2 = cx + hw;
         y2 = cy + hh;
      }

      /* Apply draw->rotation around the quad center.  Rotation is
       * computed in pixel space (using VIDEO_SCALE_W(draw->dims) / VIDEO_SCALE_H(draw->dims) as
       * the icon's true square extents) and then converted back to
       * normalised [0,1], so a non-square viewport does not skew the
       * rotated icon. */
      if (draw->rotation != 0.0f)
      {
         float cx     = (x1 + x2) * 0.5f;
         float cy     = (y1 + y2) * 0.5f;
         float half_w = VIDEO_SCALE_W(draw->dims) * 0.5f;
         float half_h = VIDEO_SCALE_H(draw->dims) * 0.5f;
         if (draw->scale_factor && draw->scale_factor != 1.0f)
         {
            half_w *= draw->scale_factor;
            half_h *= draw->scale_factor;
         }
         {
            float c      = cosf(draw->rotation);
            float s      = sinf(draw->rotation);
            float inv_vw = 1.0f / (float)video_width;
            float inv_vh = 1.0f / (float)video_height;
            float ox[4], oy[4];
            float rx[4], ry[4];
            int   k;
            /* Assigned, not initialised: C89 wants constant initialisers */
            ox[0] = -half_w; ox[1] =  half_w; ox[2] = -half_w; ox[3] =  half_w;
            oy[0] = -half_h; oy[1] = -half_h; oy[2] =  half_h; oy[3] =  half_h;
            for (k = 0; k < 4; k++)
            {
               rx[k] = (ox[k] * c - oy[k] * s) * inv_vw;
               ry[k] = (ox[k] * s + oy[k] * c) * inv_vh;
            }
            quad[0].x = cx + rx[2]; quad[0].y = cy + ry[2]; quad[0].z = 0.5f;
            quad[0].u = 0.0f; quad[0].v = 1.0f; quad[0].color = col[2];

            quad[1].x = cx + rx[3]; quad[1].y = cy + ry[3]; quad[1].z = 0.5f;
            quad[1].u = 1.0f; quad[1].v = 1.0f; quad[1].color = col[3];

            quad[2].x = cx + rx[0]; quad[2].y = cy + ry[0]; quad[2].z = 0.5f;
            quad[2].u = 0.0f; quad[2].v = 0.0f; quad[2].color = col[0];

            quad[3].x = cx + rx[1]; quad[3].y = cy + ry[1]; quad[3].z = 0.5f;
            quad[3].u = 1.0f; quad[3].v = 0.0f; quad[3].color = col[1];
         }
      }
      else
      {
         quad[0].x = x1; quad[0].y = y2; quad[0].z = 0.5f;
         quad[0].u = 0.0f; quad[0].v = 1.0f; quad[0].color = col[2];

         quad[1].x = x2; quad[1].y = y2; quad[1].z = 0.5f;
         quad[1].u = 1.0f; quad[1].v = 1.0f; quad[1].color = col[3];

         quad[2].x = x1; quad[2].y = y1; quad[2].z = 0.5f;
         quad[2].u = 0.0f; quad[2].v = 0.0f; quad[2].color = col[0];

         quad[3].x = x2; quad[3].y = y1; quad[3].z = 0.5f;
         quad[3].u = 1.0f; quad[3].v = 0.0f; quad[3].color = col[1];
      }

      /* Top-down ortho: maps X [0,1]->[-1,1], Y [0,1]->[1,-1] (Y=0 at top).
       * Column-major (transposed) layout for the Cg stock shader which
       * uses mul(matrix, vector).  This is the transpose of the HLSL
       * driver's row-major topdown_ortho. */
      {
         float topdown_ortho[16];
         cg_renderchain_t *_chain = (cg_renderchain_t*)d3d->renderchain_data;
         CGparameter cgp = cgGetNamedParameter(
               (CGprogram)_chain->stock_shader.vprg, "modelViewProj");
         d3d9_ortho_pixels(topdown_ortho, video_dims,
               -1.0f, true);
         if (cgp)
            cgD3D9SetUniformMatrix(cgp, (const D3DMATRIX*)topdown_ortho);
         /* Re-bind programs to commit the updated MVP to the GPU.
          * cgD3D9BindProgram pushes the parameter values that were
          * set via cgD3D9SetUniformMatrix into the hardware registers;
          * without this, the GPU keeps using whatever matrix was
          * active when the programs were last bound. */
         cgD3D9BindProgram((CGprogram)_chain->stock_shader.fprg);
         cgD3D9BindProgram((CGprogram)_chain->stock_shader.vprg);
         CG_DEBUG_CHECK(_chain->cgCtx, "single-sprite draw BindProgram");
      }

      gfx_display_d3d9_cg_bind_texture(draw, d3d);
      if (draw->pipeline_id == VIDEO_SHADER_XMB_PLASTIC
            && _chain && _chain->plastic_shader)
         cgD3D9BindProgram(_chain->plastic_shader);

      if (quad != quad_up)
      {
         d3d9_menu_vbuf_unmap(d3d);
         IDirect3DDevice9_SetStreamSource(dev, 0,
               (LPDIRECT3DVERTEXBUFFER9)d3d->menu_display.buffer,
               0, sizeof(Vertex));
         IDirect3DDevice9_DrawPrimitive(dev, D3DPT_TRIANGLESTRIP,
               vb_start, 2);
         if (draw->pipeline_id == VIDEO_SHADER_XMB_PLASTIC && _chain)
            cgD3D9BindProgram((CGprogram)_chain->stock_shader.fprg);
         return;
      }

      IDirect3DDevice9_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP,
            2, quad, sizeof(Vertex));
      if (draw->pipeline_id == VIDEO_SHADER_XMB_PLASTIC && _chain)
         cgD3D9BindProgram((CGprogram)_chain->stock_shader.fprg);

      /* DrawPrimitiveUP unbinds the stream source, re-bind it */
      IDirect3DDevice9_SetStreamSource(dev, 0,
            (LPDIRECT3DVERTEXBUFFER9)d3d->menu_display.buffer,
            0, sizeof(Vertex));
      return;
   }

   /* Multi-vertex path: explicit vertex/tex_coord/color arrays, a
    * strip of at least three */
   if (draw->coords->vertices < 3)
      return;
   if (!(pv = d3d9_menu_vbuf_map(d3d, draw->coords->vertices, &start)))
      return;

   vertex       = draw->coords->vertex;
   tex_coord    = draw->coords->tex_coord;
   color        = draw->coords->color;

   if (!vertex)
      vertex    = &d3d9_cg_vertexes[0];
   if (!tex_coord)
      tex_coord = &d3d9_cg_tex_coords[0];

   for (i = 0; i < draw->coords->vertices; i++)
   {
      int colors[4];

      colors[0]   = *color++ * 0xFF;
      colors[1]   = *color++ * 0xFF;
      colors[2]   = *color++ * 0xFF;
      colors[3]   = *color++ * 0xFF;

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
   d3d9_menu_vbuf_unmap(d3d);

   /* Bottom-up ortho: X [0,1]->[-1,1], Y [0,1]->[-1,1].
    * gfx_display provides explicit vertex coordinates in bottom-up
    * normalised space (see gfx_display_draw_texture_slice comment:
    * "vertex coords are specified bottom-up"). */
   {
      float bottomup_ortho[16];
      cg_renderchain_t *_chain = (cg_renderchain_t*)d3d->renderchain_data;
      d3d9_ortho_pixels(bottomup_ortho, video_dims,
            1.0f, true);
      {
         CGparameter cgp = cgGetNamedParameter(
               (CGprogram)_chain->stock_shader.vprg, "modelViewProj");
         if (cgp)
            cgD3D9SetUniformMatrix(cgp, (const D3DMATRIX*)bottomup_ortho);
      }
      cgD3D9BindProgram((CGprogram)_chain->stock_shader.fprg);
      cgD3D9BindProgram((CGprogram)_chain->stock_shader.vprg);
      CG_DEBUG_CHECK(_chain->cgCtx, "multi-vertex draw BindProgram");
   }

   gfx_display_d3d9_cg_bind_texture(draw, d3d);

   count = draw->coords->vertices - 2;

   IDirect3DDevice9_SetStreamSource(dev, 0,
         (LPDIRECT3DVERTEXBUFFER9)d3d->menu_display.buffer,
         0, sizeof(Vertex));
   IDirect3DDevice9_DrawPrimitive(dev, D3DPT_TRIANGLESTRIP, start, count);
}

static void gfx_display_d3d9_cg_draw_pipeline(gfx_display_ctx_draw_t *draw,
      gfx_display_t *p_disp,
      void *data, unsigned video_dims)
{
   struct video_coords *ca               = NULL;
   d3d9_video_t *d3d                     = (d3d9_video_t*)data;
   const struct d3d9_cg_effect *fx;

   if (!d3d || !draw || !(fx = (const struct d3d9_cg_effect*)draw->effect))
      return;
   /* One that would not compile is drawn as the background is: its
    * coordinates, blend and the stock shader are left as they are */
   if (!d3d9_cg_effect_drawable(d3d, fx))
      return;

   ca                                    = gfx_display_effect_coords(p_disp);

   if (!ca)

      return;

   draw->pos                             = VIDEO_POS_PACK(0, 0);
   draw->coords                          = NULL;
   draw->matrix_data                     = NULL;

   if (ca)
      draw->coords                       = ca;

   switch ((fx->flags & GFX_EFFECT_MESH) ? 1 : 0)
   {
      case 1:
      {
         uint32_t mesh_id = p_disp->effect_mesh->id;

         if (     d3d9_cg_menu_pipeline_vbo
               && d3d9_cg_menu_pipeline_mesh_id != mesh_id)
         {
            IDirect3DVertexBuffer9_Release(d3d9_cg_menu_pipeline_vbo);
            d3d9_cg_menu_pipeline_vbo = NULL;
         }

         if (!d3d9_cg_menu_pipeline_vbo)
         {
            unsigned i;
            Vertex *verts = NULL;

            if (FAILED(IDirect3DDevice9_CreateVertexBuffer(
                        d3d->dev, p_disp->effect_mesh->vertex_count * sizeof(Vertex),
                        D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT,
                        &d3d9_cg_menu_pipeline_vbo, NULL)))
            {
               d3d9_cg_menu_pipeline_vbo = NULL;
               draw->coords = NULL;
               return;
            }

            if (FAILED(IDirect3DVertexBuffer9_Lock(
                        d3d9_cg_menu_pipeline_vbo, 0, 0, (void**)&verts, 0)))
            {
               IDirect3DVertexBuffer9_Release(d3d9_cg_menu_pipeline_vbo);
               d3d9_cg_menu_pipeline_vbo = NULL;
               draw->coords = NULL;
               return;
            }

            for (i = 0; i < p_disp->effect_mesh->vertex_count; i++)
            {
               verts[i].x     = ca->vertex[i * 2 + 0];
               verts[i].y     = ca->vertex[i * 2 + 1];
               verts[i].z     = 0.5f;
               verts[i].u     = 0.0f;
               verts[i].v     = 0.0f;
               verts[i].color = D3DCOLOR_ARGB(0xFF, 0xFF, 0xFF, 0xFF);
            }

            if (FAILED(IDirect3DVertexBuffer9_Unlock(
                        d3d9_cg_menu_pipeline_vbo)))
            {
               IDirect3DVertexBuffer9_Release(d3d9_cg_menu_pipeline_vbo);
               d3d9_cg_menu_pipeline_vbo = NULL;
               draw->coords = NULL;
               return;
            }
            d3d9_cg_menu_pipeline_mesh_id = mesh_id;
         }

         IDirect3DDevice9_SetStreamSource(d3d->dev, 0,
               d3d9_cg_menu_pipeline_vbo, 0, sizeof(Vertex));

         IDirect3DDevice9_SetRenderState(d3d->dev,
               D3DRS_SRCBLEND, (fx->flags & GFX_EFFECT_BLEND_ADD)
                  ? D3DBLEND_ONE : D3DBLEND_DESTCOLOR);
         IDirect3DDevice9_SetRenderState(d3d->dev,
               D3DRS_DESTBLEND, D3DBLEND_ONE);
         IDirect3DDevice9_SetRenderState(d3d->dev,
               D3DRS_ALPHABLENDENABLE, TRUE);
         break;
      }

      default:
      {
         static struct video_coords blank_coords = {0};

         /* Fullscreen quad for snow/bokeh/snowflake effects.
          * Use clip-space vertices directly [-1,1] to avoid
          * MVP matrix dependency. */
         if (!d3d9_cg_menu_fullscreen_vbo)
         {
            Vertex verts[4];
            verts[0].x = -1.0f; verts[0].y = -1.0f; verts[0].z = 0.0f;
            verts[0].u = 0.0f;  verts[0].v = 1.0f;
            verts[0].color = D3DCOLOR_ARGB(0xFF, 0xFF, 0xFF, 0xFF);
            verts[1].x =  1.0f; verts[1].y = -1.0f; verts[1].z = 0.0f;
            verts[1].u = 1.0f;  verts[1].v = 1.0f;
            verts[1].color = D3DCOLOR_ARGB(0xFF, 0xFF, 0xFF, 0xFF);
            verts[2].x = -1.0f; verts[2].y =  1.0f; verts[2].z = 0.0f;
            verts[2].u = 0.0f;  verts[2].v = 0.0f;
            verts[2].color = D3DCOLOR_ARGB(0xFF, 0xFF, 0xFF, 0xFF);
            verts[3].x =  1.0f; verts[3].y =  1.0f; verts[3].z = 0.0f;
            verts[3].u = 1.0f;  verts[3].v = 0.0f;
            verts[3].color = D3DCOLOR_ARGB(0xFF, 0xFF, 0xFF, 0xFF);

            {
               void *_vbuf = NULL;
               if (SUCCEEDED(IDirect3DDevice9_CreateVertexBuffer(
                           d3d->dev, 4 * sizeof(Vertex),
                           D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT,
                           (LPDIRECT3DVERTEXBUFFER9*)&_vbuf, NULL)))
                  d3d9_cg_menu_fullscreen_vbo = (LPDIRECT3DVERTEXBUFFER9)_vbuf;
            }

            if (d3d9_cg_menu_fullscreen_vbo)
            {
               void *lock = NULL;
               IDirect3DVertexBuffer9_Lock(
                     (LPDIRECT3DVERTEXBUFFER9)d3d9_cg_menu_fullscreen_vbo,
                     0, 0, &lock, 0);
               if (lock)
               {
                  memcpy(lock, verts, sizeof(verts));
                  IDirect3DVertexBuffer9_Unlock(
                        (LPDIRECT3DVERTEXBUFFER9)d3d9_cg_menu_fullscreen_vbo);
               }
            }
         }

         if (d3d9_cg_menu_fullscreen_vbo)
         {
            IDirect3DDevice9_SetStreamSource(d3d->dev, 0,
                  (LPDIRECT3DVERTEXBUFFER9)d3d9_cg_menu_fullscreen_vbo,
                  0, sizeof(Vertex));
         }

         blank_coords.vertices = 4;
         draw->coords          = &blank_coords;

         IDirect3DDevice9_SetRenderState(d3d->dev,
               D3DRS_SRCBLEND,  D3DBLEND_SRCALPHA);
         IDirect3DDevice9_SetRenderState(d3d->dev,
               D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
         IDirect3DDevice9_SetRenderState(d3d->dev,
               D3DRS_ALPHABLENDENABLE, TRUE);
         break;
      }
   }

   /* Time increment and uniform setting is handled in the draw
    * function after cgD3D9BindProgram, since Cg requires the
    * program to be bound before setting uniforms. */
}

static void gfx_display_d3d9_cg_scissor_begin(void *data, unsigned video_dims,
      int x, int y, unsigned dims)
{
   unsigned width        = VIDEO_SCALE_W(dims);
   unsigned height       = VIDEO_SCALE_H(dims);
   RECT rect;
   d3d9_video_t *d3d9 = (d3d9_video_t*)data;

   if (!d3d9)
      return;

   rect.left          = x;
   rect.top           = y;
   rect.right         = width + x;
   rect.bottom        = height + y;

   IDirect3DDevice9_SetScissorRect(d3d9->dev, &rect);
}

static void gfx_display_d3d9_cg_scissor_end(void *data, unsigned video_dims)
{
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   RECT rect;
   d3d9_video_t            *d3d9 = (d3d9_video_t*)data;

   if (!d3d9)
      return;

   rect.left            = 0;
   rect.top             = 0;
   rect.right           = video_width;
   rect.bottom          = video_height;

   IDirect3DDevice9_SetScissorRect(d3d9->dev, &rect);
}

/*
 * FONT DRIVER
 */

typedef struct
{
   LPDIRECT3DTEXTURE9            texture;
   const font_renderer_driver_t *font_driver;
   void                         *font_data;
   struct font_atlas             *atlas;
   unsigned                      tex_dims;
   /* Scratch buffer to avoid per-line malloc/free in font rendering */
   Vertex                       *scratch_verts;
   unsigned                      scratch_capacity; /* in Vertex count */
   d3d9_video_t                 *d3d;
   bool xmb_plastic;
} d3d9_cg_font_t;

static void *d3d9_cg_font_init(void *data,
      const char *font_path, float font_size,
      bool is_threaded)
{
   unsigned i, j;
   d3d9_video_t    *d3d  = (d3d9_video_t*)data;
   d3d9_cg_font_t *font = (d3d9_cg_font_t*)calloc(1, sizeof(*font));

   if (!font)
      return NULL;

   if (!font_renderer_create_default(
            &font->font_driver, &font->font_data,
            font_path, font_size, FONT_ATLAS_FORMAT_A8))
   {
      free(font);
      return NULL;
   }

   font->d3d        = d3d;
   font->atlas      = font->font_driver->get_atlas(font->font_data);
   /* The glyphs are drawn: what follows is the device's */
   d3d9_device_begin(d3d);
   /* The atlas may grow, up to the largest texture the device takes;
    * the draw remakes the texture when the atlas's size has changed */
   {
      D3DCAPS9 caps;
      if (     SUCCEEDED(IDirect3DDevice9_GetDeviceCaps(d3d->dev, &caps))
            && caps.MaxTextureWidth  > 0
            && caps.MaxTextureHeight > 0)
         font->atlas->max_dims = VIDEO_SCALE_PACK(
               caps.MaxTextureWidth, caps.MaxTextureHeight);
   }
   font->tex_dims   = VIDEO_SCALE_PACK(font->atlas->width,
         font->atlas->height);

   /* Create an A8R8G8B8 texture from the A8 atlas buffer.
    * D3D9 doesn't universally support D3DFMT_A8
    * as a texture format, so we expand it. */
   font->texture    = NULL;
   {
      void *_tbuf = NULL;
      if (SUCCEEDED(d3d9_tex_create(d3d->dev,
                  VIDEO_SCALE_W(font->tex_dims), VIDEO_SCALE_H(font->tex_dims), 1, 0,
                  D3DFMT_A8R8G8B8,
                  (LPDIRECT3DTEXTURE9*)&_tbuf)))
         font->texture = (LPDIRECT3DTEXTURE9)_tbuf;
   }

   if (font->texture)
   {
      D3DLOCKED_RECT lr;

      if (SUCCEEDED(d3d9_tex_lock(
                  font->texture, 0, &lr, NULL, 0)))
      {
         for (j = 0; j < font->atlas->height; j++)
         {
            uint32_t       *dst = (uint32_t*)((uint8_t*)lr.pBits + j * lr.Pitch);
            const uint8_t  *src = font->atlas->buffer + j * font->atlas->width;
            for (i = 0; i < font->atlas->width; i++)
               dst[i] = D3DCOLOR_ARGB(src[i], 0xFF, 0xFF, 0xFF);
         }
         d3d9_tex_unlock(font->texture, 0, true);
      }
   }

   d3d9_device_end(d3d);

   font->atlas->dirty = false;
   return font;
}

static void d3d9_cg_font_free(void *data, bool is_threaded)
{
   d3d9_cg_font_t *font = (d3d9_cg_font_t*)data;

   if (!font)
      return;

   if (font->font_driver && font->font_data)
      font->font_driver->free(font->font_data);

   if (font->texture)
   {
      d3d9_device_begin(font->d3d);
      d3d9_tex_release(font->texture);
      d3d9_device_end(font->d3d);
   }

   free(font->scratch_verts);
   free(font);
}

static int d3d9_cg_font_get_message_width(void *data, const char *msg,
      size_t msg_len, float scale)
{
   d3d9_cg_font_t *font = (d3d9_cg_font_t*)data;
   if (!font)
      return 0;
   return font_renderer_get_message_width(font->font_driver,
         font->font_data, msg, msg_len, scale);
}

/* Emit a single glyph quad (6 vertices for two triangles)
 * into the output vertex array. Returns the number of
 * vertices written (always 6). */
static INLINE unsigned d3d9_cg_font_emit_quad(
      Vertex *pv,
      float x, float y, float w, float h,
      float tex_u, float tex_v, float tex_w, float tex_h,
      D3DCOLOR color)
{
   /* Triangle 1: top-left, top-right, bottom-left */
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

   /* Triangle 2: top-right, bottom-right, bottom-left */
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


/* Get or grow the scratch vertex buffer for font rendering.
 * Avoids per-line calloc/free on the hot path. */
static INLINE Vertex *d3d9_cg_font_get_scratch(
      d3d9_cg_font_t *font, unsigned needed)
{
   if (needed > font->scratch_capacity)
   {
      unsigned new_cap = needed > 1536 ? needed : 1536; /* 256 glyphs * 6 verts */
      Vertex *tmp = (Vertex*)realloc(font->scratch_verts, new_cap * sizeof(Vertex));
      if (!tmp)
         return NULL;
      font->scratch_verts    = tmp;
      font->scratch_capacity = new_cap;
   }
   memset(font->scratch_verts, 0, needed * sizeof(Vertex));
   return font->scratch_verts;
}


static void d3d9_cg_font_bind_atlas(d3d9_video_t *d3d, d3d9_cg_font_t *font)
{
   IDirect3DDevice9_SetTexture(d3d->dev, 0,
         (IDirect3DBaseTexture9*)font->texture);
   IDirect3DDevice9_SetSamplerState(d3d->dev,
         0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
   IDirect3DDevice9_SetSamplerState(d3d->dev,
         0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
   IDirect3DDevice9_SetSamplerState(d3d->dev,
         0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
   IDirect3DDevice9_SetSamplerState(d3d->dev,
         0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
}

/* A line's glyphs, @vs shadow vertices at @start and @vf foreground
 * ones @fg_off further, drawn where they were written in the menu's
 * vertex buffer */
static void d3d9_cg_font_draw_vbuf(d3d9_video_t *d3d, d3d9_cg_font_t *font,
      unsigned start, unsigned fg_off, unsigned vs, unsigned vf)
{
   d3d9_menu_vbuf_unmap(d3d);
   if (!vs && !vf)
      return;
   d3d9_cg_font_bind_atlas(d3d, font);
   IDirect3DDevice9_SetStreamSource(d3d->dev, 0,
         (LPDIRECT3DVERTEXBUFFER9)d3d->menu_display.buffer,
         0, sizeof(Vertex));
   if (vs)
      IDirect3DDevice9_DrawPrimitive(d3d->dev, D3DPT_TRIANGLELIST,
            start, vs / 3);
   if (vf)
      IDirect3DDevice9_DrawPrimitive(d3d->dev, D3DPT_TRIANGLELIST,
            start + fg_off, vf / 3);
}

/* Draws @vert_count glyph vertices from @verts with the atlas bound,
 * and puts the menu's vertex stream back. */
static void d3d9_cg_font_draw_verts(d3d9_video_t *d3d, d3d9_cg_font_t *font,
      Vertex *verts, unsigned vert_count)
{
   d3d9_cg_font_bind_atlas(d3d, font);

   IDirect3DDevice9_DrawPrimitiveUP(d3d->dev,
         D3DPT_TRIANGLELIST,
         vert_count / 3,
         verts,
         sizeof(Vertex));

   /* DrawPrimitiveUP unbinds stream source, re-bind for
    * subsequent display draws in the same frame */
   IDirect3DDevice9_SetStreamSource(d3d->dev, 0,
         (LPDIRECT3DVERTEXBUFFER9)d3d->menu_display.buffer,
         0, sizeof(Vertex));
}

static void d3d9_cg_font_bind_block(void *data, void *userdata)
{
   d3d9_cg_font_t *font = (d3d9_cg_font_t*)data;
   video_font_raster_block_t *block = (video_font_raster_block_t*)userdata;
   if (font)
      font->xmb_plastic = block && block->xmb_plastic;
}

static void d3d9_cg_font_render_msg(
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
   d3d9_cg_font_t *font  = (d3d9_cg_font_t*)data;
   d3d9_video_t     *d3d   = (d3d9_video_t*)userdata;
   float             width  = 0.0f;
   unsigned          height = 0;

   if (!d3d || !font || !msg || !*msg)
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

   /* Enable alpha blending for font rendering */
   IDirect3DDevice9_SetRenderState(d3d->dev,
         D3DRS_SRCBLEND,  D3DBLEND_SRCALPHA);
   IDirect3DDevice9_SetRenderState(d3d->dev,
         D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
   IDirect3DDevice9_SetRenderState(d3d->dev,
         D3DRS_ALPHABLENDENABLE, TRUE);

   /* Use top-down ortho: Y=0->top, Y=1->bottom, matching Ozone coords.
    * Transposed for the Cg stock shader's mul(matrix, vector) order. */
   {
      float topdown_ortho[16];
      cg_renderchain_t *_chain = (cg_renderchain_t*)d3d->renderchain_data;
      CGparameter cgp = cgGetNamedParameter(
            (CGprogram)_chain->stock_shader.vprg, "modelViewProj");
      d3d9_ortho_pixels(topdown_ortho, d3d->vp.full_dims,
            -1.0f, true);
      if (cgp)
         cgD3D9SetUniformMatrix(cgp, (const D3DMATRIX*)topdown_ortho);
   }

   /* Update atlas texture if dirty */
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
         respecified      = true;
         if (font->texture)
            d3d9_tex_release(font->texture);

         font->tex_dims   = VIDEO_SCALE_PACK(font->atlas->width,
               font->atlas->height);
         font->texture    = NULL;
         {
            void *_tbuf = NULL;
            if (SUCCEEDED(d3d9_tex_create(d3d->dev,
                        VIDEO_SCALE_W(font->tex_dims), VIDEO_SCALE_H(font->tex_dims), 1, 0,
                        D3DFMT_A8R8G8B8,
                        (LPDIRECT3DTEXTURE9*)&_tbuf)))
               font->texture = (LPDIRECT3DTEXTURE9)_tbuf;
         }
      }

      if (font->texture)
      {
         unsigned r;
         /* A recreated texture has no previous contents, so the whole
          * atlas is converted; otherwise each dirty rectangle the font
          * renderers tracked. Managed pool textures track locked
          * sub-rects natively. */
         unsigned rects = respecified
            ? 1 : font_atlas_dirty_rects(font->atlas);
         for (r = 0; r < rects; r++)
         {
            unsigned i, j, xy0, xy1, x0, y0, x1, y1;
            D3DLOCKED_RECT lr;
            RECT rect;
            font_atlas_dirty_rect(font->atlas, r, &xy0, &xy1);
            x0 = VIDEO_SCALE_W(xy0);
            y0 = VIDEO_SCALE_H(xy0);
            x1 = VIDEO_SCALE_W(xy1);
            y1 = VIDEO_SCALE_H(xy1);

            if (     respecified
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

            if (SUCCEEDED(d3d9_tex_lock(
                        font->texture, 0, &lr, &rect, 0)))
            {
               /* lr.pBits addresses the top-left of the locked rect */
               for (j = 0; j < y1 - y0; j++)
               {
                  uint32_t       *dst = (uint32_t*)((uint8_t*)lr.pBits
                        + j * lr.Pitch);
                  const uint8_t  *src = font->atlas->buffer
                        + (size_t)(y0 + j) * font->atlas->width + x0;
                  for (i = 0; i < x1 - x0; i++)
                     dst[i] = D3DCOLOR_ARGB(src[i], 0xFF, 0xFF, 0xFF);
               }
               d3d9_tex_unlock(font->texture, 0, true);
            }
         }
      }
      font->atlas->dirty = false;
   }

   /* Set vertex declaration and stock Cg shader for DrawPrimitiveUP */
   IDirect3DDevice9_SetVertexDeclaration(d3d->dev,
         (LPDIRECT3DVERTEXDECLARATION9)d3d->menu_display.decl);
   {
      cg_renderchain_t *_chain = (cg_renderchain_t*)d3d->renderchain_data;
      if (_chain)
      {
         cgD3D9BindProgram(font->xmb_plastic && _chain->font_plastic_shader
               ? _chain->font_plastic_shader
               : (CGprogram)_chain->stock_shader.fprg);
         cgD3D9BindProgram((CGprogram)_chain->stock_shader.vprg);
         CG_DEBUG_CHECK(_chain->cgCtx, "font_render BindProgram");
      }
   }

   {
      bool has_drop                    = drop_x || drop_y;
      bool line_ok                     = false;
      bool line_vbuf                   = false;
      unsigned vb_start                = 0;
      unsigned fg_off                  = 0;
      Vertex *verts_s                  = NULL;
      Vertex *verts_f                  = NULL;
      unsigned vs                      = 0;
      unsigned vf                      = 0;
      int lx_s                         = 0;
      int ly_s                         = 0;
      int lx_f                         = 0;
      int ly_f                         = 0;
      float inv_vp_w                   = 0.0f;
      float inv_vp_h                   = 0.0f;
      float inv_tex_w                  = 0.0f;
      float inv_tex_h                  = 0.0f;
      const struct font_glyph* (*get_glyph)(void*, uint32_t)
                                       = font->font_driver->get_glyph;
      void *font_data                  = font->font_data;
      const struct font_glyph *glyph_q = get_glyph(font_data, '?');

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
       * that order, the shadow behind. */
#define D3D9_FONT_QUAD(dst, px, py, glyph, col) \
      d3d9_cg_font_emit_quad(dst, \
            ((px) + (glyph)->draw_offset_x * scale) * inv_vp_w, \
            ((py) + (glyph)->draw_offset_y * scale) * inv_vp_h, \
            VIDEO_SCALE_W((glyph)->dims) * scale * inv_vp_w, \
            VIDEO_SCALE_H((glyph)->dims) * scale * inv_vp_h, \
            VIDEO_SCALE_W((glyph)->atlas_pos) * inv_tex_w, \
            VIDEO_SCALE_H((glyph)->atlas_pos) * inv_tex_h, \
            VIDEO_SCALE_W((glyph)->dims) * inv_tex_w, \
            VIDEO_SCALE_H((glyph)->dims) * inv_tex_h, \
            col)
#define FONT_LAYOUT_ALIGNED (text_align == TEXT_ALIGN_RIGHT \
            || text_align == TEXT_ALIGN_CENTER)
#define FONT_LAYOUT_SKIP(line, bytes) ((bytes) == 0)
#define FONT_LAYOUT_LINE(line, line_width, count, bytes) \
      do \
      { \
         float line_y = y - (float)(line) * line_height; \
         float fx     = x; \
         (void)(count); \
         vs = vf = 0; \
         fg_off    = (unsigned)(bytes) * 6; \
         line_vbuf = !!(verts_s = d3d9_menu_vbuf_map(d3d, \
                  (unsigned)(bytes) * 12, &vb_start)); \
         if (!line_vbuf) \
            verts_s = d3d9_cg_font_get_scratch(font, (bytes) * 12); \
         if (!(line_ok = !!verts_s)) \
            break; \
         verts_f   = verts_s + fg_off; \
         inv_vp_w  = 1.0f / (float)width; \
         inv_vp_h  = 1.0f / (float)height; \
         inv_tex_w = 1.0f / (float)VIDEO_SCALE_W(font->tex_dims); \
         inv_tex_h = 1.0f / (float)VIDEO_SCALE_H(font->tex_dims); \
         if (text_align == TEXT_ALIGN_RIGHT) \
            fx -= (float)((line_width) * scale) / (float)width; \
         else if (text_align == TEXT_ALIGN_CENTER) \
            fx -= (float)((line_width) * scale) / (float)width / 2.0f; \
         lx_f = roundf(fx * width); \
         ly_f = roundf((1.0f - line_y) * height); \
         if (has_drop) \
         { \
            float sx = x + scale * drop_x / (float)width; \
            if (text_align == TEXT_ALIGN_RIGHT) \
               sx -= (float)((line_width) * scale) / (float)width; \
            else if (text_align == TEXT_ALIGN_CENTER) \
               sx -= (float)((line_width) * scale) / (float)width / 2.0f; \
            lx_s = roundf(sx * width); \
            ly_s = roundf((1.0f - (line_y + scale * drop_y \
                        / (float)height)) * height); \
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
         if (has_drop) \
         { \
            vs   += D3D9_FONT_QUAD(&verts_s[vs], lx_s, ly_s, glyph, \
                  color_dark); \
            lx_s += (glyph)->advance_x * scale; \
            ly_s += (glyph)->advance_y * scale; \
         } \
         vf   += D3D9_FONT_QUAD(&verts_f[vf], lx_f, ly_f, glyph, color); \
         lx_f += (glyph)->advance_x * scale; \
         ly_f += (glyph)->advance_y * scale; \
      } while (0)
#define FONT_LAYOUT_LINE_END() \
      do \
      { \
         if (line_vbuf) \
         { \
            line_vbuf = false; \
            d3d9_cg_font_draw_vbuf(d3d, font, vb_start, fg_off, vs, vf); \
            break; \
         } \
         if (vs) \
            d3d9_cg_font_draw_verts(d3d, font, verts_s, vs); \
         if (vf) \
            d3d9_cg_font_draw_verts(d3d, font, verts_f, vf); \
      } while (0)
#include "../font_layout.h"
#undef D3D9_FONT_QUAD
   }

   if (font->xmb_plastic)
   {
      cg_renderchain_t *_chain = (cg_renderchain_t*)d3d->renderchain_data;
      if (_chain)
         cgD3D9BindProgram((CGprogram)_chain->stock_shader.fprg);
   }

}

static const struct font_glyph *d3d9_cg_font_get_glyph(
      void *data, uint32_t code)
{
   d3d9_cg_font_t *font = (d3d9_cg_font_t*)data;
   if (font && font->font_driver)
      return font->font_driver->get_glyph(
            (void*)font->font_data, code);
   return NULL;
}

static bool d3d9_cg_font_get_line_metrics(
      void *data, struct font_line_metrics **metrics)
{
   d3d9_cg_font_t *font = (d3d9_cg_font_t*)data;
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

static INLINE bool d3d9_cg_validate_param_name(const char *name)
{
   int i;
   static const char *illegal[] = {
      "PREV.",
      "PREV1.",
      "PREV2.",
      "PREV3.",
      "PREV4.",
      "PREV5.",
      "PREV6.",
      "ORIG.",
      "IN.",
      "PASS",
   };

   if (!name)
      return false;

   for (i = 0; i < (int)ARRAY_SIZE(illegal); i++)
      if (strstr(name, illegal[i]) == name)
         return false;

   return true;
}

static INLINE CGparameter d3d9_cg_find_param_from_semantic(
      CGparameter param, const char *sem)
{
   for (; param; param = cgGetNextParameter(param))
   {
      const char *semantic = NULL;
      if (cgGetParameterType(param) == CG_STRUCT)
      {
         CGparameter ret = d3d9_cg_find_param_from_semantic(
               cgGetFirstStructParameter(param), sem);

         if (ret)
            return ret;
      }

      if (     (cgGetParameterDirection(param)   != CG_IN)
            || (cgGetParameterVariability(param) != CG_VARYING))
         continue;

      semantic = cgGetParameterSemantic(param);
      if (!semantic)
         continue;

      if (     string_is_equal(sem, semantic)
            && d3d9_cg_validate_param_name(cgGetParameterName(param)))
         return param;
   }

   return NULL;
}

static bool d3d9_cg_load_program(cg_renderchain_t *chain,
      struct shader_pass *pass,
      const char *prog, bool path_is_file)
{
   const char *list           = NULL;
   char *listing_f            = NULL;
   char *listing_v            = NULL;
   CGprofile vertex_profile   = cgD3D9GetLatestVertexProfile();
   CGprofile fragment_profile = cgD3D9GetLatestPixelProfile();
   const char **fragment_opts = cgD3D9GetOptimalOptions(fragment_profile);
   const char **vertex_opts   = cgD3D9GetOptimalOptions(vertex_profile);
   CGcontext cgCtx            = chain->cgCtx;

   /* Build new option arrays with -DPARAMETER_UNIFORM appended.
    * Without this define, shaders that guard their uniform parameter
    * declarations with #ifdef PARAMETER_UNIFORM (e.g. CRT-Caligari)
    * fall through to #define constants, making the parameters
    * impossible to change at runtime via cgD3D9SetUniform. */
   const char *f_opts_with_param[64];
   const char *v_opts_with_param[64];
   unsigned f_count = 0;
   unsigned v_count = 0;

   if (fragment_opts)
      for (; fragment_opts[f_count] && f_count < 62; f_count++)
         f_opts_with_param[f_count] = fragment_opts[f_count];
   f_opts_with_param[f_count++] = "-DPARAMETER_UNIFORM";
   f_opts_with_param[f_count]   = NULL;

   if (vertex_opts)
      for (; vertex_opts[v_count] && v_count < 62; v_count++)
         v_opts_with_param[v_count] = vertex_opts[v_count];
   v_opts_with_param[v_count++] = "-DPARAMETER_UNIFORM";
   v_opts_with_param[v_count]   = NULL;

   if (
            (fragment_profile == CG_PROFILE_UNKNOWN)
         || (vertex_profile   == CG_PROFILE_UNKNOWN))
   {
      RARCH_ERR("[D3D9 Cg] Invalid profile type.\n");
      goto error;
   }

   RARCH_LOG("[D3D9 Cg] Vertex profile: %s.\n",
         cgGetProfileString(vertex_profile));
   RARCH_LOG("[D3D9 Cg] Fragment profile: %s.\n",
         cgGetProfileString(fragment_profile));

   if (path_is_file && prog && *prog)
      pass->fprg = cgCreateProgramFromFile(cgCtx, CG_SOURCE,
            prog, fragment_profile, "main_fragment", f_opts_with_param);
   else
      pass->fprg = cgCreateProgram(cgCtx, CG_SOURCE, stock_cg_d3d9_program,
            fragment_profile, "main_fragment", f_opts_with_param);

   list = cgGetLastListing(cgCtx);
   if (list)
      listing_f = strdup(list);

   if (path_is_file && prog && *prog)
      pass->vprg = cgCreateProgramFromFile(cgCtx, CG_SOURCE,
            prog, vertex_profile, "main_vertex", v_opts_with_param);
   else
      pass->vprg = cgCreateProgram(cgCtx, CG_SOURCE, stock_cg_d3d9_program,
            vertex_profile, "main_vertex", v_opts_with_param);

   list = cgGetLastListing(cgCtx);
   if (list)
      listing_v = strdup(list);

   if (!pass->fprg || !pass->vprg)
      goto error;

   cgD3D9LoadProgram((CGprogram)pass->fprg, true, 0);
   {
      CGerror _cg_err = cgGetError();
      if (_cg_err != CG_NO_ERROR)
      {
         RARCH_ERR("[D3D9 Cg] LoadProgram (fragment) failed: %s.\n",
               cgGetErrorString(_cg_err));
         goto error;
      }
   }
   cgD3D9LoadProgram((CGprogram)pass->vprg, true, 0);
   {
      CGerror _cg_err = cgGetError();
      if (_cg_err != CG_NO_ERROR)
      {
         RARCH_ERR("[D3D9 Cg] LoadProgram (vertex) failed: %s.\n",
               cgGetErrorString(_cg_err));
         goto error;
      }
   }

   free(listing_f);
   free(listing_v);

   return true;

error:
   RARCH_ERR("[D3D9 Cg] Cg error: %s.\n", cgGetErrorString(cgGetError()));
   if (listing_f)
      RARCH_ERR("[D3D9 Cg] Fragment: %s.\n", listing_f);
   else if (listing_v)
      RARCH_ERR("[D3D9 Cg] Vertex: %s.\n", listing_v);
   free(listing_f);
   free(listing_v);

   /* Drop any partially-created program objects so add_pass doesn't
    * inherit half-loaded handles -- previously these leaked, and on
    * cgD3D9LoadProgram failure pass->fprg was a valid Cg object
    * (just not GPU-loaded) which the renderer would happily try to
    * bind every frame. */
   if (pass->fprg)
   {
      cgDestroyProgram((CGprogram)pass->fprg);
      pass->fprg = NULL;
   }
   if (pass->vprg)
   {
      cgDestroyProgram((CGprogram)pass->vprg);
      pass->vprg = NULL;
   }

   return false;
}


/* Installed effect @i's programs in @chain's context, and the
 * parameters they read, found now rather than every frame */
static bool d3d9_cg_effect_compile(cg_renderchain_t *chain, unsigned i)
{
   CGcontext cgCtx            = chain->cgCtx;
   CGprofile vertex_profile   = cgD3D9GetLatestVertexProfile();
   CGprofile fragment_profile = cgD3D9GetLatestPixelProfile();
   const char *src            = d3d9_cg_effects[i].desc->hlsl_sm3;
   struct d3d9_cg_effect_prog *prog = &chain->effects[i];

   memset(prog, 0, sizeof(*prog));
   if (   !src
       || fragment_profile == CG_PROFILE_UNKNOWN
       || vertex_profile   == CG_PROFILE_UNKNOWN)
      return false;

   prog->fprg = cgCreateProgram(cgCtx, CG_SOURCE, src, fragment_profile,
         "main_fragment", cgD3D9GetOptimalOptions(fragment_profile));
   prog->vprg = cgCreateProgram(cgCtx, CG_SOURCE, src, vertex_profile,
         "main_vertex", cgD3D9GetOptimalOptions(vertex_profile));
   if (     !prog->fprg || !prog->vprg
         || (cgD3D9LoadProgram(prog->fprg, true, 0), cgGetError() != CG_NO_ERROR)
         || (cgD3D9LoadProgram(prog->vprg, true, 0), cgGetError() != CG_NO_ERROR))
   {
      RARCH_WARN("[D3D9 Cg] Could not compile a menu effect, it is drawn with the stock shader.\n");
      if (prog->fprg)
         cgDestroyProgram(prog->fprg);
      if (prog->vprg)
         cgDestroyProgram(prog->vprg);
      memset(prog, 0, sizeof(*prog));
      return false;
   }
   prog->mvp     = cgGetNamedParameter(prog->vprg, "modelViewProj");
   prog->vtime   = cgGetNamedParameter(prog->vprg, "time");
   prog->ftime   = cgGetNamedParameter(prog->fprg, "time");
   if (!prog->ftime)
      prog->ftime = cgGetNamedParameter(prog->fprg, "_time");
   prog->ribbon  = cgGetNamedParameter(prog->vprg, "Ribbon");
   prog->voutput = cgGetNamedParameter(prog->vprg, "OutputSize");
   prog->foutput = cgGetNamedParameter(prog->fprg, "OutputSize");
   if (!prog->foutput)
      prog->foutput = cgGetNamedParameter(prog->fprg, "_OutputSize");
   prog->alpha   = cgGetNamedParameter(prog->fprg, "alpha");
   return true;
}

static void *gfx_display_d3d9_cg_effect_install(void *data,
      const gfx_display_effect_desc_t *desc)
{
   d3d9_video_t *d3d = (d3d9_video_t*)data;
   cg_renderchain_t *chain;
   unsigned i;
   if (     !d3d || !desc || !desc->hlsl_sm3
         || d3d9_cg_effect_count >= ARRAY_SIZE(d3d9_cg_effects))
      return NULL;
   i                         = d3d9_cg_effect_count++;
   d3d9_cg_effects[i].desc   = desc;
   d3d9_cg_effects[i].flags  = desc->flags;
   /* The chain there is now; one made later makes it too */
   if ((chain = (cg_renderchain_t*)d3d->renderchain_data))
      d3d9_cg_effect_compile(chain, i);
   return &d3d9_cg_effects[i];
}

static bool d3d9_cg_renderchain_init_shader_fvf(
      d3d9_cg_renderchain_t *chain,
      struct shader_pass *pass)
{
   CGparameter param;
   unsigned index, i, count;
   unsigned tex_index                          = 0;
   bool texcoord0_taken                        = false;
   bool texcoord1_taken                        = false;
   bool stream_taken[4]                        = {false};
   static const D3DVERTEXELEMENT9 decl_end     = D3DDECL_END();
   D3DVERTEXELEMENT9 decl[MAXD3DDECLLENGTH]    = {{0}};
   bool indices[MAXD3DDECLLENGTH]              = {false};
   CGprogram vprg                              = (CGprogram)pass->vprg;

   if (cgD3D9GetVertexDeclaration(vprg, decl) == CG_FALSE)
      return false;

   for (count = 0; count < MAXD3DDECLLENGTH; count++)
   {
      if (memcmp(&decl_end, &decl[count], sizeof(decl_end)) == 0)
         break;
   }

   /* This is completely insane.
    * We do not have a good and easy way of setting up our
    * attribute streams, so we have to do it ourselves, yay!
    *
    * Stream 0      => POSITION
    * Stream 1      => TEXCOORD0
    * Stream 2      => TEXCOORD1
    * Stream 3      => COLOR     (Not really used for anything.)
    * Stream {4..N} => Texture coord streams for varying resources
    *                  which have no semantics.
    */


   param    = d3d9_cg_find_param_from_semantic(cgGetFirstParameter(vprg, CG_PROGRAM), "POSITION");
   if (!param)
      param = d3d9_cg_find_param_from_semantic(cgGetFirstParameter(vprg, CG_PROGRAM), "POSITION0");

   if (param)
   {
      static const D3DVERTEXELEMENT9 element =
      {
         0, 0 * sizeof(float),
         D3DDECLTYPE_FLOAT3,
         D3DDECLMETHOD_DEFAULT,
         D3DDECLUSAGE_POSITION,
         0
      };
      stream_taken[0] = true;
      index           = cgGetParameterResourceIndex(param);
      decl[index]     = element;
      indices[index]  = true;

      RARCH_LOG("[D3D9 Cg] FVF POSITION semantic found.\n");
   }

   param = d3d9_cg_find_param_from_semantic(cgGetFirstParameter(vprg, CG_PROGRAM), "TEXCOORD");
   if (!param)
      param = d3d9_cg_find_param_from_semantic(cgGetFirstParameter(vprg, CG_PROGRAM), "TEXCOORD0");

   if (param)
   {
      static const D3DVERTEXELEMENT9 tex_coord0 = D3D9_DECL_FVF_TEXCOORD(1, 3, 0);
      stream_taken[1] = true;
      texcoord0_taken = true;
      index           = cgGetParameterResourceIndex(param);
      decl[index]     = tex_coord0;
      indices[index]  = true;

      RARCH_LOG("[D3D9 Cg] FVF TEXCOORD0 semantic found.\n");
   }

   param = d3d9_cg_find_param_from_semantic(cgGetFirstParameter(vprg, CG_PROGRAM), "TEXCOORD1");
   if (param)
   {
      static const D3DVERTEXELEMENT9 tex_coord1    = D3D9_DECL_FVF_TEXCOORD(2, 5, 1);
      stream_taken[2] = true;
      texcoord1_taken = true;
      index           = cgGetParameterResourceIndex(param);
      decl[index]     = tex_coord1;
      indices[index]  = true;

      RARCH_LOG("[D3D9 Cg] FVF TEXCOORD1 semantic found.\n");
   }

   param = d3d9_cg_find_param_from_semantic(cgGetFirstParameter(vprg, CG_PROGRAM), "COLOR");
   if (!param)
      param = d3d9_cg_find_param_from_semantic(cgGetFirstParameter(vprg, CG_PROGRAM), "COLOR0");

   if (param)
   {
      static const D3DVERTEXELEMENT9 color = DECL_FVF_COLOR(3, 7, 0);
      stream_taken[3] = true;
      index           = cgGetParameterResourceIndex(param);
      decl[index]     = color;
      indices[index]  = true;

      RARCH_LOG("[D3D9 Cg] FVF COLOR0 semantic found.\n");
   }

   /* Stream {0, 1, 2, 3} might be already taken. Find first vacant stream. */
   for (index = 0; index < 4; index++)
   {
      if (!stream_taken[index])
         break;
   }

   /* Find first vacant texcoord declaration. */
   if (texcoord0_taken && texcoord1_taken)
      tex_index = 2;
   else if (texcoord1_taken && !texcoord0_taken)
      tex_index = 0;
   else if (texcoord0_taken && !texcoord1_taken)
      tex_index = 1;

   for (i = 0; i < count; i++)
   {
      if (indices[i])
         pass->attrib_map[i] = 0;
      else
      {
         /* D3D9_DECL_FVF_TEXCOORD(index, 3, tex_index), field by field:
          * C89 wants constant initialisers */
         D3DVERTEXELEMENT9 elem;
         elem.Stream     = (WORD)(index);
         elem.Offset     = (WORD)(3 * sizeof(float));
         elem.Type       = D3DDECLTYPE_FLOAT2;
         elem.Method     = D3DDECLMETHOD_DEFAULT;
         elem.Usage      = D3DDECLUSAGE_TEXCOORD;
         elem.UsageIndex = (BYTE)(tex_index);

         pass->attrib_map[i] = (unsigned char)index;

         decl[i]     = elem;

         /* Find next vacant stream. */
         while ((++index < 4) && stream_taken[index])
            index++;

         /* Find next vacant texcoord declaration. */
         if ((++tex_index == 1) && texcoord1_taken)
            tex_index++;
      }
   }


   return (SUCCEEDED(IDirect3DDevice9_CreateVertexDeclaration(chain->dev,
               (const D3DVERTEXELEMENT9*)decl,
               (IDirect3DVertexDeclaration9**)&pass->vertex_decl)));
}

static void d3d9_cg_renderchain_bind_orig(
      d3d9_cg_renderchain_t *chain,
      LPDIRECT3DDEVICE9 dev,
      struct shader_pass *pass)
{
   CGparameter param;
   float video_size[2];
   float texture_size[2];
   struct shader_pass *first_pass = (struct shader_pass*)&chain->passes[0];
   CGprogram fprg             = (CGprogram)pass->fprg;
   CGprogram vprg             = (CGprogram)pass->vprg;
   video_size[0]              = VIDEO_SCALE_W(first_pass->last_dims);
   video_size[1]              = VIDEO_SCALE_H(first_pass->last_dims);
   texture_size[0]            = VIDEO_SCALE_W(first_pass->info.tex_dims);
   texture_size[1]            = VIDEO_SCALE_H(first_pass->info.tex_dims);

   /* Vertex program */
   param                      = cgGetNamedParameter(vprg, "ORIG.video_size");
   if (param)
      cgD3D9SetUniform(param, &video_size);
   param                      = cgGetNamedParameter(vprg, "ORIG.texture_size");
   if (param)
      cgD3D9SetUniform(param, &texture_size);

   /* Fragment program */
   param                      = cgGetNamedParameter(fprg, "ORIG.video_size");
   if (param)
      cgD3D9SetUniform(param, &video_size);
   param                      = cgGetNamedParameter(fprg, "ORIG.texture_size");
   if (param)
      cgD3D9SetUniform(param, &texture_size);

   param = cgGetNamedParameter(fprg, "ORIG.texture");

   if (param)
   {
      unsigned index = cgGetParameterResourceIndex(param);
      int32_t orig_filter = d3d_translate_filter(first_pass->info.pass->filter);
      IDirect3DDevice9_SetTexture(chain->dev, index, (IDirect3DBaseTexture9*)first_pass->tex);
      IDirect3DDevice9_SetSamplerState(chain->dev,
            index, D3DSAMP_MINFILTER, orig_filter);
      IDirect3DDevice9_SetSamplerState(chain->dev,
            index, D3DSAMP_MAGFILTER, orig_filter);
      IDirect3DDevice9_SetSamplerState(chain->dev, index, D3DSAMP_ADDRESSU, D3DTADDRESS_BORDER);
      IDirect3DDevice9_SetSamplerState(chain->dev, index, D3DSAMP_ADDRESSV, D3DTADDRESS_BORDER);
      d3d9_note_bound_slot(&chain->bound_tex, index);
   }

   param = cgGetNamedParameter(vprg, "ORIG.tex_coord");
   if (param)
   {
      LPDIRECT3DVERTEXBUFFER9 vert_buf = (LPDIRECT3DVERTEXBUFFER9)first_pass->vertex_buf;
      unsigned index = pass->attrib_map[cgGetParameterResourceIndex(param)];

      IDirect3DDevice9_SetStreamSource(chain->dev, index, vert_buf, 0,
sizeof(struct D3D9CGVertex));
      d3d9_note_bound_slot(&chain->bound_vert, index);
   }
}

static void d3d9_cg_renderchain_bind_prev(d3d9_cg_renderchain_t *chain,
      LPDIRECT3DDEVICE9 dev,
      struct shader_pass *pass)
{
   unsigned i;
   float texture_size[2];
   int32_t prev_filter = d3d_translate_filter(chain->passes[0].info.pass->filter);
   static const char *prev_names[] = {
      "PREV",
      "PREV1",
      "PREV2",
      "PREV3",
      "PREV4",
      "PREV5",
      "PREV6",
   };

   texture_size[0] = VIDEO_SCALE_W(chain->passes[0].info.tex_dims);
   texture_size[1] = VIDEO_SCALE_H(chain->passes[0].info.tex_dims);

   for (i = 0; i < TEXTURES - 1; i++)
   {
      char attr[64];
      CGparameter param;
      float video_size[2];
      CGprogram fprg = (CGprogram)pass->fprg;
      CGprogram vprg = (CGprogram)pass->vprg;
      size_t _len    = strlcpy(attr, prev_names[i], sizeof(attr));

      video_size[0]  = VIDEO_SCALE_W(chain->prev.last_dims[
            (chain->prev.ptr - (i + 1)) & TEXTURESMASK]);
      video_size[1]  = VIDEO_SCALE_H(chain->prev.last_dims[
            (chain->prev.ptr - (i + 1)) & TEXTURESMASK]);

      strlcpy_lit(attr + _len, ".texture", sizeof(attr) - _len);
      param = cgGetNamedParameter(fprg, attr);
      if (param)
      {
         unsigned         index = cgGetParameterResourceIndex(param);
         LPDIRECT3DTEXTURE9 tex = (LPDIRECT3DTEXTURE9)
            chain->prev.tex[
            (chain->prev.ptr - (i + 1)) & TEXTURESMASK];

         IDirect3DDevice9_SetTexture(chain->dev, index, (IDirect3DBaseTexture9*)tex);
         d3d9_note_bound_slot(&chain->bound_tex, index);
         chain->prev.sampled = true;

         IDirect3DDevice9_SetSamplerState(chain->dev, index, D3DSAMP_MINFILTER,
               prev_filter);
         IDirect3DDevice9_SetSamplerState(chain->dev, index, D3DSAMP_MAGFILTER,
               prev_filter);
         IDirect3DDevice9_SetSamplerState(chain->dev, index, D3DSAMP_ADDRESSU, D3DTADDRESS_BORDER);
         IDirect3DDevice9_SetSamplerState(chain->dev, index, D3DSAMP_ADDRESSV, D3DTADDRESS_BORDER);
      }

      strlcpy_lit(attr + _len, ".tex_coord", sizeof(attr) - _len);
      param = cgGetNamedParameter(vprg, attr);
      if (param)
      {
         LPDIRECT3DVERTEXBUFFER9 vert_buf = (LPDIRECT3DVERTEXBUFFER9)
            chain->prev.vertex_buf[
            (chain->prev.ptr - (i + 1)) & TEXTURESMASK];
         unsigned index = pass->attrib_map[cgGetParameterResourceIndex(param)];

         IDirect3DDevice9_SetStreamSource(chain->dev, index, vert_buf, 0,
               sizeof(struct D3D9CGVertex));
         d3d9_note_bound_slot(&chain->bound_vert, index);
      }

      strlcpy_lit(attr + _len, ".video_size",   sizeof(attr) - _len);

      param = cgGetNamedParameter(vprg, attr);
      if (param)
         cgD3D9SetUniform(param, &video_size);
      param = cgGetNamedParameter(fprg, attr);
      if (param)
         cgD3D9SetUniform(param, &video_size);

      strlcpy_lit(attr + _len, ".texture_size", sizeof(attr) - _len);
      param = cgGetNamedParameter(vprg, attr);
      if (param)
         cgD3D9SetUniform(param, &texture_size);
      param = cgGetNamedParameter(fprg, attr);
      if (param)
         cgD3D9SetUniform(param, &texture_size);

   }
}

static void d3d9_cg_renderchain_bind_pass(
      d3d9_cg_renderchain_t *chain,
      LPDIRECT3DDEVICE9 dev,
      struct shader_pass *pass, unsigned pass_index)
{
   unsigned i;
   CGprogram fprg               = (CGprogram)pass->fprg;
   CGprogram vprg               = (CGprogram)pass->vprg;

   for (i = 1; i < pass_index - 1; i++)
   {
      CGparameter param;
      float video_size[2];
      float texture_size[2];
      char pass_base[64];
      struct shader_pass *curr_pass = (struct shader_pass*)&chain->passes[i];
      size_t _len = snprintf(pass_base, sizeof(pass_base), "PASS%u", i);

      video_size[0]   = VIDEO_SCALE_W(curr_pass->last_dims);
      video_size[1]   = VIDEO_SCALE_H(curr_pass->last_dims);
      texture_size[0] = VIDEO_SCALE_W(curr_pass->info.tex_dims);
      texture_size[1] = VIDEO_SCALE_H(curr_pass->info.tex_dims);

      strlcpy_lit(pass_base + _len, ".texture",  sizeof(pass_base) - _len);
      param = cgGetNamedParameter(fprg, pass_base);
      if (param)
      {
         unsigned index = cgGetParameterResourceIndex(param);
         int32_t pass_filter = d3d_translate_filter(curr_pass->info.pass->filter);
         d3d9_note_bound_slot(&chain->bound_tex, index);

         IDirect3DDevice9_SetTexture(chain->dev, index, (IDirect3DBaseTexture9*)curr_pass->tex);
         IDirect3DDevice9_SetSamplerState(chain->dev, index, D3DSAMP_MINFILTER,
               pass_filter);
         IDirect3DDevice9_SetSamplerState(chain->dev, index, D3DSAMP_MAGFILTER,
               pass_filter);
         IDirect3DDevice9_SetSamplerState(chain->dev, index, D3DSAMP_ADDRESSU, D3DTADDRESS_BORDER);
         IDirect3DDevice9_SetSamplerState(chain->dev, index, D3DSAMP_ADDRESSV, D3DTADDRESS_BORDER);
      }

      strlcpy_lit(pass_base + _len, ".tex_coord", sizeof(pass_base) - _len);
      param = cgGetNamedParameter(vprg, pass_base);
      if (param)
      {
         unsigned index = pass->attrib_map[cgGetParameterResourceIndex(param)];

         IDirect3DDevice9_SetStreamSource(chain->dev, index,
               pass->vertex_buf, 0,
               sizeof(struct D3D9CGVertex));
         d3d9_note_bound_slot(&chain->bound_vert, index);
      }

      strlcpy_lit(pass_base + _len, ".video_size",   sizeof(pass_base) - _len);
      param           = cgGetNamedParameter(vprg, pass_base);
      if (param)
         cgD3D9SetUniform(param, &video_size);
      param           = cgGetNamedParameter(fprg, pass_base);
      if (param)
         cgD3D9SetUniform(param, &video_size);

      strlcpy_lit(pass_base + _len, ".texture_size", sizeof(pass_base) - _len);
      param           = cgGetNamedParameter(vprg, pass_base);
      if (param)
         cgD3D9SetUniform(param, &texture_size);
      param           = cgGetNamedParameter(fprg, pass_base);
      if (param)
         cgD3D9SetUniform(param, &texture_size);

   }
}

static void d3d9_cg_deinit_progs(cg_renderchain_t *chain)
{
   int i;

   if (chain->chain.pass_count >= 1)
   {
      d3d9_vertex_buffer_free(NULL, chain->chain.passes[0].vertex_decl);

      for (i = 1; i < (int)chain->chain.pass_count; i++)
      {
         if (chain->chain.passes[i].tex)
            IDirect3DTexture9_Release(chain->chain.passes[i].tex);
         chain->chain.passes[i].tex = NULL;
         d3d9_vertex_buffer_free(
               chain->chain.passes[i].vertex_buf,
               chain->chain.passes[i].vertex_decl);

         if (chain->chain.passes[i].fprg)
            cgDestroyProgram((CGprogram)chain->chain.passes[i].fprg);
         if (chain->chain.passes[i].vprg)
            cgDestroyProgram((CGprogram)chain->chain.passes[i].vprg);
      }
   }

   if (chain->plastic_shader)
      cgDestroyProgram(chain->plastic_shader);
   chain->plastic_shader = NULL;
   if (chain->font_plastic_shader)
      cgDestroyProgram(chain->font_plastic_shader);
   chain->font_plastic_shader = NULL;
   if (chain->stock_shader.fprg)
      cgDestroyProgram((CGprogram)chain->stock_shader.fprg);
   if (chain->stock_shader.vprg)
      cgDestroyProgram((CGprogram)chain->stock_shader.vprg);
}

void d3d9_cg_renderchain_free(void *data)
{
   int i;
   cg_renderchain_t *chain = (cg_renderchain_t*)data;

   if (!chain)
      return;

   /* Release previous frame textures and vertex buffers */
   for (i = 0; i < TEXTURES; i++)
   {
      if (chain->chain.prev.tex[i])
         d3d9_sw_fb_release(chain->chain.sw_fb, chain->chain.prev.tex[i]);
      if (chain->chain.prev.vertex_buf[i])
         d3d9_vertex_buffer_free(chain->chain.prev.vertex_buf[i], NULL);
   }

   d3d9_cg_deinit_progs(chain);

   for (i = 0; i < (int)chain->chain.lut_count; i++)
   {
      if (chain->chain.luts[i].tex)
         d3d9_tex_release(chain->chain.luts[i].tex);
   }

   cgD3D9UnloadAllPrograms();
   cgD3D9SetDevice(NULL);


   if (chain->cgCtx)
      cgDestroyContext(chain->cgCtx);

   free(chain);
}

static bool d3d9_cg_renderchain_init_shader(d3d9_video_t *d3d,
      cg_renderchain_t *renderchain)
{
   CGcontext cgCtx    = cgCreateContext();

   if (!cgCtx)
   {
      RARCH_ERR("[D3D9 Cg] Failed to create Cg context.\n");
      return false;
   }

   if (FAILED(cgD3D9SetDevice((IDirect3DDevice9*)d3d->dev)))
      return false;

   renderchain->cgCtx = cgCtx;
   return true;
}

static bool d3d9_cg_renderchain_create_first_pass(
      LPDIRECT3DDEVICE9 dev,
      cg_renderchain_t   *cg_chain,
      d3d9_cg_renderchain_t *chain,
      const struct LinkInfo *info, unsigned _fmt)
{
   unsigned i;
   struct shader_pass pass;
   static const math_matrix_4x4 ident = VIDEO_MVP_IDENTITY;
   unsigned fmt = (_fmt == RETRO_PIXEL_FORMAT_RGB565) ?
      D3DFMT_R5G6B5 : D3DFMT_X8R8G8B8;

   IDirect3DDevice9_SetTransform(dev, D3DTS_WORLD, (D3DMATRIX*)&ident);
   IDirect3DDevice9_SetTransform(dev, D3DTS_VIEW,  (D3DMATRIX*)&ident);

   pass.info        = *info;
   pass.last_dims   = 0;


   chain->prev.ptr  = 0;

   {
      int32_t init_filter = d3d_translate_filter(info->pass->filter);
      for (i = 0; i < TEXTURES; i++)
      {
         chain->prev.last_dims[i]   = 0;
         chain->prev.vertex_buf[i]  = NULL;
            {
               void *_vbuf = NULL;
               if (SUCCEEDED(IDirect3DDevice9_CreateVertexBuffer(
                           chain->dev, 4 * sizeof(struct D3D9CGVertex),
                           D3DUSAGE_WRITEONLY, 0,
                           D3DPOOL_DEFAULT,
                           (LPDIRECT3DVERTEXBUFFER9*)&_vbuf, NULL)))
                  chain->prev.vertex_buf[i] = (LPDIRECT3DVERTEXBUFFER9)_vbuf;
            }

         if (!chain->prev.vertex_buf[i])
            return false;

         chain->prev.tex[i] = NULL;
         {
            void *_tbuf = NULL;
            if (SUCCEEDED(d3d9_tex_create(chain->dev,
                        VIDEO_SCALE_W(info->tex_dims),
                        VIDEO_SCALE_H(info->tex_dims), 1, 0,
                        (D3DFORMAT)fmt,
                        (LPDIRECT3DTEXTURE9*)&_tbuf)))
               chain->prev.tex[i] = (LPDIRECT3DTEXTURE9)_tbuf;
         }

         if (!chain->prev.tex[i])
            return false;

         IDirect3DDevice9_SetTexture(chain->dev, 0, (IDirect3DBaseTexture9*)chain->prev.tex[i]);
         IDirect3DDevice9_SetSamplerState(dev,
               0, D3DSAMP_MINFILTER, init_filter);
         IDirect3DDevice9_SetSamplerState(dev,
               0, D3DSAMP_MAGFILTER, init_filter);
         IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_ADDRESSU, D3DTADDRESS_BORDER);
         IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_ADDRESSV, D3DTADDRESS_BORDER);
         IDirect3DDevice9_SetTexture(chain->dev, 0, NULL);
      }
   }

   d3d9_cg_load_program((cg_renderchain_t*)cg_chain, &pass, info->pass->source.path, true);

   if (!d3d9_cg_renderchain_init_shader_fvf(chain, &pass))
      return false;
   chain->passes[chain->pass_count++] = pass;
   return true;
}

static bool d3d9_cg_renderchain_init(
      d3d9_video_t *d3d,
      LPDIRECT3DDEVICE9 dev,
      const D3DVIEWPORT9 *out_vp,
      const struct LinkInfo *info,
      bool rgb32)
{
   cg_renderchain_t *chain        = (cg_renderchain_t*)d3d->renderchain_data;
   unsigned fmt                   = (rgb32) ? RETRO_PIXEL_FORMAT_XRGB8888 : RETRO_PIXEL_FORMAT_RGB565;

   if (!d3d9_cg_renderchain_init_shader(d3d, chain))
   {
      RARCH_ERR("[D3D9 Cg] Failed to initialize shader subsystem.\n");
      return false;
   }

   chain->chain.dev            = dev;
   chain->chain.out_vp         = (D3DVIEWPORT9*)out_vp;
   chain->chain.pixel_size     = (fmt == RETRO_PIXEL_FORMAT_RGB565) ? 2 : 4;

   if (!d3d9_cg_renderchain_create_first_pass(dev, chain, &chain->chain, info, fmt))
      return false;
   if (!d3d9_cg_load_program((cg_renderchain_t*)chain, &chain->stock_shader, NULL, false))
      return false;

   {
      char source[1536];
      if (xmb_plastic_source(source, sizeof(source),
               XMB_PLASTIC_SM3_PREFIX, "return plastic;}", false))
      {
         chain->plastic_shader = cgCreateProgram(chain->cgCtx,
               CG_SOURCE, source, CG_PROFILE_PS_3_0, "main", NULL);
         if (chain->plastic_shader)
         {
            cgD3D9LoadProgram(chain->plastic_shader, true, 0);
            if (cgGetError() != CG_NO_ERROR)
            {
               cgDestroyProgram(chain->plastic_shader);
               chain->plastic_shader = NULL;
            }
         }
      }
   }
   {
      char source[1536];
      if (xmb_plastic_source(source, sizeof(source),
               XMB_PLASTIC_SM3_PREFIX, "return plastic;}", true))
      {
         chain->font_plastic_shader = cgCreateProgram(chain->cgCtx,
               CG_SOURCE, source, CG_PROFILE_PS_3_0, "main", NULL);
         if (chain->font_plastic_shader)
         {
            cgD3D9LoadProgram(chain->font_plastic_shader, true, 0);
            if (cgGetError() != CG_NO_ERROR)
            {
               cgDestroyProgram(chain->font_plastic_shader);
               chain->font_plastic_shader = NULL;
            }
         }
      }
   }

   cgD3D9BindProgram((CGprogram)chain->stock_shader.fprg);
   cgD3D9BindProgram((CGprogram)chain->stock_shader.vprg);
   CG_DEBUG_CHECK(chain->cgCtx, "renderchain_init BindProgram");

   /* The installed menu effects, in this chain's context */
   {
      unsigned e;
      for (e = 0; e < d3d9_cg_effect_count; e++)
         d3d9_cg_effect_compile(chain, e);
   }

   return true;
}

static bool d3d9_cg_renderchain_add_pass(void *data, const struct LinkInfo *info)
{
   LPDIRECT3DTEXTURE9      tex = NULL;
   LPDIRECT3DVERTEXBUFFER9 vertbuf = NULL;
   struct shader_pass pass;
   cg_renderchain_t *chain     = (cg_renderchain_t*)data;
   d3d9_cg_renderchain_t *_chain = &chain->chain;

   /* Zero everything first so the bail-out path has a well-defined
    * struct to clean up: load_program may leave vprg/fprg as NULL
    * on failure (stack garbage otherwise), and the post-fail cleanup
    * in renderchain_free / set_shader fallback walks these fields. */
   memset(&pass, 0, sizeof(pass));
   pass.info                   = *info;

   pass.pool                   = D3DPOOL_DEFAULT;

   /* Cg compile/link failure was previously swallowed here, leaving
    * vprg/fprg NULL but the pass still appended to the chain.  The
    * render path then bound NULL programs every frame -> black
    * screen with no recovery short of restarting the driver.
    * Bail now and let init_chain unwind. */
   if (!d3d9_cg_load_program((cg_renderchain_t*)chain, &pass,
            info->pass->source.path, true))
      goto error;

   if (!d3d9_cg_renderchain_init_shader_fvf(_chain, &pass))
      goto error;

   if (!SUCCEEDED(IDirect3DDevice9_CreateVertexBuffer(
               _chain->dev, 4 * sizeof(struct D3D9CGVertex),
               D3DUSAGE_WRITEONLY, 0,
               D3DPOOL_DEFAULT,
               (LPDIRECT3DVERTEXBUFFER9*)&vertbuf, NULL)))
      vertbuf = NULL;

   if (!vertbuf)
      goto error;

   pass.vertex_buf = vertbuf;

   {
      void *_tbuf = NULL;
      if (SUCCEEDED(IDirect3DDevice9_CreateTexture(_chain->dev,
                  VIDEO_SCALE_W(info->tex_dims),
                  VIDEO_SCALE_H(info->tex_dims), 1,
                  D3DUSAGE_RENDERTARGET,
                  (_chain->passes[
                  _chain->pass_count - 1].info.pass->fbo.flags & FBO_SCALE_FLAG_FP_FBO)
                  ? D3DFMT_A32B32G32R32F : D3DFMT_A8R8G8B8,
                  D3DPOOL_DEFAULT,
                  (struct IDirect3DTexture9**)&_tbuf, NULL)))
         tex = (LPDIRECT3DTEXTURE9)_tbuf;
   }

   if (!tex)
      goto error;

   pass.tex        = tex;

   IDirect3DDevice9_SetTexture(_chain->dev, 0, (IDirect3DBaseTexture9*)pass.tex);
   IDirect3DDevice9_SetSamplerState(_chain->dev, 0, D3DSAMP_ADDRESSU, D3DTADDRESS_BORDER);
   IDirect3DDevice9_SetSamplerState(_chain->dev, 0, D3DSAMP_ADDRESSV, D3DTADDRESS_BORDER);
   IDirect3DDevice9_SetTexture(_chain->dev, 0, (IDirect3DBaseTexture9*)NULL);

   _chain->passes[_chain->pass_count++] = pass;

   return true;

error:
   /* Release whatever we managed to create before the failure point.
    * pass is a stack local that's about to be discarded, so anything
    * the chain doesn't take ownership of must be freed here. */
   if (pass.vprg)
      cgDestroyProgram((CGprogram)pass.vprg);
   if (pass.fprg)
      cgDestroyProgram((CGprogram)pass.fprg);
   if (pass.vertex_decl)
      IDirect3DVertexDeclaration9_Release(
            (LPDIRECT3DVERTEXDECLARATION9)pass.vertex_decl);
   if (vertbuf)
      IDirect3DVertexBuffer9_Release(vertbuf);
   if (tex)
      IDirect3DTexture9_Release(tex);
   return false;
}

static void d3d9_cg_renderchain_calc_and_set_shader_mvp(
      CGprogram data, /* stock vertex program */
      unsigned vp_width, unsigned vp_height,
      unsigned rotation)
{
   math_matrix_4x4 matrix;
   CGparameter cgp = cgGetNamedParameter(data, "modelViewProj");

   /* Folded: transpose(ortho(0,W,0,H,0,1) * rot_z(angle)) */
   {
      float angle = rotation * (D3D_PI / 2.0);
      float c     = cosf(angle);
      float s     = sinf(angle);
      float rw    = 2.0f / vp_width;
      float rh    = 2.0f / vp_height;
      memset(&matrix, 0, sizeof(matrix));
      MAT_ELEM_4X4(matrix, 0, 0) =  rw * c;
      MAT_ELEM_4X4(matrix, 1, 0) = -rh * s;
      MAT_ELEM_4X4(matrix, 3, 0) = -c + s;
      MAT_ELEM_4X4(matrix, 0, 1) =  rw * s;
      MAT_ELEM_4X4(matrix, 1, 1) =  rh * c;
      MAT_ELEM_4X4(matrix, 3, 1) = -s - c;
      MAT_ELEM_4X4(matrix, 2, 2) =  1.0f;
      MAT_ELEM_4X4(matrix, 3, 3) =  1.0f;
   }

   if (cgp)
   {
      cgD3D9SetUniformMatrix(cgp, (D3DMATRIX*)&matrix);
      CG_DEBUG_CHECK(NULL, "calc_and_set_shader_mvp SetUniformMatrix");
   }
}

static void d3d9_cg_renderchain_render_pass(
      d3d9_cg_renderchain_t *chain,
      struct shader_pass *pass,
      unsigned pass_index,
      unsigned width, unsigned height,
      unsigned out_width, unsigned out_height,
      unsigned vp_width, unsigned vp_height,
      unsigned rotation,
      struct video_shader *shader,
      D3DVIEWPORT9 *vp)
{
   unsigned i;
   CGprogram fprg  = (CGprogram)pass->fprg;
   CGprogram vprg  = (CGprogram)pass->vprg;
   int32_t filter  = d3d_translate_filter(pass->info.pass->filter);

   IDirect3DDevice9_SetViewport(chain->dev, vp);

   /* Update vertex buffer if dimensions changed */
   if (pass->last_dims != VIDEO_SCALE_PACK(width, height))
   {
      struct D3D9CGVertex vert[4];
      void *verts        = NULL;
      float          _u  = (float)(width)
         / VIDEO_SCALE_W(pass->info.tex_dims);
      float          _v  = (float)(height)
         / VIDEO_SCALE_H(pass->info.tex_dims);

      pass->last_dims    = VIDEO_SCALE_PACK(width, height);

      vert[0].x         = 0.0f;
      vert[0].y         = out_height;
      vert[0].z         = 0.5f;
      vert[0].u         = 0.0f;
      vert[0].v         = 0.0f;
      vert[0].lut_u     = 0.0f;
      vert[0].lut_v     = 0.0f;
      vert[0].r         = 1.0f;
      vert[0].g         = 1.0f;
      vert[0].b         = 1.0f;
      vert[0].a         = 1.0f;

      vert[1].x         = out_width;
      vert[1].y         = out_height;
      vert[1].z         = 0.5f;
      vert[1].u         = _u;
      vert[1].v         = 0.0f;
      vert[1].lut_u     = 1.0f;
      vert[1].lut_v     = 0.0f;
      vert[1].r         = 1.0f;
      vert[1].g         = 1.0f;
      vert[1].b         = 1.0f;
      vert[1].a         = 1.0f;

      vert[2].x         = 0.0f;
      vert[2].y         = 0.0f;
      vert[2].z         = 0.5f;
      vert[2].u         = 0.0f;
      vert[2].v         = _v;
      vert[2].lut_u     = 0.0f;
      vert[2].lut_v     = 1.0f;
      vert[2].r         = 1.0f;
      vert[2].g         = 1.0f;
      vert[2].b         = 1.0f;
      vert[2].a         = 1.0f;

      vert[3].x         = out_width;
      vert[3].y         = 0.0f;
      vert[3].z         = 0.5f;
      vert[3].u         = _u;
      vert[3].v         = _v;
      vert[3].lut_u     = 1.0f;
      vert[3].lut_v     = 1.0f;
      vert[3].r         = 1.0f;
      vert[3].g         = 1.0f;
      vert[3].b         = 1.0f;
      vert[3].a         = 1.0f;

      /* Align texels and vertices.
       *
       * Fixes infamous 'half-texel offset' issue of D3D9
       *	http://msdn.microsoft.com/en-us/library/bb219690%28VS.85%29.aspx.
       */
      for (i = 0; i < 4; i++)
      {
         vert[i].x -= 0.5f;
         vert[i].y += 0.5f;
      }

      IDirect3DVertexBuffer9_Lock(pass->vertex_buf, 0, 0, &verts, D3DLOCK_DISCARD);
      if (verts)
      {
         memcpy(verts, vert, sizeof(vert));
         IDirect3DVertexBuffer9_Unlock(pass->vertex_buf);
      }
   }

   d3d9_cg_renderchain_calc_and_set_shader_mvp(vprg, vp_width, vp_height, rotation);

   /* Set shader parameters */
   {
      float frame_cnt;
      float video_size[2];
      float texture_size[2];
      float output_size[2];

      CGparameter vp_video_size   = cgGetNamedParameter(vprg, "IN.video_size");
      CGparameter vp_texture_size = cgGetNamedParameter(vprg, "IN.texture_size");
      CGparameter vp_output_size  = cgGetNamedParameter(vprg, "IN.output_size");
      CGparameter vp_frame_count  = cgGetNamedParameter(vprg, "IN.frame_count");
      CGparameter fp_video_size   = cgGetNamedParameter(fprg, "IN.video_size");
      CGparameter fp_texture_size = cgGetNamedParameter(fprg, "IN.texture_size");
      CGparameter fp_output_size  = cgGetNamedParameter(fprg, "IN.output_size");
      CGparameter fp_frame_count  = cgGetNamedParameter(fprg, "IN.frame_count");

      video_size[0]        = width;
      video_size[1]        = height;
      texture_size[0]      = VIDEO_SCALE_W(pass->info.tex_dims);
      texture_size[1]      = VIDEO_SCALE_H(pass->info.tex_dims);
      output_size[0]       = vp_width;
      output_size[1]       = vp_height;

      if (pass->info.pass->frame_count_mod)
         frame_cnt         = chain->frame_count
            % pass->info.pass->frame_count_mod;
      else
         /* SM2/SM3 has no uint registers, so frame_count is bound
          * via a float uniform here. fp32 mantissa is 23 bits, so
          * integers above 2^24 cannot be represented exactly. Mask
          * to 24 bits when the shader pass has not declared its own
          * modulo, to keep the implicit cast bit-exact in long
          * sessions. */
         frame_cnt         = chain->frame_count & 0xFFFFFFu;

      if (vp_video_size)
         cgD3D9SetUniform(vp_video_size, &video_size);
      if (vp_texture_size)
         cgD3D9SetUniform(vp_texture_size, &texture_size);
      if (vp_output_size)
         cgD3D9SetUniform(vp_output_size, &output_size);
      if (vp_frame_count)
         cgD3D9SetUniform(vp_frame_count, &frame_cnt);
      CG_DEBUG_CHECK(NULL, "set_shader_params vertex uniforms");

      if (fp_video_size)
         cgD3D9SetUniform(fp_video_size, &video_size);
      if (fp_texture_size)
         cgD3D9SetUniform(fp_texture_size, &texture_size);
      if (fp_output_size)
         cgD3D9SetUniform(fp_output_size, &output_size);
      if (fp_frame_count)
         cgD3D9SetUniform(fp_frame_count, &frame_cnt);
      CG_DEBUG_CHECK(NULL, "set_shader_params fragment uniforms");

      if (shader)
      {
         for (i = 0; i < shader->num_parameters; i++)
         {
            CGparameter cgp_vp = cgGetNamedParameter(vprg, shader->parameters[i].id);
            CGparameter cgp_fp = cgGetNamedParameter(fprg, shader->parameters[i].id);
            float       v      = video_shader_param_get(&shader->parameters[i]);

            if (cgp_vp)
               cgD3D9SetUniform(cgp_vp, &v);
            if (cgp_fp)
               cgD3D9SetUniform(cgp_fp, &v);
         }
         CG_DEBUG_CHECK(NULL, "set_shader_params user parameters");
      }
   }

   /* Bind and draw */
   cgD3D9BindProgram(fprg);
   cgD3D9BindProgram(vprg);
   CG_DEBUG_CHECK(NULL, "renderchain_render_pass BindProgram");

   IDirect3DDevice9_SetTexture(chain->dev, 0, (IDirect3DBaseTexture9*)pass->tex);
   IDirect3DDevice9_SetSamplerState(chain->dev, 0, D3DSAMP_MINFILTER, filter);
   IDirect3DDevice9_SetSamplerState(chain->dev, 0, D3DSAMP_MAGFILTER, filter);

   IDirect3DDevice9_SetVertexDeclaration(chain->dev, pass->vertex_decl);
   for (i = 0; i < 4; i++)
      IDirect3DDevice9_SetStreamSource(chain->dev, i, pass->vertex_buf,
            0, sizeof(struct D3D9CGVertex));

   d3d9_cg_renderchain_bind_orig(chain, chain->dev, pass);
   d3d9_cg_renderchain_bind_prev(chain, chain->dev, pass);

   for (i = 0; i < chain->lut_count; i++)
   {
      CGparameter vparam;
      CGparameter fparam = cgGetNamedParameter(fprg, chain->luts[i].id);
      int bound_index    = -1;

      if (fparam)
      {
         unsigned index  = cgGetParameterResourceIndex(fparam);
         bound_index     = index;
         d3d9_cg_renderchain_add_lut_internal(chain, index, i);
      }

      vparam = cgGetNamedParameter(vprg, chain->luts[i].id);

      if (vparam)
      {
         unsigned index = cgGetParameterResourceIndex(vparam);
         if (index != (unsigned)bound_index)
            d3d9_cg_renderchain_add_lut_internal(chain, index, i);
      }
   }

   if (pass_index >= 3)
      d3d9_cg_renderchain_bind_pass(chain, chain->dev, pass, pass_index);

   IDirect3DDevice9_BeginScene(chain->dev);
   IDirect3DDevice9_DrawPrimitive(chain->dev, D3DPT_TRIANGLESTRIP, 0, 2);
   IDirect3DDevice9_EndScene(chain->dev);

   /* Unbind all textures and vertex streams */
   IDirect3DDevice9_SetSamplerState(chain->dev, 0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
   IDirect3DDevice9_SetSamplerState(chain->dev, 0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);

   for (i = 0; i < chain->bound_tex.count; i++)
   {
      IDirect3DDevice9_SetSamplerState(chain->dev,
            chain->bound_tex.slots[i], D3DSAMP_MINFILTER, D3DTEXF_POINT);
      IDirect3DDevice9_SetSamplerState(chain->dev,
            chain->bound_tex.slots[i], D3DSAMP_MAGFILTER, D3DTEXF_POINT);
      IDirect3DDevice9_SetTexture(chain->dev,
            chain->bound_tex.slots[i], (IDirect3DBaseTexture9*)NULL);
   }

   for (i = 0; i < chain->bound_vert.count; i++)
      IDirect3DDevice9_SetStreamSource(chain->dev, chain->bound_vert.slots[i], 0, 0, 0);

   chain->bound_tex.count  = 0;
   chain->bound_vert.count = 0;
}

/* What to upload of @frame: NULL for the cached frame redrawn, which
 * its slot still holds and is drawn from again. Not where a pass reads
 * the earlier frames, which a redraw moves on. */
static const void *d3d9_cg_renderchain_keep_frame(d3d9_cg_renderchain_t *chain,
      const void *frame, unsigned dims, unsigned pitch,
      const video_frame_info_t *info)
{
   /* The driver's thread draws again what it holds: from this slot */
   if (!frame)
      return NULL;
   if (     !chain->prev.sampled
         && video_frame_held_is(&chain->prev.kept, frame, dims, pitch, info))
   {
      chain->prev.ptr     = (chain->prev.ptr - 1) & TEXTURESMASK;
      return NULL;
   }
   video_frame_held_set(&chain->prev.kept, frame, dims, pitch, info);
   return frame;
}

static void d3d9_cg_renderchain_render(
      d3d9_video_t *d3d,
      const void *frame_data,
      unsigned width, unsigned height,
      unsigned pitch, unsigned rotation, const video_frame_info_t *info)
{
   LPDIRECT3DSURFACE9 back_buffer, target;
   unsigned i, current_width, current_height, out_width = 0, out_height = 0;
   struct shader_pass *last_pass  = NULL;
   struct shader_pass *first_pass = NULL;
   cg_renderchain_t *_chain       = (cg_renderchain_t*)d3d->renderchain_data;
   d3d9_cg_renderchain_t *chain      = (d3d9_cg_renderchain_t*)&_chain->chain;

#ifdef D3D9_HW_RENDER
   if (chain->hw_tex)
      chain->prev.kept.held_src = NULL;
   else
#endif
   frame_data = d3d9_cg_renderchain_keep_frame(chain, frame_data,
         VIDEO_SCALE_PACK(width, height), pitch, info);

   /* Start render: copy prev frame state into pass 0 */
   chain->passes[0].tex         = chain->prev.tex[chain->prev.ptr];
   chain->passes[0].vertex_buf  = chain->prev.vertex_buf[chain->prev.ptr];
   chain->passes[0].last_dims   = chain->prev.last_dims[chain->prev.ptr];

   current_width              = width;
   current_height             = height;

   first_pass                 = (struct shader_pass*)&chain->passes[0];

   switch (first_pass->info.pass->fbo.type_x)
   {
      case RARCH_SCALE_VIEWPORT:
         out_width = first_pass->info.pass->fbo.scale_x * chain->out_vp->Width;
         break;
      case RARCH_SCALE_ABSOLUTE:
         out_width = first_pass->info.pass->fbo.abs_x;
         break;
      case RARCH_SCALE_INPUT:
         out_width = first_pass->info.pass->fbo.scale_x * current_width;
         break;
      case RARCH_SCALE_ORIGINAL:
         out_width = first_pass->info.pass->fbo.scale_x * width;
         break;
   }
   switch (first_pass->info.pass->fbo.type_y)
   {
      case RARCH_SCALE_VIEWPORT:
         out_height = first_pass->info.pass->fbo.scale_y * chain->out_vp->Height;
         break;
      case RARCH_SCALE_ABSOLUTE:
         out_height = first_pass->info.pass->fbo.abs_y;
         break;
      case RARCH_SCALE_INPUT:
         out_height = first_pass->info.pass->fbo.scale_y * current_height;
         break;
      case RARCH_SCALE_ORIGINAL:
         out_height = first_pass->info.pass->fbo.scale_y * height;
         break;
   }

#ifdef D3D9_HW_RENDER
   if (chain->hw_tex)
      first_pass->tex         = chain->hw_tex;
   else
#endif
   /* Blit frame data into the first pass texture, unless the core
    * wrote it there */
   {
      unsigned src_pitch = pitch;
      const uint8_t *src = d3d9_sw_fb_src_begin(chain->sw_fb, frame_data,
            first_pass->tex, &src_pitch);
      if (src)
      {
         d3d9_frame_put(chain->sw_fb, chain->dev,
                  first_pass->tex, first_pass->info.tex_dims,
                  first_pass->last_dims, src, src_pitch, width, height,
                  chain->pixel_size);
         d3d9_sw_fb_src_end(chain->sw_fb, frame_data, first_pass->tex);
      }
   }

   /* Grab back buffer. */
   IDirect3DDevice9_GetRenderTarget(chain->dev, 0, (LPDIRECT3DSURFACE9*)&back_buffer);

   /* In-between render target passes. */
   for (i = 0; i < chain->pass_count - 1; i++)
   {
      D3DVIEWPORT9   viewport = {0};
      struct shader_pass *from_pass  = (struct shader_pass*)&chain->passes[i];
      struct shader_pass *to_pass    = (struct shader_pass*)&chain->passes[i + 1];

      IDirect3DTexture9_GetSurfaceLevel(
		      (LPDIRECT3DTEXTURE9)to_pass->tex, 0, (IDirect3DSurface9**)&target);
      IDirect3DDevice9_SetRenderTarget(chain->dev, 0, target);

      switch (from_pass->info.pass->fbo.type_x)
      {
         case RARCH_SCALE_VIEWPORT:
            out_width = from_pass->info.pass->fbo.scale_x * chain->out_vp->Width;
            break;
         case RARCH_SCALE_ABSOLUTE:
            out_width = from_pass->info.pass->fbo.abs_x;
            break;
         case RARCH_SCALE_INPUT:
            out_width = from_pass->info.pass->fbo.scale_x * current_width;
            break;
         case RARCH_SCALE_ORIGINAL:
            out_width = from_pass->info.pass->fbo.scale_x * width;
            break;
      }
      switch (from_pass->info.pass->fbo.type_y)
      {
         case RARCH_SCALE_VIEWPORT:
            out_height = from_pass->info.pass->fbo.scale_y * chain->out_vp->Height;
            break;
         case RARCH_SCALE_ABSOLUTE:
            out_height = from_pass->info.pass->fbo.abs_y;
            break;
         case RARCH_SCALE_INPUT:
            out_height = from_pass->info.pass->fbo.scale_y * current_height;
            break;
         case RARCH_SCALE_ORIGINAL:
            out_height = from_pass->info.pass->fbo.scale_y * height;
            break;
      }

      /* Clear out whole FBO. */
      viewport.Width  = VIDEO_SCALE_W(to_pass->info.tex_dims);
      viewport.Height = VIDEO_SCALE_H(to_pass->info.tex_dims);
      viewport.MinZ   = 0.0f;
      viewport.MaxZ   = 1.0f;

      IDirect3DDevice9_SetViewport(chain->dev, (D3DVIEWPORT9*)&viewport);
      IDirect3DDevice9_Clear(chain->dev, 0, 0, D3DCLEAR_TARGET,
            0, 1, 0);

      viewport.Width  = out_width;
      viewport.Height = out_height;

      d3d9_cg_renderchain_render_pass(chain, from_pass,
            i + 1,
            current_width, current_height,
            out_width, out_height,
            out_width, out_height, 0,
            &d3d->shader, &viewport);

      current_width  = out_width;
      current_height = out_height;
      IDirect3DSurface9_Release(target);
   }

   /* Final pass */
   IDirect3DDevice9_SetRenderTarget(chain->dev, 0, back_buffer);

   last_pass = (struct shader_pass*)&chain->passes[chain->pass_count - 1];

   switch (last_pass->info.pass->fbo.type_x)
   {
      case RARCH_SCALE_VIEWPORT:
         out_width = last_pass->info.pass->fbo.scale_x * chain->out_vp->Width;
         break;
      case RARCH_SCALE_ABSOLUTE:
         out_width = last_pass->info.pass->fbo.abs_x;
         break;
      case RARCH_SCALE_INPUT:
         out_width = last_pass->info.pass->fbo.scale_x * current_width;
         break;
      case RARCH_SCALE_ORIGINAL:
         out_width = last_pass->info.pass->fbo.scale_x * width;
         break;
   }
   switch (last_pass->info.pass->fbo.type_y)
   {
      case RARCH_SCALE_VIEWPORT:
         out_height = last_pass->info.pass->fbo.scale_y * chain->out_vp->Height;
         break;
      case RARCH_SCALE_ABSOLUTE:
         out_height = last_pass->info.pass->fbo.abs_y;
         break;
      case RARCH_SCALE_INPUT:
         out_height = last_pass->info.pass->fbo.scale_y * current_height;
         break;
      case RARCH_SCALE_ORIGINAL:
         out_height = last_pass->info.pass->fbo.scale_y * height;
         break;
   }

   d3d9_cg_renderchain_render_pass(chain, last_pass,
         chain->pass_count,
         current_width, current_height,
         out_width, out_height,
         chain->out_vp->Width,
         chain->out_vp->Height,
         rotation,
         &d3d->shader, chain->out_vp);

   chain->frame_count++;

   if (back_buffer)
      IDirect3DSurface9_Release(back_buffer);

   /* End render: save pass 0 dimensions and advance prev pointer */
   chain->prev.last_dims[chain->prev.ptr]   = chain->passes[0].last_dims;
   chain->prev.ptr                          = (chain->prev.ptr + 1) & TEXTURESMASK;

   cgD3D9BindProgram((CGprogram)_chain->stock_shader.fprg);
   cgD3D9BindProgram((CGprogram)_chain->stock_shader.vprg);
   CG_DEBUG_CHECK(_chain->cgCtx, "renderchain_render post-render BindProgram");

   d3d9_cg_renderchain_calc_and_set_shader_mvp(
         (CGprogram)_chain->stock_shader.vprg,
         chain->out_vp->Width,
         chain->out_vp->Height, 0);
}

#ifdef D3D9_VIEWS
/* Views pixel shader @i from @src in the chain's context, and its
 * constant's register */
static bool d3d9_cg_views_ps_make(d3d9_video_t *d3d, unsigned i,
      const char *src)
{
   CGprogram prog;
   CGparameter param;
   cg_renderchain_t *chain = (cg_renderchain_t*)d3d->renderchain_data;
   if (!chain)
      return false;
   cgGetError();
   if (!(prog = cgCreateProgram(chain->cgCtx, CG_SOURCE, src,
               CG_PROFILE_PS_2_0, "main_fragment", NULL)))
      return false;
   cgD3D9LoadProgram(prog, CG_FALSE, 0);
   if (cgGetError() != CG_NO_ERROR)
   {
      cgDestroyProgram(prog);
      return false;
   }
   param                = cgGetNamedParameter(prog, "views_c");
   d3d->views.ps[i]     = prog;
   d3d->views.ps_reg[i] = param
      ? (int)cgGetParameterResourceIndex(param) : -1;
   return true;
}

#define D3D9V_FN(name)             d3d9_cg_##name
#define D3D9V_TAG                  "[D3D9 Cg]"
#define D3D9V_PS_MAKE(d, i, src)   d3d9_cg_views_ps_make(d, i, src)
#define D3D9V_PS_FREE(d, i)        cgDestroyProgram((CGprogram)(d)->views.ps[i])
#define D3D9V_PS_BIND(d, i)        cgD3D9BindProgram((CGprogram)(d)->views.ps[i])
#define D3D9V_CHAINS_FREE(d, first) ((void)0)
#define D3D9V_PASS(p, d, c, r, cut, again) ((void)0)
#include "../common/d3d9_views.h"

#include "d3d_sm3_shaders/effects/bloom_sm3.hlsl.h"

static bool d3d9_cg_bloom_ps_make(d3d9_video_t *d3d)
{
   CGprogram prog;
   CGparameter param;
   cg_renderchain_t *chain = (cg_renderchain_t*)d3d->renderchain_data;
   if (!chain)
      return false;
   cgGetError();
   if (!(prog = cgCreateProgram(chain->cgCtx, CG_SOURCE, bloom_sm3_ps_source,
               CG_PROFILE_PS_3_0, "main_fragment", NULL)))
      return false;
   cgD3D9LoadProgram(prog, CG_FALSE, 0);
   if (cgGetError() != CG_NO_ERROR)
   {
      cgDestroyProgram(prog);
      return false;
   }
   param                = cgGetNamedParameter(prog, "p");
   d3d->bloom.ps     = prog;
   d3d->bloom.ps_reg = param
      ? (int)cgGetParameterResourceIndex(param) : -1;
   return true;
}

#define D3D9B_FN(name) d3d9_cg_##name
#define D3D9B_FREE(d) cgDestroyProgram((CGprogram)(d)->bloom.ps)
#define D3D9B_BIND(d) cgD3D9BindProgram((CGprogram)(d)->bloom.ps)
#include "../common/d3d9_bloom.h"

#endif

static uint32_t d3d9_cg_get_flags(void *data)
{
   uint32_t flags = 0;
   d3d9_video_t *d3d = (d3d9_video_t*)data;

   /* Direct3D 9Ex Presentation took up the device */
   if (d3d && d3d->dev_ex)
      BIT32_SET(flags, GFX_CTX_FLAGS_CUSTOMIZABLE_FRAME_LATENCY);
#ifndef _XBOX
   if (win32_fullscreen_in_place())
      BIT32_SET(flags, GFX_CTX_FLAGS_FULLSCREEN_IN_PLACE);
#endif

   BIT32_SET(flags, GFX_CTX_FLAGS_BLACK_FRAME_INSERTION);
   BIT32_SET(flags, GFX_CTX_FLAGS_MENU_FRAME_FILTERING);
   BIT32_SET(flags, GFX_CTX_FLAGS_SHADERS_CG);
#ifdef D3D9_VIEWS
   if (d3d && retro_atomic_load_acquire_int(&d3d->views.allowed))
      BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS);
   if (d3d && retro_atomic_load_acquire_int(&d3d->views.fallback))
      BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK);
#endif

   return flags;
}

static void d3d9_cg_deinit_chain(d3d9_video_t *d3d)
{
   if (!d3d)
      return;

   d3d9_cg_renderchain_free(d3d->renderchain_data);

   d3d->renderchain_data   = NULL;
}

static void d3d9_cg_deinitialize(d3d9_video_t *d3d)
{
   if (!d3d)
      return;

   d3d9_reads_settle(d3d);
   d3d9_read_surface_free(d3d);
   d3d9_tex_unbind_all(d3d->dev);

#ifdef D3D9_VIEWS
   /* The device objects over frame memory: made again on use */
   d3d9_frame_mem_device_lost(&d3d->sw_fb);
#endif
#ifdef D3D9_VIEWS
   /* Its targets are in the default pool, which a reset drops, and its
    * programs in the chain's context. */
   d3d9_cg_bloom_free(d3d);
   d3d9_cg_views_release(d3d);
#endif

   d3d9_cg_deinit_chain(d3d);

#ifdef D3D9_HW_RENDER
   if (d3d->hw.state)
   {
      IDirect3DStateBlock9_Release(d3d->hw.state);
      d3d->hw.state = NULL;
   }
#endif

   d3d9_vertex_buffer_free(d3d->menu_display.buffer,
         d3d->menu_display.decl);

   d3d->menu_display.buffer = NULL;
   d3d->menu_display.decl   = NULL;

   if (d3d9_cg_menu_fullscreen_vbo)
   {
      IDirect3DVertexBuffer9_Release(d3d9_cg_menu_fullscreen_vbo);
      d3d9_cg_menu_fullscreen_vbo = NULL;
   }
   if (d3d9_cg_menu_pipeline_vbo)
   {
      IDirect3DVertexBuffer9_Release(d3d9_cg_menu_pipeline_vbo);
      d3d9_cg_menu_pipeline_vbo = NULL;
   }
   d3d9_cg_menu_pipeline_mesh_id = 0;
   /* Their programs went with the chains' contexts */
   d3d9_cg_effect_count          = 0;

   if (d3d9_cg_white_texture)
   {
      d3d9_tex_release(d3d9_cg_white_texture);
      d3d9_cg_white_texture = NULL;
   }
}

static bool d3d9_cg_init_base(d3d9_video_t *d3d, const video_info_t *info)
{
   D3DPRESENT_PARAMETERS d3dpp;
   HWND focus_window  = win32_get_window();

   memset(&d3dpp, 0, sizeof(d3dpp));

   d3d->d3d9 = (LPDIRECT3D9)d3d9_create();

   /* this needs d3d->d3d9 created first */
   d3d9_make_d3dpp(d3d, info, &d3dpp);

   if (!d3d->d3d9)
      return false;
   if (!d3d9_create_device(&d3d->dev, &d3dpp,
            d3d->d3d9,
            focus_window,
            d3d->cur_mon_id)
      )
      return false;
   return true;
}

static void d3d9_cg_log_info(const struct LinkInfo *info)
{
   RARCH_LOG("[D3D9] Render pass info:\n");
   RARCH_LOG("\tTexture width: %u\n", VIDEO_SCALE_W(info->tex_dims));
   RARCH_LOG("\tTexture height: %u\n", VIDEO_SCALE_H(info->tex_dims));

   RARCH_LOG("\tScale type (X): ");

   switch (info->pass->fbo.type_x)
   {
      case RARCH_SCALE_INPUT:
         RARCH_LOG("Relative @ %fx\n", info->pass->fbo.scale_x);
         break;

      case RARCH_SCALE_VIEWPORT:
         RARCH_LOG("Viewport @ %fx\n", info->pass->fbo.scale_x);
         break;

      case RARCH_SCALE_ABSOLUTE:
         RARCH_LOG("Absolute @ %u px\n", info->pass->fbo.abs_x);
         break;

      case RARCH_SCALE_ORIGINAL:
         RARCH_LOG("Original @ %fx\n", info->pass->fbo.scale_x);
         break;
   }

   RARCH_LOG("\tScale type (Y): ");

   switch (info->pass->fbo.type_y)
   {
      case RARCH_SCALE_INPUT:
         RARCH_LOG("Relative @ %fx\n", info->pass->fbo.scale_y);
         break;

      case RARCH_SCALE_VIEWPORT:
         RARCH_LOG("Viewport @ %fx\n", info->pass->fbo.scale_y);
         break;

      case RARCH_SCALE_ABSOLUTE:
         RARCH_LOG("Absolute @ %u px\n", info->pass->fbo.abs_y);
         break;

      case RARCH_SCALE_ORIGINAL:
         RARCH_LOG("Original @ %fx\n", info->pass->fbo.scale_y);
         break;
   }

   RARCH_LOG("\tBilinear filter: %s\n",
         info->pass->filter == RARCH_FILTER_LINEAR ? "true" : "false");
}

static bool d3d9_cg_init_multipass(d3d9_video_t *d3d, const char *shader_path)
{
   unsigned i;
   struct video_shader_pass *pass = NULL;

   memset(&d3d->shader, 0, sizeof(d3d->shader));

   if (!video_shader_load_preset_into_shader(shader_path, &d3d->shader))
      return false;

   RARCH_LOG("[D3D9] Found %u shaders.\n", d3d->shader.passes);

   for (i = 0; i < d3d->shader.passes; i++)
   {
      if (d3d->shader.pass[i].fbo.flags & FBO_SCALE_FLAG_VALID)
         continue;

      d3d->shader.pass[i].fbo.scale_y = 1.0f;
      d3d->shader.pass[i].fbo.scale_x = 1.0f;
      d3d->shader.pass[i].fbo.type_x  = RARCH_SCALE_INPUT;
      d3d->shader.pass[i].fbo.type_y  = RARCH_SCALE_INPUT;
   }

   /* The last pass gets a target of its own, drawn to the backbuffer by
    * a stock pass after it, only when the image would differ drawn
    * straight there: a scale other than the viewport at 1.0, or a
    * floating-point target. */
   if (     d3d->shader.passes < GFX_MAX_SHADERS
         && (d3d->shader.pass[d3d->shader.passes - 1].fbo.flags
            & FBO_SCALE_FLAG_VALID)
         && !GFX_FBO_SCALE_IS_VIEWPORT(
            &d3d->shader.pass[d3d->shader.passes - 1].fbo))
   {
      d3d->shader.passes++;
      pass              = (struct video_shader_pass*)
         &d3d->shader.pass[d3d->shader.passes - 1];

      pass->fbo.scale_x = 1.0f;
      pass->fbo.scale_y = 1.0f;
      pass->fbo.type_x  = RARCH_SCALE_VIEWPORT;
      pass->fbo.type_y  = RARCH_SCALE_VIEWPORT;
      pass->filter      = RARCH_FILTER_UNSPEC;
   }
   else
   {
      pass              = (struct video_shader_pass*)
         &d3d->shader.pass[d3d->shader.passes - 1];

      pass->fbo.scale_x = 1.0f;
      pass->fbo.scale_y = 1.0f;
      pass->fbo.type_x  = RARCH_SCALE_VIEWPORT;
      pass->fbo.type_y  = RARCH_SCALE_VIEWPORT;
   }

   return true;
}

static bool d3d9_cg_process_shader(d3d9_video_t *d3d)
{
   struct video_shader_pass *pass   = NULL;
   const char *shader_path = d3d->shader_path;
   if (shader_path && *shader_path)
   {
      if (!d3d9_cg_init_multipass(d3d, shader_path))
      {
         RARCH_ERR("[D3D9] Failed to parse shader preset.\n");
         return false;
      }
      return true;
   }

   memset(&d3d->shader, 0, sizeof(d3d->shader));
   d3d->shader.passes               = 1;

   pass = (struct video_shader_pass*)&d3d->shader.pass[0];

   pass->fbo.flags                 |= FBO_SCALE_FLAG_VALID;
   pass->fbo.scale_y                = 1.0;
   pass->fbo.type_y                 = RARCH_SCALE_VIEWPORT;
   pass->fbo.scale_x                = pass->fbo.scale_y;
   pass->fbo.type_x                 = pass->fbo.type_y;

   if (d3d->shader_path && *d3d->shader_path)
      strlcpy(pass->source.path, d3d->shader_path,
            sizeof(pass->source.path));
   return true;
}

static bool d3d9_cg_init_chain(d3d9_video_t *d3d,
      unsigned input_scale,
      bool rgb32)
{
   unsigned i = 0;
   struct LinkInfo link_info;
   unsigned current_width, current_height, out_width = 0, out_height = 0;
   unsigned orig_dims;
   cg_renderchain_t *renderchain;

   /* Setup information for first pass. */
   link_info.tex_dims = VIDEO_SCALE_PACK(input_scale * RARCH_SCALE_BASE,
         input_scale * RARCH_SCALE_BASE);
   link_info.pass  = &d3d->shader.pass[0];

   renderchain = d3d9_cg_alloc_chain(d3d->shader.passes, d3d->shader.luts);
   if (!renderchain)
   {
      RARCH_ERR("[D3D9 Cg] Renderchain could not be initialized.\n");
      return false;
   }




   renderchain->chain.sw_fb      = &d3d->sw_fb;
   d3d->renderchain_data         = renderchain;

   if (
         !d3d9_cg_renderchain_init(
            d3d,
            d3d->dev, &d3d->out_vp, &link_info,
            rgb32)
      )
   {
      RARCH_ERR("[D3D9 Cg] Failed to init render chain.\n");
      return false;
   }

   d3d9_cg_log_info(&link_info);

   /* The largest frame the core can send; current_* moves on with
    * each pass, and an "original" pass is sized from this instead */
   orig_dims      = link_info.tex_dims;
   current_width  = VIDEO_SCALE_W(link_info.tex_dims);
   current_height = VIDEO_SCALE_H(link_info.tex_dims);

   for (i = 1; i < d3d->shader.passes; i++)
   {
      switch (link_info.pass->fbo.type_x)
      {
         case RARCH_SCALE_VIEWPORT:
            out_width = link_info.pass->fbo.scale_x * d3d->out_vp.Width;
            break;
         case RARCH_SCALE_ABSOLUTE:
            out_width = link_info.pass->fbo.abs_x;
            break;
         case RARCH_SCALE_INPUT:
            out_width = link_info.pass->fbo.scale_x * current_width;
            break;
         case RARCH_SCALE_ORIGINAL:
            out_width = link_info.pass->fbo.scale_x * VIDEO_SCALE_W(orig_dims);
            break;
      }
      switch (link_info.pass->fbo.type_y)
      {
         case RARCH_SCALE_VIEWPORT:
            out_height = link_info.pass->fbo.scale_y * d3d->out_vp.Height;
            break;
         case RARCH_SCALE_ABSOLUTE:
            out_height = link_info.pass->fbo.abs_y;
            break;
         case RARCH_SCALE_INPUT:
            out_height = link_info.pass->fbo.scale_y * current_height;
            break;
         case RARCH_SCALE_ORIGINAL:
            out_height = link_info.pass->fbo.scale_y * VIDEO_SCALE_H(orig_dims);
            break;
      }

      link_info.pass  = &d3d->shader.pass[i];
      link_info.tex_dims = VIDEO_SCALE_PACK(next_pow2(out_width),
            next_pow2(out_height));

      current_width   = out_width;
      current_height  = out_height;

      if (!d3d9_cg_renderchain_add_pass(
               d3d->renderchain_data, &link_info))
      {
         RARCH_ERR("[D3D9 Cg] Failed to add pass.\n");
         return false;
      }
      d3d9_cg_log_info(&link_info);
   }

   {
      unsigned i;
      settings_t *settings = config_get_ptr();
      bool video_smooth    = settings->bools.video_smooth;

      for (i = 0; i < d3d->shader.luts; i++)
      {
         if (!d3d9_cg_renderchain_add_lut(
                  (d3d9_cg_renderchain_t*)d3d->renderchain_data,
                  d3d->shader.lut[i].id, d3d->shader.lut[i].path,
                  d3d->shader.lut[i].filter == RARCH_FILTER_UNSPEC
                  ? video_smooth
                  : (d3d->shader.lut[i].filter == RARCH_FILTER_LINEAR)))
         {
            RARCH_ERR("[D3D9 Cg] Failed to init LUTs.\n");
            return false;
         }
      }
   }

   return true;
}

static void d3d9_set_font_rect(
      d3d9_video_t *d3d,
      const struct font_params *params)
{
   settings_t *settings           = config_get_ptr();
   float pos_x                    = settings->floats.video_msg_pos_x;
   float pos_y                    = settings->floats.video_msg_pos_y;
   float font_size                = settings->floats.video_font_size;

   if (params)
   {
      pos_x                       = params->x;
      pos_y                       = params->y;
      font_size                  *= params->scale;
   }

   d3d->font_rect.left            = VIDEO_SCALE_W(d3d->video_info.dims) * pos_x;
   d3d->font_rect.right           = VIDEO_SCALE_W(d3d->video_info.dims);
   d3d->font_rect.top             = (1.0f - pos_y) * VIDEO_SCALE_H(d3d->video_info.dims) - font_size;
   d3d->font_rect.bottom          = VIDEO_SCALE_H(d3d->video_info.dims);

   d3d->font_rect_shifted         = d3d->font_rect;
   d3d->font_rect_shifted.left   -= 2;
   d3d->font_rect_shifted.right  -= 2;
   d3d->font_rect_shifted.top    += 2;
   d3d->font_rect_shifted.bottom += 2;
}

static void d3d9_cg_set_osd_msg(void *data,
      const char *msg, size_t msg_len,
      const struct font_params *params, void *font)
{
   d3d9_video_t          *d3d = (d3d9_video_t*)data;
   LPDIRECT3DDEVICE9     dev  = d3d->dev;

   d3d9_set_font_rect(d3d, params);
   IDirect3DDevice9_BeginScene(dev);
   font_driver_render_msg(d3d, msg, msg_len, params, font);
   IDirect3DDevice9_EndScene(dev);
}

static void d3d9_cg_set_viewport(void *data,
      unsigned dims,
      bool force_full,
      bool allow_rotate)
{
   d3d9_video_t *d3d   = (d3d9_video_t*)data;
   float translate_x   = d3d->translate_x;
   float translate_y   = d3d->translate_y;
   int x               = 0;
   int y               = 0;
   struct video_viewport vp;

   /* The viewport is fitted to the driver's own full size; the
    * caller's size word is not used. */
   vp.full_dims   = d3d->vp.full_dims;
   video_driver_update_viewport(&vp, force_full, d3d->keep_aspect, true);

   x      = VIDEO_POS_X(vp.pos);
   y      = VIDEO_POS_Y(vp.pos);

   /* D3D doesn't support negative X/Y viewports ... */
   if (x < 0)
   {
      if (!force_full)
         d3d->translate_x = x * 2;
      x = 0;
   }
   else if (!force_full)
      d3d->translate_x = 0;

   if (y < 0)
   {
      if (!force_full)
         d3d->translate_y = y * 2;
      y = 0;
   }
   else if (!force_full)
      d3d->translate_y = 0;

   if (!force_full)
   {
      if (translate_x != d3d->translate_x || translate_y != d3d->translate_y)
         d3d->needs_restore = true;
   }

   d3d->out_vp.X      = x;
   d3d->out_vp.Y      = y;
   d3d->out_vp.Width  = VIDEO_SCALE_W(vp.dims);
   d3d->out_vp.Height = VIDEO_SCALE_H(vp.dims);
   d3d->out_vp.MinZ   = 0.0f;
   d3d->out_vp.MaxZ   = 1.0f;

   d3d9_set_font_rect(d3d, NULL);
}

static bool d3d9_cg_initialize(d3d9_video_t *d3d, const video_info_t *info)
{
   bool ret             = true;

   /* Whatever device comes, it is taken up below */
   d3d->dev_ex          = NULL;
   d3d->chain_ex        = NULL;
   d3d->present_wait    = 0;
   d3d->wait_for_vblank = 0;
   d3d->present_shown   = false;

   if (!d3d->d3d9)
      ret = d3d9_cg_init_base(d3d, info);
   else if (d3d->needs_restore)
   {
      D3DPRESENT_PARAMETERS d3dpp;
      d3d9_make_d3dpp(d3d, info, &d3dpp);
      if (!d3d9_reset(d3d->dev, &d3dpp))
      {
         /* Not replaced here: the menu's, the fonts' and the overlays'
          * textures are made on this device, hold it, and work on no
          * other, and so is what a core has. The frontend builds the
          * driver anew. */
#ifdef D3D9_HW_RENDER
         if (d3d->hw.enable && d3d->hw.shared)
            d3d->hw.reinit_asked = true;
#endif
         video_driver_modify_disp_flags(VIDEO_FLAG_GPU_DEVICE_LOST, 0);
         return false;
      }

      /* The menu's textures come through a reset, and with threaded
       * video this is not the menu's thread */
   }

   if (!ret)
      return ret;

   d3d9_present_init(d3d, info->vsync);

   if (!d3d9_cg_init_chain(d3d, info->input_scale, info->rgb32))
   {
      RARCH_ERR("[D3D9 Cg] Failed to initialize render chain.\n");
      return false;
   }

   /* d3d->vp.full_* was written by the caller (d3d9_cg_init_internal
    * has already called set_size at this point). */
   d3d9_cg_set_viewport(d3d,
      d3d->vp.full_dims,
#ifdef D3D9_VIEWS
      d3d->views.active,
#else
      false,
#endif
      true);


   {
      static const D3DVERTEXELEMENT9 VertexElements[4] = {
         {0, offsetof(Vertex, x),  D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT,
            D3DDECLUSAGE_POSITION, 0},
         {0, offsetof(Vertex, u), D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT,
            D3DDECLUSAGE_TEXCOORD, 0},
         {0, offsetof(Vertex, color), D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT,
            D3DDECLUSAGE_COLOR, 0},
         D3DDECL_END()
      };
      if (!SUCCEEDED(IDirect3DDevice9_CreateVertexDeclaration(d3d->dev,
                  (const D3DVERTEXELEMENT9*)VertexElements,
                  (IDirect3DVertexDeclaration9**)&d3d->menu_display.decl)))
         return false;
   }

   if (!d3d9_menu_vbuf_create(d3d))
      return false;

   /* Create a 1x1 opaque-white fallback texture for untextured draws
    * (solid-color rectangles, dividers, etc.).  Without this, draw
    * calls that have no texture would sample from whatever texture
    * happened to be bound last, producing visual artefacts. */
   if (!d3d9_cg_white_texture)
   {
      void *_tbuf = NULL;
      if (SUCCEEDED(d3d9_tex_create(d3d->dev,
                  1, 1, 1, 0,
                  D3DFMT_A8R8G8B8,
                  (LPDIRECT3DTEXTURE9*)&_tbuf)))
         d3d9_cg_white_texture = (LPDIRECT3DTEXTURE9)_tbuf;

      if (d3d9_cg_white_texture)
      {
         D3DLOCKED_RECT lr;
         if (SUCCEEDED(d3d9_tex_lock(
                     d3d9_cg_white_texture, 0, &lr, NULL, 0)))
         {
            *((uint32_t*)lr.pBits) = 0xFFFFFFFF;
            d3d9_tex_unlock(d3d9_cg_white_texture, 0, true);
         }
      }
   }

   /* Pre-computed D3D left-handed orthographic projection (0,1,0,1,0,1) */
   {
      static const math_matrix_4x4 k_ortho = {{
         2, 0, 0,-1,   0, 2, 0,-1,   0, 0, 1, 0,    0,  0, 0, 1
      }};
      /* Store in cgD3D9SetUniformMatrix order. */
      d3d->mvp = k_ortho;
   }

   if (d3d->translate_x)
   {
      float vp_x = -(d3d->translate_x/(float)d3d->out_vp.Width);
      MAT_ELEM_4X4(d3d->mvp, 3, 0) = -1.0f + vp_x - 2.0f * 1 / (0 - 1);
   }

   if (d3d->translate_y)
   {
      float vp_y = -(d3d->translate_y/(float)d3d->out_vp.Height);
      MAT_ELEM_4X4(d3d->mvp, 3, 1) = 1.0f + vp_y + 2.0f * 1 / (0 - 1);
   }

   IDirect3DDevice9_SetRenderState(d3d->dev, D3DRS_CULLMODE, D3DCULL_NONE);
   IDirect3DDevice9_SetRenderState(d3d->dev, D3DRS_SCISSORTESTENABLE, TRUE);

#ifdef D3D9_HW_RENDER
   if (d3d->hw.enable)
      d3d9_hw_state_record(d3d);
#endif

   return true;
}

static bool d3d9_cg_restore(d3d9_video_t *d3d)
{
   bool ret = true;
#ifdef D3D9_HW_RENDER
   enum d3d9_hw_restore how = d3d9_hw_restore_begin(d3d, "[D3D9 Cg]");
   if (how != D3D9_HW_RESTORE_GO)
      return how == D3D9_HW_RESTORE_KEEP;
#endif

   d3d9_cg_deinitialize(d3d);

   if (!d3d9_cg_initialize(d3d, &d3d->video_info))
   {
      RARCH_ERR("[D3D9 Cg] Restore error.\n");
      ret = false;
   }
   else
      d3d->needs_restore = false;

#ifdef D3D9_HW_RENDER
   d3d9_hw_restore_end(d3d, ret);
#endif

   return ret;
}

static bool d3d9_cg_set_shader(void *data,
      enum rarch_shader_type type, const char *path)
{
   d3d9_video_t *d3d = (d3d9_video_t*)data;

   if (!d3d)
      return false;

   if (d3d->shader_path && *d3d->shader_path)
      free(d3d->shader_path);
   d3d->shader_path = NULL;

   switch (type)
   {
      case RARCH_SHADER_CG:
      case RARCH_SHADER_HLSL:
         if (path && *path)
            d3d->shader_path = strdup(path);
         break;
      case RARCH_SHADER_NONE:
         break;
      default:
         RARCH_WARN("[D3D9] Only Cg shaders are supported. Falling back to stock.\n");
   }

   if (!d3d9_cg_process_shader(d3d) || !d3d9_cg_restore(d3d))
   {
      /* The new preset failed to compile/link, and restore() left
       * d3d->renderchain_data pointing at a half-built chain whose
       * passes have NULL vprg/fprg.  Rendering through that chain
       * produces a black screen with no recovery path.
       *
       * Drop the bad preset and rebuild the chain against the stock
       * shader so the user lands back in a working state.  Returning
       * false tells the caller their requested preset didn't take. */
      RARCH_ERR("[D3D9 Cg] Failed to set shader, falling back to stock.\n");

      if (d3d->shader_path)
      {
         free(d3d->shader_path);
         d3d->shader_path = NULL;
      }

      if (!d3d9_cg_process_shader(d3d) || !d3d9_cg_restore(d3d))
         RARCH_ERR("[D3D9 Cg] Stock-shader fallback also failed.\n");

      return false;
   }

   return true;
}

static bool d3d9_cg_init_internal(d3d9_video_t *d3d,
      const video_info_t *info)
{
#ifdef HAVE_MONITOR
   bool windowed_full;
   RECT mon_rect;
   MONITORINFOEX current_mon;
   HMONITOR hm_to_use;
#endif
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
   win32_window_init(&d3d->windowClass, true, NULL);
#endif

#ifdef HAVE_MONITOR
   win32_monitor_info(&current_mon, &hm_to_use, &d3d->cur_mon_id);

   mon_rect              = current_mon.rcMonitor;
   g_win32_resize_width  = VIDEO_SCALE_W(info->dims);
   g_win32_resize_height = VIDEO_SCALE_H(info->dims);

   windowed_full         = settings->bools.video_windowed_fullscreen;

   full_x                = (windowed_full || VIDEO_SCALE_W(info->dims)  == 0)
      ? (unsigned)(mon_rect.right  - mon_rect.left) : VIDEO_SCALE_W(info->dims);
   full_y                = (windowed_full || VIDEO_SCALE_H(info->dims) == 0)
      ? (unsigned)(mon_rect.bottom - mon_rect.top)  : VIDEO_SCALE_H(info->dims);
#else
   {
      {
      unsigned full_dims;
      d3d9_get_video_size(d3d, &full_dims);
      full_x             = VIDEO_SCALE_W(full_dims);
      full_y             = VIDEO_SCALE_H(full_dims);
   }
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
         RARCH_ERR("[D3D9 Cg] win32_set_video_mode failed.\n");
         return false;
      }
#endif
   }

   d3d->video_info = *info;

   /* Populate d3d->shader with stock-shader defaults (or parse a
    * preset if d3d->shader_path is set) BEFORE the renderchain
    * is built.  d3d9_cg_initialize -> d3d9_cg_init_chain reads
    * d3d->shader.pass[0].fbo to size the final pass; on the first
    * init the d3d_video_t was just calloc'd, so without this call
    * fbo.type_x/y are RARCH_SCALE_INPUT (=0) with scale=0.0f, and
    * the renderchain ends up emitting a zero-sized quad — no core
    * frame on screen until something later forces a chain rebuild
    * via d3d9_cg_set_shader (which does call process_shader).
    *
    * d3d9hlsl gets away without this because its vertex positions
    * are constant [0,1], so out_width/out_height being zero just
    * means a uselessly-positioned-but-still-on-screen quad.  The
    * Cg renderchain uses pixel-space vertices (0..out_width,
    * 0..out_height) and collapses to a point when those are zero. */
   if (!d3d9_cg_process_shader(d3d))
      return false;

   if (!d3d9_cg_initialize(d3d, &d3d->video_info))
      return false;

   /* no input driver of this driver's own: the frontend starts the
    * one that goes with a Windows window */
   input_driver_video_window(INPUT_WINDOW_WINDOWS, NULL);

   {
      D3DADAPTER_IDENTIFIER9 ident = {0};

      IDirect3D9_GetAdapterIdentifier(d3d->d3d9, 0, 0, &ident);

      RARCH_LOG("[D3D9 Cg] Using GPU: \"%s\".\n", ident.Description);
      RARCH_LOG("[D3D9 Cg] GPU API Version: %u.%u.%u.%u.\n",
            HIWORD(ident.DriverVersion.HighPart),
            LOWORD(ident.DriverVersion.HighPart),
            HIWORD(ident.DriverVersion.LowPart),
            LOWORD(ident.DriverVersion.LowPart));
   }

   return true;
}

#ifdef D3D9_HW_RENDER
/* D3DCompile for a core that compiles its shaders: this driver's own are
 * the Cg runtime's. NULL if there is none. */
static retro_d3d9_compile_t d3d9_cg_find_compiler(void)
{
   static const char *const names[] = {
      "d3dcompiler_47.dll", "d3dcompiler_46.dll", "d3dcompiler_43.dll" };
   unsigned i;
   for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
   {
      /* Left loaded: a core may hold it as long as it runs */
      HMODULE dll = GetModuleHandleA(names[i]);
      FARPROC fn;
      if (!dll)
         dll      = LoadLibraryA(names[i]);
      if (dll && (fn = GetProcAddress(dll, "D3DCompile")))
         return (retro_d3d9_compile_t)(void (*)(void))fn;
   }
   return NULL;
}
#endif

static void *d3d9_cg_init(const video_info_t *info)
{
   d3d9_video_t *d3d = (d3d9_video_t*)calloc(1, sizeof(*d3d));

   if (!d3d)
      return NULL;

   if (!d3d9_initialize_symbols(GFX_CTX_DIRECT3D9_API))
   {
      free(d3d);
      return NULL;
   }

   win32_window_reset();
   win32_monitor_init();

   /* Default values */
   d3d->dev                  = NULL;
   d3d->dev_rotation         = 0;
   d3d->needs_restore        = false;
#ifdef HAVE_OVERLAY
   d3d->overlays_enabled     = false;
#endif
   d3d->should_resize        = false;
   d3d->menu                 = NULL;
#ifdef D3D9_HW_RENDER
   d3d->hw.enable            = video_driver_get_hw_context()->context_type
      == RETRO_HW_CONTEXT_D3D9;
#endif

   if (!d3d9_cg_init_internal(d3d, info))
   {
      RARCH_ERR("[D3D9 Cg] Failed to init D3D.\n");
      free(d3d);
      return NULL;
   }

#ifdef D3D9_HW_RENDER
   if (d3d->hw.enable)
      d3d9_hw_init(d3d, info, d3d9_cg_find_compiler(), "[D3D9 Cg]");
#endif

   d3d->keep_aspect       = info->force_aspect;
#ifdef D3D9_VIEWS
   d3d9_cg_views_seed(d3d);
   d3d9_cg_views_publish(d3d);
#endif

   return d3d;
}

#ifdef HAVE_OVERLAY
static void d3d9_cg_free_overlays(d3d9_video_t *d3d)
{
   unsigned i;

   for (i = 0; i < d3d->overlays_size; i++)
   {
      if (     (LPDIRECT3DTEXTURE9)d3d->overlays[i].tex
            && !d3d->overlays_borrowed)
         d3d9_tex_release((LPDIRECT3DTEXTURE9)d3d->overlays[i].tex);
      d3d9_vertex_buffer_free(d3d->overlays[i].vert_buf, NULL);
   }
   free(d3d->overlays);
   d3d->overlays          = NULL;
   d3d->overlays_size     = 0;
   d3d->overlays_borrowed = false;
}

static void d3d9_cg_overlay_tex_geom(
      void *data,
      unsigned index,
      float x, float y,
      float w, float h)
{
   d3d9_video_t *d3d = (d3d9_video_t*)data;

   /* Called whenever the frontend likes, not only after a load that
    * worked: no page, or an index off the end of it, is nothing. */
   if (!d3d || !d3d->overlays || index >= d3d->overlays_size)
      return;

   d3d->overlays[index].tex_coords[0] = x;
   d3d->overlays[index].tex_coords[1] = y;
   d3d->overlays[index].tex_coords[2] = w;
   d3d->overlays[index].tex_coords[3] = h;
}

static void d3d9_cg_overlay_vertex_geom(
      void *data,
      unsigned index,
      float x, float y,
      float w, float h)
{
   d3d9_video_t *d3d = (d3d9_video_t*)data;

   if (!d3d || !d3d->overlays || index >= d3d->overlays_size)
      return;

   y                                   = 1.0f - y;
   h                                   = -h;
   d3d->overlays[index].vert_coords[0] = x;
   d3d->overlays[index].vert_coords[1] = y;
   d3d->overlays[index].vert_coords[2] = w;
   d3d->overlays[index].vert_coords[3] = h;
}

static bool d3d9_cg_overlay_load(void *data,
      const void *image_data, unsigned num_images)
{
   unsigned i, y;
   d3d9_video_t *d3d                  = (d3d9_video_t*)data;
   const struct texture_image *images = (const struct texture_image*)
      image_data;

   if (!d3d)
      return false;

   d3d9_cg_free_overlays(d3d);
   if (!num_images)
      return true;
   d3d->overlays      = (overlay_t*)calloc(num_images, sizeof(*d3d->overlays));
   /* A size with no array behind it is a NULL the free, the draw and
    * the setters would all walk. */
   if (!d3d->overlays)
      return false;
   d3d->overlays_size = num_images;

   for (i = 0; i < num_images; i++)
   {
      D3DLOCKED_RECT d3dlr;
      unsigned width     = images[i].width;
      unsigned height    = images[i].height;
      overlay_t *overlay = (overlay_t*)&d3d->overlays[i];

      overlay->tex       = NULL;
      {
         void *_tbuf = NULL;
         if (SUCCEEDED(d3d9_tex_create(d3d->dev,
                     width, height, 1, 0,
                     D3DFMT_A8R8G8B8,
                     (LPDIRECT3DTEXTURE9*)&_tbuf)))
            overlay->tex = (LPDIRECT3DTEXTURE9)_tbuf;
      }

      if (!overlay->tex)
      {
         RARCH_ERR("[D3D9] Failed to create overlay texture.\n");
         return false;
      }

      if (SUCCEEDED(d3d9_tex_lock((LPDIRECT3DTEXTURE9)overlay->tex, 0, &d3dlr, NULL, D3DLOCK_NOSYSLOCK)))
      {
         uint32_t       *dst = (uint32_t*)(d3dlr.pBits);
         const uint32_t *src = images[i].pixels;
         unsigned      pitch = d3dlr.Pitch >> 2;
         for (y = 0; y < height; y++, dst += pitch, src += width)
            memcpy(dst, src, width << 2);
         d3d9_tex_unlock((LPDIRECT3DTEXTURE9)overlay->tex, 0, true);
      }

      overlay->tex_dims      = VIDEO_SCALE_PACK(width, height);

      /* Default. Stretch to whole screen. */
      d3d9_cg_overlay_tex_geom(d3d, i, 0, 0, 1, 1);
      d3d9_cg_overlay_vertex_geom(d3d, i, 0, 0, 1, 1);
   }

   return true;
}

/* A page of the pack's textures: d3d9_cg_load_texture's, in the same
 * format and pool as load()'s own, uploaded once for every page */
static bool d3d9_cg_overlay_load_textures(void *data,
      const uintptr_t *textures, unsigned num_textures)
{
   unsigned i;
   d3d9_video_t *d3d = (d3d9_video_t*)data;

   if (!d3d)
      return false;

   d3d9_cg_free_overlays(d3d);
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
      LPDIRECT3DTEXTURE9 tex = (LPDIRECT3DTEXTURE9)textures[i];

      if (!tex || FAILED(IDirect3DTexture9_GetLevelDesc(tex, 0, &desc)))
         continue;
      d3d->overlays[i].tex      = tex;
      d3d->overlays[i].tex_dims = VIDEO_SCALE_PACK(desc.Width, desc.Height);

      /* Default. Stretch to whole screen. */
      d3d9_cg_overlay_tex_geom(d3d, i, 0, 0, 1, 1);
      d3d9_cg_overlay_vertex_geom(d3d, i, 0, 0, 1, 1);
   }

   return true;
}

static void d3d9_cg_overlay_enable(void *data, bool state)
{
   d3d9_video_t            *d3d = (d3d9_video_t*)data;

   if (!d3d)
      return;

   d3d->overlays_enabled = state;

   win32_show_cursor(d3d, state);
}

static void d3d9_cg_overlay_full_screen(void *data, bool enable)
{
   unsigned i;
   d3d9_video_t *d3d = (d3d9_video_t*)data;

   if (!d3d || !d3d->overlays)
      return;

   for (i = 0; i < d3d->overlays_size; i++)
      d3d->overlays[i].fullscreen = enable;
}

static void d3d9_cg_overlay_set_alpha(void *data, unsigned index, float mod)
{
   d3d9_video_t *d3d = (d3d9_video_t*)data;
   if (d3d && d3d->overlays && index < d3d->overlays_size)
      d3d->overlays[index].alpha_mod = mod;
}

static const video_overlay_interface_t d3d9_cg_overlay_interface = {
   d3d9_cg_overlay_enable,
   d3d9_cg_overlay_load,
   d3d9_cg_overlay_load_textures,
   d3d9_cg_overlay_tex_geom,
   d3d9_cg_overlay_vertex_geom,
   d3d9_cg_overlay_full_screen,
   d3d9_cg_overlay_set_alpha,
};

void d3d9_cg_get_overlay_interface(void *data,
      const video_overlay_interface_t **iface)
{
   *iface = &d3d9_cg_overlay_interface;
}
#endif

/* Release the texture owned by a single overlay. */
static void d3d9_cg_free_overlay(overlay_t *overlay)
{
   if (!overlay)
      return;
   if (overlay->tex)
   {
      d3d9_tex_release((LPDIRECT3DTEXTURE9)overlay->tex);
      overlay->tex = NULL;
   }
}

static void d3d9_cg_free(void *data)
{
   d3d9_video_t   *d3d = (d3d9_video_t*)data;

   if (!d3d)
      return;

#ifdef HAVE_OVERLAY
   d3d9_cg_free_overlays(d3d);
   if (d3d->overlays)
      free(d3d->overlays);
   d3d->overlays      = NULL;
   d3d->overlays_size = 0;
#endif

   d3d9_cg_free_overlay(d3d->menu);
   if (d3d->menu)
      free(d3d->menu);
   d3d->menu          = NULL;

#ifdef D3D9_HW_RENDER
   d3d9_hw_free(d3d);
#endif
   d3d9_cg_deinitialize(d3d);
   d3d9_record_free(d3d);
   d3d9_sw_fb_collect(&d3d->sw_fb);

   if (d3d->shader_path && *d3d->shader_path)
      free(d3d->shader_path);

   IDirect3DDevice9_Release(d3d->dev);
   IDirect3D9_Release(d3d->d3d9);
#ifdef D3D9_VIEWS
   /* Frame memory left over, the device that read it gone */
   {
      unsigned i;
      for (i = 0; i < D3D9_FRAME_MEM_MAX; i++)
         d3d9_frame_mem_blk_release(&d3d->sw_fb.mem[i], true);
   }
#endif
   d3d->shader_path = NULL;
   d3d->dev         = NULL;
   d3d->d3d9          = NULL;

   d3d9_deinitialize_symbols();

#if defined(HAVE_WINDOW) && defined(HAVE_MONITOR)
   /* Left up, where it can be, for the restart a hardware core's content
    * brings: as d3d9_hlsl */
   if (!win32_window_keep())
#endif
   {
      win32_monitor_from_window();
      win32_destroy_window();
   }
#ifdef HAVE_THREADS
   gfx_cpu_menu_memory_destroy(&d3d->menu_mem);
#endif
   free(d3d);
}

/* Standalone overlay render for the D3D9 Cg driver.
 *
 * The common d3d9_cg_overlay_render() sets its MVP via
 * SetVertexShaderConstantF which does not work with Cg shaders
 * (the Cg runtime manages its own constant register mapping).
 * This reimplementation uses the Cg API to set the MVP correctly
 * and avoids any dependency on the common overlay renderer. */
static void d3d9_cg_overlay_render(
      d3d9_video_t *d3d,
      unsigned video_width,
      unsigned video_height,
      overlay_t *overlay,
      bool force_linear)
{
   Vertex quad_up[4];
   Vertex *quad;
   unsigned vb_start = 0;
   LPDIRECT3DDEVICE9 dev;
   float x, y, w, h;
   D3DCOLOR color;

   if (!d3d || !overlay || !overlay->tex)
      return;

   dev   = d3d->dev;
   x     = overlay->vert_coords[0];
   y     = overlay->vert_coords[1];
   w     = overlay->vert_coords[2];
   h     = overlay->vert_coords[3];
   color = D3DCOLOR_ARGB(
         (int)VIDEO_ALPHA_BYTE(overlay->alpha_mod),
         0xFF, 0xFF, 0xFF);

   /* Set the stock Cg program and the MVP via the Cg API.
    * Use the same bottom-up [0,1] ortho as the menu display draw. */
   {
      float bottomup_ortho[16];
      cg_renderchain_t *_chain = (cg_renderchain_t*)d3d->renderchain_data;
      /* the viewport it is drawn on, set below */
      d3d9_ortho_pixels(bottomup_ortho, overlay->fullscreen
            ? VIDEO_SCALE_PACK(video_width, video_height)
            : VIDEO_SCALE_PACK(d3d->out_vp.Width, d3d->out_vp.Height),
            1.0f, true);
      {
         CGparameter cgp = cgGetNamedParameter(
               (CGprogram)_chain->stock_shader.vprg, "modelViewProj");
         if (cgp)
            cgD3D9SetUniformMatrix(cgp, (const D3DMATRIX*)bottomup_ortho);
      }
      cgD3D9BindProgram((CGprogram)_chain->stock_shader.fprg);
      cgD3D9BindProgram((CGprogram)_chain->stock_shader.vprg);
      CG_DEBUG_CHECK(_chain->cgCtx, "overlay_render BindProgram");
   }

   if (!(quad = d3d9_menu_vbuf_map(d3d, 4, &vb_start)))
      quad = quad_up;

   /* Build a quad from the overlay's normalised coordinates.
    * vert_coords: [0]=x  [1]=y  [2]=w  [3]=h
    * tex_coords:  [0]=u  [1]=v  [2]=tw [3]=th */
   quad[0].x = x;
   quad[0].y = y;
   quad[0].z = 0.5f;
   quad[0].u = overlay->tex_coords[0];
   quad[0].v = overlay->tex_coords[1];
   quad[0].color = color;

   quad[1].x = x + w;
   quad[1].y = y;
   quad[1].z = 0.5f;
   quad[1].u = overlay->tex_coords[0] + overlay->tex_coords[2];
   quad[1].v = overlay->tex_coords[1];
   quad[1].color = color;

   quad[2].x = x;
   quad[2].y = y + h;
   quad[2].z = 0.5f;
   quad[2].u = overlay->tex_coords[0];
   quad[2].v = overlay->tex_coords[1] + overlay->tex_coords[3];
   quad[2].color = color;

   quad[3].x = x + w;
   quad[3].y = y + h;
   quad[3].z = 0.5f;
   quad[3].u = overlay->tex_coords[0] + overlay->tex_coords[2];
   quad[3].v = overlay->tex_coords[1] + overlay->tex_coords[3];
   quad[3].color = color;

   /* Render state: alpha blending on, texture filtering */
   IDirect3DDevice9_SetRenderState(dev,
         D3DRS_SRCBLEND,  D3DBLEND_SRCALPHA);
   IDirect3DDevice9_SetRenderState(dev,
         D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
   IDirect3DDevice9_SetRenderState(dev,
         D3DRS_ALPHABLENDENABLE, TRUE);

   IDirect3DDevice9_SetTexture(dev, 0,
         (IDirect3DBaseTexture9*)overlay->tex);
   IDirect3DDevice9_SetSamplerState(dev,
         0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
   IDirect3DDevice9_SetSamplerState(dev,
         0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
   IDirect3DDevice9_SetSamplerState(dev,
         0, D3DSAMP_MINFILTER, force_linear
         ? D3DTEXF_LINEAR : D3DTEXF_POINT);
   IDirect3DDevice9_SetSamplerState(dev,
         0, D3DSAMP_MAGFILTER, force_linear
         ? D3DTEXF_LINEAR : D3DTEXF_POINT);

   IDirect3DDevice9_SetVertexDeclaration(dev,
         (LPDIRECT3DVERTEXDECLARATION9)d3d->menu_display.decl);

   if (overlay->fullscreen)
   {
      D3DVIEWPORT9 vp_full;
      vp_full.X      = 0;
      vp_full.Y      = 0;
      vp_full.Width  = video_width;
      vp_full.Height = video_height;
      vp_full.MinZ   = 0.0f;
      vp_full.MaxZ   = 1.0f;
      IDirect3DDevice9_SetViewport(dev, (D3DVIEWPORT9*)&vp_full);
   }

   if (quad != quad_up)
   {
      d3d9_menu_vbuf_unmap(d3d);
      IDirect3DDevice9_SetStreamSource(dev, 0,
            (LPDIRECT3DVERTEXBUFFER9)d3d->menu_display.buffer,
            0, sizeof(Vertex));
      IDirect3DDevice9_BeginScene(dev);
      IDirect3DDevice9_DrawPrimitive(dev, D3DPT_TRIANGLESTRIP,
            vb_start, 2);
      IDirect3DDevice9_EndScene(dev);
      return;
   }

   IDirect3DDevice9_BeginScene(dev);
   IDirect3DDevice9_DrawPrimitiveUP(dev,
         D3DPT_TRIANGLESTRIP, 2,
         quad, sizeof(Vertex));
   IDirect3DDevice9_EndScene(dev);

   /* DrawPrimitiveUP unbinds the stream source, re-bind it */
   IDirect3DDevice9_SetStreamSource(dev, 0,
         (LPDIRECT3DVERTEXBUFFER9)d3d->menu_display.buffer,
         0, sizeof(Vertex));
}

static bool d3d9_cg_frame_body(void *data, const void *frame,
      unsigned dims,
      uint64_t frame_count, unsigned pitch,
      const char *msg, video_frame_info_t *video_info)
{
   unsigned frame_width = VIDEO_SCALE_W(dims);
   unsigned frame_height = VIDEO_SCALE_H(dims);
   D3DVIEWPORT9 screen_vp;
   unsigned i                          = 0;
   d3d9_video_t *d3d                   = (d3d9_video_t*)data;
   unsigned width                      = VIDEO_SCALE_W(video_info->dims);
   unsigned height                     = VIDEO_SCALE_H(video_info->dims);
   bool statistics_show                = video_info->statistics_show;
   unsigned black_frame_insertion      = video_info->black_frame_insertion;
   struct font_params *osd_params      = (struct font_params*)
      &video_info->osd_stat_params;
   const char *stat_text               = video_info->stat_text;
#ifdef HAVE_MENU
   bool menu_is_alive                  = (video_info->menu_st_flags & MENU_ST_FLAG_ALIVE) ? true : false;
#else
   bool menu_is_alive                  = false;
#endif
#ifdef HAVE_OVERLAY
   bool overlay_behind_menu            = video_info->overlay_behind_menu;
#endif
#ifdef HAVE_GFX_WIDGETS
   bool widgets_active                 = video_info->widgets_active;
#endif
   bool views_per_eye                  = false;
   bool redraw                         = false;
   bool held                           = false;
#ifdef D3D9_HW_RENDER
   bool hw_frame                       = false;
#endif
#ifdef D3D9_VIEWS
   void *view_chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t view_rects[RETRO_VIDEO_VIEWS_MAX];
   video_views_picks_t view_picks;
   bool views                          = false;
   bool views_blend                    = false;
   unsigned views_direct               = 0;
   bool views_fallback                 = false;
   bool views_ui                       = false;
#endif

   d3d->read_recording = video_info->gpu_recording;
   if (!d3d->read_recording && d3d->read_surface)
      d3d9_read_surface_free(d3d);
   if (!d3d->read_recording && d3d->read_record)
      d3d9_record_free(d3d);

#ifdef D3D9_VIEWS
   /* Without one, the views may be drawn again from their texture */
   redraw = !frame && d3d9_cg_views_redraw(d3d, video_info, dims);
#endif
#ifdef D3D9_HW_RENDER
   /* The last frame again (menu, pause, moved views) comes without one:
    * a hardware core's is the texture it handed over, if a reset left
    * it any */
   if (     !frame && (video_info->frame_repeat || redraw)
         && d3d->hw.enable)
      frame = RETRO_HW_FRAME_BUFFER_VALID;
#endif
   if (!frame && !redraw && !video_info->frame_repeat)
      return true;

#ifdef D3D9_HW_RENDER
   hw_frame = (frame == RETRO_HW_FRAME_BUFFER_VALID);
   if (!hw_frame)
#endif
   /* A frame the core wrote into the lent texture stays where it is */
   {
      cg_renderchain_t *_chain = (cg_renderchain_t*)d3d->renderchain_data;
      if (_chain && frame)
         d3d9_sw_fb_settle(&d3d->sw_fb, frame, frame_width, frame_height,
               pitch, _chain->chain.pixel_size,
               _chain->chain.prev.last_dims[_chain->chain.prev.ptr]);
   }
#ifdef D3D9_VIEWS
   /* Frame memory given back while the GPU read it */
   d3d9_frame_mem_collect(&d3d->sw_fb);
#endif

   /* We cannot recover in fullscreen. */
   if (d3d->needs_restore)
   {
      HWND window = win32_get_window();
      if (IsIconic(window))
      {
         video_info->frame_not_consumed = true;
         return true;
      }

      if (!d3d9_cg_restore(d3d))
      {
         RARCH_ERR("[D3D9 Cg] Failed to restore. Requesting reinit.\n");
         video_driver_modify_disp_flags(VIDEO_FLAG_GPU_DEVICE_LOST, 0);
         return false;
      }
   }

   /* No frame, but the last one asked for again: from the slot that
    * holds it, if a reset left it any */
   if (!frame && !redraw)
   {
      cg_renderchain_t *_chain = (cg_renderchain_t*)d3d->renderchain_data;
      unsigned last = _chain ? _chain->chain.prev.last_dims[
         (_chain->chain.prev.ptr - 1) & TEXTURESMASK] : 0;
      if (!last)
         return true;
      frame_width  = VIDEO_SCALE_W(last);
      frame_height = VIDEO_SCALE_H(last);
      held         = true;
   }

#ifdef D3D9_HW_RENDER
   /* The first pass sized for what it reads: the core's texture, or its
    * own again */
   {
      cg_renderchain_t *_chain     = (cg_renderchain_t*)d3d->renderchain_data;
      d3d9_cg_renderchain_t *chain = &_chain->chain;
      struct shader_pass *first    = &chain->passes[0];
      unsigned tex_dims            = 0;
      D3DSURFACE_DESC desc;
      if (hw_frame)
         tex_dims = d3d->hw.tex_dims;
      else if (chain->hw_sized && SUCCEEDED(
               IDirect3DTexture9_GetLevelDesc(chain->prev.tex[0], 0, &desc)))
         tex_dims = VIDEO_SCALE_PACK(desc.Width, desc.Height);
      if (tex_dims && first->info.tex_dims != tex_dims)
      {
         for (i = 0; i < TEXTURES; i++)
            chain->prev.last_dims[i] = 0;
         first->info.tex_dims = tex_dims;
      }
      chain->hw_sized = hw_frame;
      chain->hw_tex   = hw_frame ? d3d->hw.tex : NULL;
      if (hw_frame)
      {
         frame_width  = MIN(frame_width,  VIDEO_SCALE_W(tex_dims));
         frame_height = MIN(frame_height, VIDEO_SCALE_H(tex_dims));
         if (     !d3d->hw.tex && !d3d->hw.warned
               && !video_info->frame_repeat)
         {
            d3d->hw.warned = true;
            RARCH_WARN("[D3D9 Cg] HW render: no texture set.\n");
         }
      }
   }
   if (!hw_frame)
#endif
   /* A frame past the size the core declared */
   {
      cg_renderchain_t *_chain = (cg_renderchain_t*)d3d->renderchain_data;
      if (!d3d9_cg_renderchain_fit_frame(&_chain->chain,
               frame_width, frame_height))
      {
         unsigned tex_dims = _chain->chain.passes[0].info.tex_dims;
         frame_width       = MIN(frame_width,  VIDEO_SCALE_W(tex_dims));
         frame_height      = MIN(frame_height, VIDEO_SCALE_H(tex_dims));
      }
   }

#ifdef D3D9_VIEWS
   d3d->views.frame_dims = VIDEO_SCALE_PACK(frame_width, frame_height);
#ifdef D3D9_HW_RENDER
   d3d->views.hw_frame   = hw_frame;
   /* None handed over: nothing to draw them from, and FALLBACK keeps
    * the last frame's answer */
   if (!hw_frame || d3d->hw.tex)
#endif
   {
      memset(&view_picks, 0, sizeof(view_picks));
      views = d3d9_cg_views_setup(d3d, video_info, msg,
            d3d->menu && d3d->menu->enabled, &views_blend, &views_direct,
            &views_fallback, view_chains, view_rects, &view_picks);
      if (!video_views_chains_behind(&d3d->views.chains,
               &video_info->views))
         retro_atomic_store_release_int(&d3d->views.fallback,
               views_fallback ? 1 : 0);
   }
   /* The viewport is the whole window while views draw. */
   if (views != d3d->views.active)
   {
      d3d->views.active  = views;
      d3d->should_resize = true;
   }
   d3d9_cg_views_publish(d3d);
   /* Nothing to draw the frame whole from */
   if (!frame && !views && !held)
      return true;
#endif

   if (held)
   {
      cg_renderchain_t *_chain = (cg_renderchain_t*)d3d->renderchain_data;
      _chain->chain.prev.ptr = (_chain->chain.prev.ptr - 1) & TEXTURESMASK;
   }

   if (d3d->should_resize)
   {
      cg_renderchain_t   *_chain = (cg_renderchain_t*)
         d3d->renderchain_data;
      d3d9_cg_renderchain_t *chain  = (d3d9_cg_renderchain_t*)&_chain->chain;
      d3d9_cg_set_viewport(d3d, VIDEO_SCALE_PACK(width, height),
#ifdef D3D9_VIEWS
            d3d->views.active,
#else
            false,
#endif
            true);

      if (chain)
         chain->out_vp = (D3DVIEWPORT9*)&d3d->out_vp;

      d3d9_recompute_pass_sizes(chain->dev, chain, d3d);

      d3d->should_resize = false;
   }

#ifdef D3D9_HW_RENDER
   if (d3d->hw.enable)
      d3d9_hw_state_apply(d3d);
#endif

   /* render_chain() only clears out viewport,
    * clear out everything. */
   screen_vp.X      = 0;
   screen_vp.Y      = 0;
   screen_vp.MinZ   = 0;
   screen_vp.MaxZ   = 1;
   screen_vp.Width  = width;
   screen_vp.Height = height;
   IDirect3DDevice9_SetViewport(d3d->dev, (D3DVIEWPORT9*)&screen_vp);
   IDirect3DDevice9_Clear(d3d->dev, 0, 0, D3DCLEAR_TARGET,
         0, 1, 0);

   {
      cg_renderchain_t *_chain = (cg_renderchain_t*)d3d->renderchain_data;
      CGparameter cgp = cgGetNamedParameter(
            (CGprogram)_chain->stock_shader.vprg, "modelViewProj");
      if (cgp)
      {
         cgD3D9SetUniformMatrix(cgp, (const D3DMATRIX*)&d3d->mvp);
         CG_DEBUG_CHECK(_chain->cgCtx, "set_mvp SetUniformMatrix");
      }
   }
#ifdef D3D9_VIEWS
   /* The frame into its texture as ever, each view drawn from there */
   if (views)
   {
      struct d3d9_views_draw d;
      cg_renderchain_t *_chain  = (cg_renderchain_t*)d3d->renderchain_data;
      struct shader_pass *first = &_chain->chain.passes[0];
      d.video_info = video_info;
      d.frame      = frame;
      d.rects      = view_rects;
      d.pitch      = pitch;
      d.tex        = _chain->chain.prev.tex[_chain->chain.prev.ptr];
      _chain->chain.prev.kept.held_src = NULL;
      d.tex_dims   = first->info.tex_dims;
      d.filter     = (DWORD)d3d_translate_filter(first->info.pass->filter);
      d.rotation   = (d3d->dev_rotation + video_info->views_layout.turn) & 3u;
#ifdef D3D9_HW_RENDER
      /* The core's texture, as the first pass was sized for it */
      if (hw_frame)
         d.tex     = _chain->chain.hw_tex;
      else
#endif
      if (frame)
      {
         unsigned src_pitch = pitch;
         const uint8_t *src = d3d9_sw_fb_src_begin(&d3d->sw_fb, frame,
               d.tex, &src_pitch);
         if (src)
         {
            /* As ever, nothing past the frame cleared: its size given
             * as the texture's last */
            d3d9_frame_put(&d3d->sw_fb, d3d->dev, d.tex, d.tex_dims,
                  VIDEO_SCALE_PACK(frame_width, frame_height), src,
                  src_pitch, frame_width, frame_height,
                  _chain->chain.pixel_size);
            d3d9_sw_fb_src_end(&d3d->sw_fb, frame, d.tex);
         }
      }
      d3d9_cg_views_render(d3d, &d, view_chains, &view_picks, views_blend,
            views_direct);
#ifdef D3D9_HW_RENDER
      /* views_render unbound it: the core draws into it next */
      _chain->chain.hw_tex = NULL;
#endif
      cgD3D9BindProgram((CGprogram)_chain->stock_shader.fprg);
      cgD3D9BindProgram((CGprogram)_chain->stock_shader.vprg);
   }
   else
#endif
#ifdef D3D9_HW_RENDER
   if (hw_frame)
   {
      cg_renderchain_t *_chain = (cg_renderchain_t*)d3d->renderchain_data;
      if (_chain->chain.hw_tex)
      {
         d3d9_cg_renderchain_render(
               d3d, frame, frame_width, frame_height,
               pitch, d3d->dev_rotation, video_info);
         /* The core draws into it next */
         IDirect3DDevice9_SetTexture(d3d->dev, 0, NULL);
         _chain->chain.hw_tex = NULL;
      }
   }
   else
#endif
   d3d9_cg_renderchain_render(
            d3d, frame, frame_width, frame_height,
            pitch, d3d->dev_rotation, video_info);

   if (black_frame_insertion && !d3d->menu->enabled)
   {
      int n;
      for (n = 0; n < (int)video_info->black_frame_insertion; ++n)
      {
        bool ret = (IDirect3DDevice9_Present(d3d->dev,
                 NULL, NULL, NULL, NULL) != D3DERR_DEVICELOST);
        if (!ret || d3d->needs_restore)
          return true;
        IDirect3DDevice9_Clear(d3d->dev, 0, 0, D3DCLEAR_TARGET,
              0, 1, 0);
      }
   }

#ifdef D3D9_VIEWS
   /* As the main thread laid the UI out, also in a frame drawn whole:
    * it lays out later frames whole once it reads the fallback. */
   views_per_eye = video_views_ui_per_eye(&video_info->views,
         &video_info->views_layout, d3d9_cg_views_allowed(d3d));
   if (!views_per_eye)
      d3d9_cg_vv_target_drop(d3d, &d3d->views.ui_target, &d3d->views.ui);
   /* Drawn and composited only when there is UI; overlays are hidden. */
   views_ui = VIDEO_VIEWS_UI_WANTED(views_per_eye,
         d3d->menu->enabled, msg, statistics_show,
         video_info->widgets_visible)
      && d3d->views.layer
      && d3d9_cg_vv_target_ensure(d3d, &d3d->views.ui_target,
            &d3d->views.ui, video_info->views_layout.ui_dims);
   if (views_ui)
   {
      d3d9_cg_views_ui_begin(d3d, video_info);
      width            = VIDEO_SCALE_W(video_info->dims);
      height           = VIDEO_SCALE_H(video_info->dims);
      screen_vp.Width  = width;
      screen_vp.Height = height;
   }
#endif

#ifdef HAVE_OVERLAY
   if (d3d->overlays_enabled && overlay_behind_menu && !views_per_eye)
   {
      for (i = 0; i < d3d->overlays_size; i++)
         d3d9_cg_overlay_render(d3d, width, height, &d3d->overlays[i], true);
   }
#endif

#ifdef HAVE_MENU
   if (d3d->menu && d3d->menu->enabled)
   {
#ifdef D3D9_VIEWS
      if (d3d->views.active || views_ui)
         d3d9_cg_views_menu_viewport(d3d, video_info->dims);
#endif
      d3d9_cg_overlay_render(d3d, width, height, d3d->menu, false);

      d3d->menu_display.offset = 0;
      IDirect3DDevice9_SetVertexDeclaration(d3d->dev, (LPDIRECT3DVERTEXDECLARATION9)d3d->menu_display.decl);
      IDirect3DDevice9_SetStreamSource(d3d->dev, 0,
            (LPDIRECT3DVERTEXBUFFER9)d3d->menu_display.buffer,
            0, sizeof(Vertex));
      IDirect3DDevice9_SetViewport(d3d->dev, (D3DVIEWPORT9*)&screen_vp);
      {
         cg_renderchain_t *_chain = (cg_renderchain_t*)d3d->renderchain_data;
         if (_chain)
         {
            cgD3D9BindProgram((CGprogram)_chain->stock_shader.fprg);
            cgD3D9BindProgram((CGprogram)_chain->stock_shader.vprg);
            CG_DEBUG_CHECK(_chain->cgCtx, "frame menu BindProgram");
         }
      }
      IDirect3DDevice9_BeginScene(d3d->dev);
      menu_driver_frame(menu_is_alive, video_info);
      IDirect3DDevice9_EndScene(d3d->dev);
   }
   else if (statistics_show)
   {
      if (osd_params)
      {
         IDirect3DDevice9_SetViewport(d3d->dev, (D3DVIEWPORT9*)&screen_vp);
         IDirect3DDevice9_BeginScene(d3d->dev);
         font_driver_render_msg(d3d, stat_text, video_info->stat_text_len,
               (const struct font_params*)osd_params, NULL);
         IDirect3DDevice9_EndScene(d3d->dev);
      }
   }
#endif

#ifdef HAVE_OVERLAY
   if (d3d->overlays_enabled && !overlay_behind_menu && !views_per_eye)
   {
      for (i = 0; i < d3d->overlays_size; i++)
         d3d9_cg_overlay_render(d3d, width, height, &d3d->overlays[i], true);
   }
#endif

#ifdef HAVE_GFX_WIDGETS
   if (widgets_active)
   {
      cg_renderchain_t *_chain = (cg_renderchain_t*)d3d->renderchain_data;
      RECT scissor_rect;

      d3d->menu_display.offset = 0;
      IDirect3DDevice9_SetVertexDeclaration(d3d->dev,
            (LPDIRECT3DVERTEXDECLARATION9)d3d->menu_display.decl);
      IDirect3DDevice9_SetStreamSource(d3d->dev, 0,
            (LPDIRECT3DVERTEXBUFFER9)d3d->menu_display.buffer,
            0, sizeof(Vertex));
      IDirect3DDevice9_SetViewport(d3d->dev, (D3DVIEWPORT9*)&screen_vp);

      /* Reset scissor rect to full screen */
      scissor_rect.left   = 0;
      scissor_rect.top    = 0;
      scissor_rect.right  = width;
      scissor_rect.bottom = height;
      IDirect3DDevice9_SetScissorRect(d3d->dev, &scissor_rect);

      IDirect3DDevice9_SetRenderState(d3d->dev,
            D3DRS_ALPHABLENDENABLE, TRUE);
      IDirect3DDevice9_SetRenderState(d3d->dev,
            D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
      IDirect3DDevice9_SetRenderState(d3d->dev,
            D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
      IDirect3DDevice9_SetRenderState(d3d->dev,
            D3DRS_ZENABLE, FALSE);
      IDirect3DDevice9_SetRenderState(d3d->dev,
            D3DRS_CULLMODE, D3DCULL_NONE);
      if (_chain)
      {
         cgD3D9BindProgram((CGprogram)_chain->stock_shader.fprg);
         cgD3D9BindProgram((CGprogram)_chain->stock_shader.vprg);
         CG_DEBUG_CHECK(_chain->cgCtx, "widgets BindProgram");
      }
      IDirect3DDevice9_BeginScene(d3d->dev);
      gfx_widgets_frame(video_info);
      IDirect3DDevice9_EndScene(d3d->dev);
   }
#endif

   if (msg && *msg)
   {
      IDirect3DDevice9_SetViewport(d3d->dev, (D3DVIEWPORT9*)&screen_vp);
      IDirect3DDevice9_BeginScene(d3d->dev);
      font_driver_render_msg(d3d, msg, strlen(msg), NULL, NULL);
      IDirect3DDevice9_EndScene(d3d->dev);
   }

#ifdef D3D9_VIEWS
   if (views_ui)
   {
      cg_renderchain_t *_chain = (cg_renderchain_t*)d3d->renderchain_data;
      d3d9_cg_views_ui_end(d3d, video_info);
      cgD3D9BindProgram((CGprogram)_chain->stock_shader.fprg);
      cgD3D9BindProgram((CGprogram)_chain->stock_shader.vprg);
   }
#endif

   video_driver_update_title(NULL);

   d3d9_read_dest_take(d3d);
   {
      HRESULT hr = d3d9_present(d3d);
      if (hr == D3DERR_DEVICELOST)
      {
         RARCH_WARN("[D3D9 Cg] Device lost detected on Present().\n");
#ifdef D3D9_HW_RENDER
         /* Under the wrapper, the main thread's rebuild resets it */
         if (d3d->hw.shared && d3d9_hw_reset_costs(d3d))
            d3d->hw.reinit_asked = true;
         else
#endif
         d3d->needs_restore = true;
         video_driver_modify_disp_flags(VIDEO_FLAG_GPU_DEVICE_LOST, 0);
         return false;
      }
   }

   return true;
}

static bool d3d9_cg_frame(void *data, const void *frame,
      unsigned dims,
      uint64_t frame_count, unsigned pitch,
      const char *msg, video_frame_info_t *video_info)
{
#ifdef D3D9_HW_RENDER
   d3d9_video_t *d3d = (d3d9_video_t*)data;
   if (d3d->hw.enable)
   {
      bool ret = !d3d9_hw_frame_begin(d3d)
         || d3d9_cg_frame_body(data, frame, dims, frame_count, pitch,
               msg, video_info);
      d3d9_hw_leave(d3d);
      return ret;
   }
#endif
   return d3d9_cg_frame_body(data, frame, dims, frame_count, pitch,
         msg, video_info);
}

static void d3d9_cg_set_aspect_ratio(void *data, unsigned aspect_ratio_idx)
{
   d3d9_video_t *d3d = (d3d9_video_t*)data;

   if (!d3d)
      return;

   d3d->keep_aspect   = true;
   d3d->should_resize = true;
}

static void d3d9_cg_apply_state_changes(void *data)
{
   d3d9_video_t *d3d = (d3d9_video_t*)data;
   if (d3d)
      d3d->should_resize = true;
}

void d3d9_cg_set_menu_texture_enable(void *data,
      bool state, bool full_screen)
{
   d3d9_video_t *d3d = (d3d9_video_t*)data;

   if (!d3d || !d3d->menu)
      return;

   d3d->menu->enabled            = state;
   d3d->menu->fullscreen         = full_screen;
}

static void d3d9_cg_set_menu_texture_frame_internal(void *data,
      const void *frame, bool rgb32, unsigned dims,
      float alpha)
{
   unsigned width = VIDEO_SCALE_W(dims);
   unsigned height = VIDEO_SCALE_H(dims);
   D3DLOCKED_RECT d3dlr;
   d3d9_video_t *d3d = (d3d9_video_t*)data;

   if (!d3d || !d3d->menu)
      return;

   if (       (!d3d->menu->tex)
            || (d3d->menu->tex_dims != dims)
            || (d3d->menu_tex_rgb32 != rgb32))
   {
      if (d3d->menu->tex)
         d3d9_tex_release((LPDIRECT3DTEXTURE9)d3d->menu->tex);

      d3d->menu->tex = NULL;
      {
         /* RGUI sends 16bpp ARGB4444 (the d3d9 case in RGUI's pixel
          * format dispatcher selects argb32_to_argb4444), so we can
          * upload it byte-for-byte into a D3DFMT_A4R4G4B4 texture and
          * skip the per-pixel CPU expansion to ARGB8888 the previous
          * implementation did every frame.  The rgb32 path is preserved
          * for callers that hand us 32bpp data; in current practice no
          * such caller exists, but the API contract supports it. */
         void *_tbuf = NULL;
         if (SUCCEEDED(d3d9_tex_create(d3d->dev,
                     width, height, 1, 0,
                     rgb32 ? D3DFMT_A8R8G8B8 : D3D9_ARGB4444_FORMAT,
                     (LPDIRECT3DTEXTURE9*)&_tbuf)))
            d3d->menu->tex = (LPDIRECT3DTEXTURE9)_tbuf;
      }

      if (!d3d->menu->tex)
      {
         RARCH_ERR("[D3D9] Failed to create menu texture.\n");
         return;
      }

      d3d->menu->tex_dims       = dims;
      d3d->menu_tex_rgb32       = rgb32;
   }

   d3d->menu->alpha_mod = alpha;

   if (!SUCCEEDED(d3d9_tex_lock((LPDIRECT3DTEXTURE9)d3d->menu->tex,
         0, &d3dlr, NULL, D3DLOCK_NOSYSLOCK)))
      return;
   {
      unsigned h;

      if (rgb32)
      {
         uint8_t        *dst = (uint8_t*)d3dlr.pBits;
         const uint32_t *src = (const uint32_t*)frame;

         for (h = 0; h < height; h++, dst += d3dlr.Pitch, src += width)
         {
            memcpy(dst, src, width * sizeof(uint32_t));
            memset(dst + width * sizeof(uint32_t), 0,
                  d3dlr.Pitch - width * sizeof(uint32_t));
         }
      }
      else
      {
         /* Direct ARGB4444 upload.  The bit layout produced by
          * argb32_to_argb4444 (host-endian uint16_t with A in bits
          * 15..12, R 11..8, G 7..4, B 3..0) matches D3DFMT_A4R4G4B4
          * exactly: D3D reads the locked memory as host-endian
          * 16-bit units with the same bit assignments, so the same
          * source bytes work on LE (PC) and BE (Xbox 360) hosts
          * without a byte swap. */
         uint8_t        *dst = (uint8_t*)d3dlr.pBits;
         const uint8_t  *src = (const uint8_t*)frame;
         unsigned src_pitch  = width * sizeof(uint16_t);
         unsigned row_bytes  = width * sizeof(uint16_t);

         for (h = 0; h < height; h++, dst += d3dlr.Pitch, src += src_pitch)
         {
            memcpy(dst, src, row_bytes);
            if (d3dlr.Pitch > (int)row_bytes)
               memset(dst + row_bytes, 0, d3dlr.Pitch - row_bytes);
         }
      }
   }

   d3d9_tex_unlock((LPDIRECT3DTEXTURE9)d3d->menu->tex, 0, true);
}

static void d3d9_cg_set_menu_texture_frame(void *data,
      const void *frame, bool rgb32, unsigned dims,
      float alpha)
{
   d3d9_device_begin((d3d9_video_t*)data);
   d3d9_cg_set_menu_texture_frame_internal(data, frame, rgb32, dims, alpha);
   d3d9_device_end((d3d9_video_t*)data);
}

static void d3d9_cg_set_video_mode(void *data,
      unsigned dims,
      bool fullscreen)
{
#ifndef _XBOX
   d3d9_video_t *d3d = (d3d9_video_t*)data;
   if (
#ifdef D3D9_HW_RENDER
            d3d9_hw_reset_barred(d3d) ||
#endif
            !win32_window_set_fullscreen(dims, fullscreen))
      video_driver_modify_disp_flags(VIDEO_FLAG_DRIVER_REINIT, 0);
   else
      d3d->video_info.fullscreen = fullscreen;
#endif
}

/* The next frame's texture, lent to the core to write its frame into */
static bool d3d9_cg_get_current_software_framebuffer(void *data,
      struct retro_framebuffer *fb)
{
   d3d9_video_t     *d3d   = (d3d9_video_t*)data;
   cg_renderchain_t *chain = d3d
      ? (cg_renderchain_t*)d3d->renderchain_data : NULL;

   if (!chain || !fb || d3d->needs_restore)
      return false;
#ifdef D3D9_VIEWS
   /* Views read the frame where the core left it */
   if (d3d->views.active || d3d->views.chains.count)
      return false;
#endif
   return d3d9_sw_fb_lend(&d3d->sw_fb,
         chain->chain.prev.tex[chain->chain.prev.ptr],
         chain->chain.passes[0].info.tex_dims,
         chain->chain.pixel_size, fb);
}

static struct video_shader *d3d9_cg_get_current_shader(void *data)
{
   d3d9_video_t *d3d = (d3d9_video_t*)data;
   if (!d3d)
      return NULL;
   return &d3d->shader;
}

/* The Direct3D 9 present interval is a presentation parameter whose
 * largest vsync-locked value is D3DPRESENT_INTERVAL_FOUR, so this
 * driver holds a frame for at most four display intervals. */
static unsigned d3d9_cg_get_swap_interval_cap(void *data)
{
   return 4;
}

/* The vblank the most recent present went out on, for display pacing
 * (d3d9_last_present_time) */
static retro_time_t d3d9_cg_get_last_present_time(void *data)
{
   return d3d9_last_present_time((d3d9_video_t*)data);
}

/* How long the last frame's present waited for the display, and
 * whether its frame was out as it returned (d3d9_present) */
static retro_time_t d3d9_cg_get_last_present_wait(void *data, bool *shown)
{
   d3d9_video_t *d3d = (d3d9_video_t*)data;
   *shown            = false;
   if (!d3d)
      return 0;
   *shown            = d3d->present_shown;
   return d3d->present_wait;
}

#ifdef D3D9_VIEWS
/* Frame memory for the threaded wrapper: on a Direct3D9Ex device the
 * GPU reads the frame slots where they lie (d3d9_sw_fb.h) */
static void *d3d9_cg_frame_mem_alloc(void *data, size_t size,
      uintptr_t *id, bool *cached, unsigned *pitch_align)
{
   static bool said;
   d3d9_video_t *d3d = (d3d9_video_t*)data;
   void *mem         = d3d ? d3d9_frame_mem_alloc(&d3d->sw_fb, d3d->dev,
         size, id, cached, pitch_align) : NULL;
   if (mem && !said)
   {
      said = true;
      RARCH_LOG("[D3D9] Frame memory: the GPU reads the frames where they "
            "lie.\n");
   }
   return mem;
}

static bool d3d9_cg_frame_mem_ready(void *data, uintptr_t id)
{
   d3d9_video_t *d3d = (d3d9_video_t*)data;
   return !d3d || d3d9_frame_mem_ready(&d3d->sw_fb, id);
}

static void d3d9_cg_frame_mem_free(void *data, uintptr_t id)
{
   d3d9_video_t *d3d = (d3d9_video_t*)data;
   if (d3d)
   {
#ifdef HAVE_THREADS
      if (gfx_cpu_menu_memory_free(&d3d->menu_mem, id))
         return;
#endif
      d3d9_frame_mem_free(&d3d->sw_fb, id);
   }
}
#endif

#ifdef HAVE_THREADS
static void *d3d9_cg_menu_mem_alloc(void *data, size_t size, uintptr_t *id)
{
   d3d9_video_t *d3d = (d3d9_video_t*)data;
   return gfx_cpu_menu_memory_alloc(d3d ? &d3d->menu_mem : NULL, size, id);
}
#ifndef D3D9_VIEWS
static void d3d9_cg_menu_mem_free(void *data, uintptr_t id)
{
   d3d9_video_t *d3d = (d3d9_video_t*)data;
   if (d3d)
      gfx_cpu_menu_memory_free(&d3d->menu_mem, id);
}
#endif
#endif

static bool d3d9_cg_read_viewport_internal(void *data, uint8_t *buffer,
      bool is_idle, bool bgrx);

/* On the wrapper's thread, of the frame it has just drawn */
static bool d3d9_cg_record_read(void *data, uint8_t *buffer, bool bgrx,
      bool *bottom_up)
{
   bool ret;
   d3d9_video_t *d3d = (d3d9_video_t*)data;
   if (!d3d || !d3d->read_recording)
      return false;
   *bottom_up = !bgrx;
   /* Past the frame, so a hardware core may be on the device */
   d3d9_device_begin(d3d);
   ret = d3d9_cg_read_viewport_internal(d3d, buffer, true, bgrx);
   d3d9_device_end(d3d);
   return ret;
}

static const video_poke_interface_t d3d9_cg_poke_interface = {
   d3d9_cg_get_flags,
   d3d9_cg_load_texture,
   d3d9_cg_unload_texture,
   d3d9_cg_set_video_mode,
#if defined(__WINRT__)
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
   d3d9_cg_set_aspect_ratio,
   d3d9_cg_apply_state_changes,
   d3d9_cg_set_menu_texture_frame,
   d3d9_cg_set_menu_texture_enable,
   d3d9_cg_set_osd_msg,
   win32_show_cursor,
   NULL, /* grab_mouse_toggle */
   d3d9_cg_get_current_shader,
   d3d9_cg_get_current_software_framebuffer,
#ifdef D3D9_HW_RENDER
   d3d9_get_hw_render_interface,
#else
   NULL, /* get_hw_render_interface */
#endif
   NULL, /* set_hdr_menu_nits */
   NULL, /* set_hdr_paper_white_nits */
   NULL, /* set_hdr_expand_gamut */
   NULL, /* set_hdr_scanlines */
   NULL, /* set_hdr_subpixel_layout */
   d3d9_supports_texture_format,
   d3d9_device_load_texture_compressed,
   NULL, /* present_last */
   d3d9_cg_get_last_present_time,
#ifdef D3D9_HW_RENDER
   d3d9_hw_ring_install,
   hw_fence_issued_new, /* one device, one command stream */
   hw_fence_issued_free,
   hw_fence_issued_signal,
   hw_fence_issued_wait,
#else
   NULL, /* hw_ring_install */
   NULL, /* hw_ring_fence_new */
   NULL, /* hw_ring_fence_free */
   NULL, /* hw_ring_fence_signal */
   NULL, /* hw_ring_fence_wait */
#endif
   NULL, /* hw_ring_capture */
   NULL, /* hw_ring_present_slot */
   NULL, /* hw_ring_context_new */
   NULL, /* hw_ring_context_free */
   NULL, /* hw_ring_framebuffer */
   d3d9_cg_update_texture,
   d3d9_cg_get_swap_interval_cap,
   NULL, /* texture_lend */
   NULL, /* texture_lend_ready */
#ifdef D3D9_VIEWS
   d3d9_cg_get_last_present_wait,
   d3d9_cg_set_view_count,
#else
   NULL, /* get_last_present_wait */
   NULL, /* set_view_count */
#endif
   NULL, /* hw_context_destroying */
   NULL, /* get_headset_refresh */
   NULL, /* set_frame_format */
#ifdef D3D9_VIEWS
   d3d9_cg_frame_mem_alloc,
   d3d9_cg_frame_mem_ready,
   d3d9_cg_frame_mem_free,
#else
   NULL, /* frame_mem_alloc */
#ifdef HAVE_THREADS
   gfx_cpu_menu_memory_ready,
   d3d9_cg_menu_mem_free,
#else
   NULL, /* frame_mem_ready */
   NULL, /* frame_mem_free */
#endif
#endif
   NULL, /* get_device */
   NULL, /* import_texture */
   NULL, /* get_last_present_sync */
   d3d9_cg_record_read,
   NULL, /* import_movie_frame */
   NULL, /* get_menu_framebuffer */
#ifdef HAVE_THREADS
   d3d9_cg_menu_mem_alloc,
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
   d3d9_device_read_viewport_begin,
   d3d9_load_menu_masks,
   NULL, /* record_acquire */
   NULL, /* grow_view_count */
   true, /* shader_off_posts */
   true  /* views_grow_posts */
};

static void d3d9_cg_get_poke_interface(void *data,
      const video_poke_interface_t **iface)
{
   *iface = &d3d9_cg_poke_interface;
}

#ifdef HAVE_GFX_WIDGETS
static bool d3d9_cg_gfx_widgets_enabled(void *data)
{
   return true;
}
#endif

static void d3d9_cg_set_resize(d3d9_video_t *d3d,
      unsigned dims)
{
   /* No changes? */
   if (d3d->video_info.dims == dims)
      return;

   d3d->video_info.dims   = dims;
   video_driver_set_output_dims(dims);
   d3d->vp.full_dims      = dims;
}

static bool d3d9_cg_alive(void *data)
{
   unsigned temp_dims   = 0;
   bool ret              = false;
   bool        quit      = false;
   bool        resize    = false;
   d3d9_video_t *d3d     = (d3d9_video_t*)data;

   /* Read from local bookkeeping rather than video_st (which would
    * cross threads needlessly).  d3d->vp.full_* is
    * written at every set_size call site in this driver. */
   temp_dims  = d3d->vp.full_dims;

   win32_check_window(NULL, &quit, &resize, &temp_dims);

   if (quit)
      d3d->quitting      = quit;

   if (resize)
   {
      d3d->should_resize = true;
#ifndef _XBOX
      if (d3d9_backbuffer_outgrown(d3d, temp_dims))
      {
#ifdef D3D9_HW_RENDER
         /* No reset: drawn at the size there is, for Present to scale */
         if (d3d9_hw_reset_barred(d3d))
            temp_dims          = d3d->vp.full_dims;
         else
#endif
            d3d->needs_restore = true;
      }
#endif
      d3d9_cg_set_resize(d3d, temp_dims);
      d3d9_cg_restore(d3d);
   }

   ret = !quit;

   if (  VIDEO_SCALE_W(temp_dims)  != 0 &&
         VIDEO_SCALE_H(temp_dims) != 0)
   {
      video_driver_set_output_dims(temp_dims);
      d3d->vp.full_dims   = temp_dims;
   }

   return ret;
}

static void d3d9_cg_set_nonblock_state(void *data, bool state,
      bool adaptive_vsync_enabled,
      unsigned swap_interval)
{
   d3d9_video_t     *d3d = (d3d9_video_t*)data;

   if (!d3d)
      return;

   d3d->video_info.vsync = !state;
   d3d->needs_restore    = true;
   d3d9_cg_restore(d3d);
}

void d3d9_cg_set_rotation(void *data, unsigned rot)
{
   d3d9_video_t        *d3d = (d3d9_video_t*)data;
   if (d3d)
      d3d->dev_rotation = rot;
}

void d3d9_cg_viewport_info(void *data, struct video_viewport *vp)
{
   d3d9_video_t *d3d   = (d3d9_video_t*)data;

   vp->pos             = VIDEO_POS_PACK(d3d->out_vp.X, d3d->out_vp.Y);
   vp->dims            = VIDEO_SCALE_PACK(d3d->out_vp.Width,
         d3d->out_vp.Height);

   vp->full_dims       = d3d->vp.full_dims;
}

static INLINE bool d3d9_cg_device_get_render_target_data(
      LPDIRECT3DDEVICE9 dev,
      LPDIRECT3DSURFACE9 src, LPDIRECT3DSURFACE9 dst)
{
   return (   dev
           && SUCCEEDED(IDirect3DDevice9_GetRenderTargetData(
               dev, src, dst)));
}

static bool d3d9_cg_read_viewport_internal(void *data, uint8_t *buffer,
      bool is_idle, bool bgrx)
{
   D3DLOCKED_RECT rect;
   LPDIRECT3DSURFACE9 target = NULL;
   LPDIRECT3DSURFACE9 dest   = NULL;
   bool ret                  = true;
   d3d9_video_t *d3d         = (d3d9_video_t*)data;
   LPDIRECT3DDEVICE9 d3dr    = d3d->dev;
   bool recording            = d3d->read_recording;
   unsigned width            = VIDEO_SCALE_W(d3d->vp.full_dims);
   unsigned height           = VIDEO_SCALE_H(d3d->vp.full_dims);
   unsigned w                = d3d->out_vp.Width;
   unsigned h                = d3d->out_vp.Height;

   if (recording && d3dr && d3d9_record_read(d3d, buffer, bgrx, &ret))
      return ret;

   if (!d3dr || !(dest = d3d9_read_surface_take(d3d,
               D3DFMT_X8R8G8B8)))
      return false;

   /* A screenshot: the frame drawn again, without the menu, and copied
    * before Present. Not for a recorder, which reads every frame. */
   d3d->read_dest = dest;
   if (!is_idle && !recording)
   {
      video_driver_cached_frame();
      if (w != d3d->out_vp.Width || h != d3d->out_vp.Height
            || width != VIDEO_SCALE_W(d3d->vp.full_dims)
            || height != VIDEO_SCALE_H(d3d->vp.full_dims))
      {
         ret = false;
         goto end;
      }
   }
   d3dr           = d3d->dev;

   if (     d3d->read_dest
         && (  !(d3dr && SUCCEEDED(IDirect3DDevice9_GetRenderTarget(
                     d3dr, 0, (LPDIRECT3DSURFACE9*)&target)))
            || !d3d9_cg_device_get_render_target_data(d3dr, target, dest)))
   {
      ret = false;
      goto end;
   }

   if (!SUCCEEDED(IDirect3DSurface9_LockRect(dest, &rect, NULL, D3DLOCK_READONLY)))
   {
      ret = false;
      goto end;
   }

   ret = d3d_read_locked_pixels(buffer, rect.pBits, rect.Pitch,
         width, height, d3d->out_vp.X, d3d->out_vp.Y, w, h, true, bgrx);
   IDirect3DSurface9_UnlockRect(dest);

end:
   d3d->read_dest = NULL;
   if (target)
      IDirect3DSurface9_Release(target);
   if (ret && recording)
   {
      d3d->read_surface = dest;
      d3d->read_dims    = d3d->vp.full_dims;
   }
   else
      IDirect3DSurface9_Release(dest);
   return ret;
}

bool d3d9_cg_read_viewport(void *data, uint8_t *buffer, bool is_idle)
{
   bool ret;
   d3d9_device_begin((d3d9_video_t*)data);
   ret = d3d9_cg_read_viewport_internal(data, buffer, is_idle, false);
   d3d9_device_end((d3d9_video_t*)data);
   return ret;
}

static bool d3d9_cg_read_viewport_bgrx(void *data, uint8_t *buffer,
      bool is_idle, bool *bottom_up)
{
   bool ret;
   *bottom_up = false;
   d3d9_device_begin((d3d9_video_t*)data);
   ret = d3d9_cg_read_viewport_internal(data, buffer, is_idle, true);
   d3d9_device_end((d3d9_video_t*)data);
   return ret;
}

static bool d3d9_cg_has_windowed(void *data)
{
   return true;
}

static font_renderer_t d3d9_cg_font = {
   d3d9_cg_font_init,
   d3d9_cg_font_free,
   d3d9_cg_font_render_msg,
   "d3d9_cg",
   d3d9_cg_font_get_glyph,
   d3d9_cg_font_bind_block,
   NULL, /* flush */
   d3d9_cg_font_get_message_width,
   d3d9_cg_font_get_line_metrics
};

video_driver_t video_d3d9_cg = {
   d3d9_cg_init,
   d3d9_cg_frame,
   d3d9_cg_set_nonblock_state,
   d3d9_cg_alive,
   /* As the other Windows drivers: the threaded wrapper takes a driver
    * without it to have no focus */
   win32_has_focus,
   win32_suspend_screensaver,
   d3d9_cg_has_windowed,
   d3d9_cg_set_shader,
   d3d9_cg_free,
   "d3d9_cg",
   d3d9_cg_set_viewport,
   d3d9_cg_set_rotation,
   d3d9_cg_viewport_info,
   d3d9_cg_read_viewport,
#ifdef HAVE_OVERLAY
   d3d9_cg_get_overlay_interface,
#endif
   d3d9_cg_get_poke_interface,
   NULL, /* wrap_type_to_enum */
   NULL, /* shader_load_begin */
   NULL, /* shader_load_step */
#ifdef HAVE_GFX_WIDGETS
   d3d9_cg_gfx_widgets_enabled,
#endif
#ifdef D3D9_HW_RENDER
   d3d9_invalidate_hw_render_cache,
#else
   NULL, /* invalidate_hw_render_cache */
#endif
   NULL, /* read_viewport_hdr */
   &d3d9_cg_font,
#ifdef HAVE_OPENXR
   NULL, /* set_vr_content_info */
#endif
   d3d9_cg_read_viewport_bgrx,
};

gfx_display_ctx_driver_t gfx_display_ctx_d3d9_cg = {
   gfx_display_d3d9_cg_draw,
   gfx_display_d3d9_cg_draw_pipeline,
   gfx_display_d3d9_cg_blend_begin,
   gfx_display_d3d9_cg_blend_end,
   NULL,                                     /* get_default_mvp        */
   NULL,                                     /* get_default_vertices   */
   NULL,                                     /* get_default_tex_coords */
   &d3d9_cg_font,
   GFX_VIDEO_DRIVER_DIRECT3D9_CG,
   "d3d9_cg",
   true,
   true,
   gfx_display_d3d9_cg_scissor_begin,
   gfx_display_d3d9_cg_scissor_end,
   NULL,
#ifdef D3D9_VIEWS
   d3d9_cg_bloom_begin,
   d3d9_cg_bloom_end,
#else
   NULL, NULL,
#endif
   NULL,                                     /* bloom_composite */
   gfx_display_d3d9_cg_effect_install,
   NULL,                                     /* media_shader_draw */
#ifdef D3D9_VIEWS
   d3d9_cg_blur_rect,
#else
   NULL,
#endif
   NULL /* music_upload_row */,
};
