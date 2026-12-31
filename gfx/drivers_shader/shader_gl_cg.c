/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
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

#ifdef _MSC_VER
#pragma comment(lib, "cg")
#pragma comment(lib, "cggl")
#endif

#include <stdint.h>
#include <string.h>

#include <compat/strl.h>
#include <compat/posix_string.h>
#include <file/config_file.h>
#include <file/file_path.h>
#include <string/stdstring.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#ifdef HAVE_OPENGL
#include "../common/gl2_common.h"
#if defined(HAVE_OPENGLES) && !defined(CGGL_NO_OPENGL)
#define CGGL_NO_OPENGL
#endif
#include "../include/Cg/cgGL.h"
#endif

#include "../include/Cg/cg.h"
#include "shader_gl_cg.h"

#include "../video_shader_parse.h"
#include "../common/xmb_plastic.h"
#if defined(HAVE_MENU) && defined(HAVE_XMB)
#include "../../configuration.h"
#include "../../menu/menu_driver.h"
#endif
#include "../../core.h"
#include "../../retroarch.h"
#include "../../verbosity.h"
#ifdef HAVE_REWIND
#include "../../state_manager.h"
#endif

#if defined(HAVE_OPENGLES)
#define CG(src)   "" #src
#define GLSL(src) "#extension GL_OES_standard_derivatives : enable\n" \
                  "#ifdef GL_ES\n" \
                  "  #ifdef GL_FRAGMENT_PRECISION_HIGH\n" \
                  "    precision highp float;\n" \
                  "  #else\n" \
                  "    precision mediump float;\n" \
                  "  #endif\n" \
                  "#else\n" \
                  "  precision mediump float;\n" \
                  "#endif\n" #src
#define GLSL_STANDARD_DERIVATIVES(src) "#version 130\n" \
                  "#extension GL_OES_standard_derivatives : enable\n" \
                  "#ifdef GL_ES\n" \
                  "  #ifdef GL_FRAGMENT_PRECISION_HIGH\n" \
                  "    precision highp float;\n" \
                  "  #else\n" \
                  "    precision mediump float;\n" \
                  "  #endif\n" \
                  "#else\n" \
                  "  precision mediump float;\n" \
                  "#endif\n" #src
#else
#define CG(src)   "" #src
#define GLSL(src) "" #src
#define GLSL_STANDARD_DERIVATIVES(src) "" #src
#endif

#ifndef GLSL_300
#define GLSL_300(src)   "#version 300 es\n"   #src
#endif

static const char *stock_cg_gl_program = CG(
      struct input
      {
        float2 tex_coord;
        float4 color;
        float4 vertex_coord;
        uniform float4x4 mvp_matrix;
        uniform sampler2D texture;
      };

      struct vertex_data
      {
        float2 tex;
        float4 color;
      };

      void main_vertex
      (
        out float4 oPosition : POSITION,
        input IN,
        out vertex_data vert
      )
      {
        oPosition = mul(IN.mvp_matrix, IN.vertex_coord);
        vert = vertex_data(IN.tex_coord, IN.color);
      }

      float4 main_fragment(input IN, vertex_data vert, uniform sampler2D s0 : TEXUNIT0) : COLOR
      {
        return vert.color * tex2D(s0, vert.tex);
      }
);


#define PREV_TEXTURES         (GFX_MAX_TEXTURES - 1)

#define set_param_2f(param, x, y)    if (param) cgGLSetParameter2f(param, x, y)
#define cg_gl_set_param_1f(param, x) if (param) cgGLSetParameter1f(param, x)

#if 0
#define RARCH_CG_DEBUG
#endif

struct cg_fbo_params
{
   CGparameter vid_size_f;
   CGparameter tex_size_f;
   CGparameter vid_size_v;
   CGparameter tex_size_v;
   CGparameter tex;
   CGparameter coord;
};

struct shader_program_cg
{
   CGprogram vprg;
   CGprogram fprg;

   CGparameter tex;
   CGparameter lut_tex;
   CGparameter color;
   CGparameter vertex;

   CGparameter vid_size_f;
   CGparameter tex_size_f;
   CGparameter out_size_f;
   CGparameter frame_cnt_f;
   CGparameter frame_dir_f;
   CGparameter rotation_f;
   CGparameter originalaspect_f;
   CGparameter originalaspectrotated_f;
   CGparameter vid_size_v;
   CGparameter tex_size_v;
   CGparameter out_size_v;
   CGparameter frame_cnt_v;
   CGparameter frame_dir_v;
   CGparameter rotation_v;
   CGparameter originalaspect_v;
   CGparameter originalaspectrotated_v;
   CGparameter mvp;

   struct cg_fbo_params fbo[GFX_MAX_SHADERS];
   struct cg_fbo_params orig;
   struct cg_fbo_params feedback;
   struct cg_fbo_params prev[PREV_TEXTURES];
};

typedef struct cg_shader_data
{
   struct video_shader *shader;
   CGcontext cgCtx;
   CGparameter attribs_elems[32 * PREV_TEXTURES + 2 + 4 + GFX_MAX_SHADERS];
   CGprofile cgVProf;
   CGprofile cgFProf;
   struct shader_program_cg prg[VIDEO_SHADER_PROGRAM_COUNT];
   size_t attribs_index;
   GLuint lut_textures[GFX_MAX_TEXTURES];
   unsigned media_source_dims;
   unsigned rotation_override; /* 0: none, 1..4: rot + 1 */
   unsigned active_idx;
   unsigned plastic_tried;
   char alias_define[GFX_MAX_SHADERS][128];
} cg_shader_data_t;

struct uniform_cg
{
   CGparameter loc;
};

#define gl_cg_set_coord_array(param, cg, ptr, len) \
{ \
   cgGLSetParameterPointer(param, len, GL_FLOAT, 0, ptr); \
   cgGLEnableClientState(param); \
   cg->attribs_elems[cg->attribs_index++] = param; \
}

#define cg_gl_set_texture_parameter(param, texture) \
   if (param) \
   { \
      cgGLSetTextureParameter(param, texture); \
      cgGLEnableTextureParameter(param); \
   }

static void gl_cg_set_uniform_parameter(
      void *data,
      struct uniform_info *param,
      void *uniform_data)
{
   CGparameter location;
   cg_shader_data_t *cg        = (cg_shader_data_t*)data;

   if (!param || !param->enabled)
      return;

   if (param->lookup.enable)
   {
      char ident[64];
      CGprogram prog = 0;

      ident[0] = '\0';

      switch (param->lookup.type)
      {
         case SHADER_PROGRAM_VERTEX:
            prog = cg->prg[param->lookup.idx].vprg;
            break;
         case SHADER_PROGRAM_FRAGMENT:
         default:
            prog = cg->prg[param->lookup.idx].fprg;
            break;
      }

      if (param->lookup.add_prefix)
      {
         size_t _len = strlcpy_lit(ident, "IN.", sizeof(ident));
         strlcpy(ident + _len, param->lookup.ident, sizeof(ident) - _len);
      }
      location = cgGetNamedParameter(prog, param->lookup.add_prefix ? ident : param->lookup.ident);
   }
   else
   {
      struct uniform_cg *cg_param = (struct uniform_cg*)uniform_data;
      location = cg_param->loc;
   }

   switch (param->type)
   {
      case UNIFORM_1F:
         cgGLSetParameter1f(location, param->result.f.v0);
         break;
      case UNIFORM_2F:
         cgGLSetParameter2f(location, param->result.f.v0, param->result.f.v1);
         break;
      case UNIFORM_3F:
         cgGLSetParameter3f(location, param->result.f.v0, param->result.f.v1,
               param->result.f.v2);
         break;
      case UNIFORM_4F:
         cgGLSetParameter4f(location, param->result.f.v0, param->result.f.v1,
               param->result.f.v2, param->result.f.v3);
         break;
      case UNIFORM_1FV:
         cgGLSetParameter1fv(location, param->result.floatv);
         break;
      case UNIFORM_2FV:
         cgGLSetParameter2fv(location, param->result.floatv);
         break;
      case UNIFORM_3FV:
         cgGLSetParameter3fv(location, param->result.floatv);
         break;
      case UNIFORM_4FV:
         if (param->count)
            cgGLSetParameterArray4f(location, 0, param->count, param->result.floatv);
         else
            cgGLSetParameter4fv(location, param->result.floatv);
         break;
      case UNIFORM_1I:
         /* Unimplemented - Cg limitation */
         break;
   }
}

#ifdef RARCH_CG_DEBUG
static void cg_err_handler(CGcontext ctx, CGerror err, void *data)
{
   switch (err)
   {
      case CG_INVALID_PARAM_HANDLE_ERROR:
         RARCH_ERR("[Cg] Invalid param handle.\n");
         break;

      case CG_INVALID_PARAMETER_ERROR:
         RARCH_ERR("[Cg] Invalid parameter.\n");
         break;

      default:
         break;
   }

   RARCH_ERR("[Cg] Error: \"%s\".\n", cgGetErrorString(err));
}
#endif

static void gl_cg_reset_attrib(void *data)
{
   size_t i;
   cg_shader_data_t *cg = (cg_shader_data_t*)data;
   for (i = 0; i < cg->attribs_index; i++)
      cgGLDisableClientState(cg->attribs_elems[i]);
   cg->attribs_index = 0;
}

static bool gl_cg_set_mvp(void *shader_data,
      const void *mat_data)
{
   cg_shader_data_t *cg = (cg_shader_data_t*)shader_data;
   if (cg && cg->prg[cg->active_idx].mvp)
   {
      const math_matrix_4x4 *mat = (const math_matrix_4x4*)mat_data;
      cgGLSetMatrixParameterfc(cg->prg[cg->active_idx].mvp, mat->data);
      return true;
   }

   return false;
}

static bool gl_cg_set_coords(void *shader_data,
      const struct video_coords *coords)
{
   cg_shader_data_t *cg = (cg_shader_data_t*)shader_data;

   if (!cg || !coords)
   {
      if (coords)
         return false;
      return true;
   }

   /* A NULL stream means the caller has nothing for that attribute;
    * leave it unbound rather than walk a NULL pointer. */
   if (cg->prg[cg->active_idx].vertex && coords->vertex)
      gl_cg_set_coord_array(cg->prg[cg->active_idx].vertex, cg, coords->vertex, 2);

   if (cg->prg[cg->active_idx].tex && coords->tex_coord)
      gl_cg_set_coord_array(cg->prg[cg->active_idx].tex, cg, coords->tex_coord, 2);

   if (cg->prg[cg->active_idx].lut_tex && coords->lut_tex_coord)
      gl_cg_set_coord_array(cg->prg[cg->active_idx].lut_tex, cg, coords->lut_tex_coord, 2);

   if (cg->prg[cg->active_idx].color && coords->color)
      gl_cg_set_coord_array(cg->prg[cg->active_idx].color, cg, coords->color, 4);

   return true;
}

static void gl_cg_set_texture_info(
      cg_shader_data_t *cg,
      const struct cg_fbo_params *params,
      const struct video_tex_info *info)
{
   CGparameter param                     = params->tex;

   cg_gl_set_texture_parameter(param, info->tex);

   set_param_2f(params->vid_size_v,
         info->input_size[0], info->input_size[1]);
   set_param_2f(params->vid_size_f,
         info->input_size[0], info->input_size[1]);
   set_param_2f(params->tex_size_v,
         info->tex_size[0],   info->tex_size[1]);
   set_param_2f(params->tex_size_f,
         info->tex_size[0],   info->tex_size[1]);

   if (params->coord)
      gl_cg_set_coord_array(params->coord, cg, info->coord, 2);
}

static void gl_cg_set_params(void *dat, void *shader_data)
{
   unsigned int i;
   int rot;
   float originalaspectrotated;
   video_shader_ctx_params_t          *params =
      (video_shader_ctx_params_t*)dat;
   unsigned width                             = VIDEO_SCALE_W(params->dims);
   unsigned height                            = VIDEO_SCALE_H(params->dims);
   unsigned tex_width                         = VIDEO_SCALE_W(params->tex_dims);
   unsigned tex_height                        = VIDEO_SCALE_H(params->tex_dims);
   unsigned out_width                         = VIDEO_SCALE_W(params->out_dims);
   unsigned out_height                        = VIDEO_SCALE_H(params->out_dims);
   unsigned frame_count                       = params->frame_counter;
   const void *_info                          = params->info;
   const void *_prev_info                     = params->prev_info;
   const void *_feedback_info                 = params->feedback_info;
   const void *_fbo_info                      = params->fbo_info;
   unsigned fbo_info_cnt                      = params->fbo_info_cnt;
   const struct video_tex_info *info          = (const struct video_tex_info*)_info;
   const struct video_tex_info *prev_info     = (const struct video_tex_info*)_prev_info;
   const struct video_tex_info *feedback_info = (const struct video_tex_info*)_feedback_info;
   const struct video_tex_info *fbo_info      = (const struct video_tex_info*)_fbo_info;
   cg_shader_data_t *cg                       = (cg_shader_data_t*)shader_data;

   if (!cg || (cg->active_idx == 0))
         return;
   if (cg->active_idx == VIDEO_SHADER_STOCK_BLEND)
      return;

   /* Set frame. */
   set_param_2f(cg->prg[cg->active_idx].vid_size_f, width, height);
   set_param_2f(cg->prg[cg->active_idx].tex_size_f, tex_width, tex_height);
   set_param_2f(cg->prg[cg->active_idx].out_size_f, out_width, out_height);

#ifdef HAVE_REWIND
   if (!cg->media_source_dims && state_manager_frame_is_reversed())
   {
      cg_gl_set_param_1f(cg->prg[cg->active_idx].frame_dir_f, -1.0);
      cg_gl_set_param_1f(cg->prg[cg->active_idx].frame_dir_v, -1.0);
   }
   else
#endif
   {
      cg_gl_set_param_1f(cg->prg[cg->active_idx].frame_dir_f, 1.0);
      cg_gl_set_param_1f(cg->prg[cg->active_idx].frame_dir_v, 1.0);
   }
   rot = (int)(cg->rotation_override
            ? (cg->rotation_override - 1)
            : (cg->media_source_dims
               ? 0u : video_driver_get_rotation_snapshot()));
   cg_gl_set_param_1f(cg->prg[cg->active_idx].rotation_f, (float)rot);
   cg_gl_set_param_1f(cg->prg[cg->active_idx].rotation_v, (float)rot);

   cg_gl_set_param_1f(cg->prg[cg->active_idx].originalaspect_f, (float)(cg->media_source_dims
            ? (float)VIDEO_SCALE_W(cg->media_source_dims) / VIDEO_SCALE_H(cg->media_source_dims)
            : video_driver_get_core_aspect()));
   cg_gl_set_param_1f(cg->prg[cg->active_idx].originalaspect_v, (float)(cg->media_source_dims
            ? (float)VIDEO_SCALE_W(cg->media_source_dims) / VIDEO_SCALE_H(cg->media_source_dims)
            : video_driver_get_core_aspect()));

   /* OriginalAspectRotated: return 1/aspect for 90 and 270 rotated content */
   originalaspectrotated = (cg->media_source_dims
            ? (float)VIDEO_SCALE_W(cg->media_source_dims) / VIDEO_SCALE_H(cg->media_source_dims)
            : video_driver_get_core_aspect());
   if (rot == 1 || rot == 3)
      originalaspectrotated = 1/originalaspectrotated;
   cg_gl_set_param_1f(cg->prg[cg->active_idx].originalaspectrotated_f, (float)originalaspectrotated);
   cg_gl_set_param_1f(cg->prg[cg->active_idx].originalaspectrotated_v, (float)originalaspectrotated);

   set_param_2f(cg->prg[cg->active_idx].vid_size_v, width, height);
   set_param_2f(cg->prg[cg->active_idx].tex_size_v, tex_width, tex_height);
   set_param_2f(cg->prg[cg->active_idx].out_size_v, out_width, out_height);

   if (  cg->prg[cg->active_idx].frame_cnt_f ||
         cg->prg[cg->active_idx].frame_cnt_v)
   {
      unsigned modulo = cg->shader->pass[cg->active_idx - 1].frame_count_mod;
      if (modulo)
         frame_count %= modulo;
      else
         /* fp32 mantissa is 23 bits; integers above 2^24 cannot be
          * represented exactly. Mask to 24 bits when the shader pass
          * has not declared its own modulo, so (float)frame_count stays
          * bit-exact and time-based Cg shaders keep animating beyond
          * ~77 h of continuous play. */
         frame_count &= 0xFFFFFFu;

      cg_gl_set_param_1f(cg->prg[cg->active_idx].frame_cnt_f, (float)frame_count);
      cg_gl_set_param_1f(cg->prg[cg->active_idx].frame_cnt_v, (float)frame_count);
   }

   /* Set lookup textures. */
   for (i = 0; i < cg->shader->luts; i++)
   {
      CGparameter fparam = cgGetNamedParameter(
            cg->prg[cg->active_idx].fprg, cg->shader->lut[i].id);
      CGparameter vparam = cgGetNamedParameter(cg->prg[cg->active_idx].vprg,
		  cg->shader->lut[i].id);

      cg_gl_set_texture_parameter(fparam, cg->lut_textures[i]);
      cg_gl_set_texture_parameter(vparam, cg->lut_textures[i]);
   }

   if (cg->active_idx)
   {
      /* Set original texture. */
      gl_cg_set_texture_info(cg, &cg->prg[cg->active_idx].orig, info);

      /* Set feedback texture. */
      gl_cg_set_texture_info(cg, &cg->prg[cg->active_idx].feedback, feedback_info);

      /* Bind FBO textures. */
      for (i = 0; i < fbo_info_cnt; i++)
         gl_cg_set_texture_info(cg, &cg->prg[cg->active_idx].fbo[i], &fbo_info[i]);
   }

   /* Set previous textures. */
   for (i = 0; i < PREV_TEXTURES; i++)
      gl_cg_set_texture_info(cg, &cg->prg[cg->active_idx].prev[i], &prev_info[i]);

   /* #pragma parameters. */
   for (i = 0; i < cg->shader->num_parameters; i++)
   {
      CGparameter param_v = cgGetNamedParameter(
            cg->prg[cg->active_idx].vprg, cg->shader->parameters[i].id);
      CGparameter param_f = cgGetNamedParameter(
            cg->prg[cg->active_idx].fprg, cg->shader->parameters[i].id);
      float v = video_shader_param_get(&cg->shader->parameters[i]);
      cg_gl_set_param_1f(param_v, v);
      cg_gl_set_param_1f(param_f, v);
   }
}

static void gl_cg_deinit_progs(void *data)
{
   unsigned i;
   cg_shader_data_t *cg = (cg_shader_data_t*)data;

   if (!cg)
      return;

   RARCH_LOG("[Cg] Destroying programs.\n");
   cgGLUnbindProgram(cg->cgFProf);
   cgGLUnbindProgram(cg->cgVProf);

   /* Programs may alias [0]. */
   for (i = 1; i < VIDEO_SHADER_PROGRAM_COUNT; i++)
   {
      if (cg->prg[i].fprg && cg->prg[i].fprg != cg->prg[0].fprg)
         cgDestroyProgram(cg->prg[i].fprg);
      if (cg->prg[i].vprg && cg->prg[i].vprg != cg->prg[0].vprg)
         cgDestroyProgram(cg->prg[i].vprg);
   }

   if (cg->prg[0].fprg)
      cgDestroyProgram(cg->prg[0].fprg);
   if (cg->prg[0].vprg)
      cgDestroyProgram(cg->prg[0].vprg);

   memset(cg->prg, 0, sizeof(cg->prg));
}

static void gl_cg_destroy_resources(void *data)
{
   cg_shader_data_t *cg = (cg_shader_data_t*)data;
   if (!cg)
      return;

   gl_cg_reset_attrib(data);

   gl_cg_deinit_progs(data);

   if (cg->shader && cg->shader->luts)
   {
      glDeleteTextures(cg->shader->luts, cg->lut_textures);
      memset(cg->lut_textures, 0, sizeof(cg->lut_textures));
   }

   free(cg->shader);
   cg->shader = NULL;
}

/* Final deinit. */
static void gl_cg_deinit_context_state(void *data)
{
   cg_shader_data_t *cg = (cg_shader_data_t*)data;
   if (cg->cgCtx)
   {
      RARCH_LOG("[Cg] Destroying context.\n");
      cgDestroyContext(cg->cgCtx);
   }
   cg->cgCtx = NULL;
}

/* Full deinit. */
static void gl_cg_deinit(void *data)
{
   cg_shader_data_t *cg = (cg_shader_data_t*)data;
   if (!cg)
      return;

   gl_cg_destroy_resources(cg);
   gl_cg_deinit_context_state(cg);

   free(cg);
}

static bool gl_cg_compile_program(
      void *data,
      unsigned idx,
      void *program_data,
      struct shader_program_info *program_info)
{
   const char *argv[2 + GFX_MAX_SHADERS];
   const char *list                  = NULL;
   bool ret                          = true;
   char *listing_f                   = NULL;
   char *listing_v                   = NULL;
   unsigned i, argc                  = 0;
   struct shader_program_cg *program = (struct shader_program_cg*)program_data;
   cg_shader_data_t              *cg = (cg_shader_data_t*)data;

   if (!program)
      program = &cg->prg[idx];

   argv[argc++] = "-DPARAMETER_UNIFORM";

   for (i = 0; i < GFX_MAX_SHADERS; i++)
   {
      if (*(cg->alias_define[i]))
         argv[argc++] = cg->alias_define[i];
   }

   argv[argc] = NULL;

   if (program_info->is_file)
      program->fprg = cgCreateProgramFromFile(
            cg->cgCtx, CG_SOURCE,
            program_info->combined, cg->cgFProf, "main_fragment", argv);
   else
      program->fprg = cgCreateProgram(cg->cgCtx, CG_SOURCE,
            program_info->combined, cg->cgFProf, "main_fragment", argv);

   list = cgGetLastListing(cg->cgCtx);

   if (list)
      listing_f = strdup(list);

   list = NULL;

   if (program_info->is_file)
      program->vprg = cgCreateProgramFromFile(
            cg->cgCtx, CG_SOURCE,
            program_info->combined, cg->cgVProf, "main_vertex", argv);
   else
      program->vprg = cgCreateProgram(cg->cgCtx, CG_SOURCE,
            program_info->combined, cg->cgVProf, "main_vertex", argv);

   list = cgGetLastListing(cg->cgCtx);

   if (list)
      listing_v = strdup(list);

   if (!program->fprg || !program->vprg)
   {
      RARCH_ERR("[Cg] Error: %s.\n", cgGetErrorString(cgGetError()));
      if (listing_f)
         RARCH_ERR("[Cg] Fragment: %s.\n", listing_f);
      else if (listing_v)
         RARCH_ERR("[Cg] Vertex: %s.\n", listing_v);

      ret = false;
      goto end;
   }

   cgGLLoadProgram(program->fprg);
   cgGLLoadProgram(program->vprg);

end:
   free(listing_f);
   free(listing_v);
   return ret;
}

static void gl_cg_set_program_base_attrib(void *data, unsigned i)
{
   cg_shader_data_t      *cg = (cg_shader_data_t*)data;
   CGparameter         param = cgGetFirstParameter(
         cg->prg[i].vprg, CG_PROGRAM);

   for (; param; param = cgGetNextParameter(param))
   {
      const char *semantic = NULL;
      if (     (cgGetParameterDirection(param)   != CG_IN)
            || (cgGetParameterVariability(param) != CG_VARYING))
         continue;

      semantic = cgGetParameterSemantic(param);
      if (!semantic)
         continue;

      RARCH_LOG("[Cg] Found semantic \"%s\" in prog #%u.\n", semantic, i);

      if (
               string_is_equal(semantic, "TEXCOORD")
            || string_is_equal(semantic, "TEXCOORD0")
         )
         cg->prg[i].tex     = param;
      else if (
               string_is_equal(semantic, "COLOR")
            || string_is_equal(semantic, "COLOR0")
            )
            cg->prg[i].color   = param;
      else if (string_is_equal(semantic, "POSITION"))
         cg->prg[i].vertex  = param;
      else if (string_is_equal(semantic, "TEXCOORD1"))
         cg->prg[i].lut_tex = param;
   }

   if (!cg->prg[i].tex)
      cg->prg[i].tex     = cgGetNamedParameter(cg->prg[i].vprg, "IN.tex_coord");
   if (!cg->prg[i].color)
      cg->prg[i].color   = cgGetNamedParameter(cg->prg[i].vprg, "IN.color");
   if (!cg->prg[i].vertex)
      cg->prg[i].vertex  = cgGetNamedParameter(cg->prg[i].vprg, "IN.vertex_coord");
   if (!cg->prg[i].lut_tex)
      cg->prg[i].lut_tex = cgGetNamedParameter(cg->prg[i].vprg, "IN.lut_tex_coord");
}

static bool gl_cg_load_stock(void *data)
{
   struct shader_program_info program_info;
   cg_shader_data_t *cg  = (cg_shader_data_t*)data;

   program_info.combined = stock_cg_gl_program;
   program_info.is_file  = false;

   if (!gl_cg_compile_program(data, 0, &cg->prg[0], &program_info))
   {
      RARCH_ERR("[Cg] Failed to compile passthrough shader, is something wrong with your environment?\n");
      return false;
   }

   gl_cg_set_program_base_attrib(data, 0);

   return true;
}

static bool gl_cg_load_plain(void *data, const char *path)
{
   cg_shader_data_t *cg = (cg_shader_data_t*)data;

   if (!gl_cg_load_stock(cg))
      return false;

   cg->shader = (struct video_shader*)
      calloc(1, sizeof(*cg->shader));
   if (!cg->shader)
      return false;

   cg->shader->passes = 1;

   if (!path || !*path)
   {
      RARCH_LOG("[Cg] Loading stock Cg file.\n");
      cg->prg[1] = cg->prg[0];
   }
   else
   {
      struct shader_program_info program_info;

      program_info.combined = path;
      program_info.is_file  = true;

      RARCH_LOG("[Cg] Loading Cg file: \"%s\".\n", path);
      strlcpy(cg->shader->pass[0].source.path, path,
            sizeof(cg->shader->pass[0].source.path));
      if (!gl_cg_compile_program(data, 1, &cg->prg[1], &program_info))
         return false;
   }

   video_shader_resolve_parameters(cg->shader);
   video_shader_load_current_parameter_values(NULL, cg->shader);
   return true;
}

static bool gl_cg_load_shader(void *data, unsigned i)
{
   struct shader_program_info program_info;
   cg_shader_data_t *cg  = (cg_shader_data_t*)data;

   program_info.combined = cg->shader->pass[i].source.path;
   program_info.is_file  = true;

   RARCH_LOG("[Cg] Loading Cg shader: \"%s\".\n",
         cg->shader->pass[i].source.path);

   if (!gl_cg_compile_program(data, i + 1, &cg->prg[i + 1],&program_info))
      return false;

   return true;
}

static bool gl_cg_load_preset(void *data, const char *path)
{
   unsigned i;
   cg_shader_data_t *cg = (cg_shader_data_t*)data;

   if (!gl_cg_load_stock(cg))
      return false;

   RARCH_LOG("[Cg] Loading Cg meta-shader: \"%s\".\n", path);

   cg->shader = (struct video_shader*)calloc(1, sizeof(*cg->shader));
   if (!cg->shader)
   {
      return false;
   }

   if (!video_shader_load_preset_into_shader(path, cg->shader))
   {
      RARCH_ERR("[Cg] Failed to parse CGP file.\n");
      return false;
   }

   if (cg->shader->passes > GFX_MAX_SHADERS - 3)
   {
      RARCH_WARN("[Cg] Too many shaders... Capping shader amount to %d.\n",
            GFX_MAX_SHADERS - 3);
      cg->shader->passes = GFX_MAX_SHADERS - 3;
   }

   for (i = 0; i < cg->shader->passes; i++)
   {
      if (*cg->shader->pass[i].alias)
         snprintf(cg->alias_define[i],
               sizeof(cg->alias_define[i]),
               "-D%s_ALIAS",
               cg->shader->pass[i].alias);
   }

   for (i = 0; i < cg->shader->passes; i++)
   {
      if (!gl_cg_load_shader(cg, i))
      {
         RARCH_ERR("[Cg] Failed to load shaders.\n");
         return false;
      }
   }

   if (!gl2_load_luts(cg->shader, cg->lut_textures))
   {
      RARCH_ERR("[Cg] Failed to load lookup textures.\n");
      return false;
   }

   return true;
}

static void gl_cg_set_pass_attrib(
      struct shader_program_cg *program,
      struct cg_fbo_params *fbo,
      const char *attr)
{
   char attr_buf[64];
   size_t _len = strlcpy(attr_buf, attr, sizeof(attr_buf));
   snprintf(attr_buf + _len, sizeof(attr_buf) - _len, ".texture");
   if (!fbo->tex)
      fbo->tex = cgGetNamedParameter(program->fprg, attr_buf);

   snprintf(attr_buf + _len, sizeof(attr_buf) - _len, ".tex_coord");
   if (!fbo->coord)
      fbo->coord = cgGetNamedParameter(program->vprg, attr_buf);

   snprintf(attr_buf + _len, sizeof(attr_buf) - _len, ".video_size");
   if (!fbo->vid_size_v)
      fbo->vid_size_v = cgGetNamedParameter(program->vprg, attr_buf);
   if (!fbo->vid_size_f)
      fbo->vid_size_f = cgGetNamedParameter(program->fprg, attr_buf);

   snprintf(attr_buf + _len, sizeof(attr_buf) - _len, ".texture_size");
   if (!fbo->tex_size_v)
      fbo->tex_size_v = cgGetNamedParameter(program->vprg, attr_buf);
   if (!fbo->tex_size_f)
      fbo->tex_size_f = cgGetNamedParameter(program->fprg, attr_buf);

}

static INLINE void gl_cg_set_shaders(CGprogram frag, CGprogram vert)
{
   cgGLBindProgram(frag);
   cgGLBindProgram(vert);
}

static void gl_cg_set_program_attributes(void *data, unsigned i)
{
   unsigned j;
   cg_shader_data_t *cg = (cg_shader_data_t*)data;

   if (!cg)
      return;

   gl_cg_set_shaders(cg->prg[i].fprg, cg->prg[i].vprg);

   gl_cg_set_program_base_attrib(cg, i);

   cg->prg[i].vid_size_f = cgGetNamedParameter (cg->prg[i].fprg, "IN.video_size");
   cg->prg[i].tex_size_f = cgGetNamedParameter (cg->prg[i].fprg, "IN.texture_size");
   cg->prg[i].out_size_f = cgGetNamedParameter (cg->prg[i].fprg, "IN.output_size");
   cg->prg[i].frame_cnt_f = cgGetNamedParameter(cg->prg[i].fprg, "IN.frame_count");
   cg->prg[i].frame_dir_f = cgGetNamedParameter(cg->prg[i].fprg, "IN.frame_direction");
   cg->prg[i].rotation_f  = cgGetNamedParameter(cg->prg[i].fprg, "IN.rotation");
   cg->prg[i].originalaspect_f = cgGetNamedParameter(cg->prg[i].fprg, "IN.originalaspect");
   cg->prg[i].originalaspectrotated_f = cgGetNamedParameter(cg->prg[i].fprg, "IN.originalaspectrotated");
   cg->prg[i].vid_size_v = cgGetNamedParameter (cg->prg[i].vprg, "IN.video_size");
   cg->prg[i].tex_size_v = cgGetNamedParameter (cg->prg[i].vprg, "IN.texture_size");
   cg->prg[i].out_size_v = cgGetNamedParameter (cg->prg[i].vprg, "IN.output_size");
   cg->prg[i].frame_cnt_v = cgGetNamedParameter(cg->prg[i].vprg, "IN.frame_count");
   cg->prg[i].frame_dir_v = cgGetNamedParameter(cg->prg[i].vprg, "IN.frame_direction");
   cg->prg[i].rotation_v  = cgGetNamedParameter(cg->prg[i].vprg, "IN.rotation");
   cg->prg[i].originalaspect_v = cgGetNamedParameter(cg->prg[i].fprg, "IN.originalaspect");
   cg->prg[i].originalaspectrotated_v = cgGetNamedParameter(cg->prg[i].fprg, "IN.originalaspectrotated");

   cg->prg[i].mvp                 = cgGetNamedParameter(cg->prg[i].vprg, "modelViewProj");
   if (!cg->prg[i].mvp)
      cg->prg[i].mvp              = cgGetNamedParameter(cg->prg[i].vprg, "IN.mvp_matrix");

   cg->prg[i].orig.tex            = cgGetNamedParameter(cg->prg[i].fprg, "ORIG.texture");
   cg->prg[i].orig.vid_size_v     = cgGetNamedParameter(cg->prg[i].vprg, "ORIG.video_size");
   cg->prg[i].orig.vid_size_f     = cgGetNamedParameter(cg->prg[i].fprg, "ORIG.video_size");
   cg->prg[i].orig.tex_size_v     = cgGetNamedParameter(cg->prg[i].vprg, "ORIG.texture_size");
   cg->prg[i].orig.tex_size_f     = cgGetNamedParameter(cg->prg[i].fprg, "ORIG.texture_size");
   cg->prg[i].orig.coord          = cgGetNamedParameter(cg->prg[i].vprg, "ORIG.tex_coord");

   cg->prg[i].feedback.tex        = cgGetNamedParameter(cg->prg[i].fprg, "FEEDBACK.texture");
   cg->prg[i].feedback.vid_size_v = cgGetNamedParameter(cg->prg[i].vprg, "FEEDBACK.video_size");
   cg->prg[i].feedback.vid_size_f = cgGetNamedParameter(cg->prg[i].fprg, "FEEDBACK.video_size");
   cg->prg[i].feedback.tex_size_v = cgGetNamedParameter(cg->prg[i].vprg, "FEEDBACK.texture_size");
   cg->prg[i].feedback.tex_size_f = cgGetNamedParameter(cg->prg[i].fprg, "FEEDBACK.texture_size");
   cg->prg[i].feedback.coord      = cgGetNamedParameter(cg->prg[i].vprg, "FEEDBACK.tex_coord");

   if (i > 1)
   {
      char pass_str[64];
      size_t _len = strlcpy_lit(pass_str, "PASSPREV", sizeof(pass_str));
      snprintf(pass_str + _len, sizeof(pass_str) - _len, "%u", i);
      gl_cg_set_pass_attrib(&cg->prg[i], &cg->prg[i].orig, pass_str);
   }

   for (j = 0; j < PREV_TEXTURES; j++)
   {
      char attr_buf_tex[64];
      char attr_buf_vid_size[64];
      char attr_buf_tex_size[64];
      char attr_buf_coord[64];
      static const char *prev_names[PREV_TEXTURES] = {
         "PREV",
         "PREV1",
         "PREV2",
         "PREV3",
         "PREV4",
         "PREV5",
         "PREV6",
      };

      attr_buf_tex[0] = attr_buf_vid_size[0] = attr_buf_tex_size[0] =
         attr_buf_coord[0] = '\0';

      snprintf(attr_buf_tex,      sizeof(attr_buf_tex),
            "%s.texture", prev_names[j]);
      snprintf(attr_buf_vid_size, sizeof(attr_buf_vid_size),
            "%s.video_size", prev_names[j]);
      snprintf(attr_buf_tex_size, sizeof(attr_buf_tex_size),
            "%s.texture_size", prev_names[j]);
      snprintf(attr_buf_coord,    sizeof(attr_buf_coord),
            "%s.tex_coord", prev_names[j]);

      cg->prg[i].prev[j].tex = cgGetNamedParameter(cg->prg[i].fprg,
            attr_buf_tex);

      cg->prg[i].prev[j].vid_size_v =
         cgGetNamedParameter(cg->prg[i].vprg, attr_buf_vid_size);
      cg->prg[i].prev[j].vid_size_f =
         cgGetNamedParameter(cg->prg[i].fprg, attr_buf_vid_size);

      cg->prg[i].prev[j].tex_size_v =
         cgGetNamedParameter(cg->prg[i].vprg, attr_buf_tex_size);
      cg->prg[i].prev[j].tex_size_f =
         cgGetNamedParameter(cg->prg[i].fprg, attr_buf_tex_size);

      cg->prg[i].prev[j].coord = cgGetNamedParameter(cg->prg[i].vprg,
            attr_buf_coord);
   }

   for (j = 0; j + 1 < i; j++)
   {
      char pass_str[64];

      pass_str[0] = '\0';

      snprintf(pass_str, sizeof(pass_str), "PASS%u", j + 1);
      gl_cg_set_pass_attrib(&cg->prg[i], &cg->prg[i].fbo[j], pass_str);
      snprintf(pass_str, sizeof(pass_str), "PASSPREV%u", i - (j + 1));
      gl_cg_set_pass_attrib(&cg->prg[i], &cg->prg[i].fbo[j], pass_str);

      if (*cg->shader->pass[j].alias)
         gl_cg_set_pass_attrib(&cg->prg[i], &cg->prg[i].fbo[j],
               cg->shader->pass[j].alias);
   }
}

/* These optional menu programs use only the stock vertex inputs and
 * transform. Avoid probing core shader passes and feedback textures. */
static void gl_cg_compile_plastic(cg_shader_data_t *cg, unsigned i)
{
   char source[2048];
   struct shader_program_info info;
   const char *prefix =
      "#define vec2 float2\n#define vec3 float3\n#define vec4 float4\n"
      "#define mix lerp\n#define XMB_SAMPLE(p) tex2D(s0,p)\n"
      "#define dFdx ddx\n#define dFdy ddy\n"
      "#define XMB_COVERAGE(p) XMB_SAMPLE(p).a\n"
      "struct input{float2 tex_coord;float4 color;float4 vertex_coord;"
      "uniform float4x4 mvp_matrix;};"
      "struct vertex_data{float2 tex;float4 color;};"
      "float4 main_fragment(input IN,vertex_data vert,"
      "uniform sampler2D s0:TEXUNIT0):COLOR{"
      "float2 uv=vert.tex;float4 tint=vert.color;";
   const char *suffix =
      "return plastic;}void main_vertex(out float4 oPosition:POSITION,"
      "input IN,out vertex_data vert){"
      "oPosition=mul(IN.mvp_matrix,IN.vertex_coord);"
      "vert=vertex_data(IN.tex_coord,IN.color);}";

   cg->plastic_tried |= i == VIDEO_SHADER_XMB_PLASTIC ? 1 : 2;
   if (!xmb_plastic_source(source, sizeof(source), prefix, suffix,
            i == VIDEO_SHADER_XMB_FONT_PLASTIC))
      return;
   info.combined = source;
   info.is_file = false;
   if (!gl_cg_compile_program(cg, i, &cg->prg[i], &info))
      return;
   gl_cg_set_program_base_attrib(cg, i);
   cg->prg[i].mvp = cgGetNamedParameter(cg->prg[i].vprg, "IN.mvp_matrix");
}

static void *gl_cg_init(void *data, const char *path)
{
   unsigned i;
   cg_shader_data_t *cg = (cg_shader_data_t*)
      calloc(1, sizeof(cg_shader_data_t));

   if (!cg)
      return NULL;

#ifdef HAVE_CG_RUNTIME_COMPILER
   cgRTCgcInit();
#endif

   cg->cgCtx = cgCreateContext();

   if (!cg->cgCtx)
   {
      RARCH_ERR("[Cg] Failed to create Cg context.\n");
      goto error;
   }

#ifdef RARCH_CG_DEBUG
   cgGLSetDebugMode(CG_TRUE);
   cgSetErrorHandler(cg_err_handler, NULL);
#endif

   cg->cgFProf = cgGLGetLatestProfile(CG_GL_FRAGMENT);
   cg->cgVProf = cgGLGetLatestProfile(CG_GL_VERTEX);

   if (
            cg->cgFProf == CG_PROFILE_UNKNOWN
         || cg->cgVProf == CG_PROFILE_UNKNOWN)
   {
      RARCH_ERR("[Cg] Invalid profile type.\n");
      goto error;
   }

   RARCH_LOG("[Cg] Vertex profile: %s.\n",   cgGetProfileString(cg->cgVProf));
   RARCH_LOG("[Cg] Fragment profile: %s.\n", cgGetProfileString(cg->cgFProf));
   cgGLSetOptimalOptions(cg->cgFProf);
   cgGLSetOptimalOptions(cg->cgVProf);
   cgGLEnableProfile(cg->cgFProf);
   cgGLEnableProfile(cg->cgVProf);

   memset(cg->alias_define, 0, sizeof(cg->alias_define));

   {
      bool is_preset;
      enum rarch_shader_type type =
         video_shader_get_type_from_ext(path_get_extension(path), &is_preset);

      if (path && *path && type != RARCH_SHADER_CG)
      {
         RARCH_ERR("[Cg] Invalid shader type, falling back to stock.\n");
         path = NULL;
      }

      if (path && *path && is_preset)
      {
         if (!gl_cg_load_preset(cg, path))
            goto error;
      }
      else
      {
         if (!gl_cg_load_plain(cg, path))
            goto error;
      }
   }

   cg->prg[0].mvp = cgGetNamedParameter(cg->prg[0].vprg, "IN.mvp_matrix");

   for (i = 1; i <= cg->shader->passes; i++)
      gl_cg_set_program_attributes(cg, i);

   /* If we aren't using last pass non-FBO shader,
    * this shader will be assumed to be "fixed-function".
    *
    * Just use prg[0] for that pass, which will be
    * pass-through. */
   cg->prg[cg->shader->passes + 1] = cg->prg[0];

   /* No need to apply Android hack in Cg. */
   cg->prg[VIDEO_SHADER_STOCK_BLEND] = cg->prg[0];
#if defined(HAVE_MENU) && defined(HAVE_XMB)
   /* Keep compilation out of the first frame when already enabled.
    * A later settings change can still request either program. */
   if (config_get_ptr()->bools.menu_xmb_plastic_effect_enable
         && string_is_equal(menu_driver_ident(), "xmb"))
   {
      gl_cg_compile_plastic(cg, VIDEO_SHADER_XMB_PLASTIC);
      gl_cg_compile_plastic(cg, VIDEO_SHADER_XMB_FONT_PLASTIC);
   }
#endif

   gl_cg_set_shaders(cg->prg[1].fprg, cg->prg[1].vprg);

   gl_cg_reset_attrib(cg);

   return cg;

error:
   gl_cg_destroy_resources(cg);
   if (!cg)
      free(cg);
   return NULL;
}

static void gl_cg_use(void *data, void *shader_data, unsigned idx, bool set_active)
{
   cg_shader_data_t *cg = (cg_shader_data_t*)shader_data;
   if (cg && (idx == VIDEO_SHADER_XMB_PLASTIC
         || idx == VIDEO_SHADER_XMB_FONT_PLASTIC))
   {
      unsigned bit = idx == VIDEO_SHADER_XMB_PLASTIC ? 1 : 2;
      if (!(cg->plastic_tried & bit))
         gl_cg_compile_plastic(cg, idx);
      if (!cg->prg[idx].vprg || !cg->prg[idx].fprg)
         idx = VIDEO_SHADER_STOCK_BLEND;
   }
   if (cg && cg->prg[idx].vprg && cg->prg[idx].fprg)
   {
      if (set_active)
      {
         gl_cg_reset_attrib(cg);
         cg->active_idx = idx;
      }

      gl_cg_set_shaders(cg->prg[idx].fprg, cg->prg[idx].vprg);
   }
}

static unsigned gl_cg_num(void *data)
{
   cg_shader_data_t *cg = (cg_shader_data_t*)data;
   if (!cg)
      return 0;
   return cg->shader->passes;
}

static bool gl_cg_filter_type(void *data, unsigned idx, bool *smooth)
{
   cg_shader_data_t *cg = (cg_shader_data_t*)data;
   if (cg && idx &&
         (cg->shader->pass[idx - 1].filter != RARCH_FILTER_UNSPEC)
      )
   {
      *smooth = (cg->shader->pass[idx - 1].filter == RARCH_FILTER_LINEAR);
      return true;
   }

   return false;
}

static enum gfx_wrap_type gl_cg_wrap_type(void *data, unsigned idx)
{
   cg_shader_data_t *cg = (cg_shader_data_t*)data;
   if (cg && idx)
      return cg->shader->pass[idx - 1].wrap;
   return RARCH_WRAP_BORDER;
}

static void gl_cg_shader_scale(void *data, unsigned idx, struct gfx_fbo_scale *scale)
{
   cg_shader_data_t *cg = (cg_shader_data_t*)data;
   if (cg && idx)
      *scale        = cg->shader->pass[idx - 1].fbo;
   else
      scale->flags &= ~FBO_SCALE_FLAG_VALID;
}

static unsigned gl_cg_get_prev_textures(void *data)
{
   unsigned i, j;
   unsigned max_prev = 0;
   cg_shader_data_t *cg = (cg_shader_data_t*)data;

   if (!cg)
      return 0;

   for (i = 1; i <= cg->shader->passes; i++)
      for (j = 0; j < PREV_TEXTURES; j++)
         if (cg->prg[i].prev[j].tex)
            max_prev = MAX(j + 1, max_prev);

   return max_prev;
}

static bool gl_cg_get_feedback_pass(void *data, unsigned *pass)
{
   cg_shader_data_t *cg = (cg_shader_data_t*)data;
   if (!cg || cg->shader->feedback_pass < 0)
      return false;

   *pass = cg->shader->feedback_pass;
   return true;
}

static bool gl_cg_mipmap_input(void *data, unsigned idx)
{
   cg_shader_data_t *cg = (cg_shader_data_t*)data;
   if (cg && idx)
      return cg->shader->pass[idx - 1].mipmap;
   return false;
}

static struct video_shader *gl_cg_get_current_shader(void *data)
{
   cg_shader_data_t *cg = (cg_shader_data_t*)data;
   if (!cg)
      return NULL;
   return cg->shader;
}

static void gl_cg_get_flags(uint32_t *flags)
{
   BIT32_SET(*flags, GFX_CTX_FLAGS_SHADERS_CG);
}

#ifdef HAVE_SHADERPIPELINE
/* The varying input a vertex program reads its position from */
static CGparameter gl_cg_position_param(CGprogram prg)
{
   CGparameter param = cgGetFirstLeafParameter(prg, CG_PROGRAM);
   for (; param; param = cgGetNextLeafParameter(param))
   {
      const char *semantic;
      if (     cgGetParameterDirection(param)   != CG_IN
            || cgGetParameterVariability(param) != CG_VARYING)
         continue;
      if (     (semantic = cgGetParameterSemantic(param))
            && (!strcmp(semantic, "POSITION") || !strcmp(semantic, "POSITION0")))
         return param;
   }
   return 0;
}

/* A uniform of either program, named plainly or in the IN struct */
static CGparameter gl_cg_effect_param(CGprogram prg, const char *name,
      const char *in_name)
{
   CGparameter param = cgGetNamedParameter(prg, name);
   if (!param && in_name)
      param = cgGetNamedParameter(prg, in_name);
   return param;
}

/* The effects' own context: they outlive the backend's, which a preset
 * change remakes, and go with the video driver */
static CGcontext gl_cg_effect_ctx;
static unsigned  gl_cg_effect_count;

bool gl_cg_effect_compile(void *shader_data, gl_cg_effect_t *fx,
      const char *source)
{
   cg_shader_data_t *cg = (cg_shader_data_t*)shader_data;
   memset(fx, 0, sizeof(*fx));
   if (!cg || !cg->cgCtx || !source)
      return false;
   if (!gl_cg_effect_ctx && !(gl_cg_effect_ctx = cgCreateContext()))
      return false;
   gl_cg_effect_count++;
   fx->fprg = cgCreateProgram(gl_cg_effect_ctx, CG_SOURCE, source,
         cg->cgFProf, "main_fragment", NULL);
   fx->vprg = cgCreateProgram(gl_cg_effect_ctx, CG_SOURCE, source,
         cg->cgVProf, "main_vertex", NULL);
   if (     !fx->fprg || !fx->vprg
         || !(fx->position = gl_cg_position_param(fx->vprg)))
   {
      RARCH_ERR("[Cg] Could not compile a menu effect: %s.\n",
            cgGetErrorString(cgGetError()));
      gl_cg_effect_free(fx);
      return false;
   }
   cgGLLoadProgram(fx->fprg);
   cgGLLoadProgram(fx->vprg);
   fx->mvp           = cgGetNamedParameter(fx->vprg, "modelViewProj");
   fx->ribbon        = cgGetNamedParameter(fx->vprg, "Ribbon");
   fx->time_v        = gl_cg_effect_param(fx->vprg, "time", "IN.time");
   fx->time_f        = gl_cg_effect_param(fx->fprg, "time", "IN.time");
   fx->output_size_v = gl_cg_effect_param(fx->vprg, "OutputSize",
         "IN.OutputSize");
   fx->output_size_f = gl_cg_effect_param(fx->fprg, "OutputSize",
         "IN.OutputSize");
   return true;
}

void gl_cg_effect_begin(void *shader_data, const gl_cg_effect_t *fx,
      const float *mvp, float time, const float *ribbon, float output_w,
      float output_h, unsigned stride)
{
   /* The arrays the backend's own program left on: one of them may be
    * the attribute the effect's position aliases, which would win */
   if (shader_data)
      gl_cg_reset_attrib(shader_data);
   gl_cg_set_shaders(fx->fprg, fx->vprg);
   if (fx->mvp && mvp)
      cgGLSetMatrixParameterfc(fx->mvp, mvp);
   if (fx->time_v)
      cgGLSetParameter1f(fx->time_v, time);
   if (fx->time_f)
      cgGLSetParameter1f(fx->time_f, time);
   if (fx->ribbon && ribbon)
      cgGLSetParameterArray4f(fx->ribbon, 0, 50, ribbon);
   if (fx->output_size_v)
      cgGLSetParameter2f(fx->output_size_v, output_w, output_h);
   if (fx->output_size_f)
      cgGLSetParameter2f(fx->output_size_f, output_w, output_h);
   cgGLSetParameterPointer(fx->position, 2, GL_FLOAT, (GLsizei)stride,
         NULL);
   cgGLEnableClientState(fx->position);
}

void gl_cg_effect_end(const gl_cg_effect_t *fx)
{
   cgGLDisableClientState(fx->position);
}

void gl_cg_effect_free(gl_cg_effect_t *fx)
{
   if (fx->fprg)
      cgDestroyProgram(fx->fprg);
   if (fx->vprg)
      cgDestroyProgram(fx->vprg);
   memset(fx, 0, sizeof(*fx));
   /* The last one takes the context with it */
   if (gl_cg_effect_count && !--gl_cg_effect_count && gl_cg_effect_ctx)
   {
      cgDestroyContext(gl_cg_effect_ctx);
      gl_cg_effect_ctx = NULL;
   }
}
#endif

static void gl_cg_set_media_source(void *data, unsigned dims)
{
   ((cg_shader_data_t*)data)->media_source_dims = dims;
}

void gl_cg_set_rotation_override(void *data, int rot)
{
   ((cg_shader_data_t*)data)->rotation_override = (rot < 0)
      ? 0 : (unsigned)((rot & 3) + 1);
}

const shader_backend_t gl_cg_backend = {
   gl_cg_init,
   gl_cg_deinit,
   gl_cg_set_params,
   gl_cg_set_uniform_parameter,
   gl_cg_compile_program,
   gl_cg_use,
   gl_cg_num,
   gl_cg_filter_type,
   gl_cg_wrap_type,
   gl_cg_shader_scale,
   gl_cg_set_coords,
   gl_cg_set_mvp,
   gl_cg_get_prev_textures,
   gl_cg_get_feedback_pass,
   gl_cg_mipmap_input,
   gl_cg_get_current_shader,
   gl_cg_get_flags,

   RARCH_SHADER_CG,
   "cg",
   gl_cg_set_media_source,
   NULL
};
