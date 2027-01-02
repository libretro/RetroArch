/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2014-2017 - Ali Bouhlel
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

#include <stdint.h>
#include <string.h>
#include <malloc.h>
#include <math.h>

#include <wiiu/os.h>
#include <wiiu/gx2.h>

#include <encodings/utf.h>
#include <formats/image.h>
#include "../common/video_mvp.h"
#include <streams/image_texture_file.h>
#include <file/file_path.h>
#include <string/stdstring.h>

#include <compat/strl.h>

#include "../../driver.h"
#include "../../configuration.h"
#include "../../verbosity.h"
#include "../../retroarch.h"

#ifdef HAVE_REWIND
#include "../../state_manager.h"
#endif

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#endif
#ifdef HAVE_GFX_WIDGETS
#include "../gfx_widgets.h"
#endif

#include "../video_defines.h"
#include "../video_shader_parse.h"
#include "../drivers_shader/slang_process.h"
#include "gx2_shaders/frame.h"
#include "gx2_shaders/tex.h"
#include "gx2_shaders/sprite.h"
#include "gx2_shaders/effects/menu_shaders.h"
#include "../../os/wiiu/system/memory.h"
#include "../../os/wiiu/wiiu_dbg.h"

#include "../common/menu_bloom.h"
#include "../video_frame_held.h"
#include "../font_driver.h"

#undef _X
#undef _B

#define _X 0x00
#define _Y 0x01
#define _Z 0x02
#define _W 0x03
#define _R 0x00
#define _G 0x01
#define _B 0x02
#define _A 0x03
#define _0 0x04
#define _1 0x05
#define GX2_COMP_SEL(c0, c1, c2, c3) (((c0) << 24) | ((c1) << 16) | ((c2) << 8) | (c3))

#define COLOR_ARGB(r, g, b, a) (((u32)(a) << 24) | ((u32)(r) << 16) | ((u32)(g) << 8) | ((u32)(b) << 0))
#define COLOR_RGBA(r, g, b, a) (((u32)(r) << 24) | ((u32)(g) << 16) | ((u32)(b) << 8) | ((u32)(a) << 0))

typedef struct
{
   int width;
   int height;
   GX2TVRenderMode mode;
} wiiu_render_mode_t;

struct gx2_overlay_data
{
   GX2Texture tex;
   sprite_vertex_t v;
   float alpha_mod;
};

typedef struct
{
   struct
   {
      GX2Texture texture;
      int width;
      int height;
      bool enable;
      sprite_vertex_t* v;
   } menu;
   /* Sampled by a quad drawn with no texture: solid colour */
   GX2Texture *white_texture;

#ifdef HAVE_OVERLAY
   struct gx2_overlay_data *overlay;
   unsigned overlays;
   bool overlay_enable;
   bool overlay_full_screen;
   bool overlay_secondary;
   /* overlay[].tex are the overlay pack's (load_textures) */
   bool overlay_borrowed;
#endif

   GX2Sampler sampler_nearest[RARCH_WRAP_MAX];
   GX2Sampler sampler_linear[RARCH_WRAP_MAX];
   GX2Texture texture;
   frame_vertex_t *v;
   GX2_vec2 *ubo_vp;
   GX2_vec2 *ubo_tex;
   GX2_mat4x4 *ubo_mvp;
   void *input_ring_buffer;
   void *output_ring_buffer;
   u32 input_ring_buffer_size;
   u32 output_ring_buffer_size;

   int width;
   int height;

   unsigned ribbon_offset;
   unsigned ribbon_vertices;
   /* Whether the ribbon being drawn has its dust */
   bool ribbon_dust;
   /* The mesh whose positions were last flushed for the GPU */
   uint32_t positions_mesh_id;
   menu_shader_uniform_t* menu_shader_ubo;

   struct
   {
      sprite_vertex_t* v;
      int size;
      int current;
   } vertex_cache;

   struct
   {
      tex_shader_vertex_t* v;
      int size;
      int current;
   } vertex_cache_tex;

   void *drc_scan_buffer;
   void *tv_scan_buffer;
   void *cmd_buffer;
   GX2ColorBuffer color_buffer;
   struct
   {
      tex_shader_vertex_t *v;
      GX2_mat4x4 *mvp;
      GX2PixelShader ps;
      GX2ColorBuffer cb[2];
      GX2Texture tex[2];
      menu_bloom_pass_t plan[MENU_BLOOM_PASSES];
      unsigned dims;
      unsigned passes;
      bool failed;
   } bloom;
   /* The menu's backdrop blur, drawn with the glow's shader: the rect
    * halved straight from the colour buffer, through screen, into
    * tex[MENU_BLUR_COPY] and blurred between tex[0] and tex[1]. Made
    * once, at the first rect's size, so nothing the GPU may still read
    * is ever freed before the driver is. */
   struct
   {
      GX2ColorBuffer cb[3];
      GX2Texture tex[3];
      GX2Texture screen;
      unsigned dims;
      bool failed;
   } blur;
   GX2ContextState *ctx_state;
   struct video_shader *shader_preset;
   struct
   {
      GFDFile *gfd;
      float *vs_ubos[2];
      float *ps_ubos[2];
      GX2Texture texture;
      GX2ColorBuffer color_buffer;
      bool mem1;
   } pass[GFX_MAX_SHADERS];
   GX2Texture luts[GFX_MAX_TEXTURES];

   struct
   {
      /* The GamePad's own colour buffer, while it shows the screens
       * after the first */
      GX2ColorBuffer drc;
      /* Four vertices per placement, the TV's then the GamePad's */
      frame_vertex_t *v;
      unsigned count[2];
      /* Each quad's place on its display */
      video_views_rect_t dst[2][VIDEO_VIEWS_MAX_SHOWN];
      /* The quads drawn black, a bit each: blank insets */
      unsigned blank[2];
      /* The part of the last frame the texture holds */
      unsigned frame_dims;
      bool drc_mem1;
      bool split;
      bool active;
      bool direct_seen;
      /* The quads' memory could not be had */
      bool failed;
   } views;

   wiiu_render_mode_t render_mode;
   video_viewport_t vp;
   /* The frame texture's two images: the one the last frame shows is
    * texture.surface.image, and the other is written next - by the
    * copy, or by a core it was lent to */
   void *frame_image[2];
   unsigned frame_slot;
   /* Where in the shown one the frame starts: a part of a loan */
   unsigned frame_x;
   unsigned frame_y;
   /* The frame it holds, for its redraws */
   video_frame_held_t frame_held;
   int frames;
   OSTime last_vsync;
   unsigned rotation;
   bool vsync;
   bool rgb32;
   bool smooth;
   bool keep_aspect;
   bool should_resize;
   bool render_msg_enabled;
} wiiu_video_t;

typedef struct
{
   GX2Texture texture;
   GX2_vec2* ubo_tex;
   const font_renderer_driver_t* font_driver;
   void* font_data;
   struct font_atlas* atlas;
   /* Images and texture-size blocks the atlas outgrew: a frame in
    * flight may still draw from them, and freeing one means waiting for
    * the GPU, so they go when the font does - the atlas grows at most
    * twice */
   void* retired[4];
   unsigned retired_count;
} gx2_font_t;

/* Temporary workaround for GX2 not being able to poll flags during init */
static gfx_ctx_driver_t gx2_fake_context;

static const wiiu_render_mode_t gx2_render_mode_map[] =
{
   {0},                                         /* GX2_TV_SCAN_MODE_NONE  */
   {854,  480,  GX2_TV_RENDER_MODE_WIDE_480P},  /* GX2_TV_SCAN_MODE_576I  */
   {854,  480,  GX2_TV_RENDER_MODE_WIDE_480P},  /* GX2_TV_SCAN_MODE_480I  */
   {854,  480,  GX2_TV_RENDER_MODE_WIDE_480P},  /* GX2_TV_SCAN_MODE_480P  */
   {1280, 720,  GX2_TV_RENDER_MODE_WIDE_720P},  /* GX2_TV_SCAN_MODE_720P  */
   {0},                                         /* GX2_TV_SCAN_MODE_unk   */
   {1920, 1080, GX2_TV_RENDER_MODE_WIDE_1080P}, /* GX2_TV_SCAN_MODE_1080I */
   {1920, 1080, GX2_TV_RENDER_MODE_WIDE_1080P}  /* GX2_TV_SCAN_MODE_1080P */
};

static void gx2_free_shader_preset(wiiu_video_t *wiiu)
{
   int i;

   for (i = 0; i < wiiu->shader_preset->passes; i++)
   {
      gfd_free(wiiu->pass[i].gfd);
      MEM2_free(wiiu->pass[i].vs_ubos[0]);
      MEM2_free(wiiu->pass[i].vs_ubos[1]);
      MEM2_free(wiiu->pass[i].ps_ubos[0]);
      MEM2_free(wiiu->pass[i].ps_ubos[1]);
      if (wiiu->pass[i].mem1)
         MEM1_free(wiiu->pass[i].texture.surface.image);
      else
         MEM2_free(wiiu->pass[i].texture.surface.image);
   }

   memset(wiiu->pass, 0, sizeof(wiiu->pass));

   for (i = 0; i < wiiu->shader_preset->luts; i++)
   {
      MEM2_free(wiiu->luts[i].surface.image);
      wiiu->luts[i].surface.image = NULL;
   }

   free(wiiu->shader_preset);
   wiiu->shader_preset = NULL;
}

static bool gx2_set_shader(void *data,
      enum rarch_shader_type type, const char *path)
{
   unsigned i;
   wiiu_video_t *wiiu  = (wiiu_video_t *)data;

   if (!wiiu)
      return false;

   GX2DrawDone();
   if (wiiu->shader_preset)
      gx2_free_shader_preset(wiiu);

   if (path && *path)
   {
      if (type != RARCH_SHADER_SLANG)
      {
         RARCH_WARN("[GX2] Only Slang shaders are supported. Falling back to stock.\n");
         return false;
      }

      wiiu->shader_preset = calloc(1, sizeof(*wiiu->shader_preset));

      /* NULL-check the calloc before passing the pointer to
       * video_shader_load_preset_into_shader, which does not
       * NULL-check its 'shader' parameter and will NULL-deref
       * on the first field write. */
      if (!wiiu->shader_preset)
         return false;

      if (!video_shader_load_preset_into_shader(path, wiiu->shader_preset))
      {
         free(wiiu->shader_preset);
         wiiu->shader_preset = NULL;
         return false;
      }

      for (i = 0; i < wiiu->shader_preset->passes; i++)
      {
         unsigned j;
         char *ptr;
         char gfdpath[PATH_MAX_LENGTH];
         struct video_shader_pass *pass = &wiiu->shader_preset->pass[i];

         strlcpy(gfdpath, pass->source.path, sizeof(gfdpath));

         if (!(ptr = strrchr(gfdpath, '.')))
            ptr = gfdpath + strlen(gfdpath);

         *ptr++ = '.';
         *ptr++ = 'g';
         *ptr++ = 's';
         *ptr++ = 'h';
         *ptr++ = '\0';

         wiiu->pass[i].gfd = gfd_open(gfdpath);

         if (!wiiu->pass[i].gfd)
         {
            if (wiiu->shader_preset)
               gx2_free_shader_preset(wiiu);
            return false;
         }

         for (j = 0; j < 2 && j < wiiu->pass[i].gfd->vs->uniformBlockCount; j++)
         {
            wiiu->pass[i].vs_ubos[j] = MEM2_alloc(wiiu->pass[i].gfd->vs->uniformBlocks[j].size,
                  GX2_UNIFORM_BLOCK_ALIGNMENT);
            memset(wiiu->pass[i].vs_ubos[j], 0, wiiu->pass[i].gfd->vs->uniformBlocks[j].size);
            GX2Invalidate(GX2_INVALIDATE_MODE_CPU_UNIFORM_BLOCK, wiiu->pass[i].vs_ubos[j],
                  wiiu->pass[i].gfd->vs->uniformBlocks[j].size);
         }

         for (j = 0; j < 2 && j < wiiu->pass[i].gfd->ps->uniformBlockCount; j++)
         {
            wiiu->pass[i].ps_ubos[j] = MEM2_alloc(wiiu->pass[i].gfd->ps->uniformBlocks[j].size,
                  GX2_UNIFORM_BLOCK_ALIGNMENT);
            memset(wiiu->pass[i].ps_ubos[j], 0, wiiu->pass[i].gfd->ps->uniformBlocks[j].size);
            GX2Invalidate(GX2_INVALIDATE_MODE_CPU_UNIFORM_BLOCK, wiiu->pass[i].ps_ubos[j],
                  wiiu->pass[i].gfd->ps->uniformBlocks[j].size);
         }
      }

      for (i = 0; i < wiiu->shader_preset->luts; i++)
      {
         struct texture_image image;
         /* pix10 is a request the load reads: cleared with the rest */
         memset(&image, 0, sizeof(image));
         image.supports_rgba        = false;

         if (image_texture_load(&image, wiiu->shader_preset->lut[i].path))
         {
            unsigned j;

            wiiu->luts[i].surface.width       = image.width;
            wiiu->luts[i].surface.height      = image.height;
            wiiu->luts[i].surface.depth       = 1;
            wiiu->luts[i].surface.dim         = GX2_SURFACE_DIM_TEXTURE_2D;
            wiiu->luts[i].surface.tileMode    = GX2_TILE_MODE_LINEAR_ALIGNED;
            wiiu->luts[i].viewNumSlices       = 1;

            wiiu->luts[i].surface.format      = GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
            wiiu->luts[i].compMap             = GX2_COMP_SEL(_G, _B, _A, _R);

            GX2CalcSurfaceSizeAndAlignment(&wiiu->luts[i].surface);
            GX2InitTextureRegs(&wiiu->luts[i]);
            wiiu->luts[i].surface.image = MEM2_alloc(wiiu->luts[i].surface.imageSize,
                  wiiu->luts[i].surface.alignment);

            for (j = 0; (j < image.height) && (j < wiiu->luts[i].surface.height); j++)
               memcpy((uint32_t *)wiiu->luts[i].surface.image + (j * wiiu->luts[i].surface.pitch),
                     image.pixels + (j * image.width), image.width * sizeof(image.pixels));

            GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, wiiu->luts[i].surface.image,
                  wiiu->luts[i].surface.imageSize);

            image_texture_free(&image);
         }
      }
   }

   return true;
}

/*
 * DISPLAY DRIVER
 */

static void gfx_display_wiiu_draw(gfx_display_ctx_draw_t *draw,
      void *data, unsigned video_dims)
{
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   wiiu_video_t             *wiiu  = (wiiu_video_t*)data;

   if (!wiiu || !draw)
      return;

   if (draw->effect)
   {
      const gfx_display_effect_desc_t *fx =
         (const gfx_display_effect_desc_t*)draw->effect;
      GX2SetShaderMode(GX2_SHADER_MODE_UNIFORM_BLOCK);
      GX2SetShader((GX2Shader*)fx->gx2);

      switch ((fx->flags & GFX_EFFECT_RIBBON) ? 0
            : (fx->flags & GFX_EFFECT_MESH) ? 1 : 2)
      {
         case 0:
            if (draw->coords->vertices)
               GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLE_STRIP,
                     draw->coords->vertices, 0, 1);
            if (wiiu->ribbon_dust && wiiu->ribbon_vertices)
            {
               GX2SetShader(&ribbon_stars_shader);
               GX2SetAttribBuffer(0, wiiu->vertex_cache_tex.size
                     * sizeof(*wiiu->vertex_cache_tex.v),
                     sizeof(*wiiu->vertex_cache_tex.v),
                     wiiu->vertex_cache_tex.v);
               GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLE_STRIP,
                     wiiu->ribbon_vertices, wiiu->ribbon_offset, 1);
            }
            GX2SetBlendControl(GX2_RENDER_TARGET_0, GX2_BLEND_MODE_SRC_ALPHA, GX2_BLEND_MODE_INV_SRC_ALPHA,
                  GX2_BLEND_COMBINE_MODE_ADD,
                  GX2_ENABLE,          GX2_BLEND_MODE_SRC_ALPHA, GX2_BLEND_MODE_INV_SRC_ALPHA,
                  GX2_BLEND_COMBINE_MODE_ADD);
            break;
         case 1:
            GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLE_STRIP, draw->coords->vertices,
                  0, 1);
            GX2SetBlendControl(GX2_RENDER_TARGET_0, GX2_BLEND_MODE_SRC_ALPHA, GX2_BLEND_MODE_INV_SRC_ALPHA,
                  GX2_BLEND_COMBINE_MODE_ADD,
                  GX2_ENABLE,          GX2_BLEND_MODE_SRC_ALPHA, GX2_BLEND_MODE_INV_SRC_ALPHA,
                  GX2_BLEND_COMBINE_MODE_ADD);
            break;
         default:
            GX2DrawEx(GX2_PRIMITIVE_MODE_QUADS, 4, 0, 1);
            break;
      }

   }
   /* TODO come up with a better check for "not all vertexes are the same color" */
   else if (draw->coords->vertex || draw->coords->color[0] != draw->coords->color[12])
   {
      int i;
      if (wiiu->vertex_cache_tex.current + 4 > wiiu->vertex_cache_tex.size)
         return;

      tex_shader_vertex_t* v = wiiu->vertex_cache_tex.v + wiiu->vertex_cache_tex.current;

      GX2SetShaderMode(GX2_SHADER_MODE_UNIFORM_BLOCK);
      GX2SetShader(&tex_shader);
      GX2SetVertexUniformBlock(tex_shader.vs.uniformBlocks[0].offset,
            tex_shader.vs.uniformBlocks[0].size,
            wiiu->ubo_mvp);
      GX2SetAttribBuffer(0, wiiu->vertex_cache_tex.size * sizeof(*wiiu->vertex_cache_tex.v),
            sizeof(*wiiu->vertex_cache_tex.v), wiiu->vertex_cache_tex.v);

      if (!draw->coords->vertex)
      {
         /* Convert the libretro bottom-up coordinate system to GX2 - low y at
            the top of the screen, large y at the bottom
            The compiler will optimise 90% of this out anyway */
         unsigned dw  = VIDEO_SCALE_W(draw->dims);
         unsigned dh  = VIDEO_SCALE_H(draw->dims);
         float x      = VIDEO_POS_X(draw->pos);
         float y      = VIDEO_POS_FLIP_Y(video_height, draw->pos, draw->dims);
         /* Remember: this is a triangle strip, not a quad, draw in a Z shape
            Bottom-left, right, top-left, right */
         v[0].pos.x   = (x          ) / video_width;
         v[0].pos.y   = (y       + dh) / video_height;
         v[1].pos.x   = (x       + dw) / video_width;
         v[1].pos.y   = (y       + dh) / video_height;
         v[2].pos.x   = (x          ) / video_width;
         v[2].pos.y   = (y          ) / video_height;
         v[3].pos.x   = (x       + dw) / video_width;
         v[3].pos.y   = (y          ) / video_height;
      }
      else
      {
         v[0].pos.x   = draw->coords->vertex[0];
         v[0].pos.y   = 1.0 - draw->coords->vertex[1];
         v[1].pos.x   = draw->coords->vertex[2];
         v[1].pos.y   = 1.0 - draw->coords->vertex[3];
         v[2].pos.x   = draw->coords->vertex[4];
         v[2].pos.y   = 1.0 - draw->coords->vertex[5];
         v[3].pos.x   = draw->coords->vertex[6];
         v[3].pos.y   = 1.0 - draw->coords->vertex[7];
      }

      if (!draw->coords->tex_coord)
      {
         v[0].coord.u = 0.0f;
         v[0].coord.v = 1.0f;
         v[1].coord.u = 1.0f;
         v[1].coord.v = 1.0f;
         v[2].coord.u = 0.0f;
         v[2].coord.v = 0.0f;
         v[3].coord.u = 1.0f;
         v[3].coord.v = 0.0f;
      }
      else
      {
         v[0].coord.u = draw->coords->tex_coord[0];
         v[0].coord.v = draw->coords->tex_coord[1];
         v[1].coord.u = draw->coords->tex_coord[2];
         v[1].coord.v = draw->coords->tex_coord[3];
         v[2].coord.u = draw->coords->tex_coord[4];
         v[2].coord.v = draw->coords->tex_coord[5];
         v[3].coord.u = draw->coords->tex_coord[6];
         v[3].coord.v = draw->coords->tex_coord[7];
      }

      for (i = 0; i < 4; i++)
      {
         v[i].color.r = draw->coords->color[(i << 2) + 0];
         v[i].color.g = draw->coords->color[(i << 2) + 1];
         v[i].color.b = draw->coords->color[(i << 2) + 2];
         v[i].color.a = draw->coords->color[(i << 2) + 3];
      }

      GX2SetPixelTexture(draw->texture
            ? (GX2Texture*)draw->texture : wiiu->white_texture,
            tex_shader.ps.samplerVars[0].location);

      GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLE_STRIP, 4, wiiu->vertex_cache_tex.current, 1);
      wiiu->vertex_cache_tex.current += 4;
   }
   else
   {
      sprite_vertex_t* v;
      if (wiiu->vertex_cache.current + 1 > wiiu->vertex_cache.size)
         return;

      v                  = wiiu->vertex_cache.v + wiiu->vertex_cache.current;
      v->pos.x           = VIDEO_POS_X(draw->pos);
      v->pos.y           = VIDEO_POS_FLIP_Y(wiiu->color_buffer.surface.height,
                           draw->pos, draw->dims);
      v->pos.width       = VIDEO_SCALE_W(draw->dims);
      v->pos.height      = VIDEO_SCALE_H(draw->dims);
      v->coord.u         = 0.0f;
      v->coord.v         = 0.0f;
      v->coord.width     = 1.0f;
      v->coord.height    = 1.0f;

      v->color           = COLOR_RGBA(
            0xFF * draw->coords->color[0], 0xFF * draw->coords->color[1],
            0xFF * draw->coords->color[2], 0xFF * draw->coords->color[3]);

      GX2SetPixelTexture(draw->texture
            ? (GX2Texture*)draw->texture : wiiu->white_texture,
            sprite_shader.ps.samplerVars[0].location);

      GX2DrawEx(GX2_PRIMITIVE_MODE_POINTS, 1, wiiu->vertex_cache.current, 1);
      wiiu->vertex_cache.current ++;
      return;
   }

   GX2SetShaderMode(GX2_SHADER_MODE_GEOMETRY_SHADER);
   GX2SetShader(&sprite_shader);
#if 0
   GX2SetGeometryShaderInputRingBuffer(wiiu->input_ring_buffer,
         wiiu->input_ring_buffer_size);
   GX2SetGeometryShaderOutputRingBuffer(wiiu->output_ring_buffer,
         wiiu->output_ring_buffer_size);
#endif
   GX2SetVertexUniformBlock(sprite_shader.vs.uniformBlocks[0].offset,
         sprite_shader.vs.uniformBlocks[0].size,
         wiiu->ubo_vp);
   GX2SetVertexUniformBlock(sprite_shader.vs.uniformBlocks[1].offset,
         sprite_shader.vs.uniformBlocks[1].size,
         wiiu->ubo_tex);
   GX2SetAttribBuffer(0, wiiu->vertex_cache.size
         * sizeof(*wiiu->vertex_cache.v),
         sizeof(*wiiu->vertex_cache.v),
         wiiu->vertex_cache.v);
}

/* Mesh positions never change once made: flush them once */
static void wiiu_mesh_positions(wiiu_video_t *wiiu,
      const gfx_display_mesh_t *mesh)
{
   if (wiiu->positions_mesh_id == mesh->id)
      return;
   GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, mesh->positions,
         mesh->vertex_count * 2 * sizeof(float));
   wiiu->positions_mesh_id = mesh->id;
}

static void gfx_display_wiiu_draw_pipeline(
      gfx_display_ctx_draw_t *draw,
      gfx_display_t *p_disp,
      void *data, unsigned video_dims)
{
   struct video_coords *ca        = NULL;
   wiiu_video_t             *wiiu = (wiiu_video_t*)data;
   const gfx_display_effect_desc_t *fx;

   if (!wiiu || !draw || !(fx = (const gfx_display_effect_desc_t*)draw->effect))
      return;

   switch ((fx->flags & GFX_EFFECT_RIBBON) ? 0
         : (fx->flags & GFX_EFFECT_MESH) ? 1 : 2)
   {
      case 0:
         {
            /* The sheet on the GPU from the mesh in place; the dust here */
            const gfx_display_mesh_t *mesh = p_disp->effect_mesh;
            const float *ribbon            = gfx_display_ribbon_data(p_disp);
            unsigned first;
            if (     !mesh || !ribbon || !mesh->positions
                  || mesh->vertex_count < GFX_DISPLAY_RIBBON_STAR_VERTICES)
               return;
            first = mesh->vertex_count - GFX_DISPLAY_RIBBON_STAR_VERTICES;
            /* A fine-light cohort has no sheet and new frame constants. */
            if (!first)
               wiiu->ribbon_vertices = 0;
            wiiu->ribbon_dust = p_disp->effect_vertices >= mesh->vertex_count;
            if (wiiu->ribbon_dust && !wiiu->ribbon_vertices)
            {
               unsigned i;
               tex_shader_vertex_t *vertices;
               if (wiiu->vertex_cache_tex.current
                     + GFX_DISPLAY_RIBBON_STAR_VERTICES
                     > (unsigned)wiiu->vertex_cache_tex.size)
                  return;
               wiiu->ribbon_offset   = wiiu->vertex_cache_tex.current;
               wiiu->ribbon_vertices = GFX_DISPLAY_RIBBON_STAR_VERTICES;
               vertices = wiiu->vertex_cache_tex.v + wiiu->ribbon_offset;
               for (i = 0; i < GFX_DISPLAY_RIBBON_STAR_VERTICES; i++)
                  gfx_display_ribbon_vertex(ribbon,
                        mesh->positions + (first + i) * 2,
                        (float*)&vertices[i], &vertices[i].color.r);
               GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER,
                     vertices,
                     GFX_DISPLAY_RIBBON_STAR_VERTICES * sizeof(*vertices));
               wiiu->vertex_cache_tex.current += GFX_DISPLAY_RIBBON_STAR_VERTICES;
            }
            draw->coords->vertices = first;
            /* Light-only draws read the transformed vertex cache. */
            if (first)
            {
               wiiu_mesh_positions(wiiu, mesh);
               GX2SetAttribBuffer(0, mesh->vertex_count * 2 * sizeof(float),
                     2 * sizeof(float), mesh->positions);
            }
         }
         GX2SetBlendControl(GX2_RENDER_TARGET_0, GX2_BLEND_MODE_ONE,
               GX2_BLEND_MODE_ONE, GX2_BLEND_COMBINE_MODE_ADD,
               GX2_ENABLE, GX2_BLEND_MODE_ZERO, GX2_BLEND_MODE_ONE,
               GX2_BLEND_COMBINE_MODE_ADD);
         break;
      case 1:
         if (!(ca = gfx_display_effect_coords(p_disp)))
            return;
         /* Read in place: mesh positions are allocated GPU-aligned */
         wiiu_mesh_positions(wiiu, p_disp->effect_mesh);
         draw->coords->vertex             = ca->vertex;
         draw->coords->vertices           = ca->vertices;
         GX2SetAttribBuffer(0,
               p_disp->effect_mesh->vertex_count * 2 * sizeof(float),
               2 * sizeof(float), (void*)ca->vertex);
         GX2SetBlendControl(GX2_RENDER_TARGET_0,
               GX2_BLEND_MODE_SRC_ALPHA,
               GX2_BLEND_MODE_ONE,
               GX2_BLEND_COMBINE_MODE_ADD,
               GX2_DISABLE, 0, 0, 0);

         break;
      default:
         GX2SetAttribBuffer(0,
               4 * sizeof(*wiiu->v),
               sizeof(*wiiu->v), wiiu->v);
         break;
   }

   if (!wiiu->menu_shader_ubo)
   {
      wiiu->menu_shader_ubo = MEM2_alloc(
            sizeof(*wiiu->menu_shader_ubo),
            GX2_UNIFORM_BLOCK_ALIGNMENT);
      /* Keep the GX2 type on the stores for little-endian uniforms. */
      memset(&wiiu->menu_shader_ubo->mvp, 0, sizeof(GX2_mat4x4));
      wiiu->menu_shader_ubo->mvp.data[0]  =  2;
      wiiu->menu_shader_ubo->mvp.data[5]  = -2;
      wiiu->menu_shader_ubo->mvp.data[10] = -1;
      wiiu->menu_shader_ubo->mvp.data[12] = -1;
      wiiu->menu_shader_ubo->mvp.data[13] =  1;
      wiiu->menu_shader_ubo->mvp.data[15] =  1;
      wiiu->menu_shader_ubo->OutputSize.width = wiiu->color_buffer.surface.width;
      wiiu->menu_shader_ubo->OutputSize.height = wiiu->color_buffer.surface.height;
      wiiu->menu_shader_ubo->time = 0.0f;
   }
   wiiu->menu_shader_ubo->time = p_disp->effect_time;
   if (fx->flags & GFX_EFFECT_RIBBON)
   {
      const float *ribbon = gfx_display_ribbon_data(p_disp);
      wiiu->menu_shader_ubo->ribbon_time  = ribbon[0];
      wiiu->menu_shader_ubo->ribbon_alpha = ribbon[49 * 4 + 2];
   }

   GX2Invalidate(GX2_INVALIDATE_MODE_CPU_UNIFORM_BLOCK, wiiu->menu_shader_ubo, sizeof(*wiiu->menu_shader_ubo));
   GX2SetVertexUniformBlock(1, sizeof(*wiiu->menu_shader_ubo), wiiu->menu_shader_ubo);
   GX2SetPixelUniformBlock(1, sizeof(*wiiu->menu_shader_ubo), wiiu->menu_shader_ubo);
}


/* The shaders are built in and set up with the driver, so the
 * description, which names its shader, is the program */
static void *gfx_display_wiiu_effect_install(void *data,
      const gfx_display_effect_desc_t *desc)
{
   (void)data;
   return (desc && desc->gx2) ? (void*)desc : NULL;
}

/* The glow's pixel shader and the identity matrix its passes draw
 * with, made the first time they are asked for; the blur draws with
 * them too */
static bool gx2_bloom_shader(wiiu_video_t *wiiu)
{
   size_t size;
   const void *code;
   if (wiiu->bloom.ps.program && wiiu->bloom.mvp)
      return true;
   code                   = gx2_bloom_program(&size);
   wiiu->bloom.ps         = tex_shader.ps;
   wiiu->bloom.ps.program = MEM2_alloc(size, GX2_SHADER_ALIGNMENT);
   wiiu->bloom.ps.size    = size;
   wiiu->bloom.ps.regs.sq_pgm_resources_ps.num_gprs = 6;
   wiiu->bloom.mvp        = MEM2_alloc(sizeof(*wiiu->bloom.mvp),
         GX2_UNIFORM_BLOCK_ALIGNMENT);
   if (!wiiu->bloom.ps.program || !wiiu->bloom.mvp)
      return false;
   memcpy(wiiu->bloom.ps.program, code, size);
   GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER, wiiu->bloom.ps.program, size);
   memset(wiiu->bloom.mvp, 0, sizeof(*wiiu->bloom.mvp));
   wiiu->bloom.mvp->data[0]  = wiiu->bloom.mvp->data[5] =
   wiiu->bloom.mvp->data[10] = wiiu->bloom.mvp->data[15] = 1;
   GX2Invalidate(GX2_INVALIDATE_MODE_CPU_UNIFORM_BLOCK,
         wiiu->bloom.mvp, sizeof(*wiiu->bloom.mvp));
   return true;
}

static unsigned gfx_display_wiiu_bloom_begin(void *data, unsigned dims,
      bool defer)
{
   wiiu_video_t *wiiu = (wiiu_video_t*)data;
   unsigned small_dims = menu_bloom_dims(VIDEO_SCALE_PACK(
         wiiu->color_buffer.surface.width, wiiu->color_buffer.surface.height));
   unsigned i, j;
   (void)dims;
   (void)defer;
   if (wiiu->bloom.failed)
      return 0;
   if (!wiiu->bloom.dims)
   {
      if (!gx2_bloom_shader(wiiu))
         goto error;
      wiiu->bloom.v = MEM2_alloc(MENU_BLOOM_PASSES * 4 * sizeof(*wiiu->bloom.v), GX2_VERTEX_BUFFER_ALIGNMENT);
      if (!wiiu->bloom.v)
         goto error;
      wiiu->bloom.passes = menu_bloom_plan(wiiu->bloom.plan, small_dims, true);
      for (i = 0; i < wiiu->bloom.passes; i++)
         for (j = 0; j < 4; j++)
         {
            tex_shader_vertex_t *v = &wiiu->bloom.v[i * 4 + j];
            v->coord.u = (float)(j & 1);
            v->coord.v = (float)(j >> 1);
            v->pos.x = v->coord.u * 2.0f - 1.0f;
            v->pos.y = 1.0f - v->coord.v * 2.0f;
            memcpy(&v->color.r, wiiu->bloom.plan[i].params,
                  sizeof(wiiu->bloom.plan[i].params));
         }
      GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER,
            wiiu->bloom.v, MENU_BLOOM_PASSES * 4 * sizeof(*wiiu->bloom.v));
      for (i = 0; i < 2; i++)
      {
         GX2Texture *t = &wiiu->bloom.tex[i];
         GX2ColorBuffer *cb = &wiiu->bloom.cb[i];
         t->surface.dim = GX2_SURFACE_DIM_TEXTURE_2D;
         t->surface.width = VIDEO_SCALE_W(small_dims);
         t->surface.height = VIDEO_SCALE_H(small_dims);
         t->surface.depth = 1;
         t->surface.mipLevels = 1;
         t->surface.format = GX2_SURFACE_FORMAT_FLOAT_R16_G16_B16_A16;
         t->surface.use = GX2_SURFACE_USE_TEXTURE | GX2_SURFACE_USE_COLOR_BUFFER;
         t->viewNumSlices = 1;
         t->viewNumMips = 1;
         t->compMap = GX2_COMP_SEL(_R, _G, _B, _A);
         GX2CalcSurfaceSizeAndAlignment(&t->surface);
         t->surface.image = MEM2_alloc(t->surface.imageSize, t->surface.alignment);
         if (!t->surface.image)
            goto error;
         GX2Invalidate(GX2_INVALIDATE_MODE_CPU, t->surface.image, t->surface.imageSize);
         GX2InitTextureRegs(t);
         cb->surface = t->surface;
         cb->viewNumSlices = 1;
         GX2InitColorBufferRegs(cb);
      }
      wiiu->bloom.dims = small_dims;
   }
   GX2ClearColor(&wiiu->bloom.cb[0], 0, 0, 0, 0);
   GX2SetColorBuffer(&wiiu->bloom.cb[0], GX2_RENDER_TARGET_0);
   GX2SetViewport(0, 0, VIDEO_SCALE_W(small_dims), VIDEO_SCALE_H(small_dims), 0, 1);
   GX2SetScissor(0, 0, VIDEO_SCALE_W(small_dims), VIDEO_SCALE_H(small_dims));
   return small_dims;
error:
   wiiu->bloom.failed = true;
   return 0;
}

static void gfx_display_wiiu_bloom_end(void *data, unsigned dims, bool defer)
{
   wiiu_video_t *wiiu = (wiiu_video_t*)data;
   unsigned i;
   (void)defer;
   for (i = 0; i < wiiu->bloom.passes; i++)
   {
      const menu_bloom_pass_t *pass = &wiiu->bloom.plan[i];
      bool output                   = pass->dst == MENU_BLOOM_OUTPUT;
      GX2Texture *source            = &wiiu->bloom.tex[pass->src];
      unsigned target_dims          = output ? dims : wiiu->bloom.dims;
      /* Added onto a cleared image is written over it */
      if (!output && !pass->add)
         GX2ClearColor(&wiiu->bloom.cb[pass->dst], 0, 0, 0, 0);
      GX2Invalidate(GX2_INVALIDATE_MODE_TEXTURE, source->surface.image,
            source->surface.imageSize);
      GX2SetColorBuffer(output ? &wiiu->color_buffer
            : &wiiu->bloom.cb[pass->dst], GX2_RENDER_TARGET_0);
      GX2SetViewport(0, 0, VIDEO_SCALE_W(target_dims), VIDEO_SCALE_H(target_dims), 0, 1);
      GX2SetScissor(0, 0, VIDEO_SCALE_W(target_dims), VIDEO_SCALE_H(target_dims));
      GX2SetShaderMode(GX2_SHADER_MODE_UNIFORM_BLOCK);
      GX2SetShader(&tex_shader);
      GX2SetPixelShader(&wiiu->bloom.ps);
      GX2SetVertexUniformBlock(1, sizeof(*wiiu->bloom.mvp), wiiu->bloom.mvp);
      GX2SetAttribBuffer(0, MENU_BLOOM_PASSES * 4 * sizeof(*wiiu->bloom.v), sizeof(*wiiu->bloom.v), wiiu->bloom.v);
      GX2SetPixelTexture(source, 0);
      GX2SetPixelSampler(&wiiu->sampler_linear[RARCH_WRAP_EDGE], 0);
      GX2SetBlendControl(GX2_RENDER_TARGET_0, GX2_BLEND_MODE_ONE,
            GX2_BLEND_MODE_ONE, GX2_BLEND_COMBINE_MODE_ADD,
            GX2_ENABLE, GX2_BLEND_MODE_ZERO, GX2_BLEND_MODE_ONE, GX2_BLEND_COMBINE_MODE_ADD);
      GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLE_STRIP, 4, i * 4, 1);
   }
}

/* A quad over the whole of the target from @u0, @v0 to @u1, @v1 of the
 * source, at @x0 .. @x1 and @y0 .. @y1 of normalised device space,
 * with the glow's parameters in its colour */
static void gx2_blur_quad(tex_shader_vertex_t *v,
      float x0, float y0, float x1, float y1,
      float u0, float v0, float u1, float v1, const float *params)
{
   unsigned j;
   for (j = 0; j < 4; j++)
   {
      v[j].pos.x   = (j & 1)  ? x1 : x0;
      v[j].pos.y   = (j >> 1) ? y1 : y0;
      v[j].coord.u = (j & 1)  ? u1 : u0;
      v[j].coord.v = (j >> 1) ? v1 : v0;
      memcpy(&v[j].color.r, params, 4 * sizeof(float));
   }
}

/* One pass from @src into @cb over @w x @h, its quad @first in the
 * vertex cache */
static void gx2_blur_pass(wiiu_video_t *wiiu, GX2Texture *src,
      GX2ColorBuffer *cb, unsigned w, unsigned h, unsigned first)
{
   GX2Invalidate(GX2_INVALIDATE_MODE_TEXTURE, src->surface.image,
         src->surface.imageSize);
   GX2SetColorBuffer(cb, GX2_RENDER_TARGET_0);
   GX2SetViewport(0, 0, w, h, 0, 1);
   GX2SetScissor(0, 0, w, h);
   GX2SetPixelTexture(src, 0);
   GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLE_STRIP, 4, first, 1);
}

static bool gfx_display_wiiu_blur_rect(void *data, unsigned video_dims,
      int x, int y, unsigned dims, float alpha, float dim)
{
   static const float still[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
   wiiu_video_t *wiiu = (wiiu_video_t*)data;
   menu_bloom_pass_t plan[MENU_BLUR_PASSES];
   tex_shader_vertex_t *v;
   float params[4], u0, v0, u1, v1, c;
   unsigned i, first, blur_size, copy;
   unsigned cw = wiiu->color_buffer.surface.width;
   unsigned ch = wiiu->color_buffer.surface.height;
   float vw    = (float)VIDEO_SCALE_W(video_dims);
   float vh    = (float)VIDEO_SCALE_H(video_dims);
   if (     wiiu->blur.failed || !vw || !vh
         || wiiu->vertex_cache_tex.current + (MENU_BLUR_PASSES + 2) * 4
            > (unsigned)wiiu->vertex_cache_tex.size)
      return false;
   /* The rect in the colour buffer's terms, clipped to it */
   u0 = (float)x / vw;
   v0 = (float)y / vh;
   u1 = (float)(x + (int)VIDEO_SCALE_W(dims)) / vw;
   v1 = (float)(y + (int)VIDEO_SCALE_H(dims)) / vh;
   if (u0 < 0.0f) u0 = 0.0f;
   if (v0 < 0.0f) v0 = 0.0f;
   if (u1 > 1.0f) u1 = 1.0f;
   if (v1 > 1.0f) v1 = 1.0f;
   if ((u1 - u0) * cw < 8.0f || (v1 - v0) * ch < 8.0f)
      return false;
   if (!wiiu->blur.dims)
   {
      if (!gx2_bloom_shader(wiiu))
         goto error;
      blur_size = menu_blur_dims(VIDEO_SCALE_PACK(
               (unsigned)((u1 - u0) * cw + 0.5f),
               (unsigned)((v1 - v0) * ch + 0.5f)));
      for (i = 0; i < 3; i++)
      {
         unsigned d         = i == MENU_BLUR_COPY
            ? MENU_BLUR_COPY_DIMS(blur_size) : blur_size;
         GX2Texture *t      = &wiiu->blur.tex[i];
         GX2ColorBuffer *cb = &wiiu->blur.cb[i];
         t->surface.dim       = GX2_SURFACE_DIM_TEXTURE_2D;
         t->surface.width     = VIDEO_SCALE_W(d);
         t->surface.height    = VIDEO_SCALE_H(d);
         t->surface.depth     = 1;
         t->surface.mipLevels = 1;
         t->surface.format    = GX2_SURFACE_FORMAT_FLOAT_R16_G16_B16_A16;
         t->surface.use       = GX2_SURFACE_USE_TEXTURE
                              | GX2_SURFACE_USE_COLOR_BUFFER;
         t->viewNumSlices     = 1;
         t->viewNumMips       = 1;
         t->compMap           = GX2_COMP_SEL(_R, _G, _B, _A);
         GX2CalcSurfaceSizeAndAlignment(&t->surface);
         t->surface.image = MEM2_alloc(t->surface.imageSize,
               t->surface.alignment);
         if (!t->surface.image)
            goto error;
         GX2Invalidate(GX2_INVALIDATE_MODE_CPU, t->surface.image,
               t->surface.imageSize);
         GX2InitTextureRegs(t);
         cb->surface       = t->surface;
         cb->viewNumSlices = 1;
         GX2InitColorBufferRegs(cb);
      }
      wiiu->blur.dims = blur_size;
   }
   /* The colour buffer read in place, through a texture of its own */
   if (wiiu->blur.screen.surface.image != wiiu->color_buffer.surface.image)
   {
      wiiu->blur.screen.surface       = wiiu->color_buffer.surface;
      wiiu->blur.screen.viewNumSlices = 1;
      wiiu->blur.screen.viewNumMips   = 1;
      wiiu->blur.screen.compMap       = GX2_COMP_SEL(_R, _G, _B, _A);
      GX2InitTextureRegs(&wiiu->blur.screen);
   }
   blur_size = wiiu->blur.dims;
   copy  = MENU_BLUR_COPY_DIMS(blur_size);

   /* The halving, the passes and the composite, in the vertex cache */
   first = wiiu->vertex_cache_tex.current;
   v     = wiiu->vertex_cache_tex.v + first;
   gx2_blur_quad(v, -1.0f, 1.0f, 1.0f, -1.0f, u0, v0, u1, v1, still);
   menu_blur_plan(plan, blur_size);
   for (i = 0; i < MENU_BLUR_PASSES; i++)
      gx2_blur_quad(v + (i + 1) * 4, -1.0f, 1.0f, 1.0f, -1.0f,
            0.0f, 0.0f, 1.0f, 1.0f, plan[i].params);
   /* The gain darkens the blurred image and fades it in, the blend
    * factor darkens what it is faded over -
    * blurred * (1 - dim) * alpha + drawn * (1 - alpha) * (1 - dim) */
   params[0] = params[1] = params[2] = 0.0f;
   params[3] = (1.0f - dim) * alpha;
   gx2_blur_quad(v + (MENU_BLUR_PASSES + 1) * 4,
         u0 * 2.0f - 1.0f, 1.0f - v0 * 2.0f,
         u1 * 2.0f - 1.0f, 1.0f - v1 * 2.0f,
         0.0f, 0.0f, 1.0f, 1.0f, params);
   GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, v,
         (MENU_BLUR_PASSES + 2) * 4 * sizeof(*v));
   wiiu->vertex_cache_tex.current += (MENU_BLUR_PASSES + 2) * 4;

   GX2SetShaderMode(GX2_SHADER_MODE_UNIFORM_BLOCK);
   GX2SetShader(&tex_shader);
   GX2SetPixelShader(&wiiu->bloom.ps);
   GX2SetVertexUniformBlock(1, sizeof(*wiiu->bloom.mvp), wiiu->bloom.mvp);
   GX2SetAttribBuffer(0, wiiu->vertex_cache_tex.size
         * sizeof(*wiiu->vertex_cache_tex.v),
         sizeof(*wiiu->vertex_cache_tex.v), wiiu->vertex_cache_tex.v);
   GX2SetPixelSampler(&wiiu->sampler_linear[RARCH_WRAP_EDGE], 0);
   /* Each pass writes its whole target */
   GX2SetBlendControl(GX2_RENDER_TARGET_0, GX2_BLEND_MODE_ONE,
         GX2_BLEND_MODE_ZERO, GX2_BLEND_COMBINE_MODE_ADD,
         GX2_ENABLE, GX2_BLEND_MODE_ONE, GX2_BLEND_MODE_ZERO,
         GX2_BLEND_COMBINE_MODE_ADD);
   gx2_blur_pass(wiiu, &wiiu->blur.screen,
         &wiiu->blur.cb[MENU_BLUR_COPY],
         VIDEO_SCALE_W(copy), VIDEO_SCALE_H(copy), first);
   for (i = 0; i < MENU_BLUR_PASSES; i++)
      gx2_blur_pass(wiiu, &wiiu->blur.tex[plan[i].src],
            &wiiu->blur.cb[plan[i].dst],
            VIDEO_SCALE_W(blur_size), VIDEO_SCALE_H(blur_size), first + (i + 1) * 4);

   c = 1.0f - (1.0f - alpha) * (1.0f - dim);
   GX2SetBlendConstantColor(c, c, c, c);
   GX2SetBlendControl(GX2_RENDER_TARGET_0, GX2_BLEND_MODE_ONE,
         GX2_BLEND_MODE_INV_BLEND_FACTOR, GX2_BLEND_COMBINE_MODE_ADD,
         GX2_ENABLE, GX2_BLEND_MODE_ZERO, GX2_BLEND_MODE_ONE,
         GX2_BLEND_COMBINE_MODE_ADD);
   gx2_blur_pass(wiiu, &wiiu->blur.tex[0], &wiiu->color_buffer, cw, ch,
         first + (MENU_BLUR_PASSES + 1) * 4);

   /* Back to the blend the menu draws with */
   GX2SetBlendControl(GX2_RENDER_TARGET_0, GX2_BLEND_MODE_SRC_ALPHA,
         GX2_BLEND_MODE_INV_SRC_ALPHA, GX2_BLEND_COMBINE_MODE_ADD,
         GX2_ENABLE, GX2_BLEND_MODE_SRC_ALPHA, GX2_BLEND_MODE_INV_SRC_ALPHA,
         GX2_BLEND_COMBINE_MODE_ADD);
   return true;
error:
   wiiu->blur.failed = true;
   return false;
}

static void gfx_display_wiiu_scissor_begin(void *data, unsigned video_dims,
      int x, int y, unsigned dims)
{
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   unsigned width        = VIDEO_SCALE_W(dims);
   unsigned height       = VIDEO_SCALE_H(dims);
   GX2SetScissor(MAX(x, 0), MAX(y, 0), MIN(width, video_width), MIN(height, video_height));
}

static void gfx_display_wiiu_scissor_end(void *data, unsigned video_dims)
{
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   GX2SetScissor(0, 0, video_width, video_height);
}

/*
 * FONT DRIVER
 */

/* The texture image and its size block, made at the atlas's size and
 * filled with all of it: on first draw, and when the atlas has grown, the
 * pair it replaces going to font->retired. False, with nothing
 * changed, when MEM1 has no room. */
static bool gx2_font_make_texture(gx2_font_t *font)
{
   unsigned i;
   GX2Texture texture;
   GX2_vec2 *ubo_tex;

   memset(&texture, 0, sizeof(texture));
   texture.surface.width    = font->atlas->width;
   texture.surface.height   = font->atlas->height;
   texture.surface.depth    = 1;
   texture.surface.dim      = GX2_SURFACE_DIM_TEXTURE_2D;
   texture.surface.tileMode = GX2_TILE_MODE_LINEAR_ALIGNED;
   texture.viewNumSlices    = 1;
   texture.surface.format   = GX2_SURFACE_FORMAT_UNORM_R8;
   texture.compMap          = GX2_COMP_SEL(_1, _1, _1, _R);

   GX2CalcSurfaceSizeAndAlignment(&texture.surface);
   GX2InitTextureRegs(&texture);
   if (!(texture.surface.image = MEM1_alloc(texture.surface.imageSize,
               texture.surface.alignment)))
      return false;
   if (!(ubo_tex = (GX2_vec2*)MEM1_alloc(sizeof(*ubo_tex),
               GX2_UNIFORM_BLOCK_ALIGNMENT)))
   {
      MEM1_free(texture.surface.image);
      return false;
   }

   for (i = 0; (i < font->atlas->height) && (i < texture.surface.height); i++)
      memcpy((uint8_t*)texture.surface.image
            + (i * texture.surface.pitch),
            font->atlas->buffer + (i * font->atlas->width),
            font->atlas->width);
   GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE,
         texture.surface.image, texture.surface.imageSize);

   ubo_tex->width  = texture.surface.width;
   ubo_tex->height = texture.surface.height;
   GX2Invalidate(GX2_INVALIDATE_MODE_CPU_UNIFORM_BLOCK, ubo_tex,
         sizeof(*ubo_tex));

   if (font->texture.surface.image)
      font->retired[font->retired_count++] = font->texture.surface.image;
   if (font->ubo_tex)
      font->retired[font->retired_count++] = font->ubo_tex;
   font->texture      = texture;
   font->ubo_tex      = ubo_tex;
   font->atlas->dirty = false;
   return true;
}

static void* gx2_font_init(void* data, const char* font_path,
      float font_size, bool is_threaded)
{
   gx2_font_t* font = (gx2_font_t*)calloc(1, sizeof(*font));

   if (!font)
      return NULL;

   if (!font_renderer_create_with_preload(
            &font->font_driver,
            &font->font_data, font_path, font_size,
            FONT_ATLAS_FORMAT_A8, false))
   {
      free(font);
      return NULL;
   }

   font->atlas                       = font->font_driver->get_atlas(font->font_data);
   /* The atlas may grow, kept modest for the 32 MB of MEM1 */
   font->atlas->max_dims = VIDEO_SCALE_PACK(1024, 1024);
   /* Cells are copied into the texture the GPU samples, and the frame
    * swapped last may still be drawing from it */
   font->atlas->inflight = 1;

   return font;
}

static void gx2_font_free(void* data, bool is_threaded)
{
   gx2_font_t* font = (gx2_font_t*)data;

   if (!font)
      return;

   if (font->font_driver && font->font_data)
      font->font_driver->free(font->font_data);

   /* Ensure the GPU has finished any draws referencing the
    * font atlas and UBO before freeing the backing memory. */
   if (font->texture.surface.image)
   {
      GX2DrawDone();
      MEM1_free(font->texture.surface.image);
   }
   if (font->ubo_tex)
      MEM1_free(font->ubo_tex);
   {
      unsigned i;
      for (i = 0; i < font->retired_count; i++)
         MEM1_free(font->retired[i]);
   }
   free(font);
}

static int gx2_font_get_message_width(void *data, const char *msg,
      size_t msg_len, float scale)
{
   gx2_font_t *font = (gx2_font_t*)data;
   if (!font)
      return 0;
   return font_renderer_get_message_width(font->font_driver,
         font->font_data, msg, msg_len, scale);
}

/* The @count glyph sprites written from the vertex cache's current one
 * out of the CPU's cache, for the GPU to read */
static void gx2_font_invalidate_sprites(wiiu_video_t *wiiu, int count)
{
   GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER,
         wiiu->vertex_cache.v + wiiu->vertex_cache.current,
         count * sizeof(*wiiu->vertex_cache.v));
}

/* Copies each of the atlas's dirty rectangles into the image and out of
 * the CPU's cache, as much of each as the image holds: an atlas the
 * image could not follow is larger than it */
static void gx2_font_upload_dirty(gx2_font_t *font)
{
   unsigned i, n = font_atlas_dirty_rects(font->atlas);
   unsigned w    = font->texture.surface.width;
   unsigned h    = font->texture.surface.height;
   if (w > font->atlas->width)
      w = font->atlas->width;
   if (h > font->atlas->height)
      h = font->atlas->height;
   for (i = 0; i < n; i++)
   {
      unsigned j, xy0, xy1, x0, y0, x1, y1;
      font_atlas_dirty_rect(font->atlas, i, &xy0, &xy1);
      x0 = VIDEO_SCALE_W(xy0);
      y0 = VIDEO_SCALE_H(xy0);
      x1 = VIDEO_SCALE_W(xy1);
      y1 = VIDEO_SCALE_H(xy1);
      if (x1 > w)
         x1 = w;
      if (y1 > h)
         y1 = h;
      if (x1 <= x0 || y1 <= y0)
         continue;
      for (j = y0; j < y1; j++)
         memcpy((uint8_t*)font->texture.surface.image
               + (j * font->texture.surface.pitch) + x0,
               font->atlas->buffer + (j * font->atlas->width) + x0,
               x1 - x0);
      GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE,
            (uint8_t*)font->texture.surface.image
                  + (y0 * font->texture.surface.pitch) + x0,
            (y1 - y0 - 1) * font->texture.surface.pitch + (x1 - x0));
   }
   font->atlas->dirty = false;
}

/* Include glyphs from the first line in the initial upload. A failed
 * allocation leaves the atlas intact for a later draw to retry. */
static bool gx2_font_prepare_texture(gx2_font_t *font)
{
   if (!font->texture.surface.image)
      return gx2_font_make_texture(font);
   if (font->atlas->dirty)
      gx2_font_upload_dirty(font);
   return true;
}

static void gx2_font_render_message(
      wiiu_video_t *wiiu,
      gx2_font_t* font, const char* msg, size_t msg_len, float scale,
      const unsigned int color, float pos_x, float pos_y,
      unsigned width, unsigned height, unsigned text_align)
{
   float line_height;
   struct font_line_metrics *line_metrics = NULL;
   sprite_vertex_t *v                     = NULL;
   bool line_ok                           = false;
   int pre_x                              = roundf(pos_x * width);
   int x                                  = 0;
   int y                                  = 0;
   const struct font_glyph* (*get_glyph)(void*, uint32_t)
                                          = font->font_driver->get_glyph;
   void *font_data                        = font->font_data;
   const struct font_glyph* glyph_q       = get_glyph(font_data, '?');
   bool aligned                           = (text_align == TEXT_ALIGN_RIGHT
                                         || text_align == TEXT_ALIGN_CENTER);

   font->font_driver->get_line_metrics(font->font_data, &line_metrics);
   line_height = line_metrics->height * scale / VIDEO_SCALE_H(wiiu->vp.dims);

#define FONT_LAYOUT_ALIGNED aligned
   /* A line the vertex cache cannot take is not looked up either */
#define FONT_LAYOUT_SKIP(line, bytes) \
   (wiiu->vertex_cache.current + ((bytes) * 4) > wiiu->vertex_cache.size)
#define FONT_LAYOUT_LINE(line, line_width, count, bytes) \
   do \
   { \
      (void)(count); \
      line_ok = (wiiu->vertex_cache.current + ((bytes) * 4) \
            <= wiiu->vertex_cache.size); \
      x       = pre_x; \
      y       = roundf((1.0 - (pos_y - (float)(line) * line_height)) \
            * height); \
      if (text_align == TEXT_ALIGN_RIGHT) \
         x -= (int)((line_width) * scale); \
      else if (text_align == TEXT_ALIGN_CENTER) \
         x -= (int)((line_width) * scale) / 2; \
      v       = wiiu->vertex_cache.v + wiiu->vertex_cache.current; \
   } while (0)
#define FONT_LAYOUT_GLYPH(glyph, pen_x, pen_y) \
   do \
   { \
      /* This driver keeps its own truncating pen */ \
      (void)(pen_x); \
      (void)(pen_y); \
      if (!line_ok) \
         break; \
      v->pos.x        = x + (glyph)->draw_offset_x * scale; \
      v->pos.y        = y + (glyph)->draw_offset_y * scale; \
      v->pos.width    = VIDEO_SCALE_W((glyph)->dims) * scale; \
      v->pos.height   = VIDEO_SCALE_H((glyph)->dims) * scale; \
      v->coord.u      = VIDEO_SCALE_W((glyph)->atlas_pos); \
      v->coord.v      = VIDEO_SCALE_H((glyph)->atlas_pos); \
      v->coord.width  = VIDEO_SCALE_W((glyph)->dims); \
      v->coord.height = VIDEO_SCALE_H((glyph)->dims); \
      v->color        = color; \
      v++; \
      x              += (glyph)->advance_x * scale; \
      y              += (glyph)->advance_y * scale; \
   } while (0)
#define FONT_LAYOUT_LINE_END() \
   do \
   { \
      int count; \
      if (!line_ok) \
         break; \
      count = v - wiiu->vertex_cache.v - wiiu->vertex_cache.current; \
      if (!count || !gx2_font_prepare_texture(font)) \
         break; \
      gx2_font_invalidate_sprites(wiiu, count); \
      GX2SetPixelTexture(&font->texture, \
            sprite_shader.ps.samplerVars[0].location); \
      GX2SetVertexUniformBlock(sprite_shader.vs.uniformBlocks[1].offset, \
            sprite_shader.vs.uniformBlocks[1].size, \
            font->ubo_tex); \
      GX2DrawEx(GX2_PRIMITIVE_MODE_POINTS, count, \
            wiiu->vertex_cache.current, 1); \
      GX2SetVertexUniformBlock(sprite_shader.vs.uniformBlocks[1].offset, \
            sprite_shader.vs.uniformBlocks[1].size, \
            wiiu->ubo_tex); \
      wiiu->vertex_cache.current = v - wiiu->vertex_cache.v; \
   } while (0)
#include "../font_layout.h"
}

static void gx2_font_render_msg(
      void *userdata,
      void* data,
      const char* msg, size_t msg_len,
      const struct font_params *params)
{
   font_params_resolved_t rp;
   float x, y, scale, drop_mod, drop_alpha;
   int drop_x, drop_y;
   enum text_alignment text_align;
   unsigned color, r, g, b, alpha;
   wiiu_video_t *wiiu         = (wiiu_video_t*)userdata;
   gx2_font_t *font           = (gx2_font_t*)data;
   unsigned width             = VIDEO_SCALE_W(wiiu->vp.full_dims);
   unsigned height            = VIDEO_SCALE_H(wiiu->vp.full_dims);

   if (!font || !wiiu || !msg || !*msg)
      return;

   /* Asked for before anything is laid out: when it has grown, an image
    * of its size takes the old one's place */
   if (font->font_driver && font->font_data)
   {
      font->atlas = font->font_driver->get_atlas(font->font_data);
      if (     font->texture.surface.image
            && font->retired_count + 2 <= sizeof(font->retired)
               / sizeof(font->retired[0])
            && (   font->texture.surface.width  != font->atlas->width
                || font->texture.surface.height != font->atlas->height))
         gx2_font_make_texture(font);
   }

   font_driver_resolve_params(params, &rp);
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
   /* The caller's colour as packed; the message colour in the
    * Wii U's own order */
   color      = params ? params->color : COLOR_RGBA(r, g, b, alpha);


   if (drop_x || drop_y)
   {
      unsigned r_dark         = r * drop_mod;
      unsigned g_dark         = g * drop_mod;
      unsigned b_dark         = b * drop_mod;
      unsigned alpha_dark     = alpha * drop_alpha;
      unsigned color_dark     = COLOR_RGBA(r_dark, g_dark, b_dark, alpha_dark);
      gx2_font_render_message(wiiu, font, msg, msg_len, scale, color_dark,
            x + scale * drop_x / width, y +
            scale * drop_y / height, width, height, text_align);
   }

   gx2_font_render_message(wiiu, font, msg, msg_len, scale,
         color, x, y, width, height, text_align);
}

static const struct font_glyph* gx2_font_get_glyph(void* data, uint32_t code)
{
   gx2_font_t* font = (gx2_font_t*)data;
   if (font && font->font_driver)
      return font->font_driver->get_glyph((void*)font->font_data, code);
   return NULL;
}

static bool gx2_font_get_line_metrics(void* data, struct font_line_metrics **metrics)
{
   gx2_font_t* font = (gx2_font_t*)data;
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

static void gx2_set_tex_coords(frame_vertex_t *v,
      GX2Texture *texture, float u0, float v0,
      float u1, float v1,
      unsigned rotation)
{
   v[0].coord.u = u0 / texture->surface.width;
   v[0].coord.v = v0 / texture->surface.height;
   v[1].coord.u = u1 / texture->surface.width;
   v[1].coord.v = v0 / texture->surface.height;
   v[2].coord.u = u1 / texture->surface.width;
   v[2].coord.v = v1 / texture->surface.height;
   v[3].coord.u = u0 / texture->surface.width;
   v[3].coord.v = v1 / texture->surface.height;
   GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, v, 4 * sizeof(*v));
}

static void gx2_set_projection(wiiu_video_t *wiiu)
{
   GX2_mat4x4 *mvp = wiiu->ubo_mvp;
   float cosine, sine;
   video_mvp_quarter_turn(wiiu->rotation, &cosine, &sine);

   /* Rotate the Y-flipped unit projection, flattening Z. A float *
    * would lose GX2's scalar storage order on PowerPC. */
   memset(mvp, 0, sizeof(*mvp));
   mvp->data[0]  = 2.0f * cosine;
   mvp->data[1]  = 2.0f * sine;
   mvp->data[4]  = 2.0f * sine;
   mvp->data[5]  = -2.0f * cosine;
   mvp->data[12] = -cosine - sine;
   mvp->data[13] = cosine - sine;
   mvp->data[15] = 1.0f;
   GX2Invalidate(GX2_INVALIDATE_MODE_CPU_UNIFORM_BLOCK, wiiu->ubo_mvp, sizeof(*wiiu->ubo_mvp));
}

static void gx2_update_viewport(wiiu_video_t *wiiu)
{
   wiiu->vp.full_dims   = VIDEO_SCALE_PACK(wiiu->color_buffer.surface.width,
         wiiu->color_buffer.surface.height);
   video_driver_update_viewport(&wiiu->vp, wiiu->views.active,
         wiiu->keep_aspect, true);
}

static void gx2_set_aspect_ratio(void *data, unsigned aspect_ratio_idx)
{
   wiiu_video_t *wiiu  = (wiiu_video_t *)data;

   if (!wiiu)
      return;

   wiiu->keep_aspect   = true;
   wiiu->should_resize = true;
}

static uint32_t gx2_get_flags(void *data);
static void gx2_views_seed(const wiiu_video_t *wiiu);
static uintptr_t gx2_load_texture(void *video_data, void *data,
      bool threaded, enum texture_filter_type filter_type);

static void *gx2_init(const video_info_t *video)
{
   unsigned i;
   float refresh_rate              = 60.0f / 1.001f;
   u32 size                        = 0;
   u32 tmp                         = 0;
   wiiu_video_t *wiiu              = (wiiu_video_t*)calloc(1, sizeof(*wiiu));
   settings_t *settings            = config_get_ptr();
   bool prefer_drc                 = settings->bools.video_wiiu_prefer_drc;

   if (!wiiu)
      return NULL;


   /* no input driver of this driver's own: the frontend starts the
    * platform's */
   input_driver_video_window(INPUT_WINDOW_PLATFORM, NULL);

   /* video initialize */
   wiiu->cmd_buffer                = MEM2_alloc(0x400000, 0x40);
   u32 init_attributes[]           =
   {
      GX2_INIT_CMD_BUF_BASE, (u32)wiiu->cmd_buffer,
      GX2_INIT_CMD_BUF_POOL_SIZE, 0x400000,
      GX2_INIT_ARGC, 0,
      GX2_INIT_ARGV, 0,
      GX2_INIT_END
   };
   GX2Init(init_attributes);

   wiiu->rgb32                     = video->rgb32;

   /* setup scanbuffers */
   wiiu->render_mode               = gx2_render_mode_map[GX2GetSystemTVScanMode()];
   GX2CalcTVSize(wiiu->render_mode.mode, GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8,
                 GX2_BUFFERING_MODE_DOUBLE, &size, &tmp);

   wiiu->tv_scan_buffer            = MEMBucket_alloc(size, GX2_SCAN_BUFFER_ALIGNMENT);
   GX2Invalidate(GX2_INVALIDATE_MODE_CPU, wiiu->tv_scan_buffer, size);
   GX2SetTVBuffer(wiiu->tv_scan_buffer, size, wiiu->render_mode.mode,
                  GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8,
                  GX2_BUFFERING_MODE_DOUBLE);

   GX2CalcDRCSize(GX2_DRC_RENDER_MODE_SINGLE, GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8,
                  GX2_BUFFERING_MODE_DOUBLE, &size,
                  &tmp);

   wiiu->drc_scan_buffer           = MEMBucket_alloc(size, GX2_SCAN_BUFFER_ALIGNMENT);
   GX2Invalidate(GX2_INVALIDATE_MODE_CPU, wiiu->drc_scan_buffer, size);
   GX2SetDRCBuffer(wiiu->drc_scan_buffer, size, GX2_DRC_RENDER_MODE_SINGLE,
                   GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8,
                   GX2_BUFFERING_MODE_DOUBLE);

   memset(&wiiu->color_buffer, 0, sizeof(GX2ColorBuffer));

   wiiu->color_buffer.surface.dim       = GX2_SURFACE_DIM_TEXTURE_2D;
   if (prefer_drc && (wiiu->render_mode.height != 480))
   {
      wiiu->color_buffer.surface.width  = 1708;
      wiiu->color_buffer.surface.height = 960;
   }
   else
   {
      wiiu->color_buffer.surface.width  = wiiu->render_mode.width;
      wiiu->color_buffer.surface.height = wiiu->render_mode.height;
   }
   wiiu->color_buffer.surface.depth     = 1;
   wiiu->color_buffer.surface.mipLevels = 1;
   wiiu->color_buffer.surface.format    = GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
   wiiu->color_buffer.surface.use       = GX2_SURFACE_USE_TEXTURE_COLOR_BUFFER_TV;
   wiiu->color_buffer.viewNumSlices     = 1;

   GX2CalcSurfaceSizeAndAlignment(&wiiu->color_buffer.surface);
   GX2InitColorBufferRegs(&wiiu->color_buffer);

   wiiu->color_buffer.surface.image     = MEM1_alloc(
         wiiu->color_buffer.surface.imageSize,
         wiiu->color_buffer.surface.alignment);
   GX2Invalidate(GX2_INVALIDATE_MODE_CPU, wiiu->color_buffer.surface.image,
                 wiiu->color_buffer.surface.imageSize);

   wiiu->ctx_state                      = (GX2ContextState *)MEM2_alloc(
         sizeof(GX2ContextState), GX2_CONTEXT_STATE_ALIGNMENT);
   GX2SetupContextStateEx(wiiu->ctx_state, GX2_TRUE);

   GX2SetContextState(wiiu->ctx_state);
   GX2SetColorBuffer(&wiiu->color_buffer, GX2_RENDER_TARGET_0);
   GX2SetViewport(0.0f, 0.0f, wiiu->color_buffer.surface.width, wiiu->color_buffer.surface.height,
                  0.0f, 1.0f);
   GX2SetScissor(0, 0, wiiu->color_buffer.surface.width, wiiu->color_buffer.surface.height);
   GX2SetDepthOnlyControl(GX2_DISABLE, GX2_DISABLE, GX2_COMPARE_FUNC_ALWAYS);
   GX2SetColorControl(GX2_LOGIC_OP_COPY, 1, GX2_DISABLE, GX2_ENABLE);
   GX2SetBlendControl(GX2_RENDER_TARGET_0, GX2_BLEND_MODE_SRC_ALPHA, GX2_BLEND_MODE_INV_SRC_ALPHA,
                      GX2_BLEND_COMBINE_MODE_ADD,
                      GX2_ENABLE,          GX2_BLEND_MODE_SRC_ALPHA, GX2_BLEND_MODE_INV_SRC_ALPHA,
                      GX2_BLEND_COMBINE_MODE_ADD);
   GX2SetCullOnlyControl(GX2_FRONT_FACE_CCW, GX2_DISABLE, GX2_DISABLE);

   GX2InitShader(&frame_shader);
   GX2InitShader(&tex_shader);
   GX2InitShader(&sprite_shader);
   GX2InitShader(&ribbon_simple_shader);
   GX2InitShader(&ribbon_shader);
   GX2InitShader(&ribbon_stars_shader);
   GX2InitShader(&bokeh_shader);
   GX2InitShader(&snow_shader);
   GX2InitShader(&snow_simple_shader);
   GX2InitShader(&snowflake_shader);

   GX2SetShader(&frame_shader);

   wiiu->ubo_vp                       = MEM1_alloc(sizeof(*wiiu->ubo_vp), GX2_UNIFORM_BLOCK_ALIGNMENT);
   wiiu->ubo_vp->width                = wiiu->color_buffer.surface.width;
   wiiu->ubo_vp->height               = wiiu->color_buffer.surface.height;
   GX2Invalidate(GX2_INVALIDATE_MODE_CPU_UNIFORM_BLOCK, wiiu->ubo_vp, sizeof(*wiiu->ubo_vp));

   wiiu->ubo_tex                      = MEM1_alloc(sizeof(*wiiu->ubo_tex), GX2_UNIFORM_BLOCK_ALIGNMENT);
   wiiu->ubo_tex->width               = 1.0;
   wiiu->ubo_tex->height              = 1.0;
   GX2Invalidate(GX2_INVALIDATE_MODE_CPU_UNIFORM_BLOCK, wiiu->ubo_tex, sizeof(*wiiu->ubo_tex));

   wiiu->ubo_mvp                      = MEM1_alloc(sizeof(*wiiu->ubo_mvp), GX2_UNIFORM_BLOCK_ALIGNMENT);
   gx2_set_projection(wiiu);

   wiiu->input_ring_buffer_size       = GX2CalcGeometryShaderInputRingBufferSize(
                                     sprite_shader.vs.ringItemSize);
   wiiu->output_ring_buffer_size      = GX2CalcGeometryShaderOutputRingBufferSize(
                                      sprite_shader.gs.ringItemSize);
   wiiu->input_ring_buffer            = MEM1_alloc(wiiu->input_ring_buffer_size, 0x1000);
   wiiu->output_ring_buffer           = MEM1_alloc(wiiu->output_ring_buffer_size, 0x1000);

   /* init menu texture */
   memset(&wiiu->menu.texture, 0, sizeof(GX2Texture));
   wiiu->menu.texture.surface.width    = 512;
   wiiu->menu.texture.surface.height   = 512;
   wiiu->menu.texture.surface.depth    = 1;
   wiiu->menu.texture.surface.dim      = GX2_SURFACE_DIM_TEXTURE_2D;
   wiiu->menu.texture.surface.format   = GX2_SURFACE_FORMAT_UNORM_R4_G4_B4_A4;
   wiiu->menu.texture.surface.tileMode = GX2_TILE_MODE_LINEAR_ALIGNED;
   wiiu->menu.texture.viewNumSlices    = 1;
   /* Presumably an endian thing. RGBA, but swap R and G, then B and A. */
   wiiu->menu.texture.compMap          = GX2_COMP_SEL(_G, _R, _A, _B);
   GX2CalcSurfaceSizeAndAlignment(&wiiu->menu.texture.surface);
   GX2InitTextureRegs(&wiiu->menu.texture);

   wiiu->menu.texture.surface.image    = MEM2_alloc(wiiu->menu.texture.surface.imageSize,
         wiiu->menu.texture.surface.alignment);

   memset(wiiu->menu.texture.surface.image, 0x0, wiiu->menu.texture.surface.imageSize);
   GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, wiiu->menu.texture.surface.image,
                 wiiu->menu.texture.surface.imageSize);

   {
      static const uint32_t white = 0xffffffffu;
      struct texture_image image;
      memset(&image, 0, sizeof(image));
      image.pixels        = (uint32_t*)&white;
      image.width         = 1;
      image.height        = 1;
      wiiu->white_texture = (GX2Texture*)gx2_load_texture(wiiu, &image,
            false, TEXTURE_FILTER_NEAREST);
   }

   wiiu->v                             = MEM2_alloc(
         4 * sizeof(*wiiu->v), GX2_VERTEX_BUFFER_ALIGNMENT);

   wiiu->v[0].pos.x                    = 0.0f;
   wiiu->v[0].pos.y                    = 0.0f;
   wiiu->v[1].pos.x                    = 1.0f;
   wiiu->v[1].pos.y                    = 0.0f;
   wiiu->v[2].pos.x                    = 1.0f;
   wiiu->v[2].pos.y                    = 1.0f;
   wiiu->v[3].pos.x                    = 0.0f;
   wiiu->v[3].pos.y                    = 1.0f;
   GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, wiiu->v, 4 * sizeof(*wiiu->v));

   gx2_set_tex_coords(wiiu->v, &wiiu->texture, 0, 0,
                       wiiu->texture.surface.width, wiiu->texture.surface.height, wiiu->rotation);

   GX2SetAttribBuffer(0, 4 * sizeof(*wiiu->v), sizeof(*wiiu->v), wiiu->v);

   wiiu->menu.v = MEM2_alloc(4 * sizeof(*wiiu->menu.v), GX2_VERTEX_BUFFER_ALIGNMENT);
   wiiu->menu.v->pos.x                 = 0.0f;
   wiiu->menu.v->pos.y                 = 0.0f;
   wiiu->menu.v->pos.width             = wiiu->color_buffer.surface.width;
   wiiu->menu.v->pos.height            = wiiu->color_buffer.surface.height;
   wiiu->menu.v->coord.u               = 0.0f;
   wiiu->menu.v->coord.v               = 0.0f;
   wiiu->menu.v->coord.width           = 1.0f;
   wiiu->menu.v->coord.height          = 1.0f;
   wiiu->menu.v->color                 = 0xFFFFFFFF;
   GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, wiiu->menu.v, 4 * sizeof(*wiiu->menu.v));

   wiiu->vertex_cache.size             = 0x1000;
   wiiu->vertex_cache.current          = 0;
   wiiu->vertex_cache.v                = MEM2_alloc(wiiu->vertex_cache.size
         * sizeof(*wiiu->vertex_cache.v), GX2_VERTEX_BUFFER_ALIGNMENT);

   wiiu->vertex_cache_tex.size         = 0x4000;
   wiiu->vertex_cache_tex.current      = 0;
   wiiu->vertex_cache_tex.v            = MEM2_alloc(wiiu->vertex_cache_tex.size
         * sizeof(*wiiu->vertex_cache_tex.v), GX2_VERTEX_BUFFER_ALIGNMENT);

   /* Initialize samplers */
   for (i = 0; i < RARCH_WRAP_MAX; i++)
   {
      switch (i)
      {
         case RARCH_WRAP_BORDER:
            GX2InitSampler(&wiiu->sampler_nearest[i],
                  GX2_TEX_CLAMP_MODE_CLAMP_BORDER,
                  GX2_TEX_XY_FILTER_MODE_POINT);
            GX2InitSampler(&wiiu->sampler_linear[i],
                  GX2_TEX_CLAMP_MODE_CLAMP_BORDER,
                  GX2_TEX_XY_FILTER_MODE_LINEAR);
            break;

         case RARCH_WRAP_EDGE:
            GX2InitSampler(&wiiu->sampler_nearest[i],
                  GX2_TEX_CLAMP_MODE_CLAMP,
                  GX2_TEX_XY_FILTER_MODE_POINT);
            GX2InitSampler(&wiiu->sampler_linear[i],
                  GX2_TEX_CLAMP_MODE_CLAMP,
                  GX2_TEX_XY_FILTER_MODE_LINEAR);
            break;

         case RARCH_WRAP_REPEAT:
            GX2InitSampler(&wiiu->sampler_nearest[i],
                  GX2_TEX_CLAMP_MODE_WRAP,
                  GX2_TEX_XY_FILTER_MODE_POINT);
            GX2InitSampler(&wiiu->sampler_linear[i],
                  GX2_TEX_CLAMP_MODE_WRAP,
                  GX2_TEX_XY_FILTER_MODE_LINEAR);
            break;

         case RARCH_WRAP_MIRRORED_REPEAT:
            GX2InitSampler(&wiiu->sampler_nearest[i],
                  GX2_TEX_CLAMP_MODE_MIRROR,
                  GX2_TEX_XY_FILTER_MODE_POINT);
            GX2InitSampler(&wiiu->sampler_linear[i],
                  GX2_TEX_CLAMP_MODE_MIRROR,
                  GX2_TEX_XY_FILTER_MODE_LINEAR);
            break;
      }
   }

   /* set Texture and Sampler */
   GX2SetPixelTexture(&wiiu->texture, frame_shader.ps.samplerVars[0].location);
   GX2SetPixelSampler(&wiiu->sampler_linear[RARCH_WRAP_DEFAULT],
                      frame_shader.ps.samplerVars[0].location);

   /* clear leftover image */
   GX2ClearColor(&wiiu->color_buffer, 0.0f, 0.0f, 0.0f, 1.0f);
   GX2CopyColorBufferToScanBuffer(&wiiu->color_buffer, GX2_SCAN_TARGET_DRC);
   GX2CopyColorBufferToScanBuffer(&wiiu->color_buffer, GX2_SCAN_TARGET_TV);

   GX2SwapScanBuffers();
   GX2Flush();
   GX2WaitForVsync();

   GX2SetTVEnable(GX2_ENABLE);
   GX2SetDRCEnable(GX2_ENABLE);

   wiiu->keep_aspect       = true;
   wiiu->should_resize     = true;
   wiiu->smooth            = video->smooth;
   wiiu->vsync             = video->vsync;
   GX2SetSwapInterval(!!video->vsync);

   wiiu->vp.pos            = VIDEO_POS_PACK(0, 0);

   if (wiiu->render_mode.height != 480 && prefer_drc)
   {
      wiiu->vp.dims        = VIDEO_SCALE_PACK(1708, 960);
      wiiu->vp.full_dims   = VIDEO_SCALE_PACK(1708, 960);
   }
   else
   {
      wiiu->vp.dims        = VIDEO_SCALE_PACK(wiiu->render_mode.width,
            wiiu->render_mode.height);
      wiiu->vp.full_dims   = VIDEO_SCALE_PACK(wiiu->render_mode.width,
            wiiu->render_mode.height);
   }

   video_driver_set_output_dims(wiiu->vp.dims);

   driver_ctl(RARCH_DRIVER_CTL_SET_REFRESH_RATE, &refresh_rate);


   {
      enum rarch_shader_type type;
      const char *shader_preset   = NULL;

      gx2_fake_context.get_flags = gx2_get_flags;

      video_context_driver_set(&gx2_fake_context);

      shader_preset               = video_shader_get_current_shader_preset();
      type                        = video_shader_parse_type(shader_preset);
      gx2_set_shader(wiiu, type, shader_preset);
   }
   gx2_views_seed(wiiu);
   video_driver_views_publish_caps(VIDEO_VIEWS_CAP_ROTATION);

   return wiiu;
}

#ifdef HAVE_OVERLAY
static void gx2_overlay_tex_geom(void *data, unsigned image,
                                 float x, float y, float w, float h)
{
   wiiu_video_t            *gx2 = (wiiu_video_t *)data;
   struct gx2_overlay_data *o = NULL;

   if (gx2 && gx2->overlay && image < gx2->overlays)
      o = (struct gx2_overlay_data *)&gx2->overlay[image];

   if (!o)
      return;

   o->v.coord.u = x;
   o->v.coord.v = y;
   o->v.coord.width = w;
   o->v.coord.height = h;
   GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, &o->v, sizeof(o->v));
}

static void gx2_overlay_vertex_geom(void *data, unsigned image,
                                    float x, float y, float w, float h)
{
   wiiu_video_t            *gx2 = (wiiu_video_t *)data;
   struct gx2_overlay_data *o = NULL;

   if (gx2 && gx2->overlay && image < gx2->overlays)
      o = (struct gx2_overlay_data *)&gx2->overlay[image];

   if (!o)
      return;

   o->v.pos.x      = x * gx2->color_buffer.surface.width;
   o->v.pos.y      = y * gx2->color_buffer.surface.height;
   o->v.pos.width  = w * gx2->color_buffer.surface.width;
   o->v.pos.height = h * gx2->color_buffer.surface.height;

   GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, &o->v, sizeof(o->v));
}

static void gx2_free_overlay(wiiu_video_t *gx2)
{
   unsigned i;

   if (!gx2->overlay_borrowed)
      for (i = 0; i < gx2->overlays; i++)
         MEM2_free(gx2->overlay[i].tex.surface.image);

   free(gx2->overlay);
   gx2->overlay          = NULL;
   gx2->overlays         = 0;
   gx2->overlay_borrowed = false;

}

static bool gx2_overlay_load(void *data,
                             const void *image_data, unsigned num_images)
{
   unsigned i, j;
   wiiu_video_t *gx2 = (wiiu_video_t *)data;
   const struct texture_image *images = (const struct texture_image *)image_data;

   gx2_free_overlay(gx2);
   gx2->overlay = (struct gx2_overlay_data *)calloc(num_images, sizeof(*gx2->overlay));

   if (!gx2->overlay)
      return false;

   gx2->overlays = num_images;

   for (i = 0; i < num_images; i++)
   {
      struct gx2_overlay_data *o = (struct gx2_overlay_data *)&gx2->overlay[i];

      memset(&o->tex, 0, sizeof(GX2Texture));
      o->tex.surface.width    = images[i].width;
      o->tex.surface.height   = images[i].height;
      o->tex.surface.depth    = 1;
      o->tex.surface.dim      = GX2_SURFACE_DIM_TEXTURE_2D;
      o->tex.surface.format   = GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
      o->tex.surface.tileMode = GX2_TILE_MODE_LINEAR_ALIGNED;
      o->tex.viewNumSlices    = 1;
      o->tex.compMap          = GX2_COMP_SEL(_G, _B, _A, _R);
      GX2CalcSurfaceSizeAndAlignment(&o->tex.surface);
      GX2InitTextureRegs(&o->tex);

      o->tex.surface.image = MEM2_alloc(o->tex.surface.imageSize,
                                        o->tex.surface.alignment);

      for (j = 0; (j < images[i].height) && (j < o->tex.surface.height); j++)
         memcpy((uint32_t *)o->tex.surface.image + (j * o->tex.surface.pitch),
                images[i].pixels + (j * images[i].width), images[i].width * sizeof(images[i].pixels));

      GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE,  o->tex.surface.image,  o->tex.surface.imageSize);

      /* Default. Stretch to whole screen. */
      gx2_overlay_tex_geom(gx2, i, 0, 0, 1, 1);
      gx2_overlay_vertex_geom(gx2, i, 0, 0, 1, 1);
      gx2->overlay[i].alpha_mod = 1.0f;
      gx2->overlay[i].v.color   = 0xFFFFFFFF;

      GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, &o->v, sizeof(o->v));

   }

   return true;
}

/* A page of the pack's textures: gx2_load_texture's, drawn from a
 * copy of each GX2Texture, uploaded once for every page */
static bool gx2_overlay_load_textures(void *data,
      const uintptr_t *textures, unsigned num_textures)
{
   unsigned i;
   wiiu_video_t *gx2 = (wiiu_video_t *)data;

   if (!gx2)
      return false;

   gx2_free_overlay(gx2);
   if (!num_textures)
      return true;
   if (!(gx2->overlay = (struct gx2_overlay_data *)calloc(num_textures,
         sizeof(*gx2->overlay))))
      return false;
   gx2->overlays         = num_textures;
   gx2->overlay_borrowed = true;

   for (i = 0; i < num_textures; i++)
   {
      struct gx2_overlay_data *o = &gx2->overlay[i];

      if (!textures[i])
         continue;
      o->tex = *(const GX2Texture*)textures[i];

      /* Default. Stretch to whole screen. */
      gx2_overlay_tex_geom(gx2, i, 0, 0, 1, 1);
      gx2_overlay_vertex_geom(gx2, i, 0, 0, 1, 1);
      o->alpha_mod = 1.0f;
      o->v.color   = 0xFFFFFFFF;

      GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, &o->v, sizeof(o->v));
   }

   return true;
}

static void gx2_overlay_enable(void *data, bool state)
{
   wiiu_video_t *gx2 = (wiiu_video_t *)data;
   gx2->overlay_enable = state;
}

static void gx2_overlay_full_screen(void *data, bool enable)
{
   wiiu_video_t *gx2 = (wiiu_video_t *)data;
   gx2->overlay_full_screen = enable;
}

static void gx2_overlay_set_alpha(void *data, unsigned image, float mod)
{
   wiiu_video_t *gx2 = (wiiu_video_t *)data;

   /* Called whenever the frontend likes, not only after a load that
    * worked: no page is a NULL array, and an index off the end of the
    * page is off the end of the allocation. */
   if (gx2 && gx2->overlay && image < gx2->overlays)
   {
      gx2->overlay[image].alpha_mod = mod;
      gx2->overlay[image].v.color = COLOR_RGBA(0xFF, 0xFF, 0xFF, VIDEO_ALPHA_BYTE(gx2->overlay[image].alpha_mod));
      GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, &gx2->overlay[image].v,
                    sizeof(gx2->overlay[image].v));
   }
}

static void gx2_render_overlay(void *data)
{
   unsigned i;

   wiiu_video_t *gx2 = (wiiu_video_t *)data;

   for (i = 0; i < gx2->overlays; i++)
   {
      if (!gx2->overlay[i].tex.surface.image)
         continue;

      GX2SetAttribBuffer(0, sizeof(gx2->overlay[i].v), sizeof(gx2->overlay[i].v), &gx2->overlay[i].v);

      GX2SetPixelTexture(&gx2->overlay[i].tex, sprite_shader.ps.samplerVars[0].location);
      GX2SetPixelSampler(&gx2->sampler_linear[RARCH_WRAP_EDGE], sprite_shader.ps.samplerVars[0].location);

      GX2DrawEx(GX2_PRIMITIVE_MODE_POINTS, 1, 0, 1);

   }

}

static void gx2_overlay_secondary_display(void *data, bool secondary)
{
   ((wiiu_video_t*)data)->overlay_secondary = secondary;
}

static const video_overlay_interface_t gx2_overlay_interface =
{
   gx2_overlay_enable,
   gx2_overlay_load,
   gx2_overlay_load_textures,
   gx2_overlay_tex_geom,
   gx2_overlay_vertex_geom,
   gx2_overlay_full_screen,
   gx2_overlay_set_alpha,
   gx2_overlay_secondary_display,
};

static void gx2_get_overlay_interface(void *data,
		const video_overlay_interface_t **iface)
{
   *iface = &gx2_overlay_interface;
}
#endif


/*
 * VIEWS
 *
 * A core's first screen goes to the TV and the screens after it to the
 * GamePad, which then has a colour buffer of its own; with the GamePad
 * preferred, or a map of one screen, the GamePad shows the TV's. Each
 * view is a quad sampling the frame's texture, laid out per display by
 * the user's aspect, scaling and rotation settings. The views are laid
 * out flat: these displays show one eye.
 */

#define GX2_VIEWS_DRC_WIDTH  854
#define GX2_VIEWS_DRC_HEIGHT 480

enum
{
   GX2_VIEWS_TV = 0,
   GX2_VIEWS_DRC
};

/* For get_flags, which has no driver: a map is drawn whole: the last
 * frame's, or with none what one would get */
static retro_atomic_int_t gx2_views_fallback;

/* Where the GamePad's touches land, for the input driver */
static video_views_touch_t gx2_views_touch_map;
/* A controller-only DRC has no core content beneath the overlay.
 * Input runs on the app thread even with threaded video. */
static retro_atomic_int_t gx2_gamepad_output;
static retro_atomic_int_t gx2_gamepad_present;

void gx2_overlay_gamepad_connected(bool connected)
{
   retro_atomic_store_release_int(&gx2_gamepad_present, connected ? 1 : 0);
}

bool gx2_overlay_uses_gamepad(void)
{
   return retro_atomic_load_acquire_int(&gx2_gamepad_output) != 0;
}

bool gx2_overlay_controller_only(void)
{
   return retro_atomic_load_acquire_int(&gx2_gamepad_output) == 2;
}

bool gx2_views_touch(int16_t x, int16_t y, int16_t *res_x, int16_t *res_y)
{
   return video_views_touch_point(&gx2_views_touch_map, x, y, res_x, res_y);
}

bool gx2_views_touch_no_input(int16_t x, int16_t y)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   long w = (long)VIDEO_SCALE_W(video_st->views_frame_dims);
   long h = (long)VIDEO_SCALE_H(video_st->views_frame_dims);
   long px, py;
   if (!video_st->views_fallback)
      return false;
   px = ((long)x + 0x7fff) * w / 0xfffe;
   py = ((long)y + 0x7fff) * h / 0xfffe;
   return video_views_point_no_input(&video_st->views_core,
         (int)(px < w ? px : w - 1), (int)(py < h ? py : h - 1));
}

/* The GamePad's colour buffer, made on first use */
static bool gx2_views_drc_make(wiiu_video_t *wiiu)
{
   GX2ColorBuffer *cb = &wiiu->views.drc;
   if (cb->surface.image)
      return true;
   memset(cb, 0, sizeof(*cb));
   cb->surface.dim       = GX2_SURFACE_DIM_TEXTURE_2D;
   cb->surface.width     = GX2_VIEWS_DRC_WIDTH;
   cb->surface.height    = GX2_VIEWS_DRC_HEIGHT;
   cb->surface.depth     = 1;
   cb->surface.mipLevels = 1;
   cb->surface.format    = GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
   cb->surface.use       = GX2_SURFACE_USE_TEXTURE
                         | GX2_SURFACE_USE_COLOR_BUFFER;
   cb->viewNumSlices     = 1;
   GX2CalcSurfaceSizeAndAlignment(&cb->surface);
   GX2InitColorBufferRegs(cb);
   wiiu->views.drc_mem1  = true;
   if (!(cb->surface.image = MEM1_alloc(cb->surface.imageSize,
               cb->surface.alignment)))
   {
      wiiu->views.drc_mem1 = false;
      cb->surface.image    = MEM2_alloc(cb->surface.imageSize,
            cb->surface.alignment);
   }
   if (!cb->surface.image)
      return false;
   GX2Invalidate(GX2_INVALIDATE_MODE_CPU, cb->surface.image,
         cb->surface.imageSize);
   return true;
}

static void gx2_views_drc_free(wiiu_video_t *wiiu)
{
   if (!wiiu->views.drc.surface.image)
      return;
   if (wiiu->views.drc_mem1)
      MEM1_free(wiiu->views.drc.surface.image);
   else
      MEM2_free(wiiu->views.drc.surface.image);
   wiiu->views.drc.surface.image = NULL;
}

/* The screens of @roots of @map and their insets laid out on display
 * @d of size @dims by @settings, a quad each; published for touches
 * when the GamePad shows it (@touch) */
static void gx2_views_place(wiiu_video_t *wiiu, const video_views_map_t *map,
      const video_views_layout_settings_t *settings, unsigned roots,
      unsigned dims, unsigned d, bool touch)
{
   unsigned i;
   video_views_map_t sub;
   video_views_layout_t layout;
   unsigned index[RETRO_VIDEO_VIEWS_MAX];
   frame_vertex_t *v = wiiu->views.v + d * VIDEO_VIEWS_MAX_SHOWN * 4;
   GX2Surface *tex   = &wiiu->texture.surface;

   wiiu->views.count[d] = 0;
   wiiu->views.blank[d] = 0;
   if (!video_views_select_screens(map, roots, &sub, index))
   {
      if (touch)
         video_views_touch_publish(&gx2_views_touch_map, NULL, NULL, NULL,
               0, 0);
      return;
   }
   /* The custom viewport is the TV's */
   video_driver_views_layout_flat(&sub, settings, dims, d == GX2_VIEWS_TV,
         &layout);
   for (i = 0; i < layout.num_placements
         && wiiu->views.count[d] < VIDEO_VIEWS_MAX_SHOWN; i++)
   {
      frame_vertex_t *q;
      const video_views_placement_t *p  = &layout.placements[i];
      const struct retro_video_view *rv = &map->views[index[p->view]];
      unsigned x = wiiu->frame_x + rv->x;
      unsigned y = wiiu->frame_y + rv->y;
      float u0 = (float)x / tex->width;
      float v0 = (float)y / tex->height;
      float u1 = (float)(x + rv->width)  / tex->width;
      float v1 = (float)(y + rv->height) / tex->height;
      float cu[4], cv[4];
      unsigned c, turn;
      if (p->flags & VIDEO_VIEWS_PLACEMENT_BLANK)
      {
         if (!(p->flags & VIDEO_VIEWS_PLACEMENT_INSET))
            continue;
         wiiu->views.blank[d] |= 1u << wiiu->views.count[d];
      }
      wiiu->views.dst[d][wiiu->views.count[d]] = p->dst;
      q            = v + wiiu->views.count[d]++ * 4;
      q[0].pos.x   = 0.0f; q[0].pos.y   = 0.0f;
      q[1].pos.x   = 1.0f; q[1].pos.y   = 0.0f;
      q[2].pos.x   = 1.0f; q[2].pos.y   = 1.0f;
      q[3].pos.x   = 0.0f; q[3].pos.y   = 1.0f;
      /* ubo_mvp already turns by wiiu->rotation */
      cu[0] = u0; cu[1] = u1; cu[2] = u1; cu[3] = u0;
      cv[0] = v0; cv[1] = v0; cv[2] = v1; cv[3] = v1;
      turn  = layout.turn & 3u;
      for (c = 0; c < 4; c++)
      {
         q[c].coord.u = cu[(c + turn) & 3u];
         q[c].coord.v = cv[(c + turn) & 3u];
      }
   }
   GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, v,
         wiiu->views.count[d] * 4 * sizeof(*v));
   if (touch)
      video_views_touch_publish(&gx2_views_touch_map, map, &layout, index,
            dims, wiiu->views.frame_dims);
}

/* Without a map, whether one would be drawn whole: under a preset, or
 * once the views' vertices could not be had */
static bool gx2_views_whole(const wiiu_video_t *wiiu)
{
   return wiiu->shader_preset || wiiu->views.failed;
}

/* Read before the first frame */
static void gx2_views_seed(const wiiu_video_t *wiiu)
{
   retro_atomic_store_release_int(&gx2_views_fallback,
         gx2_views_whole(wiiu) ? 1 : 0);
}

/* Whether this frame draws its views: no preset, and the map fits the
 * frame. Sets views.split, the GamePad taking every place but the first
 * screen's. */
static bool gx2_views_setup(wiiu_video_t *wiiu,
      const video_views_map_t *map, bool prefer_drc, bool secondary)
{
   bool views = map->num_views
      && !wiiu->shader_preset
      && video_views_fit_frame(map, wiiu->views.frame_dims);
   bool split;

   if (views && !wiiu->views.v)
   {
      wiiu->views.v = (frame_vertex_t*)MEM2_alloc(2 * VIDEO_VIEWS_MAX_SHOWN
            * 4 * sizeof(frame_vertex_t), GX2_VERTEX_BUFFER_ALIGNMENT);
      views         = wiiu->views.v != NULL;
      wiiu->views.failed = !views;
   }
   split = views && !prefer_drc && map->num_screens > 1
      && gx2_views_drc_make(wiiu);
   if (!split)
   {
      if (secondary)
         gx2_views_drc_make(wiiu);
      else
         gx2_views_drc_free(wiiu);
   }
   wiiu->views.split = split;
   if (views != wiiu->views.active)
   {
      wiiu->views.active  = views;
      /* The viewport is the whole display while views draw. */
      wiiu->should_resize = true;
      if (!views)
         video_views_touch_publish(&gx2_views_touch_map, map, NULL, NULL,
               0, 0);
   }
   /* Without a map, what one would get */
   retro_atomic_store_release_int(&gx2_views_fallback,
         (map->num_views ? !views : gx2_views_whole(wiiu)) ? 1 : 0);
   if (views && !wiiu->views.direct_seen)
   {
      wiiu->views.direct_seen = true;
      RARCH_LOG("[GX2] Views drawn straight from the frame.\n");
   }
   return views;
}

/* Draws display @d's quads into @cb with the frame shader bound */
static void gx2_views_draw(wiiu_video_t *wiiu, unsigned d)
{
   unsigned i;
   frame_vertex_t *v = wiiu->views.v + d * VIDEO_VIEWS_MAX_SHOWN * 4;
   for (i = 0; i < wiiu->views.count[d]; i++)
   {
      const video_views_rect_t *r = &wiiu->views.dst[d][i];
      bool blank                  = (wiiu->views.blank[d] >> i) & 1;
      GX2SetAttribBuffer(0, 4 * sizeof(*v), sizeof(*v), v + i * 4);
      GX2SetViewport(VIDEO_POS_X(r->pos), VIDEO_POS_Y(r->pos),
            VIDEO_SCALE_W(r->dims), VIDEO_SCALE_H(r->dims), 0.0f, 1.0f);
      /* Black whatever the texture holds: the blend drops both sides */
      if (blank)
         GX2SetBlendControl(GX2_RENDER_TARGET_0, GX2_BLEND_MODE_ZERO,
               GX2_BLEND_MODE_ZERO, GX2_BLEND_COMBINE_MODE_ADD,
               GX2_ENABLE, GX2_BLEND_MODE_ONE, GX2_BLEND_MODE_ZERO,
               GX2_BLEND_COMBINE_MODE_ADD);
      GX2DrawEx(GX2_PRIMITIVE_MODE_QUADS, 4, 0, 1);
      if (blank)
         GX2SetBlendControl(GX2_RENDER_TARGET_0, GX2_BLEND_MODE_SRC_ALPHA,
               GX2_BLEND_MODE_INV_SRC_ALPHA, GX2_BLEND_COMBINE_MODE_ADD,
               GX2_ENABLE, GX2_BLEND_MODE_SRC_ALPHA,
               GX2_BLEND_MODE_INV_SRC_ALPHA, GX2_BLEND_COMBINE_MODE_ADD);
   }
}

static void gx2_free(void *data)
{
   wiiu_video_t *wiiu = (wiiu_video_t *) data;

   if (!wiiu)
      return;

   /* clear leftover image */
   GX2ClearColor(&wiiu->color_buffer, 0.0f, 0.0f, 0.0f, 1.0f);
   GX2CopyColorBufferToScanBuffer(&wiiu->color_buffer, GX2_SCAN_TARGET_DRC);
   GX2CopyColorBufferToScanBuffer(&wiiu->color_buffer, GX2_SCAN_TARGET_TV);

   GX2SwapScanBuffers();
   GX2Flush();
   GX2DrawDone();
   GX2WaitForVsync();
   GX2Shutdown();

   GX2SetTVEnable(GX2_DISABLE);
   GX2SetDRCEnable(GX2_DISABLE);

   GX2DestroyShader(&frame_shader);
   MEM2_free(wiiu->bloom.v);
   MEM2_free(wiiu->bloom.mvp);
   MEM2_free(wiiu->bloom.ps.program);
   MEM2_free(wiiu->bloom.tex[0].surface.image);
   MEM2_free(wiiu->bloom.tex[1].surface.image);
   MEM2_free(wiiu->blur.tex[0].surface.image);
   MEM2_free(wiiu->blur.tex[1].surface.image);
   MEM2_free(wiiu->blur.tex[2].surface.image);
   GX2DestroyShader(&tex_shader);
   GX2DestroyShader(&sprite_shader);
   GX2DestroyShader(&ribbon_simple_shader);
   GX2DestroyShader(&ribbon_shader);
   GX2DestroyShader(&ribbon_stars_shader);
   GX2DestroyShader(&bokeh_shader);
   GX2DestroyShader(&snow_shader);
   GX2DestroyShader(&snow_simple_shader);
   GX2DestroyShader(&snowflake_shader);

   if (wiiu->shader_preset)
      gx2_free_shader_preset(wiiu);

#ifdef HAVE_OVERLAY
   gx2_free_overlay(wiiu);
#endif

   retro_atomic_store_release_int(&gx2_gamepad_output, 0);
   video_views_touch_publish(&gx2_views_touch_map, NULL, NULL, NULL, 0, 0);
   gx2_views_drc_free(wiiu);
   if (wiiu->views.v)
      MEM2_free(wiiu->views.v);

   MEM2_free(wiiu->ctx_state);
   MEM2_free(wiiu->cmd_buffer);
   video_driver_cached_frame_retire();
   MEM2_free(wiiu->frame_image[0]);
   MEM2_free(wiiu->frame_image[1]);
   MEM2_free(wiiu->menu.texture.surface.image);
   if (wiiu->white_texture)
   {
      MEM2_free(wiiu->white_texture->surface.image);
      free(wiiu->white_texture);
   }
   MEM2_free(wiiu->v);
   MEM2_free(wiiu->menu.v);
   MEM2_free(wiiu->vertex_cache.v);
   MEM2_free(wiiu->vertex_cache_tex.v);
   MEM2_free(wiiu->menu_shader_ubo);

   MEM1_free(wiiu->color_buffer.surface.image);
   MEM1_free(wiiu->ubo_vp);
   MEM1_free(wiiu->ubo_tex);
   MEM1_free(wiiu->ubo_mvp);
   MEM1_free(wiiu->input_ring_buffer);
   MEM1_free(wiiu->output_ring_buffer);

   MEMBucket_free(wiiu->tv_scan_buffer);
   MEMBucket_free(wiiu->drc_scan_buffer);

   free(wiiu);
}

static bool wiiu_init_frame_textures(wiiu_video_t *wiiu, unsigned width, unsigned height)
{
   unsigned i;

   /* The cached frame may be a lent image */
   if (wiiu->frame_image[0] || wiiu->frame_image[1])
      video_driver_cached_frame_retire();
   MEM2_free(wiiu->frame_image[0]);
   MEM2_free(wiiu->frame_image[1]);
   wiiu->frame_image[0] = wiiu->frame_image[1] = NULL;
   wiiu->texture.surface.image = NULL;

   if (wiiu->shader_preset)
   {
      for (i = 0; i < wiiu->shader_preset->passes; i++)
      {
         if (wiiu->pass[i].mem1)
            MEM1_free(wiiu->pass[i].texture.surface.image);
         else
            MEM2_free(wiiu->pass[i].texture.surface.image);

         wiiu->pass[i].texture.surface.image = NULL;
      }
   }

   /* Initialize frame texture */
   memset(&wiiu->texture, 0, sizeof(GX2Texture));
   wiiu->texture.surface.width       = width;
   wiiu->texture.surface.height      = height;
   wiiu->texture.surface.depth       = 1;
   wiiu->texture.surface.dim         = GX2_SURFACE_DIM_TEXTURE_2D;
   wiiu->texture.surface.tileMode    = GX2_TILE_MODE_LINEAR_ALIGNED;
   wiiu->texture.viewNumSlices       = 1;

   if (wiiu->rgb32)
   {
      wiiu->texture.surface.format   = GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
      wiiu->texture.compMap          = GX2_COMP_SEL(_G, _B, _A, _1);
   }
   else
   {
      wiiu->texture.surface.format   = GX2_SURFACE_FORMAT_UNORM_R5_G6_B5;
      wiiu->texture.compMap          = GX2_COMP_SEL(_B, _G, _R, _1);
   }

   GX2CalcSurfaceSizeAndAlignment(&wiiu->texture.surface);
   GX2InitTextureRegs(&wiiu->texture);

   for (i = 0; i < 2; i++)
   {
      if (!(wiiu->frame_image[i] = MEM2_alloc(
                  wiiu->texture.surface.imageSize,
                  wiiu->texture.surface.alignment)))
         continue;
      memset(wiiu->frame_image[i], 0x0, wiiu->texture.surface.imageSize);
      GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, wiiu->frame_image[i],
            wiiu->texture.surface.imageSize);
   }
   wiiu->frame_slot            = 0;
   wiiu->texture.surface.image = wiiu->frame_image[0];

   if (wiiu->shader_preset)
   {
      /* The frame as the core made it: width and height move on with
       * each pass, and an "original" pass is sized from this instead */
      unsigned orig_width  = width;
      unsigned orig_height = height;

      for (i = 0; i < wiiu->shader_preset->passes; i++)
      {
         struct video_shader_pass *pass = &wiiu->shader_preset->pass[i];

         switch (pass->fbo.type_x)
         {
            case RARCH_SCALE_INPUT:
               width *= pass->fbo.scale_x;
               break;

            case RARCH_SCALE_VIEWPORT:
               width = VIDEO_SCALE_W(wiiu->vp.dims) * pass->fbo.scale_x;
               break;

            case RARCH_SCALE_ABSOLUTE:
               width = pass->fbo.abs_x;
               break;

            case RARCH_SCALE_ORIGINAL:
               width = orig_width * pass->fbo.scale_x;
               break;

            default:
               break;
         }

         switch (pass->fbo.type_y)
         {
            case RARCH_SCALE_INPUT:
               height *= pass->fbo.scale_y;
               break;

            case RARCH_SCALE_VIEWPORT:
               height = VIDEO_SCALE_H(wiiu->vp.dims) * pass->fbo.scale_y;
               break;

            case RARCH_SCALE_ABSOLUTE:
               height = pass->fbo.abs_y;
               break;

            case RARCH_SCALE_ORIGINAL:
               height = orig_height * pass->fbo.scale_y;
               break;

            default:
               break;
         }

         if (!width)
            width = wiiu->color_buffer.surface.width;

         if (!height)
            height = wiiu->color_buffer.surface.height;

         memset(&wiiu->pass[i].texture, 0, sizeof(wiiu->pass[i].texture));
         wiiu->pass[i].texture.surface.dim         = GX2_SURFACE_DIM_TEXTURE_2D;
         wiiu->pass[i].texture.surface.width       = width;
         wiiu->pass[i].texture.surface.height      = height;
         wiiu->pass[i].texture.surface.depth       = 1;
#if 0
         wiiu->pass[i].texture.surface.mipLevels   = 1;
#endif
         wiiu->pass[i].texture.surface.format      =
              (pass->fbo.flags & FBO_SCALE_FLAG_FP_FBO)
            ? GX2_SURFACE_FORMAT_FLOAT_R32_G32_B32_A32
            : (pass->fbo.flags & FBO_SCALE_FLAG_SRGB_FBO)
            ? GX2_SURFACE_FORMAT_SRGB_R8_G8_B8_A8
            : GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
         wiiu->pass[i].texture.surface.use         = (GX2_SURFACE_USE_TEXTURE
                                                    | GX2_SURFACE_USE_COLOR_BUFFER);
         wiiu->pass[i].texture.viewNumSlices       = 1;
         wiiu->pass[i].texture.compMap             = GX2_COMP_SEL(_R, _G, _B, _A);

         GX2CalcSurfaceSizeAndAlignment(&wiiu->pass[i].texture.surface);
         GX2InitTextureRegs(&wiiu->pass[i].texture);

         if (     (i      != (wiiu->shader_preset->passes - 1))
               || (width  != VIDEO_SCALE_W(wiiu->vp.dims))
               || (height != VIDEO_SCALE_H(wiiu->vp.dims)))
         {
            wiiu->pass[i].mem1 = true;
            wiiu->pass[i].texture.surface.image = MEM1_alloc(wiiu->pass[i].texture.surface.imageSize,
                                                  wiiu->pass[i].texture.surface.alignment);

            if (!wiiu->pass[i].texture.surface.image)
            {
               /* Failed to allocate Render target memory from MEM1. Trying
                * MEM2... */
               wiiu->pass[i].mem1 = false;
               wiiu->pass[i].texture.surface.image = MEM2_alloc(wiiu->pass[i].texture.surface.imageSize,
                                                     wiiu->pass[i].texture.surface.alignment);

               if (!wiiu->pass[i].texture.surface.image)
               {
                  /* Failed to allocate Render target memory from MEM2. Falling
                   * back to stock... */
                  if (wiiu->shader_preset)
                     gx2_free_shader_preset(wiiu);
                  return false;
               }
            }

            memset(wiiu->pass[i].texture.surface.image, 0x00, wiiu->pass[i].texture.surface.imageSize);
            GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, wiiu->pass[i].texture.surface.image,
                          wiiu->pass[i].texture.surface.imageSize);
         }

         memset(&wiiu->pass[i].color_buffer, 0, sizeof(wiiu->pass[i].color_buffer));
         wiiu->pass[i].color_buffer.surface = wiiu->pass[i].texture.surface;
         GX2InitColorBufferRegs(&wiiu->pass[i].color_buffer);
      }
   }

   return true;
}

static void gx2_update_uniform_block(wiiu_video_t *wiiu,
      int pass, float *ubo, int chosen_id,
      int size, int uniformVarCount, GX2UniformVar *uniformVars,
      uint64_t frame_count, int32_t frame_direction, uint32_t rotation, float core_aspect,
      float core_aspect_rot, uint32_t frame_time_delta, uint32_t original_fps)
{
   unsigned i;
   for (i = 0; i < uniformVarCount; i++)
   {
      int k;
      float *dst;
      const char *id = NULL;
      if (uniformVars[i].block != chosen_id)
         continue;
      if (!(id = strrchr(uniformVars[i].name, '.')))
         continue;

      id++;

      dst = ubo + uniformVars[i].offset;

      if (string_is_equal(id, "OutputSize"))
      {
         ((GX2_vec4 *)dst)->x = wiiu->pass[pass].color_buffer.surface.width;
         ((GX2_vec4 *)dst)->y = wiiu->pass[pass].color_buffer.surface.height;
         ((GX2_vec4 *)dst)->z = 1.0f / wiiu->pass[pass].color_buffer.surface.width;
         ((GX2_vec4 *)dst)->w = 1.0f / wiiu->pass[pass].color_buffer.surface.height;
         continue;
      }

      if (string_is_equal(id, "FinalViewportSize"))
      {
         ((GX2_vec4 *)dst)->x = VIDEO_SCALE_W(wiiu->vp.dims);
         ((GX2_vec4 *)dst)->y = VIDEO_SCALE_H(wiiu->vp.dims);
         ((GX2_vec4 *)dst)->z = 1.0f / VIDEO_SCALE_W(wiiu->vp.dims);
         ((GX2_vec4 *)dst)->w = 1.0f / VIDEO_SCALE_H(wiiu->vp.dims);
         continue;
      }

      if (string_is_equal(id, "FrameCount"))
      {
         *dst        = wiiu->shader_preset->pass[pass].frame_count_mod ?
                frame_count % wiiu->shader_preset->pass[pass].frame_count_mod :
                frame_count;
         *(u32 *)dst = __builtin_bswap32(*(u32 *)dst);
         continue;
      }

      if (string_is_equal(id, "FrameDirection"))
      {
         *dst        = frame_direction;
         *(u32 *)dst = __builtin_bswap32(*(u32 *)dst);
         continue;
      }

      if (string_is_equal(id, "FrameTimeDelta"))
      {
         *dst        = frame_time_delta;
         *(u32 *)dst = __builtin_bswap32(*(u32 *)dst);
         continue;
      }

      if (string_is_equal(id, "OriginalFPS"))
      {
         *dst        = original_fps;
         continue;
      }

      if (string_is_equal(id, "Rotation"))
      {
         *dst        = rotation;
         *(u32 *)dst = __builtin_bswap32(*(u32 *)dst);
         continue;
      }

      if (string_is_equal(id, "OriginalAspect"))
      {
         *dst        = core_aspect;
         continue;
      }

      if (string_is_equal(id, "OriginalAspectRotated"))
      {
         *dst        = core_aspect_rot;
         continue;
      }

      if (string_is_equal(id, "OriginalSize"))
      {
         ((GX2_vec4 *)dst)->x = wiiu->texture.surface.width;
         ((GX2_vec4 *)dst)->y = wiiu->texture.surface.height;
         ((GX2_vec4 *)dst)->z = 1.0f / wiiu->texture.surface.width;
         ((GX2_vec4 *)dst)->w = 1.0f / wiiu->texture.surface.height;
         continue;
      }

      if (string_is_equal(id, "SourceSize"))
      {
         GX2Surface *source   = (pass > 0) ? &wiiu->pass[pass - 1].texture.surface : &wiiu->texture.surface;
         float w              = source->width;
         float h              = source->height;
         if (pass < GFX_MAX_SHADERS
               && wiiu->shader_preset->pass[pass].use_simulated_res
               && wiiu->shader_preset->sim_source_dims)
         {
            w                 = VIDEO_SCALE_W(wiiu->shader_preset->sim_source_dims);
            h                 = VIDEO_SCALE_H(wiiu->shader_preset->sim_source_dims);
         }
         ((GX2_vec4 *)dst)->x = w;
         ((GX2_vec4 *)dst)->y = h;
         ((GX2_vec4 *)dst)->z = 1.0f / w;
         ((GX2_vec4 *)dst)->w = 1.0f / h;
         continue;
      }

      if (!strncmp(id, "OriginalHistorySize",
               STRLEN_CONST("OriginalHistorySize")))
      {
         GX2Surface *source;
         unsigned index       = strtoul(id + STRLEN_CONST("OriginalHistorySize"),
               NULL, 0);
         if (index > pass)
            index             = 0;

         if (index)
            index             = pass - index;

         source               = (index > 0) ? &wiiu->pass[index - 1].texture.surface : &wiiu->texture.surface;
         ((GX2_vec4 *)dst)->x = source->width;
         ((GX2_vec4 *)dst)->y = source->height;
         ((GX2_vec4 *)dst)->z = 1.0f / source->width;
         ((GX2_vec4 *)dst)->w = 1.0f / source->height;
         continue;
      }

      if ((pass > 0 ) && !strncmp(id, "PassOutputSize",
               STRLEN_CONST("PassOutputSize")))
      {
         GX2Surface *output;
         unsigned index       = strtoul(id + STRLEN_CONST("PassOutputSize"), NULL, 0);
         if (index > pass - 1)
            index             = pass - 1;
         output               = &wiiu->pass[index].texture.surface;
         ((GX2_vec4 *)dst)->x = output->width;
         ((GX2_vec4 *)dst)->y = output->height;
         ((GX2_vec4 *)dst)->z = 1.0f / output->width;
         ((GX2_vec4 *)dst)->w = 1.0f / output->height;
         continue;
      }

      /* feedback not supported yet */
      if (!strncmp(id, "PassFeedbackSize", STRLEN_CONST("PassFeedbackSize")))
      {
         GX2Surface *output;
         unsigned index       = strtoul(id + STRLEN_CONST("PassFeedbackSize"), NULL, 0);
         if (index > wiiu->shader_preset->passes - 1)
            index             = wiiu->shader_preset->passes - 1;
         output               = &wiiu->pass[index].texture.surface;
         ((GX2_vec4 *)dst)->x = output->width;
         ((GX2_vec4 *)dst)->y = output->height;
         ((GX2_vec4 *)dst)->z = 1.0f / output->width;
         ((GX2_vec4 *)dst)->w = 1.0f / output->height;
         continue;
      }

      for (k = 0; k < wiiu->shader_preset->luts; k++)
      {
         size_t lut_id_size = strlen(wiiu->shader_preset->lut[k].id);
         if (    !strncmp(id, wiiu->shader_preset->lut[k].id, lut_id_size)
             && !!strcmp(id + lut_id_size, "Size"))
         {
            GX2Surface *surface  = &wiiu->luts[k].surface;
            ((GX2_vec4 *)dst)->x = surface->width;
            ((GX2_vec4 *)dst)->y = surface->height;
            ((GX2_vec4 *)dst)->z = 1.0f / surface->width;
            ((GX2_vec4 *)dst)->w = 1.0f / surface->height;
         }
      }

      if (string_is_equal(id, "MVP"))
      {
         memcpy(dst, wiiu->ubo_mvp, sizeof(*wiiu->ubo_mvp));
         continue;
      }

      for (k = 0; k < wiiu->shader_preset->num_parameters; k++)
      {
         if (string_is_equal(id, wiiu->shader_preset->parameters[k].id))
         {
            *dst        = video_shader_param_get(
                  &wiiu->shader_preset->parameters[k]);
            *(u32 *)dst = __builtin_bswap32(*(u32 *)dst);
            break;
         }
      }
   }

   GX2Invalidate(GX2_INVALIDATE_MODE_CPU_UNIFORM_BLOCK, ubo, size);
}

/* A frame into the frame texture's image the last frame does not show,
 * which then becomes the shown one: copied there, or already there when
 * the core wrote it into that image as lent, whole or a part of it. */
static void gx2_frame_upload(wiiu_video_t *wiiu, const void *frame,
      unsigned width, unsigned height, unsigned pitch)
{
   unsigned i;
   void *replaced       = NULL;
   unsigned next        = wiiu->frame_slot ^ 1;
   const uint8_t *image = NULL;
   bool lent            = false;

   /* In the image lent, or, drawn again, in the one shown */
   for (i = 0; i < 2 && !lent; i++)
   {
      unsigned slot = i ? wiiu->frame_slot : (wiiu->frame_slot ^ 1);
      image         = (const uint8_t*)wiiu->frame_image[slot];
      if (     image && (const uint8_t*)frame >= image
            && (const uint8_t*)frame < image
               + wiiu->texture.surface.imageSize)
      {
         next       = slot;
         lent       = true;
      }
   }

   wiiu->frame_x = wiiu->frame_y = 0;
   if (lent)
   {
      /* A frame the core wrote into the image it was lent is shown
       * from there, wherever in it it starts */
      size_t off = (size_t)((const uint8_t*)frame - image);
      unsigned x = pitch ? (unsigned)(off % pitch) / sizeof(uint32_t) : 0;
      unsigned y = pitch ? (unsigned)(off / pitch) : 0;
      if (     wiiu->rgb32 && !(off % sizeof(uint32_t))
            && pitch      == wiiu->texture.surface.pitch * sizeof(uint32_t)
            && x + width  <= wiiu->texture.surface.width
            && y + height <= wiiu->texture.surface.height)
      {
         wiiu->frame_x = x;
         wiiu->frame_y = y;
      }
      else
      {
         /* Not as it lies: that image goes once the frame is copied */
         video_driver_cached_frame_retire();
         replaced                = wiiu->frame_image[next];
         wiiu->frame_image[next] = NULL;
         lent                    = false;
      }
   }

   if (     !lent
         && (    replaced
              || (width  != wiiu->texture.surface.width)
              || (height != wiiu->texture.surface.height)))
   {
      wiiu_init_frame_textures(wiiu, width, height);
      next = wiiu->frame_slot ^ 1;
   }

   wiiu->width  = width;
   wiiu->height = height;

   if (!wiiu->frame_image[next])
      next = wiiu->frame_slot;

   if (!wiiu->frame_image[next] || lent)
      ;
   else if (wiiu->rgb32)
   {
      const uint8_t *src = (const uint8_t*)frame;
      uint8_t       *dst = (uint8_t*)wiiu->frame_image[next];
      size_t   dst_pitch = wiiu->texture.surface.pitch * sizeof(uint32_t);

      for (i = 0; i < height; i++)
      {
         memcpy(dst, src, width * sizeof(uint32_t));
         dst += dst_pitch;
         src += pitch;
      }
   }
   else
   {
      const uint16_t *src = frame;
      uint16_t       *dst = (uint16_t *)wiiu->frame_image[next];

      for (i = 0; i < height; i++)
      {
         unsigned j;

         for (j = 0; j < width; j++)
            dst[j] = __builtin_bswap16(src[j]);

         dst += wiiu->texture.surface.pitch;
         src += pitch / 2;
      }
   }

   MEM2_free(replaced);
   if (wiiu->frame_image[next])
      GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE,
            wiiu->frame_image[next], wiiu->texture.surface.imageSize);
   wiiu->frame_slot            = next;
   wiiu->texture.surface.image = wiiu->frame_image[next];
}

static bool gx2_frame(void *data, const void *frame,
      unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info)
{
   unsigned width = VIDEO_SCALE_W(dims);
   unsigned height = VIDEO_SCALE_H(dims);
   uint32_t i;
   wiiu_video_t *wiiu             = (wiiu_video_t *) data;
#ifdef HAVE_MENU
   bool menu_is_alive = (video_info->menu_st_flags & MENU_ST_FLAG_ALIVE) ? true : false;
#endif
#ifdef HAVE_GFX_WIDGETS
   bool widgets_active            = video_info->widgets_active;
#endif
   struct font_params *osd_params = (struct font_params*)
      &video_info->osd_stat_params;
   bool statistics_show           = video_info->statistics_show;
   bool views                     = false;
#ifdef HAVE_OVERLAY
   bool secondary = wiiu->overlay_enable && wiiu->overlay_secondary
      && !wiiu->menu.enable && retro_atomic_load_acquire_int(&gx2_gamepad_present);
#else
   bool secondary = false;
#endif

   if (wiiu->vsync)
   {
      uint32_t swap_count;
      uint32_t flip_count;
      OSTime last_flip;
      OSTime last_vsync;

      GX2GetSwapStatus(&swap_count, &flip_count, &last_flip, &last_vsync);

      if (wiiu->last_vsync >= last_vsync)
      {
         GX2WaitForVsync();
         wiiu->last_vsync = last_vsync + ms_to_ticks(17);
      }
      else
         wiiu->last_vsync = last_vsync;
   }

   GX2WaitForFlip();

   if (!width || !height)
      return true;

   if (frame)
      wiiu->views.frame_dims = dims;
   views = gx2_views_setup(wiiu, &video_info->views,
         video_info->video_wiiu_prefer_drc, secondary);
   secondary = secondary && wiiu->views.drc.surface.image;

   if (wiiu->should_resize)
      gx2_update_viewport(wiiu);

   if (wiiu->views.drc.surface.image)
      GX2ClearColor(&wiiu->views.drc, 0.0f, 0.0f, 0.0f, 1.0f);
   GX2ClearColor(&wiiu->color_buffer, 0.0f, 0.0f, 0.0f, 1.0f);
   /* Can't call GX2ClearColor after GX2SetContextState for whatever reason */
   GX2SetContextState(wiiu->ctx_state);

   if (frame)
   {
      if (!video_frame_held_is(&wiiu->frame_held, frame, dims, pitch,
               video_info))
      {
         gx2_frame_upload(wiiu, frame, width, height, pitch);
         video_frame_held_set(&wiiu->frame_held,
               wiiu->texture.surface.image ? frame : NULL, dims, pitch, video_info);
      }
      gx2_set_tex_coords(wiiu->v, &wiiu->texture,
            wiiu->frame_x, wiiu->frame_y,
            wiiu->frame_x + width, wiiu->frame_y + height, wiiu->rotation);
   }

   if (views)
   {
      const video_views_map_t *map = &video_info->views;
      unsigned roots               = video_views_roots(map);
      /* The first screen's place is the TV */
      unsigned on_tv               = wiiu->views.split
         ? video_views_swapped(map, roots & 1u) : roots;
      unsigned tv_dims             = VIDEO_SCALE_PACK(
            wiiu->color_buffer.surface.width,
            wiiu->color_buffer.surface.height);
      /* The GamePad's touches land on what it shows */
      gx2_views_place(wiiu, map, &video_info->views_settings,
            on_tv, tv_dims, GX2_VIEWS_TV, !wiiu->views.split);
      if (wiiu->views.split)
         gx2_views_place(wiiu, map, &video_info->views_settings,
               roots & ~on_tv,
               VIDEO_SCALE_PACK(GX2_VIEWS_DRC_WIDTH, GX2_VIEWS_DRC_HEIGHT),
               GX2_VIEWS_DRC, true);
   }

   GX2SetShaderMode(GX2_SHADER_MODE_UNIFORM_BLOCK);

   GX2SetFetchShader(&frame_shader.fs);
   GX2SetAttribBuffer(0, 4 * sizeof(*wiiu->v), sizeof(*wiiu->v), wiiu->v);

   GX2Texture *texture = &wiiu->texture;

   if (wiiu->shader_preset && !wiiu->pass[0].texture.surface.image)
   {
      wiiu_init_frame_textures(wiiu, width, height);
      wiiu->frame_held.held_src = NULL;
   }

   if (wiiu->shader_preset)
   {
      unsigned i;
#ifdef HAVE_REWIND
      int32_t frame_direction   = state_manager_frame_is_reversed() ? -1 : 1;
#else
      int32_t frame_direction   = 1;
#endif
      uint32_t frame_time_delta = (uint32_t)video_driver_get_frame_time_delta_usec();
      float original_fps        = video_driver_get_original_fps();
      uint32_t rotation         = retroarch_get_rotation();
      float core_aspect         = video_driver_get_core_aspect();
      /* OriginalAspectRotated: return 1/aspect for 90 and 270 rotated content */
      float core_aspect_rot     = core_aspect;
      if (rotation == 1 || rotation == 3)
         core_aspect_rot        = 1 / core_aspect;

      for (i = 0; i < wiiu->shader_preset->passes; i++)
      {
         unsigned j;
         GX2SetVertexShader(wiiu->pass[i].gfd->vs);

         for (j = 0; j < 2 && j < wiiu->pass[i].gfd->vs->uniformBlockCount; j++)
         {
            gx2_update_uniform_block(wiiu, i, wiiu->pass[i].vs_ubos[j], j,
                  wiiu->pass[i].gfd->vs->uniformBlocks[j].size,
                  wiiu->pass[i].gfd->vs->uniformVarCount, wiiu->pass[i].gfd->vs->uniformVars,
                  frame_count, frame_direction, rotation, core_aspect, core_aspect_rot,
                  frame_time_delta, original_fps);

            GX2SetVertexUniformBlock(wiiu->pass[i].gfd->vs->uniformBlocks[j].offset,
                  wiiu->pass[i].gfd->vs->uniformBlocks[j].size, wiiu->pass[i].vs_ubos[j]);
         }

         GX2SetPixelShader(wiiu->pass[i].gfd->ps);

         for (j = 0; j < 2 && j < wiiu->pass[i].gfd->ps->uniformBlockCount; j++)
         {
            gx2_update_uniform_block(wiiu, i, wiiu->pass[i].ps_ubos[j], j,
                  wiiu->pass[i].gfd->ps->uniformBlocks[j].size,
                  wiiu->pass[i].gfd->ps->uniformVarCount, wiiu->pass[i].gfd->ps->uniformVars,
                  frame_count, frame_direction, rotation, core_aspect, core_aspect_rot,
                  frame_time_delta, original_fps);
            GX2SetPixelUniformBlock(wiiu->pass[i].gfd->ps->uniformBlocks[j].offset,
                  wiiu->pass[i].gfd->ps->uniformBlocks[j].size, wiiu->pass[i].ps_ubos[j]);
         }

         for (j = 0; j < wiiu->pass[i].gfd->ps->samplerVarCount; j++)
         {
            int k;
            if (string_is_equal(wiiu->pass[i].gfd->ps->samplerVars[j].name, "Source"))
            {
               GX2SetPixelTexture(texture, wiiu->pass[i].gfd->ps->samplerVars[j].location);
               GX2SetPixelSampler(wiiu->shader_preset->pass[i].filter ?
                     &wiiu->sampler_linear[wiiu->shader_preset->pass[i].wrap] :
                     &wiiu->sampler_nearest[wiiu->shader_preset->pass[i].wrap],
                     wiiu->pass[i].gfd->ps->samplerVars[j].location);
               continue;
            }

            if (string_is_equal(wiiu->pass[i].gfd->ps->samplerVars[j].name, "Original"))
            {
               GX2SetPixelTexture(&wiiu->texture, wiiu->pass[i].gfd->ps->samplerVars[j].location);
               GX2SetPixelSampler(wiiu->shader_preset->pass[0].filter ?
                     &wiiu->sampler_linear[wiiu->shader_preset->pass[0].wrap] :
                     &wiiu->sampler_nearest[wiiu->shader_preset->pass[0].wrap],
                     wiiu->pass[i].gfd->ps->samplerVars[j].location);
               continue;
            }

            if (!strncmp(wiiu->pass[i].gfd->ps->samplerVars[j].name, "OriginalHistory", STRLEN_CONST("OriginalHistory")))
            {
               GX2Texture *source;
               unsigned index     = strtoul(wiiu->pass[i].gfd->ps->samplerVars[j].name + STRLEN_CONST("OriginalHistory"), NULL, 0);
               if (index > i)
                  index           = 0;
               if (index)
                  index           = i - index;

               source             = (index > 0) ? &wiiu->pass[index - 1].texture : &wiiu->texture;
               GX2SetPixelTexture(source, wiiu->pass[i].gfd->ps->samplerVars[j].location);
               GX2SetPixelSampler(wiiu->shader_preset->pass[index].filter ?
                     &wiiu->sampler_linear[wiiu->shader_preset->pass[index].wrap] :
                     &wiiu->sampler_nearest[wiiu->shader_preset->pass[index].wrap],
                     wiiu->pass[i].gfd->ps->samplerVars[j].location);
               continue;
            }

            if ((i > 0) && !strncmp(wiiu->pass[i].gfd->ps->samplerVars[j].name, "PassOutput", STRLEN_CONST("PassOutput")))
            {
               unsigned index = strtoul(wiiu->pass[i].gfd->ps->samplerVars[j].name + STRLEN_CONST("PassOutput"), NULL, 0);
               if (index > i - 1)
                  index       = i - 1;
               GX2SetPixelTexture(&wiiu->pass[index].texture, wiiu->pass[i].gfd->ps->samplerVars[j].location);
               GX2SetPixelSampler(wiiu->shader_preset->pass[index].filter ?
                     &wiiu->sampler_linear[wiiu->shader_preset->pass[index].wrap] :
                     &wiiu->sampler_nearest[wiiu->shader_preset->pass[index].wrap],
                     wiiu->pass[i].gfd->ps->samplerVars[j].location);
               continue;
            }

            /* feedback not supported yet */
            if (!strncmp(wiiu->pass[i].gfd->ps->samplerVars[j].name, "PassFeedback", STRLEN_CONST("PassFeedback")))
            {
               unsigned index = strtoul(wiiu->pass[i].gfd->ps->samplerVars[j].name + STRLEN_CONST("PassFeedback"), NULL, 0);
               if (index > wiiu->shader_preset->passes - 1)
                  index       = wiiu->shader_preset->passes - 1;

               GX2SetPixelTexture(&wiiu->pass[index].texture, wiiu->pass[i].gfd->ps->samplerVars[j].location);
               GX2SetPixelSampler(wiiu->shader_preset->pass[i].filter ?
                     &wiiu->sampler_linear[wiiu->shader_preset->pass[i].wrap] :
                     &wiiu->sampler_nearest[wiiu->shader_preset->pass[i].wrap],
                     wiiu->pass[i].gfd->ps->samplerVars[j].location);
               continue;
            }

            for (k = 0; k < wiiu->shader_preset->luts; k++)
            {
               if (wiiu->luts[k].surface.image
                     && string_is_equal(wiiu->pass[i].gfd->ps->samplerVars[j].name, wiiu->shader_preset->lut[k].id))
               {
                  GX2SetPixelTexture(&wiiu->luts[k], wiiu->pass[i].gfd->ps->samplerVars[j].location);
                  GX2SetPixelSampler(wiiu->shader_preset->lut[k].filter ?
                        &wiiu->sampler_linear[wiiu->shader_preset->lut[k].wrap] :
                        &wiiu->sampler_nearest[wiiu->shader_preset->lut[k].wrap],
                        wiiu->pass[i].gfd->ps->samplerVars[j].location);
               }

            }
         }

         if (wiiu->pass[i].color_buffer.surface.image)
         {
            GX2SetColorBuffer(&wiiu->pass[i].color_buffer, GX2_RENDER_TARGET_0);
            GX2SetViewport(0.0f, 0.0f, wiiu->pass[i].color_buffer.surface.width,
                           wiiu->pass[i].color_buffer.surface.height, 0.0f,
                           1.0f);
            GX2SetScissor(0, 0, wiiu->pass[i].color_buffer.surface.width,
                          wiiu->pass[i].color_buffer.surface.height);
            GX2DrawEx(GX2_PRIMITIVE_MODE_QUADS, 4, 0, 1);

            GX2Invalidate(GX2_INVALIDATE_MODE_TEXTURE, wiiu->pass[i].texture.surface.image,
                          wiiu->pass[i].texture.surface.imageSize);
            texture = &wiiu->pass[i].texture;
         }
         else
         {
            texture = NULL;
            break;
         }
      }

      GX2SetColorBuffer(&wiiu->color_buffer, GX2_RENDER_TARGET_0);
   }

   if (texture)
   {
      GX2SetVertexShader(&frame_shader.vs);
      GX2SetVertexUniformBlock(frame_shader.vs.uniformBlocks[0].offset,
                               frame_shader.vs.uniformBlocks[0].size, wiiu->ubo_mvp);

      GX2SetPixelShader(&frame_shader.ps);
      GX2SetPixelTexture(texture, frame_shader.ps.samplerVars[0].location);
      GX2SetPixelSampler(wiiu->smooth ? &wiiu->sampler_linear[RARCH_WRAP_DEFAULT] :
                         &wiiu->sampler_nearest[RARCH_WRAP_DEFAULT],
                         frame_shader.ps.samplerVars[0].location);
   }

   if (views && texture)
   {
      if (wiiu->views.split)
      {
         GX2SetColorBuffer(&wiiu->views.drc, GX2_RENDER_TARGET_0);
         GX2SetScissor(0, 0, GX2_VIEWS_DRC_WIDTH, GX2_VIEWS_DRC_HEIGHT);
         gx2_views_draw(wiiu, GX2_VIEWS_DRC);
         GX2SetColorBuffer(&wiiu->color_buffer, GX2_RENDER_TARGET_0);
      }
      GX2SetScissor(0, 0, wiiu->color_buffer.surface.width, wiiu->color_buffer.surface.height);
      gx2_views_draw(wiiu, GX2_VIEWS_TV);
   }
   else
   {
      GX2SetViewport(VIDEO_POS_X(wiiu->vp.pos), VIDEO_POS_Y(wiiu->vp.pos), VIDEO_SCALE_W(wiiu->vp.dims), VIDEO_SCALE_H(wiiu->vp.dims), 0.0f, 1.0f);
      GX2SetScissor(0, 0, wiiu->color_buffer.surface.width, wiiu->color_buffer.surface.height);
      GX2DrawEx(GX2_PRIMITIVE_MODE_QUADS, 4, 0, 1);
   }

   GX2SetShaderMode(GX2_SHADER_MODE_GEOMETRY_SHADER);
   GX2SetShader(&sprite_shader);
   GX2SetGeometryShaderInputRingBuffer(wiiu->input_ring_buffer, wiiu->input_ring_buffer_size);
   GX2SetGeometryShaderOutputRingBuffer(wiiu->output_ring_buffer, wiiu->output_ring_buffer_size);
   GX2SetVertexUniformBlock(sprite_shader.vs.uniformBlocks[0].offset,
                            sprite_shader.vs.uniformBlocks[0].size,
                            wiiu->ubo_vp);
   GX2SetVertexUniformBlock(sprite_shader.vs.uniformBlocks[1].offset,
                            sprite_shader.vs.uniformBlocks[1].size,
                            wiiu->ubo_tex);
   GX2SetViewport(0.0f, 0.0f, wiiu->color_buffer.surface.width, wiiu->color_buffer.surface.height,
                  0.0f, 1.0f);

#ifdef HAVE_OVERLAY
   if (wiiu->overlay_enable)
   {
      if (secondary)
      {
         GX2SetColorBuffer(&wiiu->views.drc, GX2_RENDER_TARGET_0);
         GX2SetViewport(0, 0, GX2_VIEWS_DRC_WIDTH, GX2_VIEWS_DRC_HEIGHT, 0, 1);
         GX2SetScissor(0, 0, GX2_VIEWS_DRC_WIDTH, GX2_VIEWS_DRC_HEIGHT);
      }
      gx2_render_overlay(wiiu);
      if (secondary)
      {
         unsigned w = wiiu->color_buffer.surface.width;
         unsigned h = wiiu->color_buffer.surface.height;
         GX2SetColorBuffer(&wiiu->color_buffer, GX2_RENDER_TARGET_0);
         GX2SetViewport(0, 0, w, h, 0, 1);
         GX2SetScissor(0, 0, w, h);
      }
   }
#endif

#ifdef HAVE_MENU
   if (wiiu->menu.enable)
   {
      GX2SetAttribBuffer(0, 4 * sizeof(*wiiu->menu.v), sizeof(*wiiu->menu.v), wiiu->menu.v);

      GX2SetPixelTexture(&wiiu->menu.texture, sprite_shader.ps.samplerVars[0].location);
      GX2SetPixelSampler(wiiu->smooth ? &wiiu->sampler_linear[RARCH_WRAP_DEFAULT] :
                         &wiiu->sampler_nearest[RARCH_WRAP_DEFAULT],
                         sprite_shader.ps.samplerVars[0].location);

      GX2DrawEx(GX2_PRIMITIVE_MODE_POINTS, 1, 0, 1);
   }
#endif

   wiiu->vertex_cache.current     = 0;
   wiiu->vertex_cache_tex.current = 0;
   wiiu->ribbon_vertices = 0;
   GX2SetAttribBuffer(0, wiiu->vertex_cache.size * sizeof(*wiiu->vertex_cache.v),
                      sizeof(*wiiu->vertex_cache.v), wiiu->vertex_cache.v);
   GX2SetPixelSampler(&wiiu->sampler_linear[RARCH_WRAP_EDGE],
                      sprite_shader.ps.samplerVars[0].location);

   wiiu->render_msg_enabled = true;

#ifdef HAVE_MENU
   if (wiiu->menu.enable)
      menu_driver_frame(menu_is_alive, video_info);
   else
#endif
      if (statistics_show)
      {
         if (osd_params)
            font_driver_render_msg(wiiu, video_info->stat_text, video_info->stat_text_len,
                  osd_params, NULL);
      }

#ifdef HAVE_GFX_WIDGETS
   if (widgets_active)
      gfx_widgets_frame(video_info);
#endif

   if (msg)
      font_driver_render_msg(wiiu, msg, strlen(msg), NULL, NULL);

   wiiu->render_msg_enabled = false;

   GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER,
                 wiiu->vertex_cache.v,
                 wiiu->vertex_cache.current
                 * sizeof(*wiiu->vertex_cache.v));
   GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER,
                 wiiu->vertex_cache_tex.v,
                 wiiu->vertex_cache_tex.current
                 * sizeof(*wiiu->vertex_cache_tex.v));

   if (wiiu->menu.enable)
      GX2DrawDone();

#ifdef HAVE_OVERLAY
   /* Only the output that was actually presented owns raw touches. */
   retro_atomic_store_release_int(&gx2_gamepad_output,
         secondary ? (wiiu->views.split ? 1 : 2) : 0);
#endif
   GX2CopyColorBufferToScanBuffer(wiiu->views.drc.surface.image
         ? &wiiu->views.drc : &wiiu->color_buffer, GX2_SCAN_TARGET_DRC);
   GX2CopyColorBufferToScanBuffer(&wiiu->color_buffer, GX2_SCAN_TARGET_TV);

   GX2SwapScanBuffers();
   GX2Flush();

   return true;
}

static void gx2_set_nonblock_state(void *data, bool toggle,
      bool adaptive_vsync_enabled, unsigned swap_interval)
{
   wiiu_video_t *wiiu = (wiiu_video_t *) data;

   if (!wiiu)
      return;

   wiiu->vsync = !toggle;
   GX2SetSwapInterval(!toggle);  /* do we need this ? */
}

static bool gx2_alive(void *data) { return true; }
static bool gx2_focus(void *data) { return true; }
static bool gx2_suppress_screensaver(void *a, bool b) { return false; }

static struct video_shader *gx2_get_current_shader(void *data)
{
   wiiu_video_t *wiiu = (wiiu_video_t *)data;

   if (!wiiu)
      return NULL;

   return wiiu->shader_preset;
}

static void gx2_set_rotation(void *data,
      unsigned rotation)
{
   wiiu_video_t *wiiu = (wiiu_video_t *) data;

   if (wiiu)
   {
      if (wiiu->rotation != rotation)
      {
         wiiu->rotation = rotation;
         gx2_set_projection(wiiu);
      }
      wiiu->should_resize = true;
   }
}

static void gx2_viewport_info(void *data,
      struct video_viewport *vp)
{
   wiiu_video_t *wiiu = (wiiu_video_t *) data;

   if (wiiu)
      *vp = wiiu->vp;
}

static uintptr_t gx2_load_texture(void *video_data, void *data,
      bool threaded, enum texture_filter_type filter_type)
{
   uint32_t i;
   GX2Texture *texture          = NULL;
   struct texture_image *image  = (struct texture_image *)data;

   if (!image)
      return 0;

   if (!(texture = (GX2Texture*)calloc(1, sizeof(GX2Texture))))
      return 0;

   texture->surface.width       = image->width;
   texture->surface.height      = image->height;
   texture->surface.depth       = 1;
   texture->surface.dim         = GX2_SURFACE_DIM_TEXTURE_2D;
   texture->surface.tileMode    = GX2_TILE_MODE_LINEAR_ALIGNED;
   texture->viewNumSlices       = 1;

   texture->surface.format      = GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
   texture->compMap             = GX2_COMP_SEL(_G, _B, _A, _R);

   GX2CalcSurfaceSizeAndAlignment(&texture->surface);
   GX2InitTextureRegs(texture);
   texture->surface.image       = MEM2_alloc(
         texture->surface.imageSize, texture->surface.alignment);

   for (i = 0; (i < image->height) && (i < texture->surface.height); i++)
      memcpy((uint32_t *)texture->surface.image
            + (i * texture->surface.pitch),
            image->pixels + (i * image->width),
            image->width * sizeof(image->pixels));

   GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE,
         texture->surface.image,
         texture->surface.imageSize);

   return (uintptr_t)texture;
}

/* Written in place like the menu texture: the menu's frames end on
 * GX2DrawDone, so no draw still reads it. */
static enum video_texture_update gx2_update_texture(void *video_data,
      uintptr_t id, const struct texture_image *ti, bool threaded)
{
   uint32_t i;
   GX2Texture *texture = (GX2Texture*)id;

   if (     !texture || !ti || !ti->pixels || ti->pix10 || ti->fp16
         || texture->surface.format != GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8
         || texture->surface.width  != ti->width
         || texture->surface.height != ti->height)
      return VIDEO_TEXTURE_UPDATE_REFUSED;

   for (i = 0; i < ti->height; i++)
      memcpy((uint32_t *)texture->surface.image
            + (i * texture->surface.pitch),
            ti->pixels + (i * ti->width),
            ti->width * sizeof(uint32_t));

   GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE,
         texture->surface.image,
         texture->surface.imageSize);

   return VIDEO_TEXTURE_UPDATE_DONE;
}

static void gx2_unload_texture(void *data,
      bool threaded, uintptr_t handle)
{
   GX2Texture *texture = (GX2Texture *)handle;

   if (!texture)
      return;

   /* Ensure the GPU has finished any draws referencing this
    * texture before freeing the backing memory. */
   GX2DrawDone();

   MEM2_free(texture->surface.image);
   free(texture);
}

static void gx2_set_filtering(void *data,
      unsigned index, bool smooth, bool ctx_scaling)
{
   wiiu_video_t *wiiu = (wiiu_video_t *) data;

   if (wiiu)
      wiiu->smooth = smooth;
}

static void gx2_apply_state_changes(void *data)
{
   wiiu_video_t *wiiu = (wiiu_video_t *)data;

   if (wiiu)
      wiiu->should_resize = true;
}

static void gx2_set_texture_frame(void *data,
      const void *frame, bool rgb32,
      unsigned dims, float alpha)
{
   uint32_t i;
   const uint16_t *src = NULL;
   uint16_t *dst       = NULL;
   wiiu_video_t *wiiu  = (wiiu_video_t *) data;

   if (!wiiu)
      return;

   if (!frame || !VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims))
      return;

   if (VIDEO_SCALE_W(dims) > wiiu->menu.texture.surface.width)
      VIDEO_SCALE_PUT_W(dims, wiiu->menu.texture.surface.width);

   if (VIDEO_SCALE_H(dims) > wiiu->menu.texture.surface.height)
      VIDEO_SCALE_PUT_H(dims, wiiu->menu.texture.surface.height);

   wiiu->menu.width  = VIDEO_SCALE_W(dims);
   wiiu->menu.height = VIDEO_SCALE_H(dims);

   src               = frame;
   dst               = (uint16_t *)wiiu->menu.texture.surface.image;

   for (i = 0; i < VIDEO_SCALE_H(dims); i++)
   {
      memcpy(dst, src, VIDEO_SCALE_W(dims) * sizeof(uint16_t));
      dst += wiiu->menu.texture.surface.pitch;
      src += VIDEO_SCALE_W(dims);
   }

   GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, wiiu->menu.texture.surface.image,
                 wiiu->menu.texture.surface.imageSize);

   wiiu->menu.v->pos.x        = VIDEO_POS_X(wiiu->vp.pos);
   wiiu->menu.v->pos.y        = VIDEO_POS_Y(wiiu->vp.pos);
   wiiu->menu.v->pos.width    = VIDEO_SCALE_W(wiiu->vp.dims);
   wiiu->menu.v->pos.height   = VIDEO_SCALE_H(wiiu->vp.dims);
   wiiu->menu.v->coord.u      = 0.0f;
   wiiu->menu.v->coord.v      = 0.0f;
   wiiu->menu.v->coord.width  = (float)VIDEO_SCALE_W(dims) / wiiu->menu.texture.surface.width;
   wiiu->menu.v->coord.height = (float)VIDEO_SCALE_H(dims) / wiiu->menu.texture.surface.height;
   GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, wiiu->menu.v, 4 * sizeof(*wiiu->menu.v));

}

static void gx2_set_texture_enable(void *data, bool state, bool full_screen)
{
   wiiu_video_t *wiiu = (wiiu_video_t *) data;
   if (wiiu)
      wiiu->menu.enable = state;
}

static void gx2_set_osd_msg(void *data, const char *msg, size_t msg_len,
      const struct font_params *params, void *font)
{
   wiiu_video_t *wiiu = (wiiu_video_t *)data;
   if (wiiu && wiiu->render_msg_enabled)
      font_driver_render_msg(wiiu, msg, msg_len, params, font);
}

static uint32_t gx2_get_flags(void *data)
{
   uint32_t flags = 0;

   BIT32_SET(flags, GFX_CTX_FLAGS_SCREENSHOTS_SUPPORTED);
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   BIT32_SET(flags, GFX_CTX_FLAGS_SHADERS_SLANG);
#endif
   /* A display per screen, one eye each */
   BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS);
   BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS_OWN_EYES);
   if (retro_atomic_load_acquire_int(&gx2_views_fallback))
      BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK);

   return flags;
}

/* --- GPU-native BCn compressed-texture upload --- */
/* The Wii U GPU (Latte, R700-class) samples BC1/BC2/BC3 (also BC4/BC5);
 * BC6H/BC7 do not exist on this GPU. Textures use the same
 * LINEAR_ALIGNED tile mode as the uncompressed path, so the DDS blocks map
 * in directly with no retiling. */
static bool gx2_bc_to_format(enum texture_gpu_format fmt,
      GX2SurfaceFormat *out, unsigned *block_bytes)
{
   switch (fmt)
   {
      case TEXTURE_GPU_FORMAT_BC1:
         *out = GX2_SURFACE_FORMAT_UNORM_BC1; *block_bytes = 8;  return true;
      case TEXTURE_GPU_FORMAT_BC2:
         *out = GX2_SURFACE_FORMAT_UNORM_BC2; *block_bytes = 16; return true;
      case TEXTURE_GPU_FORMAT_BC3:
         *out = GX2_SURFACE_FORMAT_UNORM_BC3; *block_bytes = 16; return true;
      case TEXTURE_GPU_FORMAT_BC4:
         *out = GX2_SURFACE_FORMAT_UNORM_BC4; *block_bytes = 8;  return true;
      case TEXTURE_GPU_FORMAT_BC5:
         *out = GX2_SURFACE_FORMAT_UNORM_BC5; *block_bytes = 16; return true;
      default:
         break;
   }
   return false;
}

static bool gx2_supports_texture_format(void *data,
      enum texture_gpu_format fmt)
{
   GX2SurfaceFormat f;
   unsigned         bb;
   (void)data;
   return gx2_bc_to_format(fmt, &f, &bb);
}

static uintptr_t gx2_load_texture_compressed(void *video_data,
      const struct texture_compressed *tc, bool threaded,
      enum texture_filter_type filter_type)
{
   GX2Texture      *texture;
   GX2SurfaceFormat f;
   unsigned         block_bytes;
   unsigned         blocks_w, blocks_h, row_bytes, dst_row_bytes, j;
   const uint8_t   *src;
   uint8_t         *dst;

   (void)threaded;
   (void)filter_type;

   if (!tc || tc->num_mips == 0)
      return 0;
   if (!gx2_bc_to_format(tc->format, &f, &block_bytes))
      return 0;
   if (!(texture = (GX2Texture*)calloc(1, sizeof(GX2Texture))))
      return 0;

   /* Upload the base level only; GX2's per-mip surface layout for
    * block-compressed formats is left to a follow-up. UI/menu DDS assets
    * are single-level in practice. */
   texture->surface.width    = tc->mips[0].width;
   texture->surface.height   = tc->mips[0].height;
   texture->surface.depth    = 1;
   texture->surface.dim      = GX2_SURFACE_DIM_TEXTURE_2D;
   texture->surface.tileMode = GX2_TILE_MODE_LINEAR_ALIGNED;
   texture->surface.format   = f;
   texture->viewNumSlices    = 1;
   /* BC4/BC5 store only R / RG: missing channels read 0, alpha 1 */
   if (tc->format == TEXTURE_GPU_FORMAT_BC4)
      texture->compMap       = GX2_COMP_SEL(_R, _0, _0, _1);
   else if (tc->format == TEXTURE_GPU_FORMAT_BC5)
      texture->compMap       = GX2_COMP_SEL(_R, _G, _0, _1);
   else
      texture->compMap       = GX2_COMP_SEL(_R, _G, _B, _A);

   GX2CalcSurfaceSizeAndAlignment(&texture->surface);
   GX2InitTextureRegs(texture);

   texture->surface.image    = MEM2_alloc(
         texture->surface.imageSize, texture->surface.alignment);
   if (!texture->surface.image)
   {
      free(texture);
      return 0;
   }

   /* Copy 4x4 blocks row by row. surface.pitch is the padded width in
    * pixels, so one block-row occupies (pitch / 4) * block_bytes. */
   blocks_w      = (tc->mips[0].width  + 3) >> 2;
   blocks_h      = (tc->mips[0].height + 3) >> 2;
   row_bytes     = blocks_w * block_bytes;
   dst_row_bytes = (texture->surface.pitch >> 2) * block_bytes;
   src           = (const uint8_t*)tc->mips[0].data;
   dst           = (uint8_t*)texture->surface.image;

   for (j = 0; j < blocks_h; j++)
      memcpy(dst + j * dst_row_bytes, src + j * row_bytes, row_bytes);

   GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE,
         texture->surface.image,
         texture->surface.imageSize);

   return (uintptr_t)texture;
}

/* The frame texture's image the last frame does not show: the frame
 * before it, which GX2WaitForFlip() in that last frame saw finished.
 * XRGB8888 only, at the texture's own size - an RGB565 frame is
 * byte-swapped on its way in. */
static bool gx2_get_current_software_framebuffer(void *data,
      struct retro_framebuffer *fb)
{
   wiiu_video_t *wiiu = (wiiu_video_t*)data;
   unsigned next;

   if (     !wiiu || !fb || !wiiu->rgb32
         || fb->width  != wiiu->texture.surface.width
         || fb->height != wiiu->texture.surface.height)
      return false;
   next = wiiu->frame_slot ^ 1;
   if (!wiiu->frame_image[next])
      return false;
   fb->data         = wiiu->frame_image[next];
   fb->pitch        = wiiu->texture.surface.pitch * sizeof(uint32_t);
   fb->format       = RETRO_PIXEL_FORMAT_XRGB8888;
   fb->memory_flags = RETRO_MEMORY_TYPE_CACHED;
   return true;
}

static const video_poke_interface_t gx2_poke_interface = {
   gx2_get_flags,
   gx2_load_texture,
   gx2_unload_texture,
   NULL, /* set_video_mode */
   NULL, /* get_refresh_rate */
   gx2_set_filtering,
   NULL, /* get_video_output_size */
   NULL, /* get_video_output_prev */
   NULL, /* get_video_output_next */
   NULL, /* get_current_framebuffer */
   NULL, /* get_proc_address */
   gx2_set_aspect_ratio,
   gx2_apply_state_changes,
   gx2_set_texture_frame,
   gx2_set_texture_enable,
   gx2_set_osd_msg,
   NULL, /* show_mouse */
   NULL, /* grab_mouse_toggle */
   gx2_get_current_shader,
   gx2_get_current_software_framebuffer,
   NULL, /* get_hw_render_interface */
   NULL, /* set_hdr_menu_nits */
   NULL, /* set_hdr_paper_white_nits */
   NULL, /* set_hdr_expand_gamut */
   NULL, /* set_hdr_scanlines */
   NULL, /* set_hdr_subpixel_layout */
   gx2_supports_texture_format,
   gx2_load_texture_compressed,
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
   gx2_update_texture
};

static void gx2_get_poke_interface(void *data,
      const video_poke_interface_t **iface) { *iface = &gx2_poke_interface; }

#ifdef HAVE_GFX_WIDGETS
static bool gx2_widgets_enabled(void *data) { return true; }
#endif

static font_renderer_t gx2_font =
{
   gx2_font_init,
   gx2_font_free,
   gx2_font_render_msg,
   "gx2",
   gx2_font_get_glyph,
   NULL,                   /* bind_block */
   NULL,                   /* flush */
   gx2_font_get_message_width,
   gx2_font_get_line_metrics
};


video_driver_t video_wiiu =
{
   gx2_init,
   gx2_frame,
   gx2_set_nonblock_state,
   gx2_alive,
   gx2_focus,
   gx2_suppress_screensaver,
   NULL, /* has_windowed */
   gx2_set_shader,
   gx2_free,
   "gx2",
   NULL, /* set_viewport */
   gx2_set_rotation,
   gx2_viewport_info,
   NULL, /* read_viewport  */
#ifdef HAVE_OVERLAY
   gx2_get_overlay_interface,
#endif
   gx2_get_poke_interface,
   NULL, /* wrap_type_to_enum */
   NULL, /* shader_load_begin */
   NULL, /* shader_load_step */
#ifdef HAVE_GFX_WIDGETS
   gx2_widgets_enabled,
#endif
   NULL, /* invalidate_hw_render_cache */
   NULL, /* read_viewport_hdr */
   &gx2_font
};

gfx_display_ctx_driver_t gfx_display_ctx_wiiu = {
   gfx_display_wiiu_draw,
   gfx_display_wiiu_draw_pipeline,
   NULL,                                     /* blend_begin            */
   NULL,                                     /* blend_end              */
   NULL,                                     /* get_default_mvp        */
   NULL,                                     /* get_default_vertices   */
   NULL,                                     /* get_default_tex_coords */
   &gx2_font,
   GFX_VIDEO_DRIVER_WIIU,
   "gx2",
   true,
   true,
   gfx_display_wiiu_scissor_begin,
   gfx_display_wiiu_scissor_end,
   NULL,
   gfx_display_wiiu_bloom_begin,
   gfx_display_wiiu_bloom_end,
   NULL,
   gfx_display_wiiu_effect_install,
   NULL,                                     /* media_shader_draw */
   gfx_display_wiiu_blur_rect,
   NULL /* music_upload_row */,
};
