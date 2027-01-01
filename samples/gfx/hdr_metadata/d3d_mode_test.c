/* Exercise the shipping D3D11 and D3D12 HDR content-encoding selection
 * across init, shader clear/load (sync & deferred), frame direct-draw,
 * frame back-buffer copy, UI composite, back-buffer format, and views
 * content classification. */

#include <boolean.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gfx/drivers_shader/glslang_util.h"

typedef unsigned DXGI_FORMAT;

#define DXGI_FORMAT_UNKNOWN             0
#define DXGI_FORMAT_R16G16B16A16_FLOAT  10
#define DXGI_FORMAT_R10G10B10A2_UNORM   24
#define DXGI_FORMAT_R8G8B8A8_UNORM      28
#define D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET 1
#ifndef countof
#define countof(a) (sizeof(a) / sizeof((a)[0]))
#endif

enum dxgi_swapchain_bit_depth
{
   DXGI_SWAPCHAIN_BIT_DEPTH_8 = 0,
   DXGI_SWAPCHAIN_BIT_DEPTH_10,
   DXGI_SWAPCHAIN_BIT_DEPTH_16
};

static settings_t stub_settings;

settings_t *config_get_ptr(void)
{
   return &stub_settings;
}

typedef struct
{
   bool shader_active;
   unsigned hdr_mode;
   struct { unsigned num_views; } views;
   unsigned dims;
   unsigned shader_subframes;
   uintptr_t backdrop_texture;
} video_frame_info_t;

typedef struct
{
   uintptr_t handle, view;
   struct { uintptr_t ptr; } gpu_descriptor[1];
   struct { unsigned Width, Height, Format, Flags; } desc;
   void *srv_heap;
   struct { uintptr_t ptr; } rt_view;
} d3d11_texture_t;
typedef d3d11_texture_t d3d12_texture_t;

typedef struct
{
   float TopLeftX, TopLeftY, Width, Height;
} d3d_viewport_t;

typedef struct
{
   float mvp[16];
   float source_size[2];
   float inverse_tonemap;
   float hdr10;
   unsigned hdr_mode;
   float scanlines;
   float paper_white_nits;
} hdr_ubo_t;

typedef struct
{
   struct
   {
      enum glslang_format format;
      bool explicit_format;
   } semantics;
   d3d11_texture_t rt;
   unsigned rotation;
} d3d_pass_t;

static DXGI_FORMAT glslang_format_to_dxgi(enum glslang_format fmt)
{
   switch (fmt)
   {
      case SLANG_FORMAT_R16G16B16A16_SFLOAT:
         return DXGI_FORMAT_R16G16B16A16_FLOAT;
      case SLANG_FORMAT_A2B10G10R10_UNORM_PACK32:
         return DXGI_FORMAT_R10G10B10A2_UNORM;
      case SLANG_FORMAT_R8G8B8A8_UNORM:
         return DXGI_FORMAT_R8G8B8A8_UNORM;
      default:
         return DXGI_FORMAT_R8G8B8A8_UNORM;
   }
}

/* ---- D3D11 stand-in ---- */

typedef hdr_ubo_t dxgi_hdr_uniform_t;
typedef void *D3D11Resource;
typedef struct { void *pData; } D3D11_MAPPED_SUBRESOURCE;
#define D3D11_MAP_WRITE_DISCARD 4
#ifndef FAILED
#define FAILED(hr) ((hr) < 0)
#endif

typedef struct mock_context mock_context_t;
struct mock_context
{
   struct mock_methods
   {
      int (*Map)(mock_context_t*, void*, unsigned, unsigned, unsigned,
            D3D11_MAPPED_SUBRESOURCE*);
      void (*Unmap)(mock_context_t*, void*, unsigned);
   } *lpVtbl;
   unsigned maps, unmaps;
   bool fail;
};

static int map_hdr(mock_context_t *ctx, void *buffer, unsigned sub,
      unsigned mode, unsigned flags, D3D11_MAPPED_SUBRESOURCE *mapped)
{
   if (sub || mode != D3D11_MAP_WRITE_DISCARD || flags)
      abort();
   ctx->maps++;
   mapped->pData = buffer;
   return ctx->fail ? -1 : 0;
}

static void unmap_hdr(mock_context_t *ctx, void *buffer, unsigned sub)
{
   if (!buffer || sub)
      abort();
   ctx->unmaps++;
}

enum
{
   D3D11_ST_FLAG_HDR_ENABLE   = (1 << 0),
   D3D11_ST_FLAG_RESIZE_CHAIN = (1 << 1),
   D3D11_ST_FLAG_SOURCE_HDR10 = (1 << 2),
   D3D11_ST_FLAG_UI_WIDE      = (1 << 3),
   D3D11_ST_FLAG_SOURCE_FP16  = (1 << 4)
};

typedef struct
{
   unsigned flags;
   unsigned hdr_mode_latched;
   enum dxgi_swapchain_bit_depth chain_bit_depth;
   uintptr_t movie_texture;
   struct { d3d_viewport_t viewport; } frame;
   struct
   {
      struct video_shader *shader_preset;
      d3d_pass_t pass[2];
   } chain;
   struct
   {
      hdr_ubo_t *ubo;
      uint8_t uploaded[sizeof(hdr_ubo_t) - offsetof(hdr_ubo_t, source_size)];
      bool uploaded_valid;
      hdr_ubo_t ubo_values;
      float menu_nits;
   } hdr;
   mock_context_t *context;
} d3d11_video_t;

static void d3d11_set_hdr_inverse_tonemap(d3d11_video_t *d3d11, bool v)
{
   d3d11->hdr.ubo_values.inverse_tonemap = v ? 1.0f : 0.0f;
}

static void d3d11_set_hdr10(d3d11_video_t *d3d11, bool v)
{
   d3d11->hdr.ubo_values.hdr10 = v ? 1.0f : 0.0f;
}

static void d3d11_set_hdr_scanlines(d3d11_video_t *d3d11, bool v)
{
   d3d11->hdr.ubo_values.scanlines = v ? 1.0f : 0.0f;
}

enum d3d11_views_content
{
   D3D11_VIEWS_CONTENT_SDR = 0,
   D3D11_VIEWS_CONTENT_PQ,
   D3D11_VIEWS_CONTENT_LINEAR
};

#include "d3d11_mode.inc"

/* ---- D3D12 stand-in ---- */

enum
{
   D3D12_ST_FLAG_HDR_ENABLE   = (1 << 0),
   D3D12_ST_FLAG_RESIZE_CHAIN = (1 << 1),
   D3D12_ST_FLAG_SOURCE_HDR10 = (1 << 2),
   D3D12_ST_FLAG_SOURCE_FP16  = (1 << 3),
   D3D12_ST_FLAG_MENU_ENABLE  = (1 << 4),
   D3D12_ST_FLAG_OVERLAYS_ENABLE = (1 << 5)
};

typedef struct
{
   unsigned flags;
   unsigned hdr_mode_latched;
   uintptr_t movie_texture;
   struct { d3d_viewport_t viewport; } frame;
   struct
   {
      enum dxgi_swapchain_bit_depth bit_depth;
      DXGI_FORMAT formats[3];
      d3d12_texture_t back_buffer;
      uintptr_t renderTargets[3];
   } chain;
   void *device;
   struct
   {
      unsigned srv_heap;
      struct { struct { uintptr_t ptr; } cpu; unsigned stride; } rtv_heap;
   } desc;
   struct
   {
      struct video_shader *shader_preset;
      d3d_pass_t pass[2];
   } filter;
   struct
   {
      hdr_ubo_t ubo_values;
      float menu_nits;
   } hdr;
   struct
   {
      DXGI_FORMAT hdr_target_format;
   } views;
} d3d12_video_t;

static unsigned target_creates, target_retires;

static void d3d12_release_texture(d3d12_video_t *video, d3d12_texture_t *texture)
{
   (void)video;
   if (texture->handle)
      target_retires++;
   texture->handle = 0;
}

static void d3d12_init_texture(void *device, d3d12_texture_t *texture)
{
   (void)device;
   target_creates++;
   texture->handle = 1;
}

static DXGI_FORMAT d3d12_views_format(const d3d12_video_t *d3d12)
{
   if (     (d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE)
         && d3d12->views.hdr_target_format != DXGI_FORMAT_UNKNOWN)
      return d3d12->views.hdr_target_format;
   return d3d12->chain.formats[d3d12->chain.bit_depth];
}

static void d3d12_set_hdr_inverse_tonemap(d3d12_video_t *d3d12, bool v)
{
   d3d12->hdr.ubo_values.inverse_tonemap = v ? 1.0f : 0.0f;
}

static void d3d12_set_hdr10(d3d12_video_t *d3d12, bool v)
{
   d3d12->hdr.ubo_values.hdr10 = v ? 1.0f : 0.0f;
}

static void d3d12_set_hdr_scanlines(d3d12_video_t *d3d12, bool v)
{
   d3d12->hdr.ubo_values.scanlines = v ? 1.0f : 0.0f;
}

enum d3d12_views_content
{
   D3D12_VIEWS_CONTENT_SDR = 0,
   D3D12_VIEWS_CONTENT_PQ,
   D3D12_VIEWS_CONTENT_LINEAR
};

#include "d3d12_mode.inc"

/* ---- Test matrix ---- */

static unsigned g_failures = 0;

static void check_ubo(const char *driver, const char *path,
      const char *case_name, unsigned out_mode,
      const hdr_ubo_t *got,
      float exp_inv, float exp_h10, unsigned exp_hm)
{
   if (     got->inverse_tonemap != exp_inv
         || got->hdr10 != exp_h10
         || got->hdr_mode != exp_hm)
   {
      fprintf(stderr,
            "FAIL [%s %s mode=%u] %s: got (inv=%.0f h10=%.0f hm=%u),"
            " want (inv=%.0f h10=%.0f hm=%u)\n",
            driver, path, out_mode, case_name,
            got->inverse_tonemap, got->hdr10, got->hdr_mode,
            exp_inv, exp_h10, exp_hm);
      g_failures++;
   }
}

static void check_uint(const char *driver, const char *label,
      unsigned got, unsigned want)
{
   if (got != want)
   {
      fprintf(stderr, "FAIL [%s] %s: got %u, want %u\n",
            driver, label, got, want);
      g_failures++;
   }
}

enum src_kind
{
   SRC_SDR = 0,
   SRC_HDR10,
   SRC_FP16,
   SRC_MOVIE_OVER_HDR10,
   SRC_MOVIE_OVER_FP16
};

struct preset_case
{
   const char *name;
   bool has_preset;
   bool shader_active;
   unsigned preset_hdr_mode; /* raw video_shader::hdr_mode (0=auto,1=SDR,2=HDR10,3=scRGB) */
   enum glslang_format last_fmt;
   bool explicit_fmt;
};

struct expected_result
{
   /* HDR10 output (out_mode == 1) */
   float h10_inv;
   float h10_hdr10;
   unsigned h10_hm;
   /* scRGB output (out_mode == 2) */
   unsigned sc_hm;
   /* views content on HDR10 / scRGB */
   unsigned views_h10;
   unsigned views_sc;
};

static struct expected_result expected_for(enum src_kind src,
      const struct preset_case *pc)
{
   struct expected_result r;
   enum glslang_format fmt = SLANG_FORMAT_UNKNOWN;
   bool linear             = false;
   int sh_mode             = -1;

   if (pc->has_preset && pc->shader_active)
   {
      if (pc->preset_hdr_mode)
         sh_mode = (int)pc->preset_hdr_mode - 1;
      if (pc->explicit_fmt)
         fmt = pc->last_fmt;
   }

   if (fmt == SLANG_FORMAT_UNKNOWN)
   {
      if (src == SRC_FP16)
      {
         fmt    = SLANG_FORMAT_R16G16B16A16_SFLOAT;
         linear = true;
      }
      else if (src == SRC_HDR10)
         fmt = SLANG_FORMAT_A2B10G10R10_UNORM_PACK32;
   }

   if (sh_mode == 0)
   {
      fmt    = SLANG_FORMAT_UNKNOWN;
      linear = false;
   }
   else if (sh_mode == 1)
   {
      fmt    = SLANG_FORMAT_A2B10G10R10_UNORM_PACK32;
      linear = false;
   }
   else if (sh_mode == 2)
   {
      fmt    = SLANG_FORMAT_R16G16B16A16_SFLOAT;
      linear = true;
   }

   /* HDR10 output */
   if (fmt == SLANG_FORMAT_A2B10G10R10_UNORM_PACK32)
   {
      r.h10_inv   = 0.0f;
      r.h10_hdr10 = 0.0f;
      r.h10_hm    = 0;
      r.views_h10 = D3D11_VIEWS_CONTENT_PQ;
   }
   else if (fmt == SLANG_FORMAT_R16G16B16A16_SFLOAT)
   {
      r.h10_inv   = 0.0f;
      r.h10_hdr10 = 0.0f;
      r.h10_hm    = linear ? 4 : 0;
      r.views_h10 = linear ? D3D11_VIEWS_CONTENT_LINEAR : D3D11_VIEWS_CONTENT_PQ;
   }
   else
   {
      r.h10_inv   = 1.0f;
      r.h10_hdr10 = 1.0f;
      r.h10_hm    = 0;
      r.views_h10 = D3D11_VIEWS_CONTENT_SDR;
   }

   /* scRGB output */
   if (fmt == SLANG_FORMAT_R16G16B16A16_SFLOAT)
   {
      r.sc_hm    = 0;
      r.views_sc = D3D11_VIEWS_CONTENT_LINEAR;
   }
   else if (fmt == SLANG_FORMAT_A2B10G10R10_UNORM_PACK32)
   {
      r.sc_hm    = 3;
      r.views_sc = D3D11_VIEWS_CONTENT_PQ;
   }
   else
   {
      r.sc_hm    = 2;
      r.views_sc = D3D11_VIEWS_CONTENT_SDR;
   }

   return r;
}

static void setup_d3d11(d3d11_video_t *v, struct video_shader *preset,
      enum src_kind src, const struct preset_case *pc, unsigned out_mode)
{
   memset(v, 0, sizeof(*v));
   memset(preset, 0, sizeof(*preset));
   v->flags            = D3D11_ST_FLAG_HDR_ENABLE;
   v->hdr_mode_latched = out_mode;
   v->chain_bit_depth  = (out_mode == 2)
      ? DXGI_SWAPCHAIN_BIT_DEPTH_16 : DXGI_SWAPCHAIN_BIT_DEPTH_10;
   v->hdr.menu_nits    = 200.0f;

   if (src == SRC_HDR10 || src == SRC_MOVIE_OVER_HDR10)
      v->flags |= D3D11_ST_FLAG_SOURCE_HDR10;
   if (src == SRC_FP16 || src == SRC_MOVIE_OVER_FP16)
      v->flags |= D3D11_ST_FLAG_SOURCE_FP16;
   if (src == SRC_MOVIE_OVER_HDR10 || src == SRC_MOVIE_OVER_FP16)
      v->movie_texture = (uintptr_t)1;

   if (pc->has_preset)
   {
      preset->passes = 1;
      preset->hdr_mode = pc->preset_hdr_mode;
      v->chain.shader_preset = preset;
      v->chain.pass[0].semantics.format          = pc->last_fmt;
      v->chain.pass[0].semantics.explicit_format = pc->explicit_fmt;
   }
}

static void setup_d3d12(d3d12_video_t *v, struct video_shader *preset,
      enum src_kind src, const struct preset_case *pc, unsigned out_mode)
{
   memset(v, 0, sizeof(*v));
   memset(preset, 0, sizeof(*preset));
   v->flags            = D3D12_ST_FLAG_HDR_ENABLE;
   v->hdr_mode_latched = out_mode;
   v->chain.bit_depth  = (out_mode == 2)
      ? DXGI_SWAPCHAIN_BIT_DEPTH_16 : DXGI_SWAPCHAIN_BIT_DEPTH_10;
   v->chain.formats[DXGI_SWAPCHAIN_BIT_DEPTH_8]  = DXGI_FORMAT_R8G8B8A8_UNORM;
   v->chain.formats[DXGI_SWAPCHAIN_BIT_DEPTH_10] = DXGI_FORMAT_R10G10B10A2_UNORM;
   v->chain.formats[DXGI_SWAPCHAIN_BIT_DEPTH_16] = DXGI_FORMAT_R16G16B16A16_FLOAT;
   v->hdr.menu_nits    = 200.0f;

   if (src == SRC_HDR10 || src == SRC_MOVIE_OVER_HDR10)
      v->flags |= D3D12_ST_FLAG_SOURCE_HDR10;
   if (src == SRC_FP16 || src == SRC_MOVIE_OVER_FP16)
      v->flags |= D3D12_ST_FLAG_SOURCE_FP16;
   if (src == SRC_MOVIE_OVER_HDR10 || src == SRC_MOVIE_OVER_FP16)
      v->movie_texture = (uintptr_t)1;

   if (pc->has_preset)
   {
      preset->passes = 1;
      preset->hdr_mode = pc->preset_hdr_mode;
      v->filter.shader_preset = preset;
      v->filter.pass[0].semantics.format          = pc->last_fmt;
      v->filter.pass[0].semantics.explicit_format = pc->explicit_fmt;
      v->views.hdr_target_format = glslang_format_to_dxgi(pc->last_fmt);
   }
   else
      v->views.hdr_target_format = v->chain.formats[v->chain.bit_depth];
}

static void run_matrix(void)
{
   static const char *src_names[] = {
      "SDR", "HDR10", "FP16", "Movie+HDR10", "Movie+FP16"
   };
   static const struct preset_case presets[] = {
      { "no_preset",         false, false, 0, SLANG_FORMAT_UNKNOWN,                false },
      { "disabled_preset",   true,  false, 2, SLANG_FORMAT_A2B10G10R10_UNORM_PACK32, true },
      { "passthrough_8bit",  true,  true,  0, SLANG_FORMAT_R8G8B8A8_UNORM,         false },
      { "fbo_fp16_nonexpl",  true,  true,  0, SLANG_FORMAT_R16G16B16A16_SFLOAT,    false },
      { "explicit_rgba8",    true,  true,  0, SLANG_FORMAT_R8G8B8A8_UNORM,         true  },
      { "explicit_pq10",     true,  true,  0, SLANG_FORMAT_A2B10G10R10_UNORM_PACK32, true },
      { "legacy_fp16",       true,  true,  0, SLANG_FORMAT_R16G16B16A16_SFLOAT,    true  },
      { "hdr_mode_0_sdr",    true,  true,  1, SLANG_FORMAT_A2B10G10R10_UNORM_PACK32, true },
      { "hdr_mode_1_hdr10",  true,  true,  2, SLANG_FORMAT_R8G8B8A8_UNORM,         false },
      { "hdr_mode_2_scrgb",  true,  true,  3, SLANG_FORMAT_R16G16B16A16_SFLOAT,    false }
   };
   struct video_shader *preset = (struct video_shader*)calloc(1, sizeof(*preset));
   unsigned s, p, out_mode;

   if (!preset)
   {
      fprintf(stderr, "OOM\n");
      g_failures++;
      return;
   }

   for (s = 0; s < 5; s++)
   {
      for (p = 0; p < sizeof(presets) / sizeof(presets[0]); p++)
      {
         const struct preset_case *pc = &presets[p];
         struct expected_result exp   = expected_for((enum src_kind)s, pc);

         for (out_mode = 1; out_mode <= 2; out_mode++)
         {
            d3d11_video_t d11;
            d3d12_video_t d12;
            video_frame_info_t info;
            char label[128];
            int sh_mode;
            DXGI_FORMAT bb11, bb12;
            float exp_inv  = (out_mode == 2) ? 0.0f : exp.h10_inv;
            float exp_h10  = (out_mode == 2) ? 0.0f : exp.h10_hdr10;
            unsigned exp_m = (out_mode == 2) ? exp.sc_hm : exp.h10_hm;
            unsigned exp_v = (out_mode == 2) ? exp.views_sc : exp.views_h10;

            sprintf(label, "%s/%s", src_names[s], pc->name);

            info.shader_active = pc->shader_active;
            info.hdr_mode      = out_mode;
            sh_mode            = (pc->has_preset && pc->shader_active
                  && pc->preset_hdr_mode) ? (int)pc->preset_hdr_mode - 1 : -1;

            /* ---- D3D11 ---- */
            setup_d3d11(&d11, preset, (enum src_kind)s, pc, out_mode);
            bb11 = pc->has_preset
               ? glslang_format_to_dxgi(pc->last_fmt)
               : ((out_mode == 2)
                  ? DXGI_FORMAT_R16G16B16A16_FLOAT
                  : DXGI_FORMAT_R10G10B10A2_UNORM);

            if (!pc->has_preset)
            {
               run_d3d11_init_ubo(&d11);
               check_ubo("d3d11", "init", label, out_mode,
                     &d11.hdr.ubo_values, exp_inv, exp_h10, exp_m);

               setup_d3d11(&d11, preset, (enum src_kind)s, pc, out_mode);
               run_d3d11_clear_shader(&d11);
               check_ubo("d3d11", "set_shader(NULL)", label, out_mode,
                     &d11.hdr.ubo_values, exp_inv, exp_h10, exp_m);
            }
            else if (pc->shader_active)
            {
               bool exp_resize = (out_mode == 2)
                  || (exp_inv == 0.0f && exp_h10 == 0.0f)
                  || (pc->last_fmt == SLANG_FORMAT_R8G8B8A8_UNORM);
               bool exp_scan   = !((pc->last_fmt == SLANG_FORMAT_R8G8B8A8_UNORM)
                     && ((out_mode == 2 && exp_m == 2)
                        || (out_mode != 2 && !(exp_inv == 0.0f && exp_h10 == 0.0f))));

               stub_settings.bools.video_hdr_scanlines = true;
               d11.hdr.ubo_values.scanlines            = 1.0f;
               run_d3d11_sync_shader(&d11);
               check_ubo("d3d11", "set_shader(sync)", label, out_mode,
                     &d11.hdr.ubo_values, exp_inv, exp_h10, exp_m);
               check_uint("d3d11", "set_shader(sync) RESIZE_CHAIN",
                     (d11.flags & D3D11_ST_FLAG_RESIZE_CHAIN) ? 1u : 0u,
                     exp_resize ? 1u : 0u);
               check_uint("d3d11", "set_shader(sync) scanlines",
                     stub_settings.bools.video_hdr_scanlines ? 1u : 0u,
                     exp_scan ? 1u : 0u);
               check_uint("d3d11", "set_shader(sync) ubo.scanlines",
                     d11.hdr.ubo_values.scanlines > 0.0f ? 1u : 0u,
                     exp_scan ? 1u : 0u);

               setup_d3d11(&d11, preset, (enum src_kind)s, pc, out_mode);
               stub_settings.bools.video_hdr_scanlines = true;
               d11.hdr.ubo_values.scanlines            = 1.0f;
               run_d3d11_deferred_shader(&d11);
               check_ubo("d3d11", "shader_load_step", label, out_mode,
                     &d11.hdr.ubo_values, exp_inv, exp_h10, exp_m);
               check_uint("d3d11", "shader_load_step RESIZE_CHAIN",
                     (d11.flags & D3D11_ST_FLAG_RESIZE_CHAIN) ? 1u : 0u,
                     exp_resize ? 1u : 0u);
               check_uint("d3d11", "shader_load_step scanlines",
                     stub_settings.bools.video_hdr_scanlines ? 1u : 0u,
                     exp_scan ? 1u : 0u);
               check_uint("d3d11", "shader_load_step ubo.scanlines",
                     d11.hdr.ubo_values.scanlines > 0.0f ? 1u : 0u,
                     exp_scan ? 1u : 0u);
            }

            /* Direct-to-swapchain frame draw (start from poisoned UBO) */
            setup_d3d11(&d11, preset, (enum src_kind)s, pc, out_mode);
            d11.hdr.ubo_values.inverse_tonemap = 1.0f;
            d11.hdr.ubo_values.hdr10           = 1.0f;
            d11.hdr.ubo_values.hdr_mode        = 99;
            run_d3d11_frame_direct(&d11, &info, sh_mode, bb11);
            check_ubo("d3d11", "frame_direct", label, out_mode,
                  &d11.hdr.ubo_values, exp_inv, exp_h10, exp_m);

            /* Back-buffer HDR copy pass */
            setup_d3d11(&d11, preset, (enum src_kind)s, pc, out_mode);
            d11.hdr.ubo_values.inverse_tonemap = 1.0f;
            d11.hdr.ubo_values.hdr10           = 1.0f;
            d11.hdr.ubo_values.hdr_mode        = 99;
            run_d3d11_frame_bb(&d11, &info, sh_mode, bb11);
            check_ubo("d3d11", "frame_back_buffer", label, out_mode,
                  &d11.hdr.ubo_values, exp_inv, exp_h10, exp_m);

            /* UI composite pass MUST ALWAYS encode SDR regardless of source,
             * following the bound swapchain's HDR mode even if video_info->hdr_mode
             * differs (deferred swapchain resize). */
            setup_d3d11(&d11, preset, (enum src_kind)s, pc, out_mode);
            info.hdr_mode = (out_mode == 2) ? 1 : 2;
            run_d3d11_frame_ui(&d11, &info);
            info.hdr_mode = out_mode;
            check_ubo("d3d11", "frame_ui", label, out_mode,
                  &d11.hdr.ubo_values,
                  (out_mode == 2) ? 0.0f : 1.0f,
                  (out_mode == 2) ? 0.0f : 1.0f,
                  (out_mode == 2) ? 2u : 0u);

            /* Views content classification */
            setup_d3d11(&d11, preset, (enum src_kind)s, pc, out_mode);
#if D3D11_VIEWS_CONTENT_USES_ACTIVE
            check_uint("d3d11", label,
                  d3d11_views_content(&d11, info.shader_active), exp_v);
#else
            check_uint("d3d11", label,
                  d3d11_views_content(&d11, sh_mode, bb11), exp_v);
#endif

            /* ---- D3D12 ---- */
            setup_d3d12(&d12, preset, (enum src_kind)s, pc, out_mode);
            {
               unsigned ui;
               bool baseline;
               info.views.num_views = 0;
               baseline = run_d3d12_back_buffer(&d12, &info);
               for (ui = 0; ui < 4; ui++)
               {
                  unsigned saved_flags = d12.flags;
                  if (ui & 1)
                     d12.flags |= D3D12_ST_FLAG_MENU_ENABLE;
                  if (ui & 2)
                     d12.flags |= D3D12_ST_FLAG_OVERLAYS_ENABLE;
                  check_uint("d3d12", "UI preserves content route",
                        run_d3d12_back_buffer(&d12, &info), baseline);
                  info.views.num_views = 1;
                  check_uint("d3d12", "HDR views keep content target",
                        run_d3d12_back_buffer(&d12, &info), 1);
                  info.views.num_views = 0;
                  d12.flags = saved_flags;
               }
               if (!pc->has_preset && s != SRC_FP16)
                  check_uint("d3d12", "stock content draws directly",
                        baseline, 0);
            }
            bb12 = pc->has_preset
               ? glslang_format_to_dxgi(pc->last_fmt)
               : d12.chain.formats[d12.chain.bit_depth];

            if (!pc->has_preset)
            {
               run_d3d12_init_ubo(&d12);
               check_ubo("d3d12", "init", label, out_mode,
                     &d12.hdr.ubo_values, exp_inv, exp_h10, exp_m);

               setup_d3d12(&d12, preset, (enum src_kind)s, pc, out_mode);
               run_d3d12_clear_shader(&d12);
               check_ubo("d3d12", "set_shader(NULL)", label, out_mode,
                     &d12.hdr.ubo_values, exp_inv, exp_h10, exp_m);
            }
            else if (pc->shader_active)
            {
               bool exp_resize = (out_mode == 2)
                  || (exp_inv == 0.0f && exp_h10 == 0.0f)
                  || (pc->last_fmt == SLANG_FORMAT_R8G8B8A8_UNORM);
               bool exp_scan   = !((pc->last_fmt == SLANG_FORMAT_R8G8B8A8_UNORM)
                     && ((out_mode == 2 && exp_m == 2)
                        || (out_mode != 2 && !(exp_inv == 0.0f && exp_h10 == 0.0f))));

               stub_settings.bools.video_hdr_scanlines = true;
               d12.hdr.ubo_values.scanlines            = 1.0f;
               run_d3d12_sync_shader(&d12);
               check_ubo("d3d12", "set_shader(sync)", label, out_mode,
                     &d12.hdr.ubo_values, exp_inv, exp_h10, exp_m);
               check_uint("d3d12", "set_shader(sync) RESIZE_CHAIN",
                     (d12.flags & D3D12_ST_FLAG_RESIZE_CHAIN) ? 1u : 0u,
                     exp_resize ? 1u : 0u);
               check_uint("d3d12", "set_shader(sync) scanlines",
                     stub_settings.bools.video_hdr_scanlines ? 1u : 0u,
                     exp_scan ? 1u : 0u);
               check_uint("d3d12", "set_shader(sync) ubo.scanlines",
                     d12.hdr.ubo_values.scanlines > 0.0f ? 1u : 0u,
                     exp_scan ? 1u : 0u);

               setup_d3d12(&d12, preset, (enum src_kind)s, pc, out_mode);
               stub_settings.bools.video_hdr_scanlines = true;
               d12.hdr.ubo_values.scanlines            = 1.0f;
               run_d3d12_deferred_shader(&d12);
               check_ubo("d3d12", "shader_load_step", label, out_mode,
                     &d12.hdr.ubo_values, exp_inv, exp_h10, exp_m);
               check_uint("d3d12", "shader_load_step RESIZE_CHAIN",
                     (d12.flags & D3D12_ST_FLAG_RESIZE_CHAIN) ? 1u : 0u,
                     exp_resize ? 1u : 0u);
               check_uint("d3d12", "shader_load_step scanlines",
                     stub_settings.bools.video_hdr_scanlines ? 1u : 0u,
                     exp_scan ? 1u : 0u);
               check_uint("d3d12", "shader_load_step ubo.scanlines",
                     d12.hdr.ubo_values.scanlines > 0.0f ? 1u : 0u,
                     exp_scan ? 1u : 0u);
            }

            setup_d3d12(&d12, preset, (enum src_kind)s, pc, out_mode);
            d12.hdr.ubo_values.inverse_tonemap = 1.0f;
            d12.hdr.ubo_values.hdr10           = 1.0f;
            d12.hdr.ubo_values.hdr_mode        = 99;
            run_d3d12_frame_direct(&d12, &info, sh_mode, bb12);
            check_ubo("d3d12", "frame_direct", label, out_mode,
                  &d12.hdr.ubo_values, exp_inv, exp_h10, exp_m);

            setup_d3d12(&d12, preset, (enum src_kind)s, pc, out_mode);
            d12.hdr.ubo_values.inverse_tonemap = 1.0f;
            d12.hdr.ubo_values.hdr10           = 1.0f;
            d12.hdr.ubo_values.hdr_mode        = 99;
            run_d3d12_frame_bb(&d12, &info, sh_mode, bb12);
            check_ubo("d3d12", "frame_back_buffer", label, out_mode,
                  &d12.hdr.ubo_values, exp_inv, exp_h10, exp_m);

            setup_d3d12(&d12, preset, (enum src_kind)s, pc, out_mode);
            info.hdr_mode = (out_mode == 2) ? 1 : 2;
            run_d3d12_frame_ui(&d12, &info);
            info.hdr_mode = out_mode;
            check_ubo("d3d12", "frame_ui", label, out_mode,
                  &d12.hdr.ubo_values,
                  (out_mode == 2) ? 0.0f : 1.0f,
                  (out_mode == 2) ? 0.0f : 1.0f,
                  (out_mode == 2) ? 2u : 0u);

            setup_d3d12(&d12, preset, (enum src_kind)s, pc, out_mode);
#if D3D12_VIEWS_CONTENT_USES_ACTIVE
            check_uint("d3d12", label,
                  d3d12_views_content(&d12, info.shader_active), exp_v);
#else
            check_uint("d3d12", label,
                  d3d12_views_content(&d12, sh_mode), exp_v);
#endif
         }
      }
   }

   /* Back-buffer format checks on D3D11 */
   {
      d3d11_video_t d11;

      memset(&d11, 0, sizeof(d11));
      check_uint("d3d11", "back_buffer_format SDR no_preset",
            d3d11_back_buffer_format(&d11, false), DXGI_FORMAT_R8G8B8A8_UNORM);

      d11.flags = D3D11_ST_FLAG_SOURCE_HDR10;
      check_uint("d3d11", "back_buffer_format HDR10 no_preset (FP16 preserves 10b PQ + UI alpha)",
            d3d11_back_buffer_format(&d11, false), DXGI_FORMAT_R16G16B16A16_FLOAT);

      d11.flags = D3D11_ST_FLAG_SOURCE_FP16;
      check_uint("d3d11", "back_buffer_format FP16 no_preset",
            d3d11_back_buffer_format(&d11, false), DXGI_FORMAT_R16G16B16A16_FLOAT);

      d11.flags = D3D11_ST_FLAG_SOURCE_HDR10 | D3D11_ST_FLAG_UI_WIDE;
      check_uint("d3d11", "back_buffer_format HDR10 UI_WIDE",
            d3d11_back_buffer_format(&d11, false), DXGI_FORMAT_R16G16B16A16_FLOAT);

      memset(preset, 0, sizeof(*preset));
      preset->passes = 1;
      d11.flags = D3D11_ST_FLAG_SOURCE_HDR10;
      d11.chain.shader_preset = preset;
      d11.chain.pass[0].semantics.format = SLANG_FORMAT_R8G8B8A8_UNORM;
      check_uint("d3d11", "back_buffer_format preset_8bit active",
            d3d11_back_buffer_format(&d11, true), DXGI_FORMAT_R8G8B8A8_UNORM);
      check_uint("d3d11", "back_buffer_format preset_8bit disabled on HDR10",
            d3d11_back_buffer_format(&d11, false), DXGI_FORMAT_R16G16B16A16_FLOAT);
   }

   /* Back-buffer format checks on D3D12 */
   {
      d3d12_video_t d12;

      memset(&d12, 0, sizeof(d12));
      d12.chain.formats[DXGI_SWAPCHAIN_BIT_DEPTH_8]  = DXGI_FORMAT_R8G8B8A8_UNORM;
      d12.chain.formats[DXGI_SWAPCHAIN_BIT_DEPTH_10] = DXGI_FORMAT_R10G10B10A2_UNORM;
      d12.chain.formats[DXGI_SWAPCHAIN_BIT_DEPTH_16] = DXGI_FORMAT_R16G16B16A16_FLOAT;
      d12.chain.bit_depth = DXGI_SWAPCHAIN_BIT_DEPTH_10;

      check_uint("d3d12", "back_buffer_format SDR no_preset on HDR10",
            d3d12_back_buffer_format(&d12, false), DXGI_FORMAT_R10G10B10A2_UNORM);

      d12.flags = D3D12_ST_FLAG_SOURCE_FP16;
      check_uint("d3d12", "back_buffer_format FP16 no_preset on HDR10",
            d3d12_back_buffer_format(&d12, false), DXGI_FORMAT_R16G16B16A16_FLOAT);

      memset(preset, 0, sizeof(*preset));
      preset->passes = 1;
      d12.filter.shader_preset = preset;
      d12.filter.pass[0].semantics.format = SLANG_FORMAT_R8G8B8A8_UNORM;
      check_uint("d3d12", "back_buffer_format preset_8bit active",
            d3d12_back_buffer_format(&d12, true), DXGI_FORMAT_R8G8B8A8_UNORM);
      check_uint("d3d12", "back_buffer_format preset_8bit disabled on FP16",
            d3d12_back_buffer_format(&d12, false), DXGI_FORMAT_R16G16B16A16_FLOAT);

      d12.flags = D3D12_ST_FLAG_SOURCE_HDR10;
      check_uint("d3d12", "back_buffer_format preset_8bit disabled on HDR10",
            d3d12_back_buffer_format(&d12, false), DXGI_FORMAT_R10G10B10A2_UNORM);
   }

   /* Init ordering checks: flags set before back_buffer / HDR UBO init */
   check_uint("d3d11", "SOURCE_HDR10 set before d3d11_init_swapchain",
         D3D11_INIT_HDR10_BEFORE_SWAPCHAIN, 1);
   check_uint("d3d11", "SOURCE_FP16 set before d3d11_init_swapchain",
         D3D11_INIT_FP16_BEFORE_SWAPCHAIN, 1);
   check_uint("d3d12", "SOURCE_HDR10 set before HDR UBO init",
         D3D12_INIT_HDR10_BEFORE_UBO, 1);
   check_uint("d3d12", "SOURCE_FP16 set before HDR UBO init",
         D3D12_INIT_FP16_BEFORE_UBO, 1);

   free(preset);
}

static void run_borrow_matrix(void)
{
   struct video_shader *preset = (struct video_shader*)calloc(1, sizeof(*preset));
   unsigned lane;
   if (!preset)
   {
      g_failures++;
      return;
   }
   for (lane = 0; lane < 26; lane++)
   {
      d3d11_video_t d11;
      d3d12_video_t d12;
      video_frame_info_t info;
      d3d11_texture_t other;
      d3d11_texture_t *t11;
      d3d12_texture_t *t12;
      bool use_back_buffer = true;
      bool expected = lane == 0 || lane == 20 || lane == 21;
      memset(&d11, 0, sizeof(d11));
      memset(&d12, 0, sizeof(d12));
      memset(&info, 0, sizeof(info));
      memset(&other, 0, sizeof(other));
      preset->passes = 1;
      d11.flags = D3D11_ST_FLAG_HDR_ENABLE;
      d12.flags = D3D12_ST_FLAG_HDR_ENABLE;
      d11.chain.shader_preset = d12.filter.shader_preset = preset;
      t11 = &d11.chain.pass[0].rt;
      t12 = &d12.filter.pass[0].rt;
      t11->handle = t12->handle = 1;
      t11->view = t12->gpu_descriptor[0].ptr = 1;
      t11->desc.Width = t12->desc.Width = 640;
      t11->desc.Height = t12->desc.Height = 480;
      d11.frame.viewport.Width = d12.frame.viewport.Width = 640;
      d11.frame.viewport.Height = d12.frame.viewport.Height = 480;
      info.shader_active = true;
      info.shader_subframes = 1;
      info.dims = (640u << 16) | 480;
      switch (lane)
      {
         case 1: d11.flags = d12.flags = 0; break;
         case 2: info.shader_active = false; break;
         case 3: d11.chain.shader_preset = d12.filter.shader_preset = NULL; break;
         case 4: preset->passes = 0; break;
         case 5: info.views.num_views = 1; break;
         case 6: info.shader_subframes = 2; break;
         case 7: d11.hdr.ubo_values.scanlines = d12.hdr.ubo_values.scanlines = 1; break;
         case 8: t11 = t12 = NULL; break;
         case 9: t11 = t12 = &other; break;
         case 10: t11->handle = t12->handle = 0; break;
         case 11: t11->view = t12->gpu_descriptor[0].ptr = 0; break;
         case 12: t11->desc.Width = t12->desc.Width = 639; break;
         case 13: t11->desc.Height = t12->desc.Height = 479; break;
         case 14: d11.chain.pass[0].rotation = d12.filter.pass[0].rotation = 1; break;
         case 15: d11.frame.viewport.TopLeftX = d12.frame.viewport.TopLeftX = 1; break;
         case 16: d11.frame.viewport.TopLeftY = d12.frame.viewport.TopLeftY = 1; break;
         case 17: d11.frame.viewport.Width = d12.frame.viewport.Width = 639; break;
         case 18: d11.frame.viewport.Height = d12.frame.viewport.Height = 479; break;
         case 19: use_back_buffer = false; break;
         case 20: info.shader_subframes = 0; break;
         case 21:
            t11->desc.Height = t12->desc.Height = 384;
            d11.frame.viewport.Height = d12.frame.viewport.Height = 384;
            d11.frame.viewport.TopLeftY = d12.frame.viewport.TopLeftY = 48;
            break;
         case 22: d11.frame.viewport.TopLeftX = d12.frame.viewport.TopLeftX = -1; break;
         case 23: d11.frame.viewport.TopLeftY = d12.frame.viewport.TopLeftY = -1; break;
         case 24:
            t11->desc.Width = t12->desc.Width = 639;
            d11.frame.viewport.Width = d12.frame.viewport.Width = 639;
            d11.frame.viewport.TopLeftX = d12.frame.viewport.TopLeftX = 0.5f;
            break;
         /* d3d11 draws a backdrop, d3d12 has none */
         case 25: info.backdrop_texture = 1; break;
      }
      check_uint("d3d11", "borrow final shader output",
            run_d3d11_borrow(&d11, t11, &info, use_back_buffer), expected);
      check_uint("d3d12", "borrow final shader output",
            run_d3d12_borrow(&d12, t12, &info, use_back_buffer),
            expected || lane == 25);
   }
   free(preset);
}

static void run_target_allocations(void)
{
   d3d12_video_t video;
   memset(&video, 0, sizeof(video));
   video.flags = D3D12_ST_FLAG_HDR_ENABLE;
   video.desc.rtv_heap.cpu.ptr = 100;
   video.desc.rtv_heap.stride = 8;
   target_creates = target_retires = 0;
   run_d3d12_target(&video, false, 640, 480, DXGI_FORMAT_R8G8B8A8_UNORM);
   check_uint("d3d12", "direct content allocates no target", target_creates, 0);
   run_d3d12_target(&video, true, 640, 480, DXGI_FORMAT_R8G8B8A8_UNORM);
   check_uint("d3d12", "fallback allocates its target", target_creates, 1);
   check_uint("d3d12", "fallback target format", video.chain.back_buffer.desc.Format,
         DXGI_FORMAT_R8G8B8A8_UNORM);
   check_uint("d3d12", "content RTV keeps reserved slot",
         (unsigned)video.chain.back_buffer.rt_view.ptr, 124);
   run_d3d12_target(&video, true, 640, 480, DXGI_FORMAT_R8G8B8A8_UNORM);
   check_uint("d3d12", "matching fallback reuses target", target_creates, 1);
   run_d3d12_target(&video, false, 1280, 720, DXGI_FORMAT_R16G16B16A16_FLOAT);
   check_uint("d3d12", "borrowed resize does not allocate", target_creates, 1);
   check_uint("d3d12", "borrow keeps fallback for reuse", target_retires, 0);
   run_d3d12_target(&video, true, 1280, 720, DXGI_FORMAT_R16G16B16A16_FLOAT);
   check_uint("d3d12", "fallback resize allocates once", target_creates, 2);
   check_uint("d3d12", "fallback resize retires old target", target_retires, 1);
   run_d3d12_target(&video, true, 1280, 720, DXGI_FORMAT_R8G8B8A8_UNORM);
   check_uint("d3d12", "fallback format change allocates once", target_creates, 3);
   video.flags = 0;
   run_d3d12_target(&video, true, 320, 240, DXGI_FORMAT_R8G8B8A8_UNORM);
   check_uint("d3d12", "SDR allocates no HDR target", target_creates, 3);
   check_uint("d3d12", "swapchain does not allocate content target",
         D3D12_CONTENT_TARGET_INIT_EAGER, 0);
   check_uint("d3d12", "content allocation follows borrow decision",
         D3D12_CONTENT_TARGET_AFTER_BORROW, 1);
   check_uint("d3d12", "content target exists before presentation draw",
         D3D12_CONTENT_TARGET_BEFORE_DRAW, 1);
}

static void run_hdr_uploads(void)
{
   struct mock_methods methods = {map_hdr, unmap_hdr};
   mock_context_t ctx = {&methods, 0, 0, false};
   hdr_ubo_t gpu;
   d3d11_video_t v;
   memset(&v, 0, sizeof(v));
   v.context = &ctx;
   d3d11_hdr_ubo_update(&v);
   v.hdr.ubo = &gpu;
   v.hdr.ubo_values.mvp[0] = 2.0f;
   d3d11_hdr_ubo_update(&v);
   d3d11_hdr_ubo_update(&v);
   check_uint("d3d11", "stable HDR buffer", ctx.maps, 1);
   v.hdr.ubo_values.hdr_mode = 2;
   ctx.fail = true;
   d3d11_hdr_ubo_update(&v);
   ctx.fail = false;
   d3d11_hdr_ubo_update(&v);
   check_uint("d3d11", "retry HDR upload", gpu.hdr_mode, 2);
   v.hdr.ubo_values.hdr_mode = 0;
   d3d11_hdr_ubo_update(&v);
   check_uint("d3d11", "restored game encoding", gpu.hdr_mode, 0);
   check_uint("d3d11", "successful HDR uploads", ctx.unmaps, 3);
}

int main(void)
{
   run_hdr_uploads();
   (void)&d3d11_hdr_output_mode;
   (void)&d3d12_hdr_output_mode;
   (void)&d3d12_views_format;
   run_matrix();
   run_borrow_matrix();
   run_target_allocations();
   if (g_failures)
   {
      fprintf(stderr, "FAILED: %u D3D HDR mode check(s) failed\n", g_failures);
      return 1;
   }
   puts("PASS D3D11 and D3D12 HDR content-encoding selection (all paths)");
   return 0;
}
