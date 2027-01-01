/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2019 - Hans-Kristian Arntzen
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

#include <retro_common_api.h>

#include "shader_gl3.h"
#include "../common/media_history.h"
#include "../common/media_history_ring.h"
#include "glslang_util.h"

#include <stdlib.h>
#include <math.h>
#include <string.h>

#include <compat/strl.h>
#include <retro_math.h>
#include <string/stdstring.h>
#include <formats/image.h>
#include <streams/image_texture_file.h>
#include <retro_miscellaneous.h>

#include "slang_process.h"
#include "slang_rect.h"
#include "slang_blob.h"
#include "spirv_opengl.h"
#if !defined(SLANG_RSLC_ONLY)
/* The SPIRV-Cross C header ends its enumerator lists with a
 * comma, which the C89 lane rejects under -pedantic. */
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#endif
#include <spirv_cross_c.h>
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
#endif

#include "../common/gl3_defines.h"
#include "../common/spirv_shaders.h"

/* GL_ARB_gl_spirv is desktop only, and glsym does not carry ShaderBinary,
 * SpecializeShader or GetStringi for the GLES targets, so the whole path
 * has to compile out there. */
#if !defined(HAVE_OPENGLES3) && !defined(HAVE_OPENGLES)
#define GL3_HAVE_SPIRV_BINARY 1
#ifndef GL_SHADER_BINARY_FORMAT_SPIR_V_ARB
#define GL_SHADER_BINARY_FORMAT_SPIR_V_ARB 0x9551
#endif
#endif

#include "../../retroarch.h"
#include "../../verbosity.h"
#include "../../msg_hash.h"
#include "../../input/input_driver.h"

/* The header declares these as struct tags; C has no implicit typedef. */
typedef struct gl3_filter_chain_texture gl3_filter_chain_texture;
typedef struct gl3_viewport gl3_viewport;
typedef struct gl3_filter_chain_pass_info gl3_filter_chain_pass_info;
typedef struct gl3_buffer_locations gl3_buffer_locations;
typedef struct gl3_common_resources gl3_common_resources;

static void gl3_build_default_matrix(float *data)
{
   data[0]  =  2.0f;
   data[1]  =  0.0f;
   data[2]  =  0.0f;
   data[3]  =  0.0f;
   data[4]  =  0.0f;
   data[5]  =  2.0f;
   data[6]  =  0.0f;
   data[7]  =  0.0f;
   data[8]  =  0.0f;
   data[9]  =  0.0f;
   data[10] =  2.0f;
   data[11] =  0.0f;
   data[12] = -1.0f;
   data[13] = -1.0f;
   data[14] =  0.0f;
   data[15] =  1.0f;
}

RETRO_BEGIN_DECLS

   void gl3_framebuffer_copy(
         GLuint fb_id,
         GLuint quad_program,
         GLuint quad_vbo,
         unsigned size_width, unsigned size_height,
         GLuint image);

   void gl3_framebuffer_copy_partial(
         GLuint fb_id,
         GLuint quad_program,
         GLuint vbo, float *vbo_rect,
         unsigned size_width, unsigned size_height,
         GLuint image,
         float ox, float oy, float rx, float ry);

   uint32_t gl3_get_cross_compiler_target_version(void);

   static GLenum address_to_gl(glslang_filter_chain_address type)
   {
      switch (type)
      {
#ifdef HAVE_OPENGLES3
         case GLSLANG_FILTER_CHAIN_ADDRESS_CLAMP_TO_BORDER:
#if 0
            RARCH_WARN("[GLCore] No CLAMP_TO_BORDER in GLES3. Falling back to edge clamp.\n");
#endif
            return GL_CLAMP_TO_EDGE;
#else
         case GLSLANG_FILTER_CHAIN_ADDRESS_CLAMP_TO_BORDER:
            return GL_CLAMP_TO_BORDER;
#endif
         case GLSLANG_FILTER_CHAIN_ADDRESS_REPEAT:
            return GL_REPEAT;
         case GLSLANG_FILTER_CHAIN_ADDRESS_MIRRORED_REPEAT:
            return GL_MIRRORED_REPEAT;
         case GLSLANG_FILTER_CHAIN_ADDRESS_CLAMP_TO_EDGE:
         default:
            break;
      }

      return GL_CLAMP_TO_EDGE;
   }

   static GLenum convert_filter_to_mag_gl(glslang_filter_chain_filter filter)
   {
      switch (filter)
      {
         case GLSLANG_FILTER_CHAIN_LINEAR:
            return GL_LINEAR;
         case GLSLANG_FILTER_CHAIN_NEAREST:
         default:
            break;
      }

      return GL_NEAREST;
   }

   static GLenum convert_filter_to_min_gl(glslang_filter_chain_filter filter, glslang_filter_chain_filter mipfilter)
   {
      if (     (filter    == GLSLANG_FILTER_CHAIN_LINEAR)
            && (mipfilter == GLSLANG_FILTER_CHAIN_LINEAR)
         )
         return GL_LINEAR_MIPMAP_LINEAR;
      else if (filter == GLSLANG_FILTER_CHAIN_LINEAR)
         return GL_LINEAR_MIPMAP_NEAREST;
      else if (mipfilter == GLSLANG_FILTER_CHAIN_LINEAR)
         return GL_NEAREST_MIPMAP_LINEAR;
      return GL_NEAREST_MIPMAP_NEAREST;
   }

RETRO_END_DECLS

#if !defined(SLANG_RSLC_ONLY)
/* Fetch one reflected-resource list; mirrors slang_process.c's helper. */
static bool gl3_spvc_list(spvc_resources resources, spvc_resource_type type,
      const spvc_reflected_resource **list, size_t *count)
{
   *list  = NULL;
   *count = 0;
   return spvc_resources_get_resource_list_for_type(
         resources, type, list, count) == SPVC_SUCCESS;
}

/* Rename a stage variable to RARCH_<prefix>_<location> and drop the
 * location decoration, the way the C++ path did. */
static void gl3_spvc_rename_by_location(spvc_compiler compiler,
      const spvc_reflected_resource *list, size_t count, const char *prefix)
{
   size_t i;
   for (i = 0; i < count; i++)
   {
      char name[64];
      unsigned location = spvc_compiler_get_decoration(compiler,
            list[i].id, SpvDecorationLocation);
      snprintf(name, sizeof(name), "%s%u", prefix, location);
      spvc_compiler_set_name(compiler, list[i].id, name);
      spvc_compiler_unset_decoration(compiler, list[i].id,
            SpvDecorationLocation);
   }
}
#endif

/* A failed compile fails whether or not the driver wrote a log. */
static GLuint gl3_compile_shader(GLenum stage, const char *source)
{
   GLint status    = 0;
   GLint length    = 0;
   GLuint shader   = glCreateShader(stage);
   const char *ptr = source;

   if (!shader)
      return 0;

   glShaderSource(shader, 1, &ptr, NULL);
   glCompileShader(shader);

   glGetShaderiv(shader, GL_COMPILE_STATUS, &status);
   if (status)
      return shader;

   glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &length);
   if (length > 1)
   {
      char *info_log = (char*)malloc(length);
      if (info_log)
      {
         glGetShaderInfoLog(shader, length, &length, info_log);
         RARCH_ERR("[GLCore] Failed to compile shader: %s\n", info_log);
         free(info_log);
      }
   }
   else
      RARCH_ERR("[GLCore] Failed to compile shader.\n");
   glDeleteShader(shader);
   return 0;
}

static GLuint gl3_text_link_program(const char *vertex_source,
      const char *fragment_source, gl3_buffer_locations *loc, bool flatten);

#if !defined(SLANG_RSLC_ONLY)
GLuint gl3_cross_compile_program(
      const uint32_t *vertex, size_t vertex_size,
      const uint32_t *fragment, size_t fragment_size,
      gl3_buffer_locations *loc, bool flatten)
{
   GLuint program                  = 0;
   GLuint vertex_shader            = 0;
   GLuint fragment_shader          = 0;
   GLint status                    = 0;
   spvc_context ctx                = NULL;
   spvc_parsed_ir vs_ir            = NULL;
   spvc_parsed_ir ps_ir            = NULL;
   spvc_compiler vs_compiler       = NULL;
   spvc_compiler ps_compiler       = NULL;
   spvc_resources vs_resources     = NULL;
   spvc_resources ps_resources     = NULL;
   spvc_compiler_options vs_opts   = NULL;
   spvc_compiler_options ps_opts   = NULL;
   const char *vertex_source       = NULL;
   const char *fragment_source     = NULL;
   uint32_t *texture_fixups        = NULL;
   size_t num_texture_fixups       = 0;
   const spvc_reflected_resource *list = NULL;
   const spvc_reflected_resource *vs_inputs = NULL;
   size_t num_vs_inputs            = 0;
   size_t count                    = 0;
   size_t i;

   if (spvc_context_create(&ctx) != SPVC_SUCCESS)
      return 0;

   if (   spvc_context_parse_spirv(ctx, (const SpvId*)vertex,
            vertex_size / 4, &vs_ir) != SPVC_SUCCESS
       || spvc_context_parse_spirv(ctx, (const SpvId*)fragment,
            fragment_size / 4, &ps_ir) != SPVC_SUCCESS
       || spvc_context_create_compiler(ctx, SPVC_BACKEND_GLSL, vs_ir,
            SPVC_CAPTURE_MODE_TAKE_OWNERSHIP, &vs_compiler) != SPVC_SUCCESS
       || spvc_context_create_compiler(ctx, SPVC_BACKEND_GLSL, ps_ir,
            SPVC_CAPTURE_MODE_TAKE_OWNERSHIP, &ps_compiler) != SPVC_SUCCESS
       || spvc_compiler_create_shader_resources(vs_compiler,
            &vs_resources) != SPVC_SUCCESS
       || spvc_compiler_create_shader_resources(ps_compiler,
            &ps_resources) != SPVC_SUCCESS
       || spvc_compiler_create_compiler_options(vs_compiler,
            &vs_opts) != SPVC_SUCCESS
       || spvc_compiler_create_compiler_options(ps_compiler,
            &ps_opts) != SPVC_SUCCESS)
      goto error;

   for (i = 0; i < 2; i++)
   {
      spvc_compiler_options o = i ? ps_opts : vs_opts;
      spvc_compiler_options_set_bool(o, SPVC_COMPILER_OPTION_GLSL_ES,
#ifdef HAVE_OPENGLES3
            SPVC_TRUE
#else
            SPVC_FALSE
#endif
            );
      spvc_compiler_options_set_uint(o, SPVC_COMPILER_OPTION_GLSL_VERSION,
            gl3_get_cross_compiler_target_version());
      spvc_compiler_options_set_bool(o,
            SPVC_COMPILER_OPTION_GLSL_ES_DEFAULT_FLOAT_PRECISION_HIGHP,
            SPVC_TRUE);
      spvc_compiler_options_set_bool(o,
            SPVC_COMPILER_OPTION_GLSL_ES_DEFAULT_INT_PRECISION_HIGHP,
            SPVC_TRUE);
      spvc_compiler_options_set_bool(o,
            SPVC_COMPILER_OPTION_GLSL_ENABLE_420PACK_EXTENSION, SPVC_FALSE);
   }

   if (   spvc_compiler_install_compiler_options(vs_compiler,
            vs_opts) != SPVC_SUCCESS
       || spvc_compiler_install_compiler_options(ps_compiler,
            ps_opts) != SPVC_SUCCESS)
      goto error;

   if (!gl3_spvc_list(vs_resources, SPVC_RESOURCE_TYPE_STAGE_INPUT,
            &vs_inputs, &num_vs_inputs))
      goto error;
   gl3_spvc_rename_by_location(vs_compiler, vs_inputs, num_vs_inputs,
         "RARCH_ATTRIBUTE_");

   if (!gl3_spvc_list(vs_resources, SPVC_RESOURCE_TYPE_STAGE_OUTPUT,
            &list, &count))
      goto error;
   gl3_spvc_rename_by_location(vs_compiler, list, count, "RARCH_VARYING_");

   if (!gl3_spvc_list(ps_resources, SPVC_RESOURCE_TYPE_STAGE_INPUT,
            &list, &count))
      goto error;
   gl3_spvc_rename_by_location(ps_compiler, list, count, "RARCH_VARYING_");

   if (!gl3_spvc_list(vs_resources, SPVC_RESOURCE_TYPE_PUSH_CONSTANT,
            &list, &count))
      goto error;
   if (count > 1)
   {
      RARCH_ERR("[GLCore] Cannot have more than one push constant buffer.\n");
      goto error;
   }
   for (i = 0; i < count; i++)
   {
      spvc_compiler_set_name(vs_compiler, list[i].id,
            "RARCH_PUSH_VERTEX_INSTANCE");
      spvc_compiler_set_name(vs_compiler, list[i].base_type_id,
            "RARCH_PUSH_VERTEX");
   }

   if (!gl3_spvc_list(vs_resources, SPVC_RESOURCE_TYPE_UNIFORM_BUFFER,
            &list, &count))
      goto error;
   if (count > 1)
   {
      RARCH_ERR("[GLCore] Cannot have more than one uniform buffer.\n");
      goto error;
   }
   for (i = 0; i < count; i++)
   {
      if (flatten)
         spvc_compiler_flatten_buffer_block(vs_compiler, list[i].id);
      spvc_compiler_set_name(vs_compiler, list[i].id,
            "RARCH_UBO_VERTEX_INSTANCE");
      spvc_compiler_set_name(vs_compiler, list[i].base_type_id,
            "RARCH_UBO_VERTEX");
      spvc_compiler_unset_decoration(vs_compiler, list[i].id,
            SpvDecorationDescriptorSet);
      spvc_compiler_unset_decoration(vs_compiler, list[i].id,
            SpvDecorationBinding);
   }

   if (!gl3_spvc_list(ps_resources, SPVC_RESOURCE_TYPE_PUSH_CONSTANT,
            &list, &count))
      goto error;
   if (count > 1)
   {
      RARCH_ERR("[GLCore] Cannot have more than one push constant block.\n");
      goto error;
   }
   for (i = 0; i < count; i++)
   {
      spvc_compiler_set_name(ps_compiler, list[i].id,
            "RARCH_PUSH_FRAGMENT_INSTANCE");
      spvc_compiler_set_name(ps_compiler, list[i].base_type_id,
            "RARCH_PUSH_FRAGMENT");
   }

   if (!gl3_spvc_list(ps_resources, SPVC_RESOURCE_TYPE_UNIFORM_BUFFER,
            &list, &count))
      goto error;
   if (count > 1)
   {
      RARCH_ERR("[GLCore] Cannot have more than one uniform buffer.\n");
      goto error;
   }
   for (i = 0; i < count; i++)
   {
      if (flatten)
         spvc_compiler_flatten_buffer_block(ps_compiler, list[i].id);
      spvc_compiler_set_name(ps_compiler, list[i].id,
            "RARCH_UBO_FRAGMENT_INSTANCE");
      spvc_compiler_set_name(ps_compiler, list[i].base_type_id,
            "RARCH_UBO_FRAGMENT");
      spvc_compiler_unset_decoration(ps_compiler, list[i].id,
            SpvDecorationDescriptorSet);
      spvc_compiler_unset_decoration(ps_compiler, list[i].id,
            SpvDecorationBinding);
   }

   if (!gl3_spvc_list(ps_resources, SPVC_RESOURCE_TYPE_SAMPLED_IMAGE,
            &list, &count))
      goto error;
   if (count)
   {
      if (!(texture_fixups = (uint32_t*)malloc(count * sizeof(*texture_fixups))))
         goto error;
      for (i = 0; i < count; i++)
      {
         char name[64];
         unsigned binding = spvc_compiler_get_decoration(ps_compiler,
               list[i].id, SpvDecorationBinding);
         snprintf(name, sizeof(name), "RARCH_TEXTURE_%u", binding);
         spvc_compiler_set_name(ps_compiler, list[i].id, name);
         spvc_compiler_unset_decoration(ps_compiler, list[i].id,
               SpvDecorationDescriptorSet);
         spvc_compiler_unset_decoration(ps_compiler, list[i].id,
               SpvDecorationBinding);
         texture_fixups[num_texture_fixups++] = binding;
      }
   }

   if (   spvc_compiler_compile(vs_compiler, &vertex_source) != SPVC_SUCCESS
       || spvc_compiler_compile(ps_compiler, &fragment_source) != SPVC_SUCCESS)
      goto error;

   vertex_shader   = gl3_compile_shader(GL_VERTEX_SHADER, vertex_source);
   fragment_shader = gl3_compile_shader(GL_FRAGMENT_SHADER, fragment_source);

   if (!vertex_shader || !fragment_shader)
   {
      RARCH_ERR("[GLCore] One or more shaders failed to compile.\n");
      if (vertex_shader)
         glDeleteShader(vertex_shader);
      if (fragment_shader)
         glDeleteShader(fragment_shader);
      goto error;
   }

   program = glCreateProgram();
   glAttachShader(program, vertex_shader);
   glAttachShader(program, fragment_shader);

   for (i = 0; i < num_vs_inputs; i++)
   {
      char name[64];
      unsigned _loc = spvc_compiler_get_decoration(vs_compiler,
            vs_inputs[i].id, SpvDecorationLocation);
      snprintf(name, sizeof(name), "RARCH_ATTRIBUTE_%u", _loc);
      glBindAttribLocation(program, _loc, name);
   }

   glLinkProgram(program);
   glDeleteShader(vertex_shader);
   glDeleteShader(fragment_shader);

   glGetProgramiv(program, GL_LINK_STATUS, &status);
   if (!status)
   {
      GLint length;
      glGetProgramiv(program, GL_INFO_LOG_LENGTH, &length);
      if (length > 0)
      {
         char *info_log = (char*)malloc(length);

         if (info_log)
         {
            glGetProgramInfoLog(program, length, &length, info_log);
            RARCH_ERR("[GLCore] Failed to link program: %s\n", info_log);
            free(info_log);
         }
      }
      else
         RARCH_ERR("[GLCore] Failed to link program.\n");
      /* A failed link fails whether or not the driver wrote a log */
      glDeleteProgram(program);
      program = 0;
      goto error;
   }

   glUseProgram(program);

   if (loc)
   {
      loc->flat_ubo_fragment            = -1;
      loc->flat_ubo_vertex              = -1;
      loc->flat_push_vertex             = -1;
      loc->flat_push_fragment           = -1;
      loc->buffer_index_ubo_vertex      = GL_INVALID_INDEX;
      loc->buffer_index_ubo_fragment    = GL_INVALID_INDEX;
      loc->buffer_index_push_vertex     = GL_INVALID_INDEX;
      loc->buffer_index_push_fragment   = GL_INVALID_INDEX;

      if (flatten)
      {
         loc->flat_ubo_vertex           = glGetUniformLocation(program, "RARCH_UBO_VERTEX");
         loc->flat_ubo_fragment         = glGetUniformLocation(program, "RARCH_UBO_FRAGMENT");
         loc->flat_push_vertex          = glGetUniformLocation(program, "RARCH_PUSH_VERTEX");
         loc->flat_push_fragment        = glGetUniformLocation(program, "RARCH_PUSH_FRAGMENT");
      }
      else
      {
         loc->buffer_index_ubo_vertex   = glGetUniformBlockIndex(program, "RARCH_UBO_VERTEX");
         loc->buffer_index_ubo_fragment = glGetUniformBlockIndex(program, "RARCH_UBO_FRAGMENT");
      }
   }

   /* Force proper bindings for textures. */
   for (i = 0; i < num_texture_fixups; i++)
   {
      char name[64];
      GLint location;
      snprintf(name, sizeof(name), "RARCH_TEXTURE_%u", texture_fixups[i]);
      if ((location = glGetUniformLocation(program, name)) >= 0)
         glUniform1i(location, texture_fixups[i]);
   }

   glUseProgram(0);

   free(texture_fixups);
   spvc_context_destroy(ctx);
   return program;

error:
   if (ctx)
   {
      const char *err = spvc_context_get_last_error_string(ctx);
      if (err && *err)
         RARCH_ERR("[GLCore] Failed to cross compile program: %s\n", err);
      spvc_context_destroy(ctx);
   }
   free(texture_fixups);
   if (program != 0)
      glDeleteProgram(program);
   return 0;
}
#else
static void gl3_text_target(struct slang_text_target *t);

/* The same program from the stages' GLSL source, printed by rslc:
 * the driver's own pipelines, whose sources are built in beside their
 * SPIR-V. */
GLuint gl3_cross_compile_program(
      const uint32_t *vertex, size_t vertex_size,
      const uint32_t *fragment, size_t fragment_size,
      gl3_buffer_locations *loc, bool flatten)
{
   struct slang_text_target text;
   GLuint      program = 0;
   const char *vs_src  = spirv_shader_glsl(vertex);
   const char *fs_src  = spirv_shader_glsl(fragment);
   char       *vs_text = NULL;
   char       *fs_text = NULL;
   (void)vertex_size;
   (void)fragment_size;
   if (!vs_src || !fs_src)
   {
      RARCH_ERR("[GLCore] No GLSL for the stages, and no SPIRV-Cross to print them.\n");
      return 0;
   }
   gl3_text_target(&text);
   text.flatten = flatten;
   if (     (vs_text = slang_print_stage(vs_src, false, &text))
         && (fs_text = slang_print_stage(fs_src, true, &text)))
      program = gl3_text_link_program(vs_text, fs_text, loc, flatten);
   free(vs_text);
   free(fs_text);
   return program;
}
#endif

/* Links a program from GLSL the compiler printed with the interface
 * named as gl3_cross_compile_program() names it, so the rest of the
 * pass sees no difference: attributes bound by location, blocks and
 * push members looked up by name, samplers set to their bindings. */
static GLuint gl3_text_link_program(const char *vertex_source,
      const char *fragment_source, gl3_buffer_locations *loc, bool flatten)
{
   GLuint vertex_shader, fragment_shader, program;
   GLint  status = 0;
   unsigned i;

   vertex_shader   = gl3_compile_shader(GL_VERTEX_SHADER, vertex_source);
   fragment_shader = gl3_compile_shader(GL_FRAGMENT_SHADER, fragment_source);
   if (!vertex_shader || !fragment_shader)
   {
      RARCH_ERR("[GLCore] One or more printed shaders failed to compile.\n");
      if (vertex_shader)
         glDeleteShader(vertex_shader);
      if (fragment_shader)
         glDeleteShader(fragment_shader);
      return 0;
   }
   program = glCreateProgram();
   glAttachShader(program, vertex_shader);
   glAttachShader(program, fragment_shader);
   /* slang stages have the two attributes at 0 and 1; the driver's own
    * pipelines take a colour at 2 */
   glBindAttribLocation(program, 0, "RARCH_ATTRIBUTE_0");
   glBindAttribLocation(program, 1, "RARCH_ATTRIBUTE_1");
   glBindAttribLocation(program, 2, "RARCH_ATTRIBUTE_2");
   glLinkProgram(program);
   glDeleteShader(vertex_shader);
   glDeleteShader(fragment_shader);
   glGetProgramiv(program, GL_LINK_STATUS, &status);
   if (!status)
   {
      GLint length;
      glGetProgramiv(program, GL_INFO_LOG_LENGTH, &length);
      if (length > 0)
      {
         char *info_log = (char*)malloc(length);
         if (info_log)
         {
            glGetProgramInfoLog(program, length, &length, info_log);
            RARCH_ERR("[GLCore] Failed to link printed program: %s\n", info_log);
            free(info_log);
         }
      }
      else
         RARCH_ERR("[GLCore] Failed to link printed program.\n");
      glDeleteProgram(program);
      return 0;
   }
   glUseProgram(program);
   if (loc)
   {
      loc->flat_ubo_fragment          = -1;
      loc->flat_ubo_vertex            = -1;
      loc->flat_push_vertex           = -1;
      loc->flat_push_fragment         = -1;
      loc->buffer_index_push_vertex   = GL_INVALID_INDEX;
      loc->buffer_index_push_fragment = GL_INVALID_INDEX;
      loc->buffer_index_ubo_vertex    = GL_INVALID_INDEX;
      loc->buffer_index_ubo_fragment  = GL_INVALID_INDEX;
      if (flatten)
      {
         loc->flat_ubo_vertex         = glGetUniformLocation(program, "RARCH_UBO_VERTEX");
         loc->flat_ubo_fragment       = glGetUniformLocation(program, "RARCH_UBO_FRAGMENT");
         loc->flat_push_vertex        = glGetUniformLocation(program, "RARCH_PUSH_VERTEX");
         loc->flat_push_fragment      = glGetUniformLocation(program, "RARCH_PUSH_FRAGMENT");
      }
      else
      {
         loc->buffer_index_ubo_vertex   = glGetUniformBlockIndex(program, "RARCH_UBO_VERTEX");
         loc->buffer_index_ubo_fragment = glGetUniformBlockIndex(program, "RARCH_UBO_FRAGMENT");
      }
   }
   for (i = 0; i < SLANG_NUM_BINDINGS; i++)
   {
      char  name[64];
      GLint location;
      snprintf(name, sizeof(name), "RARCH_TEXTURE_%u", i);
      if ((location = glGetUniformLocation(program, name)) >= 0)
         glUniform1i(location, i);
   }
   glUseProgram(0);
   if (!flatten)
      RARCH_LOG("[GLCore] Linked the compiler's GLSL directly.\n");
   return program;
}

#ifdef GL3_HAVE_SPIRV_BINARY
static GLuint gl3_spirv_compile_stage(GLenum stage,
      const uint32_t *spirv, size_t words)
{
   GLint status = 0;
   GLuint shader;

   /* ShaderBinary reports an unsupported module through the GL error
    * queue, so start from a known state. */
   while (glGetError() != GL_NO_ERROR);

   shader = glCreateShader(stage);
   if (!shader)
      return 0;

   glShaderBinary(1, &shader, GL_SHADER_BINARY_FORMAT_SPIR_V_ARB,
         spirv, (GLsizei)(words * sizeof(uint32_t)));

   if (glGetError() != GL_NO_ERROR)
   {
      glDeleteShader(shader);
      return 0;
   }

   /* No specialization constants: slang has no way to express them. */
   if (glSpecializeShader)
      glSpecializeShader(shader, "main", 0, NULL, NULL);
   else
      glSpecializeShaderARB(shader, "main", 0, NULL, NULL);

   glGetShaderiv(shader, GL_COMPILE_STATUS, &status);

   if (!status)
   {
      GLint length = 0;
      glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &length);
      if (length > 1)
      {
         char *info_log = (char*)malloc(length);
         if (info_log)
         {
            glGetShaderInfoLog(shader, length, &length, info_log);
            RARCH_WARN("[GLCore] Failed to specialize SPIR-V shader: %s\n",
                  info_log);
            free(info_log);
         }
      }
      glDeleteShader(shader);
      return 0;
   }

   while (glGetError() != GL_NO_ERROR);

   return shader;
}

GLuint gl3_spirv_link_program(
      const uint32_t *vertex, size_t vertex_words,
      const uint32_t *fragment, size_t fragment_words,
      unsigned push_binding)
{
   GLint status = 0;
   GLuint program         = 0;
   GLuint vertex_shader   = 0;
   GLuint fragment_shader = 0;
   size_t vertex_gl_cap     = vertex_words   + SPIRV_OPENGL_LOWER_EXTRA_WORDS;
   size_t fragment_gl_cap   = fragment_words + SPIRV_OPENGL_LOWER_EXTRA_WORDS;
   size_t vertex_gl_words   = 0;
   size_t fragment_gl_words = 0;
   /* The vectors zero-filled; spirv_opengl_lower writes every word it
    * reports, so plain malloc is equivalent. */
   uint32_t *vertex_gl      = (uint32_t*)malloc(vertex_gl_cap   * sizeof(uint32_t));
   uint32_t *fragment_gl    = (uint32_t*)malloc(fragment_gl_cap * sizeof(uint32_t));

   if (!vertex_gl || !fragment_gl)
      goto done;

   vertex_gl_words   = spirv_opengl_lower(vertex, vertex_words,
         vertex_gl, vertex_gl_cap, push_binding);
   fragment_gl_words = spirv_opengl_lower(fragment, fragment_words,
         fragment_gl, fragment_gl_cap, push_binding);

   /* Both stages have to make it, or neither does: the lowered push
    * constant block must match across the program. */
   if (!vertex_gl_words || !fragment_gl_words)
      goto done;

   if (!(vertex_shader = gl3_spirv_compile_stage(GL_VERTEX_SHADER,
               vertex_gl, vertex_gl_words)))
      goto done;

   if (!(fragment_shader = gl3_spirv_compile_stage(GL_FRAGMENT_SHADER,
               fragment_gl, fragment_gl_words)))
   {
      glDeleteShader(vertex_shader);
      vertex_shader = 0;
      goto done;
   }

   program = glCreateProgram();
   glAttachShader(program, vertex_shader);
   glAttachShader(program, fragment_shader);
   /* BindAttribLocation has no effect on SPIR-V shaders; the Location
    * decorations in the module are authoritative. slang already pins
    * Position to 0 and TexCoord to 1, which is what the vertex arrays
    * are set up for. */
   glLinkProgram(program);
   glDeleteShader(vertex_shader);
   glDeleteShader(fragment_shader);

   glGetProgramiv(program, GL_LINK_STATUS, &status);

   if (!status)
   {
      GLint length = 0;
      glGetProgramiv(program, GL_INFO_LOG_LENGTH, &length);
      if (length > 1)
      {
         char *info_log = (char*)malloc(length);
         if (info_log)
         {
            glGetProgramInfoLog(program, length, &length, info_log);
            RARCH_WARN("[GLCore] Failed to link SPIR-V program: %s\n",
                  info_log);
            free(info_log);
         }
      }
      glDeleteProgram(program);
      program = 0;
      goto done;
   }

   free(vertex_gl);
   free(fragment_gl);
   return program;

done:
   free(vertex_gl);
   free(fragment_gl);
   return 0;
}
#else
GLuint gl3_spirv_link_program(
      const uint32_t *vertex, size_t vertex_words,
      const uint32_t *fragment, size_t fragment_words,
      unsigned push_binding)
{
   (void)vertex;
   (void)vertex_words;
   (void)fragment;
   (void)fragment_words;
   (void)push_binding;
   return 0;
}
#endif

typedef struct
{
   gl3_filter_chain_texture texture;
   glslang_filter_chain_filter filter;
   glslang_filter_chain_filter mip_filter;
   glslang_filter_chain_address address;
} gl3_texture_t;

static GLenum convert_glslang_format(glslang_format fmt)
{
#undef FMT
#define FMT(x, r) case SLANG_FORMAT_##x: return GL_##r
   switch (fmt)
   {
      FMT(R8_UNORM, R8);
      FMT(R8_SINT, R8I);
      FMT(R8_UINT, R8UI);
      FMT(R8G8_UNORM, RG8);
      FMT(R8G8_SINT, RG8I);
      FMT(R8G8_UINT, RG8UI);
      FMT(R8G8B8A8_UNORM, RGBA8);
      FMT(R8G8B8A8_SINT, RGBA8I);
      FMT(R8G8B8A8_UINT, RGBA8UI);
      FMT(R8G8B8A8_SRGB, SRGB8_ALPHA8);

      FMT(A2B10G10R10_UNORM_PACK32, RGB10_A2);
      FMT(A2B10G10R10_UINT_PACK32, RGB10_A2UI);

      FMT(R16_UINT, R16UI);
      FMT(R16_SINT, R16I);
      FMT(R16_SFLOAT, R16F);
      FMT(R16G16_UINT, RG16UI);
      FMT(R16G16_SINT, RG16I);
      FMT(R16G16_SFLOAT, RG16F);
      FMT(R16G16B16A16_UINT, RGBA16UI);
      FMT(R16G16B16A16_SINT, RGBA16I);
      FMT(R16G16B16A16_SFLOAT, RGBA16F);

      FMT(R32_UINT, R32UI);
      FMT(R32_SINT, R32I);
      FMT(R32_SFLOAT, R32F);
      FMT(R32G32_UINT, RG32UI);
      FMT(R32G32_SINT, RG32I);
      FMT(R32G32_SFLOAT, RG32F);
      FMT(R32G32B32A32_UINT, RGBA32UI);
      FMT(R32G32B32A32_SINT, RGBA32I);
      FMT(R32G32B32A32_SFLOAT, RGBA32F);

      default:
         break;
   }

   return 0;
}

struct gl3_static_texture
{
   char *id;        /* owned (strdup'd) */
   GLuint image;
   unsigned *refs;  /* the chains that hold the image, once it is shared:
                       NULL while it is this one's alone */
   gl3_texture_t texture;
};

static void gl3_static_texture_init(struct gl3_static_texture *tex,
      const char *id_, GLuint image_,
      unsigned width, unsigned height, bool linear, bool mipmap,
      glslang_filter_chain_address address)
{
   GLenum gl_address         = address_to_gl(address);
   gl3_texture_t *texture          = &tex->texture;

   tex->id                   = id_ ? strdup(id_) : NULL;
   tex->image                = image_;
   tex->refs                 = NULL;

   texture->filter            = GLSLANG_FILTER_CHAIN_NEAREST;
   texture->mip_filter        = GLSLANG_FILTER_CHAIN_NEAREST;
   texture->address           = address;
   texture->texture.dims      = VIDEO_SCALE_PACK(width, height);
   texture->texture.format    = 0;
   texture->texture.image     = image_;

   if (linear)
   {
      texture->filter         = GLSLANG_FILTER_CHAIN_LINEAR;
      if (mipmap)
         texture->mip_filter  = GLSLANG_FILTER_CHAIN_LINEAR;
   }

   glBindTexture(GL_TEXTURE_2D, image_);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, gl_address);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, gl_address);

   if (linear)
   {
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      if (mipmap)
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
               GL_LINEAR_MIPMAP_LINEAR);
      else
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
               GL_LINEAR);
   }
   else
   {
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   }

   glBindTexture(GL_TEXTURE_2D, 0);
}

static void gl3_static_texture_free(struct gl3_static_texture *tex)
{
   if (!tex)
      return;
   if (tex->refs && --*tex->refs)
      tex->image = 0; /* another chain's still */
   else
      free(tex->refs);
   if (tex->image != 0)
      glDeleteTextures(1, &tex->image);
   tex->image = 0;
   tex->refs  = NULL;
   free(tex->id);
   tex->id    = NULL;
}

struct gl3_common_resources
{
   gl3_texture_t *original_history;
   size_t num_original_history;
   gl3_texture_t *framebuffer_feedback;
   size_t num_framebuffer_feedback;
   gl3_texture_t *pass_outputs;
   size_t num_pass_outputs;
   struct gl3_static_texture *luts;
   size_t num_luts;
   /* Passes told the simulated SourceSize, one bit each. */
   uint64_t sim_source_passes;

   slang_texture_semantic_name_map texture_semantic_map;
   slang_texture_semantic_name_map texture_semantic_uniform_map;
   struct video_shader *shader_preset;
   /* shader_preset is lent: read only, never freed here */
   bool preset_lent;

   /* While passes are built on another thread, in a context of the
    * window's share group: the chain's passes so far. Such a build
    * makes no framebuffer, which contexts do not share, and stays off
    * the list of programs, which is the drawing thread's; the finalize
    * does both. NULL otherwise. */
   struct gl3_pass **away_passes;
   unsigned away_count;
   /* What such a build's first draws need to know of the driver:
    * gl3_filter_chain_set_away_formats() */
   GLenum away_frame_format;
   bool away_frame_swapped;
   bool away_own_surface;

   /* While passes or LUTs are made beside a chain of the same preset
    * that this thread made before: that one's passes and resources, for
    * the programs and images the two have in common. NULL otherwise. */
   struct gl3_pass **beside_passes;
   unsigned beside_count;
   gl3_common_resources *beside;

   GLuint quad_program;
   GLuint quad_vbo;
   /* The quad of a copy out of part of a texture, written each copy */
   GLuint partial_vbo;
   float  partial_rect[4];       /* what it holds; none is all zeros */
   unsigned source_hdr;
   unsigned passthrough;
   unsigned hdr_mode;
   float paper_white_nits;
   float peak_nits;
   unsigned expand_gamut;
   /* The simulated SourceSize from the preset; 0 when off. */
   unsigned sim_source_dims;

   /* Frames may come inside a larger texture: passes are built to read
    * them there, sampling as the first pass samples. */
   bool frame_rect;
   bool viewer_colour;
   /* what a pass read again for its remap expands its includes through:
    * the preset's, while its passes are compiled; NULL otherwise */
   void *include_cache;
   float viewer_colour_rows[12];
   bool frame_linear;
   enum slang_rect_wrap frame_wrap;
};

/* Every field starts at zero, so a memset covers the whole struct. */
static void gl3_common_resources_init(gl3_common_resources *common)
{
   gl3_buffer_locations loc;
   static const float projection[16] = {
      2,0,0,0, 0,2,0,0, 0,0,2,0, -1,-1,0,1
   };
   static const float quad_data[] = {
      0.0f, 0.0f, 0.0f, 0.0f,
      1.0f, 0.0f, 1.0f, 0.0f,
      0.0f, 1.0f, 0.0f, 1.0f,
      1.0f, 1.0f, 1.0f, 1.0f,
   };

   memset(common, 0, sizeof(*common));

   glGenBuffers(1, &common->quad_vbo);
   glBindBuffer(GL_ARRAY_BUFFER, common->quad_vbo);
   glBufferData(GL_ARRAY_BUFFER, sizeof(quad_data), quad_data, GL_STATIC_DRAW);
   glGenBuffers(1, &common->partial_vbo);
   glBindBuffer(GL_ARRAY_BUFFER, common->partial_vbo);
   glBufferData(GL_ARRAY_BUFFER, sizeof(quad_data), NULL, GL_STREAM_DRAW);
   glBindBuffer(GL_ARRAY_BUFFER, 0);

   common->quad_program = gl3_cross_compile_program(
         spirv_opaque_vert, spirv_opaque_vert_size,
         spirv_opaque_frag, spirv_opaque_frag_size, &loc, true);
   /* Full and partial copies differ only in texture coordinates. */
   if (common->quad_program && loc.flat_ubo_vertex >= 0)
   {
      glUseProgram(common->quad_program);
      glUniform4fv(loc.flat_ubo_vertex, 4, projection);
      glUseProgram(0);
   }
}

static void gl3_common_set_sim_source_dims(gl3_common_resources *common,
      const struct video_shader *shader)
{
   unsigned i;
   common->sim_source_passes = 0;
   common->sim_source_dims   = shader->sim_source_dims;
   for (i = 0; i < shader->passes && i < GFX_MAX_SHADERS; i++)
      if (shader->pass[i].use_simulated_res)
         common->sim_source_passes |= (uint64_t)1 << i;
}

static void gl3_common_resources_free(gl3_common_resources *common)
{
   size_t i;
   /* The LUT array owns its textures, so each one is released by
    * hand before the array itself goes. */
   for (i = 0; i < common->num_luts; i++)
      gl3_static_texture_free(&common->luts[i]);
   free(common->luts);
   common->luts     = NULL;
   common->num_luts = 0;
   /* the three gl3_texture_t vectors and the common->shader_preset unique_ptr were
    * released by the implicit member destructors */
   free(common->original_history);
   free(common->framebuffer_feedback);
   free(common->pass_outputs);
   common->original_history       = NULL;
   common->framebuffer_feedback   = NULL;
   common->pass_outputs           = NULL;
   common->num_original_history   = 0;
   common->num_framebuffer_feedback = 0;
   common->num_pass_outputs       = 0;
   if (!common->preset_lent)
      free(common->shader_preset);
   common->shader_preset          = NULL;
   slang_texture_semantic_name_map_free(&common->texture_semantic_map);
   slang_texture_semantic_name_map_free(&common->texture_semantic_uniform_map);
   if (common->quad_program != 0)
      glDeleteProgram(common->quad_program);
   if (common->quad_vbo != 0)
      glDeleteBuffers(1, &common->quad_vbo);
   if (common->partial_vbo != 0)
      glDeleteBuffers(1, &common->partial_vbo);
}

struct gl3_framebuffer
{
   GLuint image;
   /* The target's size, in VIDEO_SCALE_PACK's layout. */
   unsigned size_dims;
   GLenum format;
   unsigned max_levels;
   unsigned levels;
   GLuint framebuffer;
   bool complete;
};

static void gl3_framebuffer_build(struct gl3_framebuffer *fb);

/* The target's name, unless it has one: on the thread that draws */
static void gl3_framebuffer_name(struct gl3_framebuffer *fb)
{
   if (fb->framebuffer)
      return;
   glGenFramebuffers(1, &fb->framebuffer);

   /* Need to bind to create */
   glBindFramebuffer(GL_FRAMEBUFFER, fb->framebuffer);
   glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

/* Returns NULL rather than a half-built object; the caller owns the
 * result and releases it with gl3_framebuffer_delete. It has no name
 * yet (gl3_framebuffer_name). */
static struct gl3_framebuffer *gl3_framebuffer_new(GLenum format_,
      unsigned max_levels_)
{
   struct gl3_framebuffer *fb = (struct gl3_framebuffer*)
      calloc(1, sizeof(*fb));

   if (!fb)
      return NULL;

   fb->size_dims   = VIDEO_SCALE_PACK(1, 1);
   fb->format      = format_;
   fb->max_levels  = max_levels_;

   if (fb->format == 0)
      fb->format = GL_RGBA8;

   return fb;
}

static void gl3_framebuffer_set_size(struct gl3_framebuffer *fb,
      unsigned dims, GLenum format_)
{
   fb->size_dims   = dims;
   if (format_ != 0)
      fb->format = format_;

   gl3_framebuffer_build(fb);
}

static void gl3_framebuffer_build(struct gl3_framebuffer *fb)
{
   GLenum status;

   gl3_framebuffer_name(fb);
   glBindFramebuffer(GL_FRAMEBUFFER, fb->framebuffer);
   if (fb->image != 0)
   {
      glFramebufferTexture2D(GL_FRAMEBUFFER,
            GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
      glDeleteTextures(1, &fb->image);
   }

   glGenTextures(1, &fb->image);
   glBindTexture(GL_TEXTURE_2D, fb->image);

   if (VIDEO_SCALE_W(fb->size_dims) == 0)
      VIDEO_SCALE_PUT_W(fb->size_dims, 1);
   if (VIDEO_SCALE_H(fb->size_dims) == 0)
      VIDEO_SCALE_PUT_H(fb->size_dims, 1);

   fb->levels = glslang_num_miplevels(
         VIDEO_SCALE_W(fb->size_dims), VIDEO_SCALE_H(fb->size_dims));
   if (fb->max_levels < fb->levels)
      fb->levels = fb->max_levels;
   if (fb->levels == 0)
      fb->levels = 1;

   glTexStorage2D(GL_TEXTURE_2D, fb->levels,
                  fb->format,
                  VIDEO_SCALE_W(fb->size_dims), VIDEO_SCALE_H(fb->size_dims));

   glFramebufferTexture2D(GL_FRAMEBUFFER,
         GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, fb->image, 0);

   status   = glCheckFramebufferStatus(GL_FRAMEBUFFER);
   fb->complete = true;

   if (status != GL_FRAMEBUFFER_COMPLETE)
   {
      fb->complete = false;

      switch (status)
      {
         case GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT:
            RARCH_ERR("[GLCore] Incomplete attachment.\n");
            break;

         case GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT:
            RARCH_ERR("[GLCore] Incomplete, missing attachment.\n");
            break;

         case GL_FRAMEBUFFER_UNSUPPORTED:
            {
               unsigned levels;

               RARCH_ERR("[GLCore] Unsupported FBO, falling back to RGBA8.\n");

               glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
               glDeleteTextures(1, &fb->image);
               glGenTextures(1, &fb->image);
               glBindTexture(GL_TEXTURE_2D, fb->image);

               levels = glslang_num_miplevels(
                     VIDEO_SCALE_W(fb->size_dims),
                     VIDEO_SCALE_H(fb->size_dims));
               if (fb->max_levels < levels)
                  levels = fb->max_levels;
               glTexStorage2D(GL_TEXTURE_2D, levels,
                     GL_RGBA8,
                     VIDEO_SCALE_W(fb->size_dims),
                     VIDEO_SCALE_H(fb->size_dims));
               glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, fb->image, 0);
               fb->complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
            }
            break;
      }
   }

   glBindFramebuffer(GL_FRAMEBUFFER, 0);
   glBindTexture(GL_TEXTURE_2D, 0);
}

/* Gives up the target's texture, keeping its framebuffer name,
 * format and level cap: a pass that draws into another pass's
 * framebuffer holds no texture of its own. Incomplete, its next draw
 * into it builds it again. */
static void gl3_framebuffer_release(struct gl3_framebuffer *fb)
{
   if (fb->image == 0)
      return;
   glBindFramebuffer(GL_FRAMEBUFFER, fb->framebuffer);
   glFramebufferTexture2D(GL_FRAMEBUFFER,
         GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
   glBindFramebuffer(GL_FRAMEBUFFER, 0);
   glDeleteTextures(1, &fb->image);
   fb->image    = 0;
   fb->levels   = 0;
   fb->complete = false;
}

static void gl3_framebuffer_delete(struct gl3_framebuffer *fb)
{
   if (!fb)
      return;
   if (fb->framebuffer != 0)
      glDeleteFramebuffers(1, &fb->framebuffer);
   if (fb->image != 0)
      glDeleteTextures(1, &fb->image);
   free(fb);
}

/* The ring has always been sixteen buffers deep; a fixed array removes the
 * allocation the vector was doing for a compile-time constant. */
#define GL3_UBO_RING_SIZE 16

struct gl3_pass_parameter
{
   char *id;                /* owned */
   unsigned index;
   unsigned semantic_index;
};

struct gl3_ubo_ring
{
   GLuint buffers[GL3_UBO_RING_SIZE];
   unsigned num_buffers;
   unsigned buffer_index;
   /* With buffer storage, one buffer mapped for its life, a slot a
    * draw: a slot is lent once the fence of its last draw has
    * signalled, else the draw takes the buffers above. */
   GLsync fences[GL3_UBO_RING_SIZE];
   uint8_t *mapped;
   size_t size;
   size_t stride;
   GLuint storage;
   unsigned slot;
   bool lent;
};

/* Every resize below follows a clear and every element is written before it
 * is read, so allocating fresh zeroed storage matches what vector::resize
 * did. */
static bool gl3_texture_array_resize(gl3_texture_t **arr, size_t *count,
      size_t want)
{
   gl3_texture_t *next;
   free(*arr);
   *arr   = NULL;
   *count = 0;
   if (!want)
      return true;
   if (!(next = (gl3_texture_t*)calloc(want, sizeof(*next))))
      return false;
   *arr   = next;
   *count = want;
   return true;
}

static void gl3_ubo_ring_free(struct gl3_ubo_ring *ring)
{
   unsigned i;
   if (ring->num_buffers)
      glDeleteBuffers((GLsizei)ring->num_buffers, ring->buffers);
   ring->num_buffers  = 0;
   ring->buffer_index = 0;
   for (i = 0; i < GL3_UBO_RING_SIZE; i++)
   {
      if (ring->fences[i])
         glDeleteSync(ring->fences[i]);
      ring->fences[i] = NULL;
   }
   if (ring->storage)
      glDeleteBuffers(1, &ring->storage);
   ring->storage = 0;
   ring->mapped  = NULL;
   ring->slot    = 0;
   ring->lent    = false;
}

struct gl3_pass
{

   bool final_pass;
   /* Counted once in the input driver's shader sensor readers */
   bool reads_sensors;

   GLuint pipeline;                    /* program->id */
   struct gl3_program *program;        /* one reference */
   gl3_common_resources *common;

   /* The size this pass last rendered at, in VIDEO_SCALE_PACK's
    * layout. */
   unsigned current_framebuffer_size_dims;
   gl3_viewport curr_vp;
   gl3_filter_chain_pass_info pass_info;

   struct slang_blob *vertex_blob;     /* the stages, one reference each;
                                          the pointers below view them */
   struct slang_blob *fragment_blob;
   const uint32_t *vertex_shader;
   size_t num_vertex_shader;
   const uint32_t *fragment_shader;
   size_t num_fragment_shader;
   /* GLSL the compiler printed for this driver (rslc), in place of
    * crossing the SPIR-V, where the stage's blob does not hold it: read
    * through gl3_pass_text() */
   char *vertex_text;
   char *fragment_text;
   struct gl3_framebuffer *framebuffer;
   struct gl3_framebuffer *framebuffer_feedback;
   /* What the pass draws into this frame: its own framebuffer, or the
    * framebuffer of an earlier pass whose output no pass reads any more
    * by the time this one draws (gl3_chain_share_targets()). A pass
    * that draws into another's keeps no texture of its own. */
   struct gl3_framebuffer *fb_target;

   /* Plain C struct: must be explicitly zero-initialized, since the
       * first build() and a teardown before any build() both run
       * slang_reflection_free() on it.  The previous C++ type had a
       * default constructor doing this implicitly. */
      slang_reflection reflection;

   uint8_t *uniforms;
   size_t uniforms_size;

   uint64_t frame_count;
   uint64_t swap_count;
   unsigned frame_count_period;
   int32_t frame_direction;
   uint32_t frame_time_delta;
   float original_fps;
   uint32_t rotation;
   float core_aspect;
   float core_aspect_rot;
   unsigned pass_number;
   uint32_t total_subframes;
   uint32_t current_subframe;
   /* What the final pass is cut to, when scissor_set. */
   struct gl3_viewport scissor;
   bool scissor_set;
#ifdef GL3_ROLLING_SCANLINE_SIMULATION
   bool simulate_scanline;
#endif /* GL3_ROLLING_SCANLINE_SIMULATION */

   size_t ubo_offset;
   char *pass_name;   /* owned */

   struct gl3_pass_parameter *parameters;
   size_t num_parameters;
   /* Indices into parameters[]; the vector of copies this replaces stayed
    * valid across a push_back reallocation, and indices do too. */
   unsigned *filtered_parameters;
   size_t num_filtered_parameters;
   uint8_t *push_constant_buffer;
   size_t push_constant_buffer_size;
   gl3_buffer_locations locations;
   struct gl3_ubo_ring ubo_ring;
   /* Only allocated on the GL_ARB_gl_spirv path, where the push constant
    * block becomes a second uniform buffer. */
   struct gl3_ubo_ring push_ring;
   /* SPIR-V modules carry no name reflection, so glGetUniformLocation()
    * cannot be used to find individual block members. */
   bool spirv_binary;
   /* Reads the frame in a way only a texture of its own serves. */
   bool frame_copy;
   bool colour_tried;
   bool colour_missing; /* ... and these can't convert the viewer's */
};

static const struct gl3_framebuffer * gl3_pass_get_framebuffer(struct gl3_pass *pass);
static struct gl3_framebuffer * gl3_pass_get_feedback_framebuffer(struct gl3_pass *pass);
static void gl3_pass_set_frame_count(struct gl3_pass *pass, uint64_t count);
static void gl3_pass_set_frame_count_period(struct gl3_pass *pass, unsigned period);
static void gl3_pass_set_frame_direction(struct gl3_pass *pass, int32_t direction);
static void gl3_pass_set_frame_time_delta(struct gl3_pass *pass, uint32_t time_delta);
static void gl3_pass_set_original_fps(struct gl3_pass *pass, float fps);
static void gl3_pass_set_rotation(struct gl3_pass *pass, uint32_t rot);
static void gl3_pass_set_core_aspect(struct gl3_pass *pass, float coreaspect);
static void gl3_pass_set_core_aspect_rot(struct gl3_pass *pass, float coreaspectrot);
static void gl3_pass_set_shader_subframes(struct gl3_pass *pass, uint32_t tot_subframes);
static void gl3_pass_set_current_shader_subframe(struct gl3_pass *pass, uint32_t cur_subframe);
static void gl3_pass_set_simulate_scanline(struct gl3_pass *pass, bool simulate);
static void gl3_pass_set_name(struct gl3_pass *pass, const char *name);
static const char * gl3_pass_get_name(struct gl3_pass *pass);
static glslang_filter_chain_filter gl3_pass_get_source_filter(struct gl3_pass *pass);
static glslang_filter_chain_filter gl3_pass_get_mip_filter(struct gl3_pass *pass);
static glslang_filter_chain_address gl3_pass_get_address_mode(struct gl3_pass *pass);
static void gl3_pass_set_common_resources(struct gl3_pass *pass, gl3_common_resources *common);
static const slang_reflection *gl3_pass_get_reflection(struct gl3_pass *pass);
static void gl3_pass_set_pass_number(struct gl3_pass *pass, unsigned number);
static bool gl3_pass_build(struct gl3_pass *pass);
static void gl3_pass_reflect_parameter(struct gl3_pass *pass, const char *name, slang_semantic_meta *meta);
static void gl3_pass_reflect_texture_parameter(struct gl3_pass *pass, const char *name, slang_texture_semantic_meta *meta);
static void gl3_pass_reflect_parameter_array(struct gl3_pass *pass, const char *name, slang_texture_semantic_array *meta);
static bool gl3_pass_init_pipeline(struct gl3_pass *pass);
static void gl3_pass_set_pass_info(struct gl3_pass *pass, const gl3_filter_chain_pass_info info);
static unsigned gl3_pass_get_output_size(struct gl3_pass *pass,
      unsigned original_dims, unsigned source_dims);
static void gl3_pass_end_frame(struct gl3_pass *pass);
static void gl3_pass_build_semantic_vec4(struct gl3_pass *pass, uint8_t *data, enum slang_semantic semantic,
      unsigned dims);
static void gl3_pass_build_semantic_parameter(struct gl3_pass *pass, uint8_t *data, unsigned index, float value);
static void gl3_pass_build_semantic_uint(struct gl3_pass *pass, uint8_t *data, enum slang_semantic semantic,
                               uint32_t value);
static void gl3_pass_build_semantic_int(struct gl3_pass *pass, uint8_t *data, enum slang_semantic semantic,
                              int32_t value);
static void gl3_pass_build_semantic_float(struct gl3_pass *pass, uint8_t *data, enum slang_semantic semantic,
                              float value);
static void gl3_pass_build_semantic_vec3(struct gl3_pass *pass, uint8_t *data, enum slang_semantic semantic,
                              const float *values);
static void gl3_pass_build_semantic_texture(struct gl3_pass *pass, uint8_t *buffer,
      enum slang_texture_semantic semantic, const gl3_texture_t *texture);
static void gl3_pass_build_semantic_texture_array_vec4(struct gl3_pass *pass, uint8_t *data, enum slang_texture_semantic semantic,
      unsigned index, unsigned dims);
static void gl3_pass_build_semantic_texture_vec4(struct gl3_pass *pass, uint8_t *data, enum slang_texture_semantic semantic,
      unsigned dims);
static bool gl3_pass_init_feedback(struct gl3_pass *pass);
static void gl3_pass_set_shader(struct gl3_pass *pass, GLenum stage,
      const uint32_t *spirv,
      size_t spirv_words);
static void gl3_pass_set_blob(struct gl3_pass *pass, GLenum stage,
      struct slang_blob *blob);
/* The compiler's own GLSL for a stage, malloc'd, which the pass takes;
 * NULL leaves it to what the stage's blob holds. */
static void gl3_pass_set_shader_text(struct gl3_pass *pass, GLenum stage,
      char *text)
{
   char **slot = stage == GL_VERTEX_SHADER ? &pass->vertex_text : &pass->fragment_text;
   free(*slot);
   *slot = text;
}

/* That GLSL, the pass's own or its blob's; NULL when the compiler did
 * not print it and the SPIR-V crosses. */
static const char *gl3_pass_text(const struct gl3_pass *pass, GLenum stage)
{
   bool vertex                   = stage == GL_VERTEX_SHADER;
   const char *text              = vertex ? pass->vertex_text : pass->fragment_text;
   const struct slang_blob *blob = vertex ? pass->vertex_blob : pass->fragment_blob;
   if (!text && blob && blob->text && (blob->text_id & SLANG_TEXT_STAYS))
      text = blob->text;
   return text;
}

static void gl3_pass_add_parameter(struct gl3_pass *pass, unsigned index, const char *id);
static void gl3_pass_set_semantic_texture(struct gl3_pass *pass, enum slang_texture_semantic semantic,
      const gl3_texture_t *texture);
static void gl3_pass_build_semantic_texture_array(struct gl3_pass *pass, uint8_t *buffer,
      enum slang_texture_semantic semantic, unsigned index, const gl3_texture_t *texture);
static void gl3_pass_build_semantics(struct gl3_pass *pass, uint8_t *buffer,
      const float *mvp, const gl3_texture_t *original, const gl3_texture_t *source);
static void gl3_pass_build_commands(struct gl3_pass *pass,
      const gl3_texture_t *original,
      const gl3_texture_t *source,
      const gl3_viewport *vp,
      const float *mvp);
static void gl3_pass_free(struct gl3_pass *pass);

/* Every field starts at zero except the four set below, so the
 * allocation is zeroed and only those are written. */
static struct gl3_pass *gl3_pass_new(bool final_pass)
{
   struct gl3_pass *pass = (struct gl3_pass*)calloc(1, sizeof(*pass));

   if (!pass)
      return NULL;

   pass->final_pass       = final_pass;
   pass->frame_direction  = 1;
   pass->total_subframes  = 1;
   pass->current_subframe = 1;
   return pass;
}

static const struct gl3_framebuffer * gl3_pass_get_framebuffer(struct gl3_pass *pass)
{
   return pass->fb_target ? pass->fb_target : pass->framebuffer;
}

static struct gl3_framebuffer * gl3_pass_get_feedback_framebuffer(struct gl3_pass *pass)
{
      return pass->framebuffer_feedback;
   }

static void gl3_pass_set_frame_count(struct gl3_pass *pass, uint64_t count)
{
      pass->frame_count = count;
   }

static void gl3_pass_set_frame_count_period(struct gl3_pass *pass, unsigned period)
{
      pass->frame_count_period = period;
   }

static void gl3_pass_set_frame_direction(struct gl3_pass *pass, int32_t direction)
{
      pass->frame_direction = direction;
   }

static void gl3_pass_set_frame_time_delta(struct gl3_pass *pass, uint32_t time_delta)
{
      pass->frame_time_delta = time_delta;
   }

static void gl3_pass_set_original_fps(struct gl3_pass *pass, float fps)
{
      pass->original_fps = fps;
   }

static void gl3_pass_set_rotation(struct gl3_pass *pass, uint32_t rot)
{
      pass->rotation = rot;
   }

static void gl3_pass_set_core_aspect(struct gl3_pass *pass, float coreaspect)
{
      pass->core_aspect = coreaspect;
   }

static void gl3_pass_set_core_aspect_rot(struct gl3_pass *pass, float coreaspectrot)
{
      pass->core_aspect_rot = coreaspectrot;
   }

static void gl3_pass_set_shader_subframes(struct gl3_pass *pass, uint32_t tot_subframes)
{
      pass->total_subframes = tot_subframes;
   }

static void gl3_pass_set_current_shader_subframe(struct gl3_pass *pass, uint32_t cur_subframe)
{
      pass->current_subframe = cur_subframe;
   }

static void gl3_pass_set_simulate_scanline(struct gl3_pass *pass, bool simulate)
{
      pass->simulate_scanline = simulate;
   }

static void gl3_pass_set_name(struct gl3_pass *pass, const char *name)
{
      free(pass->pass_name);
      pass->pass_name = name ? strdup(name) : NULL;
   }

static const char * gl3_pass_get_name(struct gl3_pass *pass)
{
      return pass->pass_name ? pass->pass_name : "";
   }

static glslang_filter_chain_filter gl3_pass_get_source_filter(struct gl3_pass *pass)
{
      return pass->pass_info.source_filter;
   }

static glslang_filter_chain_filter gl3_pass_get_mip_filter(struct gl3_pass *pass)
{
      return pass->pass_info.mip_filter;
   }

static glslang_filter_chain_address gl3_pass_get_address_mode(struct gl3_pass *pass)
{
      return pass->pass_info.address;
   }

static void gl3_pass_set_common_resources(struct gl3_pass *pass,
      gl3_common_resources *common)
{
   pass->common = common;
}

static const slang_reflection *gl3_pass_get_reflection(struct gl3_pass *pass)
{
      return &pass->reflection;
   }

static void gl3_pass_set_pass_number(struct gl3_pass *pass, unsigned number)
{
   pass->pass_number = number;
}


static void gl3_text_target(struct slang_text_target *t);

/* Has a pass's stages read the frame where it lies, as slang_rect.h
 * describes. Stages rslc compiled it compiles again from the pass's
 * source, printed when the pass links the compiler's text; others are
 * rewritten on the SPIR-V and cross. A pass that cannot keeps its
 * stages and needs the frame copied out. */
static void gl3_pass_read_frame_in_place(struct gl3_pass *pass)
{
   enum slang_rect_result res;
#if !defined(SLANG_RSLC_ONLY)
   uint32_t *nv = NULL, *nf = NULL;
   size_t    nvl = 0, nfl = 0;
#endif
#ifdef HAVE_RSLC
   struct slang_text_target   text;
   struct slang_blob         *vb     = NULL;
   struct slang_blob         *fb     = NULL;
   char                      *vt     = NULL;
   char                      *ft     = NULL;
   bool                       print  =
            gl3_pass_text(pass, GL_VERTEX_SHADER)
         && gl3_pass_text(pass, GL_FRAGMENT_SHADER);
   const struct video_shader *preset = pass->common->shader_preset;

   gl3_text_target(&text);
   if (     pass->vertex_blob   && pass->vertex_blob->refl
         && pass->fragment_blob && pass->fragment_blob->refl
         && preset && pass->pass_number < preset->passes
         && slang_compile_remapped(preset->pass[pass->pass_number].source.path,
               pass->vertex_shader, pass->num_vertex_shader,
               pass->fragment_shader, pass->num_fragment_shader,
               pass->pass_number == 0, pass->common->frame_linear,
               pass->common->frame_wrap, print ? &text : NULL,
               pass->common->include_cache,
               &res, &vb, &fb, &vt, &ft))
   {
      pass->frame_copy = res == SLANG_RECT_UNSUPPORTED;
      if (vb)
      {
         gl3_pass_set_blob(pass, GL_VERTEX_SHADER, vb);
         gl3_pass_set_shader_text(pass, GL_VERTEX_SHADER, vt);
      }
      if (fb)
      {
         gl3_pass_set_blob(pass, GL_FRAGMENT_SHADER, fb);
         gl3_pass_set_shader_text(pass, GL_FRAGMENT_SHADER, ft);
      }
      return;
   }
#endif
#if !defined(SLANG_RSLC_ONLY)
   res = slang_rect_remap_pass(
         pass->vertex_shader, pass->num_vertex_shader,
         pass->fragment_shader, pass->num_fragment_shader,
         pass->pass_number == 0, pass->common->frame_linear,
         pass->common->frame_wrap, &nv, &nvl, &nf, &nfl);
   pass->frame_copy = res == SLANG_RECT_UNSUPPORTED;
   /* a rewritten stage is a module without tables; it crosses */
   if (nv)
      gl3_pass_set_blob(pass, GL_VERTEX_SHADER, slang_blob_adopt_words(nv, nvl));
   if (nf)
      gl3_pass_set_blob(pass, GL_FRAGMENT_SHADER, slang_blob_adopt_words(nf, nfl));
   if (res == SLANG_RECT_REWRITTEN)
   {
      /* the rewrite is on the SPIR-V: the compiler's text is behind it */
      gl3_pass_set_shader_text(pass, GL_VERTEX_SHADER, NULL);
      gl3_pass_set_shader_text(pass, GL_FRAGMENT_SHADER, NULL);
   }
#else
   /* nothing prints a module the SPIR-V rewrite made: the frame is
    * copied out instead */
   pass->frame_copy = true;
#endif
}

static bool gl3_pass_colour_in_place(struct gl3_pass *pass)
{
#ifdef HAVE_RSLC
   struct slang_text_target text;
   struct slang_blob *vb = NULL, *fb = NULL;
   char *vt = NULL, *ft = NULL;
   enum slang_rect_result result;
   const struct video_shader *preset = pass->common->shader_preset;
   bool print = gl3_pass_text(pass, GL_VERTEX_SHADER)
      && gl3_pass_text(pass, GL_FRAGMENT_SHADER);
   if (pass->colour_tried) return true;
   if (!preset) return false;
   if (pass->pass_number >= preset->passes) return true;
   gl3_text_target(&text);
   if (!slang_compile_colour(preset->pass[pass->pass_number].source.path,
            pass->vertex_shader, pass->num_vertex_shader,
            pass->fragment_shader, pass->num_fragment_shader,
            pass->pass_number == 0, print ? &text : NULL,
            pass->common->include_cache,
            &result, &vb, &fb, &vt, &ft)) return false;
   if (result == SLANG_RECT_UNSUPPORTED) return false;
   if (vb)
   {
      gl3_pass_set_blob(pass, GL_VERTEX_SHADER, vb);
      gl3_pass_set_shader_text(pass, GL_VERTEX_SHADER, vt);
   }
   if (fb)
   {
      gl3_pass_set_blob(pass, GL_FRAGMENT_SHADER, fb);
      gl3_pass_set_shader_text(pass, GL_FRAGMENT_SHADER, ft);
   }
   pass->colour_tried = true;
   return true;
#else
   (void)pass;
   return false;
#endif
}

static bool gl3_pass_build(struct gl3_pass *pass)
{
   slang_semantic_name_map semantic_map = { 0 };
   unsigned i;
   unsigned j = 0;

   if (pass->common->frame_rect)
      gl3_pass_read_frame_in_place(pass);
   if (pass->common->viewer_colour && !gl3_pass_colour_in_place(pass))
      pass->colour_tried = pass->colour_missing = true;

   gl3_framebuffer_delete(pass->framebuffer);
   pass->framebuffer          = NULL;
   pass->fb_target            = NULL;
   gl3_framebuffer_delete(pass->framebuffer_feedback);
   pass->framebuffer_feedback = NULL;

   if (!pass->final_pass)
   {
      if (!(pass->framebuffer = gl3_framebuffer_new(
                  pass->pass_info.rt_format, pass->pass_info.max_levels)))
         return false;
      pass->fb_target = pass->framebuffer;
   }

   for (i = 0; i < pass->num_parameters; i++)
   {
      if (!slang_semantic_name_map_set_unique(
               &semantic_map, pass->parameters[i].id, NULL,
               SLANG_SEMANTIC_FLOAT_PARAMETER, j))
      {
         slang_semantic_name_map_free(&semantic_map);
         return false;
      }
      j++;
   }

   slang_reflection_free(&pass->reflection);
   if (!slang_reflection_init(&pass->reflection))
   {
      slang_semantic_name_map_free(&semantic_map);
      return false;
   }
   pass->reflection.pass_number                  = pass->pass_number;
   pass->reflection.texture_semantic_map         = &pass->common->texture_semantic_map;
   pass->reflection.texture_semantic_uniform_map = &pass->common->texture_semantic_uniform_map;
   pass->reflection.semantic_map                 = &semantic_map;

   {
      bool refl_ok = pass->vertex_blob && pass->fragment_blob
         && slang_reflect_pass(pass->vertex_blob, pass->fragment_blob,
               &pass->reflection);
      /* The parameter map is only needed during pass->reflection; the
       * pass->reflection keeps a dangling pointer otherwise. */
      slang_semantic_name_map_free(&semantic_map);
      pass->reflection.semantic_map = NULL;
      if (!refl_ok)
         return false;
   }

   /* Filter out pass->parameters which we will never use anyways. */
   pass->num_filtered_parameters = 0;

   for (i = 0; i < pass->reflection.num_float_parameters; i++)
   {
      if (pass->reflection.semantic_float_parameters[i].uniform ||
          pass->reflection.semantic_float_parameters[i].push_constant)
      {
         unsigned *next = (unsigned*)realloc(pass->filtered_parameters,
               (pass->num_filtered_parameters + 1) * sizeof(*pass->filtered_parameters));
         if (!next)
            return false;
         pass->filtered_parameters                          = next;
         pass->filtered_parameters[pass->num_filtered_parameters] = i;
         pass->num_filtered_parameters++;
      }
   }

   if (!gl3_pass_init_pipeline(pass))
      return false;

   return true;
}

/* The four instance-block prefixes are literals, so the qualified name
 * fits a fixed buffer the same way reflect_parameter_array's does. */
static int gl3_uniform_location_prefixed(GLuint pipeline,
      const char *prefix, const char *name)
{
   char n[256];
   size_t _len = strlcpy(n, prefix, sizeof(n));
   strlcpy(n + _len, name, sizeof(n) - _len);
   return glGetUniformLocation(pipeline, n);
}

static void gl3_pass_reflect_parameter(struct gl3_pass *pass, const char *name, slang_semantic_meta *meta)
{
   if (pass->spirv_binary)
      return;

   if (meta->uniform)
   {
      int vert = gl3_uniform_location_prefixed(pass->pipeline,
            "RARCH_UBO_VERTEX_INSTANCE.", name);
      int frag = gl3_uniform_location_prefixed(pass->pipeline,
            "RARCH_UBO_FRAGMENT_INSTANCE.", name);

      if (vert >= 0)
         meta->location.ubo_vertex = vert;
      if (frag >= 0)
         meta->location.ubo_fragment = frag;
   }

   if (meta->push_constant)
   {
      int vert = gl3_uniform_location_prefixed(pass->pipeline,
            "RARCH_PUSH_VERTEX_INSTANCE.", name);
      int frag = gl3_uniform_location_prefixed(pass->pipeline,
            "RARCH_PUSH_FRAGMENT_INSTANCE.", name);

      if (vert >= 0)
         meta->location.push_vertex = vert;
      if (frag >= 0)
         meta->location.push_fragment = frag;
   }
}

static void gl3_pass_reflect_texture_parameter(struct gl3_pass *pass, const char *name, slang_texture_semantic_meta *meta)
{
   if (pass->spirv_binary)
      return;

   if (meta->uniform)
   {
      int vert = gl3_uniform_location_prefixed(pass->pipeline,
            "RARCH_UBO_VERTEX_INSTANCE.", name);
      int frag = gl3_uniform_location_prefixed(pass->pipeline,
            "RARCH_UBO_FRAGMENT_INSTANCE.", name);

      if (vert >= 0)
         meta->location.ubo_vertex = vert;
      if (frag >= 0)
         meta->location.ubo_fragment = frag;
   }

   if (meta->push_constant)
   {
      int vert = gl3_uniform_location_prefixed(pass->pipeline,
            "RARCH_PUSH_VERTEX_INSTANCE.", name);
      int frag = gl3_uniform_location_prefixed(pass->pipeline,
            "RARCH_PUSH_FRAGMENT_INSTANCE.", name);

      if (vert >= 0)
         meta->location.push_vertex = vert;
      if (frag >= 0)
         meta->location.push_fragment = frag;
   }
}

static void gl3_pass_reflect_parameter_array(struct gl3_pass *pass, const char *name, slang_texture_semantic_array *meta)
{
   size_t i;

   if (pass->spirv_binary)
      return;

   for (i = 0; i < meta->size; i++)
   {
      char n[128];
      size_t _len;
      slang_texture_semantic_meta *m = &meta->data[i];
      _len = strlcpy(n, name, sizeof(n));
      snprintf(n + _len, sizeof(n) - _len, "%u", (unsigned)i);

      if (m->uniform)
      {
         int vert, frag;
         char vert_n[256];
         char frag_n[256];
         size_t _len  = strlcpy_lit(vert_n, "RARCH_UBO_VERTEX_INSTANCE.",   sizeof(vert_n));
         size_t _len2 = strlcpy_lit(frag_n, "RARCH_UBO_FRAGMENT_INSTANCE.", sizeof(frag_n));
         strlcpy(vert_n + _len,  n, sizeof(vert_n) - _len);
         strlcpy(frag_n + _len2, n, sizeof(frag_n) - _len2);
         vert = glGetUniformLocation(pass->pipeline, vert_n);
         frag = glGetUniformLocation(pass->pipeline, frag_n);

         if (vert >= 0)
            m->location.ubo_vertex   = vert;
         if (frag >= 0)
            m->location.ubo_fragment = frag;
      }

      if (m->push_constant)
      {
         int vert, frag;
         char vert_n[256];
         char frag_n[256];
         size_t _len  = strlcpy_lit(vert_n, "RARCH_PUSH_VERTEX_INSTANCE.",   sizeof(vert_n));
         size_t _len2 = strlcpy_lit(frag_n, "RARCH_PUSH_FRAGMENT_INSTANCE.", sizeof(frag_n));
         strlcpy(vert_n + _len,  n, sizeof(vert_n) - _len);
         strlcpy(frag_n + _len2, n, sizeof(frag_n) - _len2);
         vert = glGetUniformLocation(pass->pipeline, vert_n);
         frag = glGetUniformLocation(pass->pipeline, frag_n);

         if (vert >= 0)
            m->location.push_vertex   = vert;
         if (frag >= 0)
            m->location.push_fragment = frag;
      }
   }
}

#if !defined(HAVE_OPENGLES) && defined(GL_MAJOR_VERSION) \
      && defined(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT)
#define GL3_UBO_STORAGE
/* GL 4.4's, which older headers lack */
#ifndef GL_MAP_PERSISTENT_BIT
#define GL_MAP_PERSISTENT_BIT 0x0040
#endif
#ifndef GL_MAP_COHERENT_BIT
#define GL_MAP_COHERENT_BIT 0x0080
#endif
#endif

#ifdef GL3_UBO_STORAGE
/* Persistently mapped buffers, GL 4.4's */
static bool gl3_ubo_storage_supported(void)
{
   GLint major = 0, minor = 0;
   if (     !glBufferStorage || !glMapBufferRange || !glBindBufferRange
         || !glFenceSync || !glClientWaitSync || !glDeleteSync)
      return false;
   glGetIntegerv(GL_MAJOR_VERSION, &major);
   glGetIntegerv(GL_MINOR_VERSION, &minor);
   return major > 4 || (major == 4 && minor >= 4);
}
#endif

/* @block: the pass reads the ring as a uniform block, which a slot of
 * mapped storage can be bound as */
static void gl3_ubo_ring_init(struct gl3_ubo_ring *ring, size_t size,
      bool block)
{
   unsigned i;

   /* Re-init would strand the previous generation of buffers. */
   gl3_ubo_ring_free(ring);

   ring->num_buffers = GL3_UBO_RING_SIZE;
   ring->size        = size;
   glGenBuffers((GLsizei)ring->num_buffers, ring->buffers);

   for (i = 0; i < ring->num_buffers; i++)
   {
      glBindBuffer(GL_UNIFORM_BUFFER, ring->buffers[i]);
      glBufferData(GL_UNIFORM_BUFFER, size, NULL, GL_STREAM_DRAW);
   }

#ifdef GL3_UBO_STORAGE
   if (block && size && gl3_ubo_storage_supported())
   {
      GLint align   = 0;
      uint8_t *zero;
      glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &align);
      if (align < 16)
         align = 16;
      ring->stride  = (size + (size_t)align - 1) / (size_t)align * (size_t)align;
      /* Zeroed as the staging every slot stands in for */
      if ((zero = (uint8_t*)calloc(GL3_UBO_RING_SIZE, ring->stride)))
      {
         glGenBuffers(1, &ring->storage);
         glBindBuffer(GL_UNIFORM_BUFFER, ring->storage);
         glBufferStorage(GL_UNIFORM_BUFFER,
               (GLsizeiptr)(ring->stride * GL3_UBO_RING_SIZE), zero,
               GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT);
         ring->mapped = (uint8_t*)glMapBufferRange(GL_UNIFORM_BUFFER, 0,
               (GLsizeiptr)(ring->stride * GL3_UBO_RING_SIZE),
               GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT);
         free(zero);
         if (!ring->mapped && ring->storage)
         {
            glDeleteBuffers(1, &ring->storage);
            ring->storage = 0;
         }
      }
   }
#else
   (void)block;
#endif

   glBindBuffer(GL_UNIFORM_BUFFER, 0);
}

/* The slot the next draw's values are written into where they are read,
 * if its last draw is done; NULL: the draw takes a buffer of the ring.
 * Never waits. */
static uint8_t *gl3_ubo_ring_lend(struct gl3_ubo_ring *ring)
{
   GLsync fence;
   if (!ring->mapped)
      return NULL;
   if ((fence = ring->fences[ring->slot]))
   {
      GLenum ready = glClientWaitSync(fence, 0, 0);
      if (ready != GL_ALREADY_SIGNALED && ready != GL_CONDITION_SATISFIED)
         return NULL;
      glDeleteSync(fence);
      ring->fences[ring->slot] = NULL;
   }
   ring->lent = true;
   return ring->mapped + ring->slot * ring->stride;
}

/* The lent slot bound at @vertex and @fragment, or else @data uploaded
 * into the ring's next buffer and that bound */
static void gl3_ubo_ring_bind(struct gl3_ubo_ring *ring, const void *data,
      size_t len, unsigned vertex, unsigned fragment)
{
   if (ring->lent)
   {
      GLintptr at = (GLintptr)(ring->slot * ring->stride);
      if (vertex != GL_INVALID_INDEX)
         glBindBufferRange(GL_UNIFORM_BUFFER, vertex, ring->storage, at,
               (GLsizeiptr)ring->size);
      if (fragment != GL_INVALID_INDEX && fragment != vertex)
         glBindBufferRange(GL_UNIFORM_BUFFER, fragment, ring->storage, at,
               (GLsizeiptr)ring->size);
      return;
   }
   {
      GLuint id = ring->buffers[ring->buffer_index];
      glBindBuffer(GL_UNIFORM_BUFFER, id);
      glBufferSubData(GL_UNIFORM_BUFFER, 0, len, data);
      glBindBuffer(GL_UNIFORM_BUFFER, 0);
      if (vertex != GL_INVALID_INDEX)
         glBindBufferBase(GL_UNIFORM_BUFFER, vertex, id);
      if (fragment != GL_INVALID_INDEX && fragment != vertex)
         glBindBufferBase(GL_UNIFORM_BUFFER, fragment, id);
      if (++ring->buffer_index >= ring->num_buffers)
         ring->buffer_index = 0;
   }
}

/* The draw that read the lent slot is issued: fenced, and the next slot
 * lent next. With no fence it is never lent again. */
static void gl3_ubo_ring_drawn(struct gl3_ubo_ring *ring)
{
   if (!ring->lent)
      return;
   ring->lent = false;
   if (!(ring->fences[ring->slot] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0)))
   {
      ring->mapped = NULL;
      return;
   }
   if (++ring->slot >= GL3_UBO_RING_SIZE)
      ring->slot = 0;
}

/* A linked program, shared by every pass that binds the same two
 * blobs: the program is a function of the stages alone (the push
 * block's binding comes from their reflection), so two slots of one
 * preset naming one .slang, or a chain built while the one it replaces
 * still holds its passes, link once.  Listed while a pass holds it;
 * the last pass to let go deletes it.  One GL context, one thread. */
struct gl3_program
{
   struct slang_blob   *vertex;     /* references, so the pair is unique
                                       while the program is listed */
   struct slang_blob   *fragment;
   gl3_buffer_locations locations;
   GLuint               id;
   unsigned             refs;
   bool                 spirv_binary;
   bool                 listed;
};

static struct
{
   struct gl3_program **v;
   size_t               n;
   size_t               cap;
   unsigned             reused;
} gl3_programs;

static struct gl3_program *gl3_program_find(const struct slang_blob *vs,
      const struct slang_blob *fs)
{
   size_t i;
   for (i = 0; i < gl3_programs.n; i++)
   {
      struct gl3_program *p = gl3_programs.v[i];
      if (p->vertex != vs || p->fragment != fs)
         continue;
      p->refs++;
      gl3_programs.reused++;
      return p;
   }
   return NULL;
}

static void gl3_program_list(struct gl3_program *p)
{
   if (gl3_programs.n == gl3_programs.cap)
   {
      size_t cap              = gl3_programs.cap ? gl3_programs.cap * 2 : 32;
      struct gl3_program **v  = (struct gl3_program**)realloc(gl3_programs.v,
            cap * sizeof(*v));
      if (!v)
         return; /* unlisted: linked again next time, deleted with its pass */
      gl3_programs.v   = v;
      gl3_programs.cap = cap;
   }
   gl3_programs.v[gl3_programs.n++] = p;
   p->listed                        = true;
}

static void gl3_program_unref(struct gl3_program *p)
{
   size_t i;
   if (!p || --p->refs)
      return;
   for (i = 0; p->listed && i < gl3_programs.n; i++)
   {
      if (gl3_programs.v[i] != p)
         continue;
      gl3_programs.v[i] = gl3_programs.v[--gl3_programs.n];
      break;
   }
   if (p->listed && !gl3_programs.n)
   {
      free(gl3_programs.v);
      gl3_programs.v   = NULL;
      gl3_programs.cap = 0;
   }
   glDeleteProgram(p->id);
   slang_blob_unref(p->vertex);
   slang_blob_unref(p->fragment);
   free(p);
}

/* As above, among the first @count of @passes */
static struct gl3_program *gl3_program_find_in(const struct gl3_pass *pass,
      struct gl3_pass *const *passes, unsigned count)
{
   unsigned i;
   for (i = 0; i < count; i++)
   {
      struct gl3_program *p = passes[i]->program;
      if (     !p || p->vertex != pass->vertex_blob
            || p->fragment != pass->fragment_blob)
         continue;
      p->refs++;
      return p;
   }
   return NULL;
}

/* As above, among the passes of the chain being built away and of the
 * one built before it */
static struct gl3_program *gl3_program_find_away(const struct gl3_pass *pass)
{
   const gl3_common_resources *common = pass->common;
   struct gl3_program *p              = gl3_program_find_in(pass,
         common->away_passes, common->away_count);
   return p ? p : gl3_program_find_in(pass,
         common->beside_passes, common->beside_count);
}

/* Links the pass's two stages, or takes the program a pass that binds
 * the same two blobs already linked. */
static bool gl3_pass_link(struct gl3_pass *pass)
{
   struct gl3_program *p;
   const char *vs_text, *fs_text;
   bool away = pass->common->away_passes != NULL;

   gl3_program_unref(pass->program);
   pass->program  = NULL;
   pass->pipeline = 0;

   if ((p = away ? gl3_program_find_away(pass)
            : gl3_program_find(pass->vertex_blob, pass->fragment_blob)))
   {
      pass->program      = p;
      pass->pipeline     = p->id;
      pass->locations    = p->locations;
      pass->spirv_binary = p->spirv_binary;
      return true;
   }

   if (!(p = (struct gl3_program*)calloc(1, sizeof(*p))))
      return false;
   p->refs         = 1;
   p->spirv_binary = false;

   /* Handing the SPIR-V straight to the driver skips both SPIRV-Cross and
    * the driver's GLSL front end, which is most of the cost of bringing up
    * a multi-pass preset. Not every module can be expressed under the
    * OpenGL SPIR-V environment though, so this quietly falls back. */
   if (gl3_spirv_binary_supported())
   {
      /* The lowered push constant block needs a binding of its own. slang
       * only ever declares a single UBO, so one other slot always exists. */
      unsigned push_binding = (pass->reflection.ubo_binding == 0) ? 1 : 0;

      if ((p->id = gl3_spirv_link_program(
                  pass->vertex_shader,   pass->num_vertex_shader,
                  pass->fragment_shader, pass->num_fragment_shader,
                  push_binding)))
      {
         p->spirv_binary                       = true;

         p->locations.flat_ubo_vertex          = -1;
         p->locations.flat_ubo_fragment        = -1;
         p->locations.flat_push_vertex         = -1;
         p->locations.flat_push_fragment       = -1;

         /* Block bindings in a SPIR-V shader are immutable and cannot be
          * looked up by name, so they come from pass->reflection rather than
          * glGetUniformBlockIndex(). */
         p->locations.buffer_index_ubo_vertex  =
            (pass->reflection.ubo_size
             && (pass->reflection.ubo_stage_mask & SLANG_STAGE_VERTEX_MASK))
            ? pass->reflection.ubo_binding : GL_INVALID_INDEX;
         p->locations.buffer_index_ubo_fragment =
            (pass->reflection.ubo_size
             && (pass->reflection.ubo_stage_mask & SLANG_STAGE_FRAGMENT_MASK))
            ? pass->reflection.ubo_binding : GL_INVALID_INDEX;

         p->locations.buffer_index_push_vertex =
            (pass->reflection.push_constant_size
             && (pass->reflection.push_constant_stage_mask & SLANG_STAGE_VERTEX_MASK))
            ? push_binding : GL_INVALID_INDEX;
         p->locations.buffer_index_push_fragment =
            (pass->reflection.push_constant_size
             && (pass->reflection.push_constant_stage_mask & SLANG_STAGE_FRAGMENT_MASK))
            ? push_binding : GL_INVALID_INDEX;
      }
   }

   if (     !p->id
         && (vs_text = gl3_pass_text(pass, GL_VERTEX_SHADER))
         && (fs_text = gl3_pass_text(pass, GL_FRAGMENT_SHADER)))
      p->id = gl3_text_link_program(vs_text, fs_text, &p->locations, false);

   if (!p->id)
      p->id = gl3_cross_compile_program(
            pass->vertex_shader,   pass->num_vertex_shader   * sizeof(uint32_t),
            pass->fragment_shader, pass->num_fragment_shader * sizeof(uint32_t),
            &p->locations, false);
   if (!p->id)
   {
      free(p);
      return false;
   }

   p->vertex          = slang_blob_ref(pass->vertex_blob);
   p->fragment        = slang_blob_ref(pass->fragment_blob);
   if (!away)
      gl3_program_list(p);

   pass->program      = p;
   pass->pipeline     = p->id;
   pass->locations    = p->locations;
   pass->spirv_binary = p->spirv_binary;
   return true;
}

static void gl3_pass_reflect(struct gl3_pass *pass);

static bool gl3_pass_init_pipeline(struct gl3_pass *pass)
{
   if (!gl3_pass_link(pass))
      return false;

   free(pass->uniforms);
   pass->uniforms      = NULL;
   pass->uniforms_size = 0;
   if (pass->reflection.ubo_size)
   {
      if (!(pass->uniforms = (uint8_t*)calloc(1, pass->reflection.ubo_size)))
         return false;
      pass->uniforms_size = pass->reflection.ubo_size;
   }
   if (pass->reflection.ubo_size)
      gl3_ubo_ring_init(&pass->ubo_ring, pass->reflection.ubo_size,
               pass->locations.buffer_index_ubo_vertex   != GL_INVALID_INDEX
            || pass->locations.buffer_index_ubo_fragment != GL_INVALID_INDEX);

   free(pass->push_constant_buffer);
   pass->push_constant_buffer      = NULL;
   pass->push_constant_buffer_size = 0;
   if (pass->reflection.push_constant_size)
   {
      if (!(pass->push_constant_buffer = (uint8_t*)calloc(1,
                  pass->reflection.push_constant_size)))
         return false;
      pass->push_constant_buffer_size = pass->reflection.push_constant_size;
   }
   if (     pass->locations.buffer_index_push_vertex   != GL_INVALID_INDEX
         || pass->locations.buffer_index_push_fragment != GL_INVALID_INDEX)
   {
      /* A push constant block is packed std430, so its declared size need
       * not be a multiple of 16 the way a std140 block's is. Round up so
       * the buffer can never come up short of the block size the driver
       * derives from the SPIR-V offsets. */
      gl3_ubo_ring_init(&pass->push_ring,
            (pass->reflection.push_constant_size + 15) & ~((size_t)15), true);
   }

   gl3_pass_reflect(pass);
   return true;
}

/* Where the pass's program has each of its uniforms */
static void gl3_pass_reflect(struct gl3_pass *pass)
{
   size_t mi;
   gl3_pass_reflect_parameter(pass, "MVP", &pass->reflection.semantics[SLANG_SEMANTIC_MVP]);
   gl3_pass_reflect_parameter(pass, "OutputSize", &pass->reflection.semantics[SLANG_SEMANTIC_OUTPUT]);
   gl3_pass_reflect_parameter(pass, "FinalViewportSize", &pass->reflection.semantics[SLANG_SEMANTIC_FINAL_VIEWPORT]);
   gl3_pass_reflect_parameter(pass, "FrameCount", &pass->reflection.semantics[SLANG_SEMANTIC_FRAME_COUNT]);
   gl3_pass_reflect_parameter(pass, "FrameDirection", &pass->reflection.semantics[SLANG_SEMANTIC_FRAME_DIRECTION]);
   gl3_pass_reflect_parameter(pass, "FrameTimeDelta", &pass->reflection.semantics[SLANG_SEMANTIC_FRAME_TIME_DELTA]);
   gl3_pass_reflect_parameter(pass, "OriginalFPS", &pass->reflection.semantics[SLANG_SEMANTIC_ORIGINAL_FPS]);
   gl3_pass_reflect_parameter(pass, "Rotation", &pass->reflection.semantics[SLANG_SEMANTIC_ROTATION]);
   gl3_pass_reflect_parameter(pass, "OriginalAspect", &pass->reflection.semantics[SLANG_SEMANTIC_CORE_ASPECT]);
   gl3_pass_reflect_parameter(pass, "OriginalAspectRotated", &pass->reflection.semantics[SLANG_SEMANTIC_CORE_ASPECT_ROT]);
   gl3_pass_reflect_parameter(pass, "TotalSubFrames", &pass->reflection.semantics[SLANG_SEMANTIC_TOTAL_SUBFRAMES]);
   gl3_pass_reflect_parameter(pass, "CurrentSubFrame", &pass->reflection.semantics[SLANG_SEMANTIC_CURRENT_SUBFRAME]);
   gl3_pass_reflect_parameter(pass, "HDRMode", &pass->reflection.semantics[SLANG_SEMANTIC_HDR]);
   gl3_pass_reflect_parameter(pass, "BrightnessNits", &pass->reflection.semantics[SLANG_SEMANTIC_PAPER_WHITE_NITS]);
   gl3_pass_reflect_parameter(pass, "PaperWhiteNits", &pass->reflection.semantics[SLANG_SEMANTIC_PAPER_WHITE_ALIAS]);
   gl3_pass_reflect_parameter(pass, "PeakNits", &pass->reflection.semantics[SLANG_SEMANTIC_PEAK_NITS]);
   gl3_pass_reflect_parameter(pass, "MaxNits", &pass->reflection.semantics[SLANG_SEMANTIC_MAX_NITS_ALIAS]);
   gl3_pass_reflect_parameter(pass, "EnableHDR", &pass->reflection.semantics[SLANG_SEMANTIC_ENABLE_HDR]);
   gl3_pass_reflect_parameter(pass, "MinNits", &pass->reflection.semantics[SLANG_SEMANTIC_MIN_NITS]);
   gl3_pass_reflect_parameter(pass, "SourceHDR", &pass->reflection.semantics[SLANG_SEMANTIC_SOURCE_HDR]);
   gl3_pass_reflect_parameter(pass, "Passthrough", &pass->reflection.semantics[SLANG_SEMANTIC_PASSTHROUGH]);
   gl3_pass_reflect_parameter(pass, "TonemapOperator", &pass->reflection.semantics[SLANG_SEMANTIC_TONEMAP_OPERATOR]);
   gl3_pass_reflect_parameter(pass, "ExpandGamut", &pass->reflection.semantics[SLANG_SEMANTIC_EXPAND_GAMUT]);
   gl3_pass_reflect_parameter(pass, "Gyroscope", &pass->reflection.semantics[SLANG_SEMANTIC_GYROSCOPE]);
   gl3_pass_reflect_parameter(pass, "Accelerometer", &pass->reflection.semantics[SLANG_SEMANTIC_ACCELEROMETER]);
   gl3_pass_reflect_parameter(pass, "AccelerometerRest", &pass->reflection.semantics[SLANG_SEMANTIC_ACCELEROMETER_REST]);
   gl3_pass_reflect_parameter(pass, "SwapCount", &pass->reflection.semantics[SLANG_SEMANTIC_SWAP_COUNT]);
   gl3_pass_reflect_parameter(pass, SLANG_RECT_NAME_RECT, &pass->reflection.semantics[SLANG_SEMANTIC_ORIGINAL_RECT]);
   gl3_pass_reflect_parameter(pass, SLANG_RECT_NAME_CLAMP, &pass->reflection.semantics[SLANG_SEMANTIC_ORIGINAL_CLAMP]);
   gl3_pass_reflect_parameter(pass, SLANG_RECT_NAME_TEXELS, &pass->reflection.semantics[SLANG_SEMANTIC_ORIGINAL_TEXELS]);

   {
      const slang_semantic_meta *g =
         &pass->reflection.semantics[SLANG_SEMANTIC_GYROSCOPE];
      const slang_semantic_meta *a =
         &pass->reflection.semantics[SLANG_SEMANTIC_ACCELEROMETER];
      const slang_semantic_meta *r =
         &pass->reflection.semantics[SLANG_SEMANTIC_ACCELEROMETER_REST];
      if (    !pass->reads_sensors
          && (g->uniform || g->push_constant ||
              a->uniform || a->push_constant ||
              r->uniform || r->push_constant))
      {
         pass->reads_sensors = true;
         input_driver_shader_sensors_ref();
      }
   }

   gl3_pass_reflect_texture_parameter(pass, "OriginalSize",
         &pass->reflection.semantic_textures[SLANG_TEXTURE_SEMANTIC_ORIGINAL].data[0]);
   gl3_pass_reflect_texture_parameter(pass, "SourceSize",
         &pass->reflection.semantic_textures[SLANG_TEXTURE_SEMANTIC_SOURCE].data[0]);
   gl3_pass_reflect_parameter_array(pass, "OriginalHistorySize", &pass->reflection.semantic_textures[SLANG_TEXTURE_SEMANTIC_ORIGINAL_HISTORY]);
   gl3_pass_reflect_parameter_array(pass, "PassOutputSize", &pass->reflection.semantic_textures[SLANG_TEXTURE_SEMANTIC_PASS_OUTPUT]);
   gl3_pass_reflect_parameter_array(pass, "PassFeedbackSize", &pass->reflection.semantic_textures[SLANG_TEXTURE_SEMANTIC_PASS_FEEDBACK]);
   gl3_pass_reflect_parameter_array(pass, "UserSize", &pass->reflection.semantic_textures[SLANG_TEXTURE_SEMANTIC_USER]);
   for (mi = 0; mi < pass->common->texture_semantic_uniform_map.count; mi++)
   {
      const slang_texture_semantic_map_entry *ent =
         &pass->common->texture_semantic_uniform_map.entries[mi];
      slang_texture_semantic_array *array =
         &pass->reflection.semantic_textures[ent->semantic];
      if (ent->index < array->size)
         gl3_pass_reflect_texture_parameter(pass, ent->name,
               &array->data[ent->index]);
   }

   {
      size_t f;
      for (f = 0; f < pass->num_filtered_parameters; f++)
      {
         const struct gl3_pass_parameter *m = &pass->parameters[pass->filtered_parameters[f]];
         if (m->semantic_index < pass->reflection.num_float_parameters)
            gl3_pass_reflect_parameter(pass, m->id,
                  &pass->reflection.semantic_float_parameters[m->semantic_index]);
      }
   }
}

/* The pass's program was linked away: the thread that draws takes the
 * one that a chain there has of the same blobs, which the driver knows
 * from its draws, and else lists it */
static void gl3_pass_take_program(struct gl3_pass *pass)
{
   struct gl3_program *have;
   struct gl3_program *p = pass->program;
   if (!p || p->listed)
      return;
   if (!(have = gl3_program_find(p->vertex, p->fragment)))
   {
      gl3_program_list(p);
      return;
   }
   if (have->spirv_binary != p->spirv_binary)
   {
      /* the pass's buffers are for the other kind */
      gl3_program_unref(have);
      return;
   }
   pass->program   = have;
   pass->pipeline  = have->id;
   pass->locations = have->locations;
   gl3_program_unref(p);
   gl3_pass_reflect(pass);
}

static void gl3_pass_set_pass_info(struct gl3_pass *pass, const gl3_filter_chain_pass_info info)
{
   pass->pass_info = info;
}

/* Returns the size this pass renders at, in VIDEO_SCALE_PACK's
 * layout. The two axes scale independently of each other, so they are
 * worked out separately and joined only on the way out. */
static unsigned gl3_pass_get_output_size(struct gl3_pass *pass,
      unsigned original_dims, unsigned source_dims)
{
   float width  = 0.0f;
   float height = 0.0f;
   switch (pass->pass_info.scale_type_x)
   {
      case GLSLANG_FILTER_CHAIN_SCALE_ORIGINAL:
         width = (float)VIDEO_SCALE_W(original_dims) * pass->pass_info.scale_x;
         break;

      case GLSLANG_FILTER_CHAIN_SCALE_SOURCE:
         width = (float)VIDEO_SCALE_W(source_dims) * pass->pass_info.scale_x;
         break;

      case GLSLANG_FILTER_CHAIN_SCALE_VIEWPORT:
         width = (pass->rotation % 2 ? VIDEO_SCALE_H(pass->curr_vp.dims) : VIDEO_SCALE_W(pass->curr_vp.dims)) * pass->pass_info.scale_x;
         break;

      case GLSLANG_FILTER_CHAIN_SCALE_ABSOLUTE:
         width = pass->pass_info.scale_x;
         break;

      default:
         break;
   }

   switch (pass->pass_info.scale_type_y)
   {
      case GLSLANG_FILTER_CHAIN_SCALE_ORIGINAL:
         height = (float)VIDEO_SCALE_H(original_dims) * pass->pass_info.scale_y;
         break;

      case GLSLANG_FILTER_CHAIN_SCALE_SOURCE:
         height = (float)VIDEO_SCALE_H(source_dims) * pass->pass_info.scale_y;
         break;

      case GLSLANG_FILTER_CHAIN_SCALE_VIEWPORT:
         height = (pass->rotation % 2 ? VIDEO_SCALE_W(pass->curr_vp.dims) : VIDEO_SCALE_H(pass->curr_vp.dims)) * pass->pass_info.scale_y;
         break;

      case GLSLANG_FILTER_CHAIN_SCALE_ABSOLUTE:
         height = pass->pass_info.scale_y;
         break;

      default:
         break;
   }

   /* VIDEO_PX rounds rather than truncates and bounds the conversion:
    * a scale factor that puts either axis outside int range would make
    * a plain cast undefined. */
   return VIDEO_SCALE_PACK(VIDEO_PX(width), VIDEO_PX(height));
}

static void gl3_pass_end_frame(struct gl3_pass *pass)
{
   struct gl3_framebuffer *tmp = pass->framebuffer;
   pass->framebuffer                 = pass->framebuffer_feedback;
   pass->framebuffer_feedback        = tmp;
   pass->fb_target                   = pass->framebuffer;
}

static void gl3_pass_build_semantic_vec4(struct gl3_pass *pass, uint8_t *data, enum slang_semantic semantic,
      unsigned dims)
{
   unsigned width  = VIDEO_SCALE_W(dims);
   unsigned height = VIDEO_SCALE_H(dims);
   slang_semantic_meta *refl = (slang_semantic_meta*)
      &pass->reflection.semantics[semantic];

   if (data && refl->uniform)
   {
      if (refl->location.ubo_vertex >= 0 || refl->location.ubo_fragment >= 0)
      {
         float v4[4];
         v4[0] = (float)(width);
         v4[1] = (float)(height);
         v4[2] = 1.0f / (float)(width);
         v4[3] = 1.0f / (float)(height);
         if (refl->location.ubo_vertex >= 0)
            glUniform4fv(refl->location.ubo_vertex, 1, v4);
         if (refl->location.ubo_fragment >= 0)
            glUniform4fv(refl->location.ubo_fragment, 1, v4);
      }
      else
      {
         float *_data = ((float *)(data + refl->ubo_offset));
         _data[0]     = (float)(width);
         _data[1]     = (float)(height);
         _data[2]     = 1.0f / (float)(width);
         _data[3]     = 1.0f / (float)(height);
      }
   }

   if (refl->push_constant)
   {
      if (  refl->location.push_vertex   >= 0 ||
            refl->location.push_fragment >= 0)
      {
         float v4[4];
         v4[0] = (float)(width);
         v4[1] = (float)(height);
         v4[2] = 1.0f / (float)(width);
         v4[3] = 1.0f / (float)(height);
         if (refl->location.push_vertex >= 0)
            glUniform4fv(refl->location.push_vertex, 1, v4);
         if (refl->location.push_fragment >= 0)
            glUniform4fv(refl->location.push_fragment, 1, v4);
      }
      else
      {
         float *_data = (float*)
               (pass->push_constant_buffer + refl->push_constant_offset);
         _data[0]     = (float)(width);
         _data[1]     = (float)(height);
         _data[2]     = 1.0f / (float)(width);
         _data[3]     = 1.0f / (float)(height);
      }
   }
}

static void gl3_pass_build_semantic_parameter(struct gl3_pass *pass, uint8_t *data, unsigned index, float value)
{
   slang_semantic_meta *refl = (slang_semantic_meta*)
      &pass->reflection.semantic_float_parameters[index];

   /* We will have filtered out stale pass->parameters. */
   if (data && refl->uniform)
   {
      if (refl->location.ubo_vertex >= 0 || refl->location.ubo_fragment >= 0)
      {
         if (refl->location.ubo_vertex >= 0)
            glUniform1f(refl->location.ubo_vertex, value);
         if (refl->location.ubo_fragment >= 0)
            glUniform1f(refl->location.ubo_fragment, value);
      }
      else
         *((float *)(data + refl->ubo_offset)) = value;
   }

   if (refl->push_constant)
   {
      if (refl->location.push_vertex >= 0 || refl->location.push_fragment >= 0)
      {
         if (refl->location.push_vertex >= 0)
            glUniform1f(refl->location.push_vertex, value);
         if (refl->location.push_fragment >= 0)
            glUniform1f(refl->location.push_fragment, value);
      }
      else
         *((float *)(pass->push_constant_buffer + refl->push_constant_offset)) = value;
   }
}

static void gl3_pass_build_semantic_uint(struct gl3_pass *pass, uint8_t *data, enum slang_semantic semantic,
                               uint32_t value)
{
   slang_semantic_meta *refl = &pass->reflection.semantics[semantic];

   if (data && refl->uniform)
   {
      if (refl->location.ubo_vertex >= 0 || refl->location.ubo_fragment >= 0)
      {
         if (refl->location.ubo_vertex >= 0)
            glUniform1ui(refl->location.ubo_vertex, value);
         if (refl->location.ubo_fragment >= 0)
            glUniform1ui(refl->location.ubo_fragment, value);
      }
      else
         *((uint32_t *)(data + pass->reflection.semantics[semantic].ubo_offset)) = value;
   }

   if (refl->push_constant)
   {
      if (refl->location.push_vertex >= 0 || refl->location.push_fragment >= 0)
      {
         if (refl->location.push_vertex >= 0)
            glUniform1ui(refl->location.push_vertex, value);
         if (refl->location.push_fragment >= 0)
            glUniform1ui(refl->location.push_fragment, value);
      }
      else
         *((uint32_t *)(pass->push_constant_buffer + refl->push_constant_offset)) = value;
   }
}

static void gl3_pass_build_semantic_int(struct gl3_pass *pass, uint8_t *data, enum slang_semantic semantic,
                              int32_t value)
{
   slang_semantic_meta *refl = &pass->reflection.semantics[semantic];

   if (data && refl->uniform)
   {
      if (refl->location.ubo_vertex >= 0 || refl->location.ubo_fragment >= 0)
      {
         if (refl->location.ubo_vertex >= 0)
            glUniform1i(refl->location.ubo_vertex, value);
         if (refl->location.ubo_fragment >= 0)
            glUniform1i(refl->location.ubo_fragment, value);
      }
      else
         *((int32_t *)(data + pass->reflection.semantics[semantic].ubo_offset)) = value;
   }

   if (refl->push_constant)
   {
      if (refl->location.push_vertex >= 0 || refl->location.push_fragment >= 0)
      {
         if (refl->location.push_vertex >= 0)
            glUniform1i(refl->location.push_vertex, value);
         if (refl->location.push_fragment >= 0)
            glUniform1i(refl->location.push_fragment, value);
      }
      else
         *((int32_t *)(pass->push_constant_buffer + refl->push_constant_offset)) = value;
   }
}

static void gl3_pass_build_semantic_float(struct gl3_pass *pass, uint8_t *data, enum slang_semantic semantic,
                              float value)
{
   slang_semantic_meta *refl = &pass->reflection.semantics[semantic];

   if (data && refl->uniform)
   {
      if (refl->location.ubo_vertex >= 0 || refl->location.ubo_fragment >= 0)
      {
         if (refl->location.ubo_vertex >= 0)
            glUniform1f(refl->location.ubo_vertex, value);
         if (refl->location.ubo_fragment >= 0)
            glUniform1f(refl->location.ubo_fragment, value);
      }
      else
         *((float *)(data + pass->reflection.semantics[semantic].ubo_offset)) = value;
   }

   if (refl->push_constant)
   {
      if (refl->location.push_vertex >= 0 || refl->location.push_fragment >= 0)
      {
         if (refl->location.push_vertex >= 0)
            glUniform1f(refl->location.push_vertex, value);
         if (refl->location.push_fragment >= 0)
            glUniform1f(refl->location.push_fragment, value);
      }
      else
         *((float *)(pass->push_constant_buffer + refl->push_constant_offset)) = value;
   }
}

static void gl3_pass_build_semantic_vec3(struct gl3_pass *pass, uint8_t *data, enum slang_semantic semantic,
                              const float *values)
{
   slang_semantic_meta *refl = &pass->reflection.semantics[semantic];

   if (data && refl->uniform)
   {
      if (refl->location.ubo_vertex >= 0 || refl->location.ubo_fragment >= 0)
      {
         if (refl->location.ubo_vertex >= 0)
            glUniform3fv(refl->location.ubo_vertex, 1, values);
         if (refl->location.ubo_fragment >= 0)
            glUniform3fv(refl->location.ubo_fragment, 1, values);
      }
      else
         memcpy(data + refl->ubo_offset, values, 3 * sizeof(float));
   }

   if (refl->push_constant)
   {
      if (refl->location.push_vertex >= 0 || refl->location.push_fragment >= 0)
      {
         if (refl->location.push_vertex >= 0)
            glUniform3fv(refl->location.push_vertex, 1, values);
         if (refl->location.push_fragment >= 0)
            glUniform3fv(refl->location.push_fragment, 1, values);
      }
      else
         memcpy(pass->push_constant_buffer + refl->push_constant_offset, values, 3 * sizeof(float));
   }
}

static void gl3_pass_build_semantic_vec4_values(struct gl3_pass *pass,
      uint8_t *data, enum slang_semantic semantic, const float *values)
{
   slang_semantic_meta *refl = &pass->reflection.semantics[semantic];

   if (data && refl->uniform)
   {
      if (refl->location.ubo_vertex >= 0 || refl->location.ubo_fragment >= 0)
      {
         if (refl->location.ubo_vertex >= 0)
            glUniform4fv(refl->location.ubo_vertex, 1, values);
         if (refl->location.ubo_fragment >= 0)
            glUniform4fv(refl->location.ubo_fragment, 1, values);
      }
      else
         memcpy(data + refl->ubo_offset, values, 4 * sizeof(float));
   }

   if (refl->push_constant)
   {
      if (refl->location.push_vertex >= 0 || refl->location.push_fragment >= 0)
      {
         if (refl->location.push_vertex >= 0)
            glUniform4fv(refl->location.push_vertex, 1, values);
         if (refl->location.push_fragment >= 0)
            glUniform4fv(refl->location.push_fragment, 1, values);
      }
      else
         memcpy(pass->push_constant_buffer + refl->push_constant_offset,
               values, 4 * sizeof(float));
   }
}

/* Where the frame lies in the texture bound for it: the whole of it
 * unless padded_dims says the texture is larger. */
static void gl3_pass_build_semantic_frame_rect(struct gl3_pass *pass,
      uint8_t *buffer, const gl3_filter_chain_texture *frame)
{
   float    v[12];
   unsigned tex_dims = frame->padded_dims ? frame->padded_dims : frame->dims;

   if (     !pass->reflection.semantics[SLANG_SEMANTIC_ORIGINAL_RECT].uniform
         && !pass->reflection.semantics[SLANG_SEMANTIC_ORIGINAL_RECT].push_constant
         && !pass->reflection.semantics[SLANG_SEMANTIC_ORIGINAL_CLAMP].uniform
         && !pass->reflection.semantics[SLANG_SEMANTIC_ORIGINAL_CLAMP].push_constant
         && !pass->reflection.semantics[SLANG_SEMANTIC_ORIGINAL_TEXELS].uniform
         && !pass->reflection.semantics[SLANG_SEMANTIC_ORIGINAL_TEXELS].push_constant)
      return;

   slang_rect_values(v, frame->dims, frame->origin, tex_dims);
   gl3_pass_build_semantic_vec4_values(pass, buffer,
         SLANG_SEMANTIC_ORIGINAL_RECT, v);
   gl3_pass_build_semantic_vec4_values(pass, buffer,
         SLANG_SEMANTIC_ORIGINAL_CLAMP, v + 4);
   gl3_pass_build_semantic_vec4_values(pass, buffer,
         SLANG_SEMANTIC_ORIGINAL_TEXELS, v + 8);
}

static void gl3_pass_build_semantic_texture(struct gl3_pass *pass, uint8_t *buffer,
      enum slang_texture_semantic semantic, const gl3_texture_t *texture)
{
   unsigned dims = texture->texture.dims;
   if (semantic == SLANG_TEXTURE_SEMANTIC_SOURCE
         && pass->common->sim_source_dims
         && pass->pass_number < GFX_MAX_SHADERS
         && (pass->common->sim_source_passes
            & ((uint64_t)1 << pass->pass_number)))
      dims = pass->common->sim_source_dims;
   gl3_pass_build_semantic_texture_vec4(pass, buffer, semantic, dims);
   gl3_pass_set_semantic_texture(pass, semantic, texture);
}

static void gl3_pass_build_semantic_texture_array_vec4(struct gl3_pass *pass, uint8_t *data, enum slang_texture_semantic semantic,
      unsigned index, unsigned dims)
{
   unsigned width  = VIDEO_SCALE_W(dims);
   unsigned height = VIDEO_SCALE_H(dims);
   const slang_texture_semantic_array *arr =
      &pass->reflection.semantic_textures[semantic];
   const slang_texture_semantic_meta *refl;
   if (index >= arr->size)
      return;
   refl = &arr->data[index];

   if (data && refl->uniform)
   {
      if (refl->location.ubo_vertex >= 0 || refl->location.ubo_fragment >= 0)
      {
         float v4[4];
         v4[0] = (float)(width);
         v4[1] = (float)(height);
         v4[2] = 1.0f / (float)(width);
         v4[3] = 1.0f / (float)(height);
         if (refl->location.ubo_vertex >= 0)
            glUniform4fv(refl->location.ubo_vertex, 1, v4);
         if (refl->location.ubo_fragment >= 0)
            glUniform4fv(refl->location.ubo_fragment, 1, v4);
      }
      else
      {
         float *_data = ((float *)(data + refl->ubo_offset));
         _data[0]     = (float)(width);
         _data[1]     = (float)(height);
         _data[2]     = 1.0f / (float)(width);
         _data[3]     = 1.0f / (float)(height);
      }
   }

   if (refl->push_constant)
   {
      if (refl->location.push_vertex >= 0 || refl->location.push_fragment >= 0)
      {
         float v4[4];
         v4[0] = (float)(width);
         v4[1] = (float)(height);
         v4[2] = 1.0f / (float)(width);
         v4[3] = 1.0f / (float)(height);
         if (refl->location.push_vertex >= 0)
            glUniform4fv(refl->location.push_vertex, 1, v4);
         if (refl->location.push_fragment >= 0)
            glUniform4fv(refl->location.push_fragment, 1, v4);
      }
      else
      {
         float *_data = ((float *)(pass->push_constant_buffer + refl->push_constant_offset));
         _data[0]     = (float)(width);
         _data[1]     = (float)(height);
         _data[2]     = 1.0f / (float)(width);
         _data[3]     = 1.0f / (float)(height);
      }
   }
}

static void gl3_pass_build_semantic_texture_vec4(struct gl3_pass *pass, uint8_t *data, enum slang_texture_semantic semantic,
      unsigned dims)
{
   gl3_pass_build_semantic_texture_array_vec4(pass, data, semantic, 0, dims);
}

static bool gl3_pass_init_feedback(struct gl3_pass *pass)
{
   if (pass->final_pass)
      return false;

   gl3_framebuffer_delete(pass->framebuffer_feedback);
   pass->framebuffer_feedback = gl3_framebuffer_new(pass->pass_info.rt_format,
         pass->pass_info.max_levels);
   return true;
}

static void gl3_pass_free(struct gl3_pass *pass)
{
   if (!pass)
      return;

   if (pass->reads_sensors)
      input_driver_shader_sensors_unref();
   gl3_program_unref(pass->program);
   /* the unique_ptrs these replaced were released by ~Pass itself */
   gl3_framebuffer_delete(pass->framebuffer);
   gl3_framebuffer_delete(pass->framebuffer_feedback);
   /* likewise ~UBORing, which ran as a member destructor */
   gl3_ubo_ring_free(&pass->ubo_ring);
   gl3_ubo_ring_free(&pass->push_ring);
   /* and the string / vector members these replaced */
   {
      size_t p;
      for (p = 0; p < pass->num_parameters; p++)
         free(pass->parameters[p].id);
   }
   free(pass->parameters);
   free(pass->filtered_parameters);
   free(pass->pass_name);
   slang_blob_unref(pass->vertex_blob);
   slang_blob_unref(pass->fragment_blob);
   free(pass->vertex_text);
   free(pass->fragment_text);
   free(pass->uniforms);
   free(pass->push_constant_buffer);
   slang_reflection_free(&pass->reflection);
   /* the destructor released the members; `delete` released the object,
    * and nothing else does now */
   free(pass);
}

/* The pass takes @blob's reference. */
static void gl3_pass_set_blob(struct gl3_pass *pass, GLenum stage,
      struct slang_blob *blob)
{
   pass->colour_tried = false;
   pass->colour_missing = false;
   switch (stage)
   {
      case GL_VERTEX_SHADER:
         slang_blob_unref(pass->vertex_blob);
         pass->vertex_blob       = blob;
         pass->vertex_shader     = blob ? blob->words : NULL;
         pass->num_vertex_shader = blob ? blob->nwords : 0;
         break;
      case GL_FRAGMENT_SHADER:
         slang_blob_unref(pass->fragment_blob);
         pass->fragment_blob       = blob;
         pass->fragment_shader     = blob ? blob->words : NULL;
         pass->num_fragment_shader = blob ? blob->nwords : 0;
         break;
      default:
         slang_blob_unref(blob);
         break;
   }
}

/* Words from elsewhere (the built-in stock stages, a caller of the
 * public API) become a blob of their own. */
static void gl3_pass_set_shader(struct gl3_pass *pass, GLenum stage,
      const uint32_t *spirv,
      size_t spirv_words)
{
   uint32_t *words = NULL;
   if (spirv_words && (words = (uint32_t*)malloc(spirv_words * sizeof(uint32_t))))
      memcpy(words, spirv, spirv_words * sizeof(uint32_t));
   switch (stage)
   {
      case GL_VERTEX_SHADER:
      case GL_FRAGMENT_SHADER:
         gl3_pass_set_blob(pass, stage, words ? slang_blob_adopt_words(words, spirv_words) : NULL);
         break;
      default:
         free(words);
         break;
   }
}

static void gl3_pass_add_parameter(struct gl3_pass *pass, unsigned index, const char *id)
{
   struct gl3_pass_parameter *next = (struct gl3_pass_parameter*)realloc(pass->parameters,
         (pass->num_parameters + 1) * sizeof(*pass->parameters));

   if (!next)
      return;

   pass->parameters                        = next;
   pass->parameters[pass->num_parameters].id     = id ? strdup(id) : NULL;
   pass->parameters[pass->num_parameters].index  = index;
   pass->parameters[pass->num_parameters].semantic_index = (unsigned)pass->num_parameters;
   pass->num_parameters++;
}

static void gl3_pass_bind_texture(unsigned binding,
      const gl3_texture_t *texture)
{
   glActiveTexture(GL_TEXTURE0 + binding);
   glBindTexture(GL_TEXTURE_2D, texture->texture.image);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, convert_filter_to_mag_gl(texture->filter));
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, convert_filter_to_min_gl(texture->filter, texture->mip_filter));
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, address_to_gl(texture->address));
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, address_to_gl(texture->address));
}

static void gl3_pass_set_semantic_texture(struct gl3_pass *pass, enum slang_texture_semantic semantic,
      const gl3_texture_t *texture)
{
   if (pass->reflection.semantic_textures[semantic].data[0].texture)
      gl3_pass_bind_texture(
            pass->reflection.semantic_textures[semantic].data[0].binding,
            texture);
}

static void gl3_pass_build_semantic_texture_array(struct gl3_pass *pass, uint8_t *buffer,
      enum slang_texture_semantic semantic, unsigned index, const gl3_texture_t *texture)
{
   gl3_pass_build_semantic_texture_array_vec4(pass, buffer, semantic, index,
         texture->texture.dims);

   if (index < pass->reflection.semantic_textures[semantic].size &&
         pass->reflection.semantic_textures[semantic].data[index].texture)
      gl3_pass_bind_texture(
            pass->reflection.semantic_textures[semantic].data[index].binding,
            texture);
}

static void gl3_pass_build_mvp(struct gl3_pass *pass, uint8_t *buffer,
      const float *mvp)
{
   slang_semantic_meta *meta = &pass->reflection.semantics[SLANG_SEMANTIC_MVP];
   float fallback[16];
   if (!mvp)
   {
      gl3_build_default_matrix(fallback);
      mvp = fallback;
   }
   if (meta->uniform)
   {
      if (meta->location.ubo_vertex >= 0 || meta->location.ubo_fragment >= 0)
      {
         if (meta->location.ubo_vertex >= 0)
            glUniformMatrix4fv(meta->location.ubo_vertex, 1, GL_FALSE, mvp);
         if (meta->location.ubo_fragment >= 0)
            glUniformMatrix4fv(meta->location.ubo_fragment, 1, GL_FALSE, mvp);
      }
      else if (buffer)
         memcpy(buffer + meta->ubo_offset, mvp, sizeof(float) * 16);
   }
   if (meta->push_constant)
   {
      if (meta->location.push_vertex >= 0 || meta->location.push_fragment >= 0)
      {
         if (meta->location.push_vertex >= 0)
            glUniformMatrix4fv(meta->location.push_vertex, 1, GL_FALSE, mvp);
         if (meta->location.push_fragment >= 0)
            glUniformMatrix4fv(meta->location.push_fragment, 1, GL_FALSE, mvp);
      }
      else if (pass->push_constant_buffer)
         memcpy(pass->push_constant_buffer + meta->push_constant_offset,
               mvp, sizeof(float) * 16);
   }
}

static void gl3_pass_build_semantics(struct gl3_pass *pass, uint8_t *buffer,
      const float *mvp, const gl3_texture_t *original, const gl3_texture_t *source)
{
   unsigned i;
   gl3_pass_build_mvp(pass, buffer, mvp);

   /* Output information */
   gl3_pass_build_semantic_vec4(pass, buffer, SLANG_SEMANTIC_OUTPUT,
                       pass->current_framebuffer_size_dims);
   gl3_pass_build_semantic_vec4(pass, buffer, SLANG_SEMANTIC_FINAL_VIEWPORT,
                       pass->curr_vp.dims);

   gl3_pass_build_semantic_uint(pass, buffer, SLANG_SEMANTIC_FRAME_COUNT,
                       pass->frame_count_period
                       ? (uint32_t)(pass->frame_count % pass->frame_count_period)
                       : (uint32_t)(pass->frame_count));

   gl3_pass_build_semantic_int(pass, buffer, SLANG_SEMANTIC_FRAME_DIRECTION,
                      pass->frame_direction);

   gl3_pass_build_semantic_uint(pass, buffer, SLANG_SEMANTIC_FRAME_TIME_DELTA,
                      pass->frame_time_delta);

   gl3_pass_build_semantic_float(pass, buffer, SLANG_SEMANTIC_ORIGINAL_FPS,
                      pass->original_fps);

   gl3_pass_build_semantic_uint(pass, buffer, SLANG_SEMANTIC_ROTATION,
                      pass->rotation);

   gl3_pass_build_semantic_float(pass, buffer, SLANG_SEMANTIC_CORE_ASPECT,
                      pass->core_aspect);

   gl3_pass_build_semantic_float(pass, buffer, SLANG_SEMANTIC_CORE_ASPECT_ROT,
                      pass->core_aspect_rot);

   gl3_pass_build_semantic_uint(pass, buffer, SLANG_SEMANTIC_TOTAL_SUBFRAMES,
                      pass->total_subframes);
   gl3_pass_build_semantic_uint(pass, buffer, SLANG_SEMANTIC_CURRENT_SUBFRAME,
                      pass->current_subframe);
   gl3_pass_build_semantic_float(pass, buffer, SLANG_SEMANTIC_MIN_NITS, 0.0f);
   gl3_pass_build_semantic_uint(pass, buffer, SLANG_SEMANTIC_TONEMAP_OPERATOR, 0);
   gl3_pass_build_semantic_uint(pass, buffer, SLANG_SEMANTIC_SOURCE_HDR, pass->common->source_hdr);
   gl3_pass_build_semantic_uint(pass, buffer, SLANG_SEMANTIC_PASSTHROUGH, pass->common->passthrough);
   gl3_pass_build_semantic_uint(pass, buffer, SLANG_SEMANTIC_HDR,
                      pass->common->hdr_mode);
   gl3_pass_build_semantic_float(pass, buffer, SLANG_SEMANTIC_ENABLE_HDR,
                      pass->common->hdr_mode ? 1.0f : 0.0f);
   gl3_pass_build_semantic_float(pass, buffer, SLANG_SEMANTIC_PAPER_WHITE_NITS,
                      pass->common->paper_white_nits);
   gl3_pass_build_semantic_float(pass, buffer, SLANG_SEMANTIC_PAPER_WHITE_ALIAS,
                      pass->common->paper_white_nits);
   gl3_pass_build_semantic_float(pass, buffer, SLANG_SEMANTIC_PEAK_NITS,
                      pass->common->peak_nits);
   gl3_pass_build_semantic_float(pass, buffer, SLANG_SEMANTIC_MAX_NITS_ALIAS,
                      pass->common->peak_nits);
   gl3_pass_build_semantic_uint(pass, buffer, SLANG_SEMANTIC_EXPAND_GAMUT,
                      pass->common->expand_gamut);
   /* Each sub-frame is its own present; CurrentSubFrame is 1-based. */
   gl3_pass_build_semantic_uint(pass, buffer, SLANG_SEMANTIC_SWAP_COUNT,
                      (uint32_t)(pass->swap_count
                         + (pass->current_subframe
                            ? pass->current_subframe - 1 : 0)));

   if (pass->reads_sensors)
   {
      const float *v = input_driver_sensor_snapshot_borrow(pass->frame_count);
      gl3_pass_build_semantic_vec3(pass, buffer, SLANG_SEMANTIC_GYROSCOPE,
            v + INPUT_SENSOR_SNAP_GYRO);
      gl3_pass_build_semantic_vec3(pass, buffer, SLANG_SEMANTIC_ACCELEROMETER,
            v + INPUT_SENSOR_SNAP_ACCEL);
      gl3_pass_build_semantic_vec3(pass, buffer,
            SLANG_SEMANTIC_ACCELEROMETER_REST, v + INPUT_SENSOR_SNAP_REST);
   }

   /* Standard inputs */
   gl3_pass_build_semantic_frame_rect(pass, buffer, &original->texture);
   gl3_pass_build_semantic_vec4_values(pass, buffer,
         SLANG_SEMANTIC_VIEWER_COLOUR0, pass->common->viewer_colour_rows);
   gl3_pass_build_semantic_vec4_values(pass, buffer,
         SLANG_SEMANTIC_VIEWER_COLOUR1, pass->common->viewer_colour_rows + 4);
   gl3_pass_build_semantic_vec4_values(pass, buffer,
         SLANG_SEMANTIC_VIEWER_COLOUR2, pass->common->viewer_colour_rows + 8);
   gl3_pass_build_semantic_texture(pass, buffer, SLANG_TEXTURE_SEMANTIC_ORIGINAL, original);
   gl3_pass_build_semantic_texture(pass, buffer, SLANG_TEXTURE_SEMANTIC_SOURCE, source);

   /* ORIGINAL_HISTORY[0] is an alias of ORIGINAL. */
   gl3_pass_build_semantic_texture_array(pass, buffer,
         SLANG_TEXTURE_SEMANTIC_ORIGINAL_HISTORY, 0, original);

   /* Parameters. */
   for (i = 0; i < pass->num_filtered_parameters; i++)
   {
      const struct gl3_pass_parameter *m = &pass->parameters[pass->filtered_parameters[i]];
      gl3_pass_build_semantic_parameter(pass, buffer, m->semantic_index,
            video_shader_param_get(
               &pass->common->shader_preset->parameters[m->index]));
   }

   /* Previous inputs. */
   for (i = 0; i < pass->common->num_original_history; i++)
      gl3_pass_build_semantic_texture_array(pass, buffer,
            SLANG_TEXTURE_SEMANTIC_ORIGINAL_HISTORY, i + 1,
            &pass->common->original_history[i]);

   /* Previous passes. */
   for (i = 0; i < pass->common->num_pass_outputs; i++)
      gl3_pass_build_semantic_texture_array(pass, buffer,
            SLANG_TEXTURE_SEMANTIC_PASS_OUTPUT, i,
            &pass->common->pass_outputs[i]);

   /* Feedback FBOs. */
   for (i = 0; i < pass->common->num_framebuffer_feedback; i++)
      gl3_pass_build_semantic_texture_array(pass, buffer,
            SLANG_TEXTURE_SEMANTIC_PASS_FEEDBACK, i,
            &pass->common->framebuffer_feedback[i]);

   /* LUTs. */
   for (i = 0; i < pass->common->num_luts; i++)
      gl3_pass_build_semantic_texture_array(pass, buffer,
            SLANG_TEXTURE_SEMANTIC_USER, i,
            &pass->common->luts[i].texture);
}

static void gl3_pass_draw_quad(struct gl3_pass *pass)
{
   glEnableVertexAttribArray(0);
   glEnableVertexAttribArray(1);
   glBindBuffer(GL_ARRAY_BUFFER, pass->common->quad_vbo);
   glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float),
                         (void*)(uintptr_t)0);
   glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float),
                         (void*)(uintptr_t)(2 * sizeof(float)));
   glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
   gl3_ubo_ring_drawn(&pass->ubo_ring);
   gl3_ubo_ring_drawn(&pass->push_ring);
   glBindBuffer(GL_ARRAY_BUFFER, 0);
   glDisableVertexAttribArray(0);
   glDisableVertexAttribArray(1);
}

static void gl3_pass_build_commands(struct gl3_pass *pass,
      const gl3_texture_t *original,
      const gl3_texture_t *source,
      const gl3_viewport *vp,
      const float *mvp)
{
   unsigned size_dims;
   struct gl3_framebuffer *fb = pass->fb_target
      ? pass->fb_target : pass->framebuffer;

   pass->curr_vp    = *vp;
   size_dims        = gl3_pass_get_output_size(pass,
         original->texture.dims, source->texture.dims);

   /* gl3_framebuffer_new() makes no GL object; nothing is attached
    * until a set_size. Build an unbuilt one even at the 1x1 seed size. */
   if (     fb
         && (  !fb->complete
            || size_dims != fb->size_dims))
      gl3_framebuffer_set_size(fb, size_dims, 0);

   pass->current_framebuffer_size_dims = size_dims;

   /* With no target of its own the draw below would land on the
    * backbuffer, which every pass leaves bound when it finishes. */
   if (!pass->final_pass && !(fb && fb->complete))
      return;

   glUseProgram(pass->pipeline);

   {
      /* Written into the slots the draw reads, where they are free */
      bool ubo_block       =
            (  pass->locations.buffer_index_ubo_vertex   != GL_INVALID_INDEX
            || pass->locations.buffer_index_ubo_fragment != GL_INVALID_INDEX)
         && pass->locations.flat_ubo_vertex   < 0
         && pass->locations.flat_ubo_fragment < 0;
      bool push_block      =
            (  pass->locations.buffer_index_push_vertex   != GL_INVALID_INDEX
            || pass->locations.buffer_index_push_fragment != GL_INVALID_INDEX)
         && pass->locations.flat_push_vertex   < 0
         && pass->locations.flat_push_fragment < 0;
      uint8_t *ubo         = ubo_block
         ? gl3_ubo_ring_lend(&pass->ubo_ring) : NULL;
      uint8_t *push        = push_block
         ? gl3_ubo_ring_lend(&pass->push_ring) : NULL;
      uint8_t *staged_push = pass->push_constant_buffer;
      if (push)
         pass->push_constant_buffer = push;
      gl3_pass_build_semantics(pass, ubo ? ubo : pass->uniforms, mvp,
            original, source);
      pass->push_constant_buffer = staged_push;
   }

   if (pass->locations.flat_ubo_vertex >= 0)
      glUniform4fv(pass->locations.flat_ubo_vertex,
                   (GLsizei)((pass->reflection.ubo_size + 15) / 16),
                   (const float*)pass->uniforms);

   if (pass->locations.flat_ubo_fragment >= 0)
      glUniform4fv(pass->locations.flat_ubo_fragment,
                   (GLsizei)((pass->reflection.ubo_size + 15) / 16),
                   (const float*)pass->uniforms);

   if (pass->locations.flat_push_vertex >= 0)
      glUniform4fv(pass->locations.flat_push_vertex,
                   (GLsizei)((pass->reflection.push_constant_size + 15) / 16),
                   (const float*)pass->push_constant_buffer);

   if (pass->locations.flat_push_fragment >= 0)
      glUniform4fv(pass->locations.flat_push_fragment,
                   (GLsizei)((pass->reflection.push_constant_size + 15) / 16),
                   (const float*)pass->push_constant_buffer);

   if (!(      pass->locations.buffer_index_ubo_vertex   == GL_INVALID_INDEX
            && pass->locations.buffer_index_ubo_fragment == GL_INVALID_INDEX))
      gl3_ubo_ring_bind(&pass->ubo_ring, pass->uniforms,
            pass->reflection.ubo_size,
            pass->locations.buffer_index_ubo_vertex,
            pass->locations.buffer_index_ubo_fragment);

   /* The GL_ARB_gl_spirv path carries the push constant block in a
    * uniform buffer of its own. */
   if (!(      pass->locations.buffer_index_push_vertex   == GL_INVALID_INDEX
            && pass->locations.buffer_index_push_fragment == GL_INVALID_INDEX))
      gl3_ubo_ring_bind(&pass->push_ring, pass->push_constant_buffer,
            pass->reflection.push_constant_size,
            pass->locations.buffer_index_push_vertex,
            pass->locations.buffer_index_push_fragment);

   /* The final pass is always executed inside
    * another render pass since the frontend will
    * want to overlay various things on top for
    * the passes that end up on-screen. */
   if (!pass->final_pass && fb->complete)
   {
      glBindFramebuffer(GL_FRAMEBUFFER, fb->framebuffer);
      glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
      glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
      glClear(GL_COLOR_BUFFER_BIT);
   }

#ifdef GL3_ROLLING_SCANLINE_SIMULATION
   if (pass->simulate_scanline)
   {
      glEnable(GL_SCISSOR_TEST);
   }
#endif /* GL3_ROLLING_SCANLINE_SIMULATION */

   if (pass->final_pass)
   {
      glViewport(VIDEO_POS_X(pass->curr_vp.pos), VIDEO_POS_Y(pass->curr_vp.pos),
                 VIDEO_SCALE_W(pass->curr_vp.dims), VIDEO_SCALE_H(pass->curr_vp.dims));
#ifdef GL3_ROLLING_SCANLINE_SIMULATION
      if (pass->simulate_scanline)
      {
         glScissor(  VIDEO_POS_X(pass->curr_vp.pos),
                     (int32_t)(((float)(VIDEO_SCALE_H(pass->curr_vp.dims)) / (float)(pass->total_subframes))
                              * (float)(pass->current_subframe - 1)),
                     VIDEO_SCALE_W(pass->curr_vp.dims),
                     (uint32_t)((float)(VIDEO_SCALE_H(pass->curr_vp.dims)) / (float)(pass->total_subframes))
         );
      }
      else
      {
         glScissor(  VIDEO_POS_X(pass->curr_vp.pos),     VIDEO_POS_Y(pass->curr_vp.pos),
                     VIDEO_SCALE_W(pass->curr_vp.dims), VIDEO_SCALE_H(pass->curr_vp.dims));
      }
#endif /* GL3_ROLLING_SCANLINE_SIMULATION */
      if (pass->scissor_set)
      {
         int x0 = VIDEO_POS_X(pass->scissor.pos);
         int y0 = VIDEO_POS_Y(pass->scissor.pos);
         int x1 = x0 + (int)VIDEO_SCALE_W(pass->scissor.dims);
         int y1 = y0 + (int)VIDEO_SCALE_H(pass->scissor.dims);
#ifdef GL3_ROLLING_SCANLINE_SIMULATION
         if (pass->simulate_scanline)
         {
            float rows = (float)(VIDEO_SCALE_H(pass->curr_vp.dims))
               / (float)(pass->total_subframes);
            int top    = (int)(rows * (float)(pass->current_subframe - 1));
            y0         = MAX(y0, top);
            y1         = MIN(y1, top + (int)rows);
         }
#endif /* GL3_ROLLING_SCANLINE_SIMULATION */
         glEnable(GL_SCISSOR_TEST);
         glScissor(x0, y0, MAX(x1 - x0, 0), MAX(y1 - y0, 0));
      }
   }
   else
   {
      glViewport(0, 0, VIDEO_SCALE_W(size_dims), VIDEO_SCALE_H(size_dims));

#ifdef GL3_ROLLING_SCANLINE_SIMULATION
      if (pass->simulate_scanline)
      {
         glScissor(  0,
                     (int32_t)(((float)(VIDEO_SCALE_H(size_dims))
                              / (float)(pass->total_subframes))
                              * (float)(pass->current_subframe - 1)),
                     VIDEO_SCALE_W(size_dims),
                     (uint32_t)((float)(VIDEO_SCALE_H(size_dims))
                              / (float)(pass->total_subframes))
         );
      }
      else
      {
         glScissor(0, 0, VIDEO_SCALE_W(size_dims), VIDEO_SCALE_H(size_dims));
      }
#endif /* GL3_ROLLING_SCANLINE_SIMULATION */
   }

#if !defined(HAVE_OPENGLES)
   if (fb && fb->format == GL_SRGB8_ALPHA8)
      glEnable(GL_FRAMEBUFFER_SRGB);
   else
      glDisable(GL_FRAMEBUFFER_SRGB);
#endif

   /* Draw quad */
   glDisable(GL_CULL_FACE);
   if (     pass->final_pass
         && pass->common->shader_preset
         && pass->common->shader_preset->backdrop_blend)
   {
      glEnable(GL_BLEND);
      glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
            GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
   }
   else
      glDisable(GL_BLEND);
   glDisable(GL_DEPTH_TEST);
   gl3_pass_draw_quad(pass);
#ifdef GL3_ROLLING_SCANLINE_SIMULATION
   if (pass->simulate_scanline)
   {
      glDisable(GL_SCISSOR_TEST);
   }
#endif /* GL3_ROLLING_SCANLINE_SIMULATION */
   if (pass->scissor_set)
      glDisable(GL_SCISSOR_TEST);
   glDisable(GL_BLEND);

#if !defined(HAVE_OPENGLES)
   glDisable(GL_FRAMEBUFFER_SRGB);
#endif

   glBindFramebuffer(GL_FRAMEBUFFER, 0);

   if (!pass->final_pass)
      if (fb->levels > 1)
      {
         glBindFramebuffer(GL_FRAMEBUFFER, 0);
         glBindTexture(GL_TEXTURE_2D, fb->image);
         glGenerateMipmap(GL_TEXTURE_2D);
         glBindTexture(GL_TEXTURE_2D, 0);
      }
}

/* Only managed viewer sources participate. The producer keeps a GL name
 * until unload; history then owns its deletion until the last reader leaves. */
struct gl3_history_lease
{
   gl3_filter_chain_texture texture;
   bool retired;
};

struct gl3_filter_chain
{
   struct glslang_last_pass last_pass;
   struct gl3_pass **passes;
   size_t num_passes;
   gl3_filter_chain_pass_info *pass_info;
   size_t num_pass_info;
   struct gl3_framebuffer *copy_framebuffer;
   gl3_common_resources common;
   gl3_filter_chain_texture input_texture;
   gl3_filter_chain_texture history_input;
   gfx_media_history_t *media_history;
   gfx_media_history_ring_t history_ring;
   bool history_input_valid;
   bool borrow_input;
   struct gl3_history_lease *history_leases;
   /* The count the last frame's final pass was drawn with. */
   uint64_t drawn_frame_count;
   /* num_original_history framebuffers; one more than the shaders read
    * for a replaying chain, so the frame's input goes where the last
    * frame did not. */
   struct gl3_framebuffer **original_history;
   size_t num_original_history;
   bool require_clear;
   /* A frame's final pass was drawn since the passes were built. */
   bool drawn;
   /* See gl3_filter_chain_create_from_preset. */
   bool replay;
   bool alias_initialized;
   /* Every pass reads a frame where it lies: none is copied out. */
   bool frame_in_place;
};

static void gl3_chain_update_history_info(struct gl3_filter_chain *chain);
static void gl3_chain_update_feedback_info(struct gl3_filter_chain *chain);
static void gl3_chain_build_offscreen_passes(struct gl3_filter_chain *chain, const gl3_viewport vp);
static void gl3_chain_end_frame(struct gl3_filter_chain *chain);
static void gl3_chain_build_viewport_pass(struct gl3_filter_chain *chain, const gl3_viewport vp, const float *mvp,
      bool again);
static bool gl3_chain_init_history(struct gl3_filter_chain *chain);
static bool gl3_chain_init_feedback(struct gl3_filter_chain *chain);
static bool gl3_chain_init_alias(struct gl3_filter_chain *chain);
static void gl3_chain_set_pass_info(struct gl3_filter_chain *chain, unsigned pass, const gl3_filter_chain_pass_info info);
static bool gl3_chain_set_num_passes(struct gl3_filter_chain *chain, unsigned num_passes_);
static void gl3_chain_set_shader(struct gl3_filter_chain *chain, unsigned pass, GLenum stage, const uint32_t *spirv, size_t spirv_words);
static void gl3_chain_set_blob(struct gl3_filter_chain *chain, unsigned pass, GLenum stage, struct slang_blob *blob);
static void gl3_chain_add_parameter(struct gl3_filter_chain *chain, unsigned pass,
      unsigned index, const char *id);
static bool gl3_chain_init(struct gl3_filter_chain *chain);
static bool gl3_chain_init_single_pass(struct gl3_filter_chain *chain, unsigned pass_idx);
static bool gl3_chain_check_last_pass(struct gl3_filter_chain *chain,
      const glslang_output *output, unsigned pass)
{
   if (!slang_last_pass_feedback(&chain->last_pass, output))
      return false;
   if (pass == chain->last_pass.index && chain->last_pass.inspect_feedback
         && !chain->last_pass.needs_target
         && chain->num_passes == pass + 2)
   {
      unsigned copy = pass + 1;
      gl3_pass_free(chain->passes[copy]);
      chain->passes[copy] = NULL;
      chain->num_passes--;
      chain->passes[pass]->final_pass = true;
   }
   return true;
}

static bool gl3_chain_compile_full_pass(struct gl3_filter_chain *chain, unsigned pass_idx,
      glslang_filter_chain_filter default_filter, void *include_cache);
static bool gl3_chain_init_alias_early(struct gl3_filter_chain *chain);
static bool gl3_chain_finalize(struct gl3_filter_chain *chain);
static bool gl3_chain_load_luts(struct gl3_filter_chain *chain);
static void gl3_chain_clear_history_and_feedback(struct gl3_filter_chain *chain);
static void gl3_chain_set_input_texture(struct gl3_filter_chain *chain, const gl3_filter_chain_texture texture);
static bool gl3_chain_add_static_texture(struct gl3_filter_chain *chain, const struct gl3_static_texture *texture);
static void gl3_chain_set_frame_count(struct gl3_filter_chain *chain, uint64_t count);
static void gl3_chain_set_frame_count_period(struct gl3_filter_chain *chain, unsigned pass, unsigned period);
static void gl3_chain_set_frame_direction(struct gl3_filter_chain *chain, int32_t direction);
static void gl3_chain_set_frame_time_delta(struct gl3_filter_chain *chain, uint32_t time_delta);
static void gl3_chain_set_original_fps(struct gl3_filter_chain *chain, float fps);
static void gl3_chain_set_rotation(struct gl3_filter_chain *chain, uint32_t rot);
static void gl3_chain_set_core_aspect(struct gl3_filter_chain *chain, float coreaspect);
static void gl3_chain_set_core_aspect_rot(struct gl3_filter_chain *chain, float coreaspectrot);
static void gl3_chain_set_shader_subframes(struct gl3_filter_chain *chain, uint32_t tot_subframes);
static void gl3_chain_set_current_shader_subframe(struct gl3_filter_chain *chain, uint32_t cur_subframe);
static void gl3_chain_set_simulate_scanline(struct gl3_filter_chain *chain, bool simulate_scanline);
static void gl3_chain_set_pass_name(struct gl3_filter_chain *chain, unsigned pass, const char *name);
static void gl3_chain_set_shader_preset(struct gl3_filter_chain *chain,
      struct video_shader *shader);
static struct video_shader *gl3_chain_get_shader_preset(
      struct gl3_filter_chain *chain);
static void gl3_chain_free(struct gl3_filter_chain *chain);

static struct gl3_filter_chain *gl3_chain_new(unsigned num_passes)
{
   struct gl3_filter_chain *chain = (struct gl3_filter_chain*)
      calloc(1, sizeof(*chain));

   if (!chain)
      return NULL;

   /* ran as the member constructor until gl3_common_resources flattened */
   gl3_common_resources_init(&chain->common);

   if (!gl3_chain_set_num_passes(chain, num_passes))
   {
      gl3_chain_free(chain);
      return NULL;
   }
   return chain;
}

static void gl3_chain_release_history_slot(struct gl3_filter_chain *chain,
      unsigned slot)
{
   unsigned i;
   struct gl3_history_lease *lease = &chain->history_leases[slot];
   GLuint image = lease->texture.image;
   bool retired = lease->retired;
   if (!image) return;
   memset(lease, 0, sizeof(*lease));
   if (!retired) return;
   for (i = 0; i < chain->num_original_history; i++)
      if (chain->history_leases[i].texture.image == image)
      {
         chain->history_leases[i].retired = true;
         return;
      }
   glDeleteTextures(1, &image);
}

static void gl3_chain_release_history_leases(struct gl3_filter_chain *chain,
      bool all)
{
   unsigned i;
   if (!chain->history_leases) return;
   for (i = 0; i < chain->num_original_history; i++)
      if (all || !chain->history_ring.refs[i])
         gl3_chain_release_history_slot(chain, i);
}

/* Preserve raw pixels without disturbing the producer's draw state or
 * running a shader/colour conversion. The framebuffer already belongs to
 * this history slot and is reused on the next mutation. */
static bool gl3_framebuffer_preserve(struct gl3_framebuffer *fb,
      const gl3_filter_chain_texture *texture)
{
   GLint old_read, old_draw, old_texture;
   GLuint old_image = fb->image;
   bool ok = false;
   glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &old_read);
   glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &old_draw);
   glGetIntegerv(GL_TEXTURE_BINDING_2D, &old_texture);
   if (!fb->complete || fb->size_dims != texture->dims || fb->format != texture->format)
      gl3_framebuffer_set_size(fb, texture->dims, texture->format);
   if (old_image && old_image != fb->image && (GLuint)old_texture == old_image)
      old_texture = 0;
   if (fb->complete)
   {
      glBindFramebuffer(GL_FRAMEBUFFER, fb->framebuffer);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
            GL_TEXTURE_2D, texture->image, 0);
      if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE)
      {
         glBindTexture(GL_TEXTURE_2D, fb->image);
         glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0,
               VIDEO_SCALE_W(texture->dims), VIDEO_SCALE_H(texture->dims));
         ok = true;
      }
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
            GL_TEXTURE_2D, fb->image, 0);
   }
   glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)old_read);
   glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)old_draw);
   glBindTexture(GL_TEXTURE_2D, (GLuint)old_texture);
   return ok;
}

/* Called before the producer mutates its image. Snapshot only the old
 * versions that still have logical history readers, into reusable storage. */
bool gl3_filter_chain_preserve_history(gl3_filter_chain_t *chain, unsigned image)
{
   unsigned i;
   if (!chain || !chain->history_leases || !image) return true;
   for (i = 0; i < chain->num_original_history; i++)
   {
      struct gl3_history_lease *lease = &chain->history_leases[i];
      struct gl3_framebuffer *fb = chain->original_history[i];
      if (lease->texture.image != image) continue;
      if (!gl3_framebuffer_preserve(fb, &lease->texture)) return false;
      gl3_chain_release_history_slot(chain, i);
   }
   return true;
}

void gl3_filter_chain_source_sampler(gl3_filter_chain_t *chain, GLint filter[4])
{
   struct gl3_pass *pass=chain->passes[0];
   glslang_filter_chain_filter source=gl3_pass_get_source_filter(pass);
   filter[0]=convert_filter_to_min_gl(source,gl3_pass_get_mip_filter(pass));
   filter[1]=convert_filter_to_mag_gl(source);
   filter[2]=filter[3]=address_to_gl(gl3_pass_get_address_mode(pass));
}

bool gl3_filter_chain_history_references(gl3_filter_chain_t *chain, unsigned image)
{
   unsigned i;
   if (!chain || !chain->history_leases) return false;
   for (i=0;i<chain->num_original_history;i++)
      if (chain->history_leases[i].texture.image==image) return true;
   return false;
}

bool gl3_filter_chain_retire_history(gl3_filter_chain_t *chain, unsigned image)
{
   unsigned i;
   bool found = false;
   if (!chain || !chain->history_leases || !image) return false;
   for (i = 0; i < chain->num_original_history; i++)
      if (chain->history_leases[i].texture.image == image)
      {
         chain->history_leases[i].retired = true;
         found = true;
      }
   return found;
}

void gl3_filter_chain_set_history_borrow(gl3_filter_chain_t *chain, bool enabled)
{
   if (chain) chain->borrow_input = enabled;
}

static void gl3_chain_free(struct gl3_filter_chain *chain)
{
   size_t h;

   if (!chain)
      return;

   gl3_chain_release_history_leases(chain, true);
   free(chain->history_leases);
   for (h = 0; h < chain->num_original_history; h++)
      gl3_framebuffer_delete(chain->original_history[h]);
   free(chain->original_history);
   gl3_framebuffer_delete(chain->copy_framebuffer);
   for (h = 0; h < chain->num_passes; h++)
      gl3_pass_free(chain->passes[h]);
   free(chain->passes);
   free(chain->pass_info);
   /* ran as the member destructor until gl3_common_resources flattened */
   gl3_common_resources_free(&chain->common);
   free(chain);
}

static void gl3_chain_set_shader_preset(struct gl3_filter_chain *chain,
      struct video_shader *shader)
{
   if (chain->common.shader_preset != shader && !chain->common.preset_lent)
      free(chain->common.shader_preset);
   chain->common.shader_preset = shader;
}

static struct video_shader *gl3_chain_get_shader_preset(
      struct gl3_filter_chain *chain)
{
   return chain->common.shader_preset;
}



static void gl3_chain_update_history_info(struct gl3_filter_chain *chain)
{
   unsigned i;

   for (i = 0; i < chain->common.num_original_history; i++)
   {
      unsigned slot = gfx_media_history_ring_get(&chain->history_ring, i);
      gl3_texture_t *source = (gl3_texture_t*)
         &chain->common.original_history[i];

      if (!source)
         continue;

      memset(&source->texture, 0, sizeof(source->texture));
      if (chain->history_leases && chain->history_leases[slot].texture.image)
         source->texture = chain->history_leases[slot].texture;
      else
      {
         source->texture.image = chain->original_history[slot]->image;
         source->texture.dims  = chain->original_history[slot]->size_dims;
      }
      source->filter         = gl3_pass_get_source_filter(chain->passes[0]);
      source->mip_filter     = gl3_pass_get_mip_filter(chain->passes[0]);
      source->address        = gl3_pass_get_address_mode(chain->passes[0]);
   }
}

static void gl3_chain_update_feedback_info(struct gl3_filter_chain *chain)
{
   unsigned i;

   for (i = 0; i < chain->num_passes - 1; i++)
   {
      struct gl3_framebuffer *fb = gl3_pass_get_feedback_framebuffer(chain->passes[i]);
      gl3_texture_t *source;
      if (!fb)
         continue;

      source = (gl3_texture_t*)&chain->common.framebuffer_feedback[i];

      if (!source)
         continue;

      source->texture.image  = fb->image;
      source->texture.dims   = fb->size_dims;
      source->filter         = gl3_pass_get_source_filter(chain->passes[i]);
      source->mip_filter     = gl3_pass_get_mip_filter(chain->passes[i]);
      source->address        = gl3_pass_get_address_mode(chain->passes[i]);
   }
}

/* The most offscreen passes gl3_chain_share_targets() plans for on
 * the stack; a longer chain draws every pass into its own target. */
#define GL3_SHARE_MAX_PASSES (GFX_MAX_SHADERS + 1)

/* Which framebuffer each offscreen pass draws into this frame.
 *
 * A pass's output is read by the passes after it up to the last one
 * that samples it (as Source, or as PassOutputN); after that its
 * texture holds nothing anyone reads again this frame. A later pass
 * that renders at the same size, format and level cap can draw into
 * that texture instead of one of its own, the way a long chain
 * ping-pongs between a few targets, and its own texture is given back.
 *
 * What keeps a target of its own:
 * - a pass read through PassFeedback, whose output is read next frame;
 * - a pass whose PassOutputN is read by itself or an earlier pass,
 *   which reads what it drew in the last frame;
 * - every pass while scanline simulation draws a frame in bands.
 * The final pass reads its sources at the end of the frame, and a
 * replay reads them again in a later frame with nothing drawn in
 * between: both are inside the lifetimes worked out here.
 *
 * Worked out every frame from this frame's sizes: a few compares a
 * pass. Textures change hands only when the sizes change; a pass that
 * starts drawing into its own again builds it then, as any resize
 * does. */
static void gl3_chain_share_targets(struct gl3_filter_chain *chain,
      const gl3_viewport *vp)
{
   unsigned i, k;
   unsigned share_dims[GL3_SHARE_MAX_PASSES];
   unsigned share_last[GL3_SHARE_MAX_PASSES];
   unsigned share_busy[GL3_SHARE_MAX_PASSES];
   unsigned share_owner[GL3_SHARE_MAX_PASSES];
   bool     share_pinned[GL3_SHARE_MAX_PASSES];
   unsigned num_offscreen = (unsigned)chain->num_passes - 1;
   unsigned src_dims      = chain->input_texture.dims;
   bool can_share         = num_offscreen >= 3
      && num_offscreen <= GL3_SHARE_MAX_PASSES;

   for (i = 0; can_share && i < num_offscreen; i++)
   {
      if (!chain->passes[i]->framebuffer)
         can_share = false;
#ifdef GL3_ROLLING_SCANLINE_SIMULATION
      else if (chain->passes[i]->simulate_scanline)
         can_share = false;
#endif
   }

   if (!can_share)
   {
      for (i = 0; i < num_offscreen; i++)
         chain->passes[i]->fb_target = chain->passes[i]->framebuffer;
      return;
   }

   /* This frame's sizes, as gl3_pass_build_commands() will work them
    * out, and the last pass that reads each output. */
   for (i = 0; i < num_offscreen; i++)
   {
      struct gl3_pass *pass = chain->passes[i];
      pass->curr_vp         = *vp;
      share_dims[i]         = gl3_pass_get_output_size(pass,
            chain->input_texture.dims, src_dims);
      src_dims              = share_dims[i];
      share_last[i]         = i + 1;
      share_pinned[i]       = pass->framebuffer_feedback != NULL;
   }
   for (k = 0; k < chain->num_passes; k++)
   {
      const slang_texture_semantic_array *outputs =
         &chain->passes[k]->reflection.semantic_textures[
         SLANG_TEXTURE_SEMANTIC_PASS_OUTPUT];
      unsigned num_outputs = (unsigned)MIN(outputs->size,
            (size_t)num_offscreen);
      for (i = 0; i < num_outputs; i++)
      {
         if (!outputs->data[i].texture)
            continue;
         if (i >= k)
            share_pinned[i] = true;
         else if (k > share_last[i])
            share_last[i]   = k;
      }
   }

   for (i = 0; i < num_offscreen; i++)
   {
      struct gl3_pass *pass             = chain->passes[i];
      const struct gl3_framebuffer *own = pass->framebuffer;
      share_owner[i]                    = i;
      if (!share_pinned[i])
      {
         unsigned j;
         for (j = 0; j < i; j++)
         {
            const struct gl3_framebuffer *other =
               chain->passes[j]->framebuffer;
            if (     share_owner[j]  == j
                  && !share_pinned[j]
                  && share_busy[j]   <  i
                  && share_dims[j]   == share_dims[i]
                  && other->format     == own->format
                  && other->max_levels == own->max_levels)
            {
               share_owner[i] = j;
               break;
            }
         }
      }
      share_busy[share_owner[i]] = share_last[i];
      pass->fb_target = chain->passes[share_owner[i]]->framebuffer;
      if (share_owner[i] != i)
         gl3_framebuffer_release(pass->framebuffer);
   }
}

static void gl3_chain_build_offscreen_passes(struct gl3_filter_chain *chain, const gl3_viewport vp)
{
   unsigned i;

   /* First frame, make sure our history and feedback textures
    * are in a clean state. */
   gl3_texture_t original;
   gl3_texture_t source;

   if (chain->require_clear)
   {
      gl3_chain_clear_history_and_feedback(chain);
      chain->require_clear = false;
   }

   gl3_chain_update_history_info(chain);
   if (chain->common.num_framebuffer_feedback)
      gl3_chain_update_feedback_info(chain);

   original.texture    = chain->input_texture;
   original.filter     = gl3_pass_get_source_filter(chain->passes[0]);
   original.mip_filter = gl3_pass_get_mip_filter(chain->passes[0]);
   original.address    = gl3_pass_get_address_mode(chain->passes[0]);
   source              = original;

   gl3_chain_share_targets(chain, &vp);

   for (i = 0; i < chain->num_passes - 1; i++)
   {
      const struct gl3_framebuffer *fb;
      gl3_pass_build_commands(chain->passes[i], &original, &source, &vp, NULL);

      fb = gl3_pass_get_framebuffer(chain->passes[i]);

      source.texture.image             = fb->image;
      source.texture.dims              = fb->size_dims;
      source.filter                    = gl3_pass_get_source_filter(chain->passes[i + 1]);
      source.mip_filter                = gl3_pass_get_mip_filter(chain->passes[i + 1]);
      source.address                   = gl3_pass_get_address_mode(chain->passes[i + 1]);

      chain->common.pass_outputs[i]           = source;
   }
}

static void gl3_chain_end_frame(struct gl3_filter_chain *chain)
{
   if (chain->num_original_history && chain->history_leases
         && chain->borrow_input && chain->media_history
         && chain->media_history->managed && chain->input_texture.image
         && !chain->input_texture.origin
         && (!chain->input_texture.padded_dims
             || chain->input_texture.padded_dims == chain->input_texture.dims)
         && (!chain->copy_framebuffer
             || chain->input_texture.image != chain->copy_framebuffer->image))
   {
      bool repeated = chain->history_ring.valid
            && !gfx_media_history_needed(chain->media_history, 1);
      unsigned slot = gfx_media_history_ring_target(&chain->history_ring, repeated);
      if (!repeated)
      {
         gl3_chain_release_history_slot(chain, slot);
         chain->history_leases[slot].texture = chain->input_texture;
         gfx_media_history_written(chain->media_history);
      }
      gfx_media_history_ring_advance(&chain->history_ring, slot);
      gl3_chain_release_history_leases(chain, false);
      chain->media_history = NULL;
      return;
   }
   /* If we need to keep old frames, copy it after fragment is complete.
    * TODO: We can improve pipelining by figuring out which
    * pass is the last that reads from
    * the history and dispatch the copy earlier. */
   if (chain->num_original_history
         && (!chain->copy_framebuffer || chain->copy_framebuffer->complete
             || chain->input_texture.image != chain->copy_framebuffer->image))
   {
      bool repeated = chain->history_ring.valid
            && !gfx_media_history_needed(chain->media_history, 1);
      unsigned slot = gfx_media_history_ring_target(&chain->history_ring, repeated);
      struct gl3_framebuffer *tmp = chain->original_history[slot];

      if (     !tmp->complete
            || chain->input_texture.dims != tmp->size_dims
            || (   chain->input_texture.format != 0
                && chain->input_texture.format != tmp->format))
      {
         gl3_framebuffer_set_size(tmp, chain->input_texture.dims,
               chain->input_texture.format);
         repeated = false;
         if (chain->media_history) chain->media_history->copies = 0;
      }

      if (!repeated)
      {
         if (chain->history_leases)
            gl3_chain_release_history_slot(chain, slot);
         if (     tmp->complete && chain->copy_framebuffer
               && chain->copy_framebuffer->complete
               && chain->input_texture.image == chain->copy_framebuffer->image)
         {
            /* The owned crop is already the snapshot. The retired target
             * becomes scratch only after its last logical reader. */
            chain->original_history[slot] = chain->copy_framebuffer;
            chain->copy_framebuffer = tmp;
            tmp = chain->original_history[slot];
         }
         /* A frame read where it lies is copied from there */
         else if (tmp->complete && chain->input_texture.padded_dims)
         {
            const gl3_filter_chain_texture *in = &chain->input_texture;
            float pw = (float)VIDEO_SCALE_W(in->padded_dims);
            float ph = (float)VIDEO_SCALE_H(in->padded_dims);
            gl3_framebuffer_copy_partial(
                  tmp->framebuffer,
                  chain->common.quad_program,
                  chain->common.partial_vbo, chain->common.partial_rect,
                  VIDEO_SCALE_W(tmp->size_dims), VIDEO_SCALE_H(tmp->size_dims),
                  in->image,
                  (float)VIDEO_SCALE_W(in->origin) / pw,
                  (float)VIDEO_SCALE_H(in->origin) / ph,
                  (float)VIDEO_SCALE_W(in->dims)   / pw,
                  (float)VIDEO_SCALE_H(in->dims)   / ph);
         }
         else if (tmp->complete)
            gl3_framebuffer_copy(
                  tmp->framebuffer,
                  chain->common.quad_program,
                  chain->common.quad_vbo,
                  VIDEO_SCALE_W(tmp->size_dims), VIDEO_SCALE_H(tmp->size_dims),
                  chain->input_texture.image);

         if (tmp->complete) gfx_media_history_written(chain->media_history);
         else if (chain->media_history) chain->media_history->copies = 0;
      }

      if (tmp->complete)
         gfx_media_history_ring_advance(&chain->history_ring, slot);
   }
   else if (!chain->num_original_history && chain->copy_framebuffer
         && chain->copy_framebuffer->complete
         && chain->input_texture.image == chain->copy_framebuffer->image
         && gfx_media_history_needed(chain->media_history, 1))
      gfx_media_history_written(chain->media_history);
   gl3_chain_release_history_leases(chain, false);
   chain->media_history = NULL;
}

static void gl3_chain_build_viewport_pass(struct gl3_filter_chain *chain, const gl3_viewport vp, const float *mvp,
      bool again)
{
   unsigned i;
   /* First frame, make sure our history and
    * feedback textures are in a clean state. */
   gl3_texture_t source;
   gl3_texture_t original;

   if (chain->require_clear)
   {
      gl3_chain_clear_history_and_feedback(chain);
      chain->require_clear = false;
   }

   original.texture    = chain->input_texture;
   original.filter     = gl3_pass_get_source_filter(chain->passes[0]);
   original.mip_filter = gl3_pass_get_mip_filter(chain->passes[0]);
   original.address    = gl3_pass_get_address_mode(chain->passes[0]);

   if (chain->num_passes == 1)
   {
      source.texture    = chain->input_texture;
      source.filter     = gl3_pass_get_source_filter(chain->passes[chain->num_passes - 1]);
      source.mip_filter = gl3_pass_get_mip_filter(chain->passes[chain->num_passes - 1]);
      source.address    =
         gl3_pass_get_address_mode(chain->passes[chain->num_passes - 1]);
   }
   else if (again)
      /* The first draw's feedback swap moved this pass's framebuffer:
       * read what the first draw read. */
      source = chain->common.pass_outputs[chain->num_passes - 2];
   else
   {
      const struct gl3_framebuffer *fb =
         gl3_pass_get_framebuffer(chain->passes[chain->num_passes - 2]);
      source.texture.image           = fb->image;
      source.texture.dims            = fb->size_dims;
      source.filter                  = gl3_pass_get_source_filter(chain->passes[chain->num_passes - 1]);
      source.mip_filter              = gl3_pass_get_mip_filter(chain->passes[chain->num_passes - 1]);
      source.address                 = gl3_pass_get_address_mode(chain->passes[chain->num_passes - 1]);
   }

   gl3_pass_build_commands(chain->passes[chain->num_passes - 1],
         &original, &source, &vp, mvp);

   /* For feedback FBOs, swap current and previous. */
   if (!again)
   {
      for (i = 0; i < chain->num_passes; i++)
      {
         struct gl3_framebuffer *fb = gl3_pass_get_feedback_framebuffer(chain->passes[i]);
         if (fb)
            gl3_pass_end_frame(chain->passes[i]);
      }
      chain->drawn_frame_count =
         chain->passes[chain->num_passes - 1]->frame_count;
      chain->drawn             = true;
   }
}

/* The last frame's final pass in a later frame, at vp: what it read
 * then - the passes' outputs and feedback, the history it saw - and its
 * count. Nothing else runs; feedback does not swap, history stays. */
static void gl3_chain_replay_viewport_pass(struct gl3_filter_chain *chain,
      const gl3_viewport vp, const float *mvp)
{
   uint64_t count;
   struct gl3_pass *pass = chain->passes[chain->num_passes - 1];

   count             = pass->frame_count;
   pass->frame_count = chain->drawn_frame_count;
   gl3_chain_build_viewport_pass(chain, vp, mvp, true);
   pass->frame_count = count;
}

static bool gl3_chain_init_history(struct gl3_filter_chain *chain)
{
   unsigned i;
   size_t required_images = 0;

   {
      size_t h;
      gl3_chain_release_history_leases(chain, true);
      free(chain->history_leases);
      chain->history_leases = NULL;
      for (h = 0; h < chain->num_original_history; h++)
         gl3_framebuffer_delete(chain->original_history[h]);
      free(chain->original_history);
      chain->original_history     = NULL;
      chain->num_original_history = 0;
      gfx_media_history_ring_init(&chain->history_ring, NULL, 0);
   }
   gl3_texture_array_resize(&chain->common.original_history,
         &chain->common.num_original_history, 0);

   for (i = 0; i < chain->num_passes; i++)
   {
      size_t _y = gl3_pass_get_reflection(chain->passes[i])->semantic_textures[
                SLANG_TEXTURE_SEMANTIC_ORIGINAL_HISTORY].size;
      required_images = MAX(required_images, _y);
   }

   if (required_images < 2)
   {
      RARCH_LOG("[GLCore] Not using frame history.\n");
      return true;
   }

   /* We don't need to store array element #0,
    * since it's aliased with the actual original. */
   required_images--;
   if (!gl3_texture_array_resize(&chain->common.original_history,
            &chain->common.num_original_history, required_images))
      return false;
   /* And one more to replay: the last frame's history stays. */
   if (chain->replay)
      required_images++;
   chain->original_history = (struct gl3_framebuffer**)
      calloc(required_images, sizeof(*chain->original_history) + 2 * sizeof(unsigned));
   if (!chain->original_history)
      return false;
   chain->num_original_history = required_images;
   if (chain->replay)
   {
      chain->history_leases = (struct gl3_history_lease*)calloc(required_images,
            sizeof(*chain->history_leases));
      if (!chain->history_leases) return false;
   }
   gfx_media_history_ring_init(&chain->history_ring,
         (unsigned*)(chain->original_history + required_images),
         (unsigned)required_images);

   for (i = 0; i < required_images; i++)
   {
      chain->original_history[i] = gl3_framebuffer_new(0, 1);
      if (!chain->original_history[i])
         return false;
   }

   RARCH_LOG("[GLCore] Using history of %u frames.\n",
         (unsigned)chain->common.num_original_history);

   /* On first frame, we need to clear the textures to
    * a known state, but we need
    * a command buffer for that, so just defer to first frame.
    */
   chain->require_clear = true;
   return true;
}

static bool gl3_chain_init_feedback(struct gl3_filter_chain *chain)
{
   unsigned i;
   bool use_feedbacks = false;

   gl3_texture_array_resize(&chain->common.framebuffer_feedback,
         &chain->common.num_framebuffer_feedback, 0);

   /* Final pass cannot have feedback. */
   for (i = 0; i < chain->num_passes - 1; i++)
   {
      bool use_feedback = false;
      size_t q;
      for (q = 0; q < chain->num_passes; q++)
      {
         const slang_reflection *r          =
            gl3_pass_get_reflection(chain->passes[q]);
         const slang_texture_semantic_array *feedbacks =
            &r->semantic_textures[SLANG_TEXTURE_SEMANTIC_PASS_FEEDBACK];

         if (i < feedbacks->size && feedbacks->data[i].texture)
         {
            use_feedback  = true;
            use_feedbacks = true;
            break;
         }
      }

      if (use_feedback && !gl3_pass_init_feedback(chain->passes[i]))
         return false;

      if (use_feedback)
         RARCH_LOG("[GLCore] Using framebuffer feedback for pass #%u.\n", i);
   }

   if (!use_feedbacks)
   {
      RARCH_LOG("[GLCore] Not using framebuffer feedback.\n");
      return true;
   }

   if (!gl3_texture_array_resize(&chain->common.framebuffer_feedback,
            &chain->common.num_framebuffer_feedback, chain->num_passes - 1))
      return false;
   chain->require_clear = true;
   return true;
}

static bool gl3_chain_init_alias(struct gl3_filter_chain *chain)
{
   int i;

   slang_texture_semantic_name_map_free(&chain->common.texture_semantic_map);
   slang_texture_semantic_name_map_free(&chain->common.texture_semantic_uniform_map);

   for (i = 0; i < (int)chain->num_passes; i++)
   {
      unsigned j;
      const char *name = gl3_pass_get_name(chain->passes[i]);
      if (string_is_empty(name))
         continue;

      j = (unsigned)i;

      if (!slang_texture_semantic_name_map_set_unique(
               &chain->common.texture_semantic_map, name, NULL,
               SLANG_TEXTURE_SEMANTIC_PASS_OUTPUT, j))
         return false;

      if (!slang_texture_semantic_name_map_set_unique(
               &chain->common.texture_semantic_uniform_map, name, "Size",
               SLANG_TEXTURE_SEMANTIC_PASS_OUTPUT, j))
         return false;

      if (!slang_texture_semantic_name_map_set_unique(
               &chain->common.texture_semantic_map, name, "Feedback",
               SLANG_TEXTURE_SEMANTIC_PASS_FEEDBACK, j))
         return false;

      if (!slang_texture_semantic_name_map_set_unique(
               &chain->common.texture_semantic_uniform_map, name,
               "FeedbackSize",
               SLANG_TEXTURE_SEMANTIC_PASS_FEEDBACK, j))
         return false;
   }

   for (i = 0; i < (int)chain->common.num_luts; i++)
   {
      unsigned j = (unsigned)i;
      if (!slang_texture_semantic_name_map_set_unique(
               &chain->common.texture_semantic_map,
               chain->common.luts[i].id, NULL,
               SLANG_TEXTURE_SEMANTIC_USER, j))
         return false;

      if (!slang_texture_semantic_name_map_set_unique(
               &chain->common.texture_semantic_uniform_map,
               chain->common.luts[i].id, "Size",
               SLANG_TEXTURE_SEMANTIC_USER, j))
         return false;
   }

   return true;
}

static void gl3_chain_set_pass_info(struct gl3_filter_chain *chain, unsigned pass, const gl3_filter_chain_pass_info info)
{
   if (pass >= chain->num_pass_info)
   {
      /* Growth here keeps the entries already set, so this is a realloc
       * with the new tail zeroed -- not the clear-and-allocate the other
       * resizes in this file do. */
      gl3_filter_chain_pass_info *next = (gl3_filter_chain_pass_info*)
         realloc(chain->pass_info, (pass + 1) * sizeof(*chain->pass_info));
      if (!next)
         return;
      memset(next + chain->num_pass_info, 0,
            ((pass + 1) - chain->num_pass_info) * sizeof(*next));
      chain->pass_info     = next;
      chain->num_pass_info = pass + 1;
   }
   chain->pass_info[pass] = info;

   /* Every pass samples the frame as the first does. */
   if (pass == 0)
   {
      chain->common.frame_linear =
         info.source_filter == GLSLANG_FILTER_CHAIN_LINEAR;
      switch (info.address)
      {
         case GLSLANG_FILTER_CHAIN_ADDRESS_REPEAT:
            chain->common.frame_wrap = SLANG_RECT_WRAP_REPEAT;
            break;
         case GLSLANG_FILTER_CHAIN_ADDRESS_MIRRORED_REPEAT:
            chain->common.frame_wrap = SLANG_RECT_WRAP_MIRROR;
            break;
         case GLSLANG_FILTER_CHAIN_ADDRESS_CLAMP_TO_BORDER:
#ifdef HAVE_OPENGLES3
            /* address_to_gl() gives edge clamp there. */
            chain->common.frame_wrap = SLANG_RECT_WRAP_EDGE;
#else
            chain->common.frame_wrap = SLANG_RECT_WRAP_BORDER;
#endif
            break;
         case GLSLANG_FILTER_CHAIN_ADDRESS_CLAMP_TO_EDGE:
         default:
            chain->common.frame_wrap = SLANG_RECT_WRAP_EDGE;
            break;
      }
   }
}

/* Whether frames can be read where they lie, once every pass is built.
 * History is copied straight out of where the frame lies. */
static void gl3_chain_init_frame_in_place(struct gl3_filter_chain *chain)
{
   size_t i;
   chain->frame_in_place = chain->common.frame_rect;
   for (i = 0; i < chain->num_passes && chain->frame_in_place; i++)
      if (chain->passes[i]->frame_copy)
         chain->frame_in_place = false;
   if (chain->frame_in_place)
      RARCH_LOG("[GLCore] Preset reads frames where the core leaves "
            "them.\n");
}

static bool gl3_chain_set_num_passes(struct gl3_filter_chain *chain, unsigned num_passes_)
{
   unsigned i;

   /* The vectors released the old generation on resize; the arrays do
    * not, so drop any previous set first. */
   for (i = 0; i < chain->num_passes; i++)
      gl3_pass_free(chain->passes[i]);
   free(chain->passes);
   chain->passes         = NULL;
   chain->num_passes     = 0;
   free(chain->pass_info);
   chain->pass_info      = NULL;
   chain->num_pass_info  = 0;

   if (!num_passes_)
      return true;

   if (!(chain->pass_info = (gl3_filter_chain_pass_info*)
            calloc(num_passes_, sizeof(*chain->pass_info))))
      return false;
   chain->num_pass_info  = num_passes_;

   if (!(chain->passes = (struct gl3_pass**)
            calloc(num_passes_, sizeof(*chain->passes))))
      return false;

   for (i = 0; i < num_passes_; i++)
   {
      if (!(chain->passes[i] = gl3_pass_new(i + 1 == num_passes_)))
         return false;
      gl3_pass_set_common_resources(chain->passes[i], &chain->common);
      gl3_pass_set_pass_number(chain->passes[i], i);
      chain->num_passes++;
   }
   return true;
}

static void gl3_chain_set_shader(struct gl3_filter_chain *chain, unsigned pass, GLenum stage, const uint32_t *spirv, size_t spirv_words)
{
#if defined(SLANG_RSLC_ONLY)
   /* one of the driver's own stages: built from its GLSL, tables and
    * text, since nothing prints the SPIR-V */
   const char *source = spirv_shader_glsl(spirv);
   if (source)
   {
      struct slang_text_target text;
      struct slang_blob       *blob    = NULL;
      char                    *printed = NULL;
      gl3_text_target(&text);
      if (slang_compile_builtin(source, stage == GL_FRAGMENT_SHADER,
               &text, &blob, &printed))
      {
         gl3_pass_set_blob(chain->passes[pass], stage, blob);
         gl3_pass_set_shader_text(chain->passes[pass], stage, printed);
         return;
      }
   }
#endif
   gl3_pass_set_shader(chain->passes[pass], stage, spirv, spirv_words);
}

static void gl3_chain_set_blob(struct gl3_filter_chain *chain, unsigned pass, GLenum stage, struct slang_blob *blob)
{
   gl3_pass_set_blob(chain->passes[pass], stage, blob);
}

/* What @output holds of the text beside its blobs, which moves */
static void gl3_chain_set_shader_text(struct gl3_filter_chain *chain, unsigned pass,
      glslang_output *output)
{
   gl3_pass_set_shader_text(chain->passes[pass], GL_VERTEX_SHADER, output->vertex_text);
   gl3_pass_set_shader_text(chain->passes[pass], GL_FRAGMENT_SHADER, output->fragment_text);
   output->vertex_text   = NULL;
   output->fragment_text = NULL;
}

/* What this driver wants printed beside the SPIR-V: GLSL at the
 * context's version, named as gl3_cross_compile_program() names the
 * interface. */
static void gl3_text_target(struct slang_text_target *t)
{
   memset(t, 0, sizeof(*t));
   t->version        = gl3_get_cross_compiler_target_version();
#if defined(HAVE_OPENGLES3) || defined(HAVE_OPENGLES)
   t->es             = true;
#endif
   t->stays          = true;
   t->attr_prefix    = "RARCH_ATTRIBUTE_";
   t->varying_prefix = "RARCH_VARYING_";
   t->sampler_prefix = "RARCH_TEXTURE_";
   t->ubo_block[0]     = "RARCH_UBO_VERTEX";
   t->ubo_block[1]     = "RARCH_UBO_FRAGMENT";
   t->ubo_instance[0]  = "RARCH_UBO_VERTEX_INSTANCE";
   t->ubo_instance[1]  = "RARCH_UBO_FRAGMENT_INSTANCE";
   t->push_block[0]    = "RARCH_PUSH_VERTEX";
   t->push_block[1]    = "RARCH_PUSH_FRAGMENT";
   t->push_instance[0] = "RARCH_PUSH_VERTEX_INSTANCE";
   t->push_instance[1] = "RARCH_PUSH_FRAGMENT_INSTANCE";
}

static void gl3_chain_add_parameter(struct gl3_filter_chain *chain, unsigned pass,
      unsigned index, const char *id)
{
   gl3_pass_add_parameter(chain->passes[pass], index, id);
}

static bool gl3_chain_init(struct gl3_filter_chain *chain)
{
   unsigned i;

   if (!gl3_chain_init_alias(chain))
      return false;
   chain->alias_initialized = true;

   for (i = 0; i < chain->num_passes; i++)
   {
      RARCH_LOG("[GLCore] Building pass #%u (%s)\n", i,
            string_is_empty(gl3_pass_get_name(chain->passes[i])) ?
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NOT_AVAILABLE) :
            gl3_pass_get_name(chain->passes[i]));

      gl3_pass_set_pass_info(chain->passes[i], chain->pass_info[i]);
      if (!gl3_pass_build(chain->passes[i]))
         return false;
   }

   if (!gl3_chain_load_luts(chain))
      return false;
   chain->require_clear = false;
   if (!gl3_chain_init_history(chain))
      return false;
   if (!gl3_chain_init_feedback(chain))
      return false;
   if (!gl3_texture_array_resize(&chain->common.pass_outputs,
            &chain->common.num_pass_outputs, chain->num_passes))
      return false;
   /* A rebuild remakes what a replay reads. */
   chain->drawn = false;
   gl3_chain_init_frame_in_place(chain);
   return true;
}

static bool gl3_chain_init_single_pass(struct gl3_filter_chain *chain, unsigned pass_idx)
{
   if (pass_idx >= chain->num_passes)
      return false;

   RARCH_LOG("[GLCore] Building pass #%u (%s)\n", pass_idx,
         string_is_empty(gl3_pass_get_name(chain->passes[pass_idx])) ?
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NOT_AVAILABLE) :
         gl3_pass_get_name(chain->passes[pass_idx]));

   gl3_pass_set_pass_info(chain->passes[pass_idx], chain->pass_info[pass_idx]);
   if (!gl3_pass_build(chain->passes[pass_idx]))
      return false;

   return true;
}

static bool gl3_chain_compile_full_pass(struct gl3_filter_chain *chain, unsigned pass_idx,
      glslang_filter_chain_filter default_filter, void *include_cache)
{
   size_t j;
   glslang_output output;
   struct slang_text_target text;
   struct gl3_filter_chain_pass_info p_info;
   bool explicit_format;
   struct video_shader_parameter *itr;
   const struct video_shader_pass *pass;
   const struct video_shader_pass *next_pass;
   struct video_shader *shader = chain->common.shader_preset;

   if (!shader)
      return false;
   /* A pruned copy still occupies its originally scheduled compile step. */
   if (pass_idx == shader->passes && chain->num_passes == shader->passes
         && chain->last_pass.inspect_feedback)
      return true;
   if (pass_idx >= chain->num_passes)
      return false;

   /* For the extra opaque pass appended when last_pass_is_fbo,
    * the SPIRV was already set in create_deferred — just build. */
   if (pass_idx >= shader->passes)
      return gl3_chain_init_single_pass(chain, pass_idx);

   /* the passes list their own from here, in the order the parse did */
   if (!pass_idx && !chain->common.preset_lent)
      shader->num_parameters = 0;

   pass      = &shader->pass[pass_idx];
   next_pass =
      pass_idx + 1 < shader->passes
      ? &shader->pass[pass_idx + 1] : NULL;

   /* ---- SPIRV cross-compile (CPU) ---- */
   gl3_text_target(&text);
   if (!glslang_compile_shader_text(pass->source.path, &output, include_cache,
            &text))
   {
      RARCH_ERR("[GLCore] Failed to compile shader: \"%s\".\n",
            pass->source.path);
      return false;
   }

   if (!gl3_chain_check_last_pass(chain, &output, pass_idx))
   {
      glslang_output_free(&output);
      return false;
   }

   /* ---- Extract parameters ---- */
   for (j = 0; j < output.meta.num_parameters; j++)
   {
      const glslang_parameter *meta_param = &output.meta.parameters[j];

      if (     shader->num_parameters >= GFX_MAX_PARAMETERS
            && !chain->common.preset_lent)
      {
         RARCH_ERR("[GLCore] Exceeded maximum number of parameters (%u).\n",
               GFX_MAX_PARAMETERS);
         glslang_output_free(&output);
         return false;
      }

      itr = NULL;
      {
         unsigned k;
         size_t mid_len = strlen(meta_param->id);
         for (k = 0; k < shader->num_parameters; k++)
         {
            /* Gate the memcmp behind two byte loads; the scan is
             * O(n^2) across Mega Bezel-scale parameter counts. */
            const char *sid = shader->parameters[k].id;
            if (sid[0] == meta_param->id[0] && sid[mid_len] == '\0'
                  && !memcmp(sid, meta_param->id, mid_len))
            {
               itr = &shader->parameters[k];
               break;
            }
         }
      }

      if (itr)
      {
         if (   strcmp(meta_param->desc, itr->desc)
             || meta_param->initial != itr->initial
             || meta_param->minimum != itr->minimum
             || meta_param->maximum != itr->maximum
             || meta_param->step    != itr->step)
         {
            RARCH_ERR("[GLCore] Duplicate parameters found for \"%s\","
                  " but arguments do not match.\n", itr->id);
            glslang_output_free(&output);
            return false;
         }
         gl3_chain_add_parameter(chain, pass_idx,
               (unsigned)(itr - shader->parameters), meta_param->id);
      }
      else if (chain->common.preset_lent)
      {
         RARCH_ERR("[GLCore] Parameter \"%s\" is not in the preset.\n",
               meta_param->id);
         glslang_output_free(&output);
         return false;
      }
      else
      {
         struct video_shader_parameter *param =
            &shader->parameters[shader->num_parameters];
         strlcpy(param->id, meta_param->id, sizeof(param->id));
         strlcpy(param->desc, meta_param->desc, sizeof(param->desc));
         param->initial = meta_param->initial;
         param->minimum = meta_param->minimum;
         param->maximum = meta_param->maximum;
         param->step    = meta_param->step;
         gl3_chain_add_parameter(chain, pass_idx, shader->num_parameters, meta_param->id);
         shader->num_parameters++;
      }
   }

   /* ---- the stages, shared with the output ---- */
   gl3_chain_set_blob(chain, pass_idx, GL_VERTEX_SHADER,
         slang_blob_ref(output.vertex_blob));
   gl3_chain_set_blob(chain, pass_idx, GL_FRAGMENT_SHADER,
         slang_blob_ref(output.fragment_blob));
   gl3_chain_set_shader_text(chain, pass_idx, &output);

   gl3_chain_set_frame_count_period(chain, pass_idx, pass->frame_count_mod);

   /* ---- Pass name (from shader #pragma or preset alias) ---- */
   if (output.meta.name[0])
      gl3_chain_set_pass_name(chain, pass_idx, output.meta.name);
   if (*pass->alias)
      gl3_chain_set_pass_name(chain, pass_idx, pass->alias);

   /* Update the alias map so later chain->passes can reference this one.
    * Re-running init_alias is safe — it clears and repopulates. */
   if (!string_is_empty(gl3_pass_get_name(chain->passes[pass_idx])))
   {
      chain->alias_initialized = false;
      if (!gl3_chain_init_alias_early(chain))
      {
         glslang_output_free(&output);
         return false;
      }
   }

   /* ---- Pass info (scale, filter, format) ---- */
   p_info.scale_type_x  = GLSLANG_FILTER_CHAIN_SCALE_ORIGINAL;
   p_info.scale_type_y  = GLSLANG_FILTER_CHAIN_SCALE_ORIGINAL;
   p_info.scale_x       = 0.0f;
   p_info.scale_y       = 0.0f;
   p_info.rt_format     = 0;
   p_info.source_filter = GLSLANG_FILTER_CHAIN_LINEAR;
   p_info.mip_filter    = GLSLANG_FILTER_CHAIN_LINEAR;
   p_info.address       = GLSLANG_FILTER_CHAIN_ADDRESS_REPEAT;
   p_info.max_levels    = 0;

   if (pass->filter == RARCH_FILTER_UNSPEC)
      p_info.source_filter = default_filter;
   else
   {
      p_info.source_filter =
         pass->filter == RARCH_FILTER_LINEAR
         ? GLSLANG_FILTER_CHAIN_LINEAR
         : GLSLANG_FILTER_CHAIN_NEAREST;
   }
   p_info.address    = rarch_wrap_to_address(pass->wrap);
   p_info.max_levels = 1;

   if (next_pass && next_pass->mipmap)
      p_info.max_levels = ~0u;

   p_info.mip_filter = p_info.source_filter == GLSLANG_FILTER_CHAIN_LINEAR
      && pass->mipmap
      ? GLSLANG_FILTER_CHAIN_LINEAR
      : GLSLANG_FILTER_CHAIN_NEAREST;
   output.meta.rt_format = glslang_hdr_output_format(
         shader, pass_idx, output.meta.rt_format);

   explicit_format = output.meta.rt_format != SLANG_FORMAT_UNKNOWN;

   if (output.meta.rt_format == SLANG_FORMAT_UNKNOWN)
      output.meta.rt_format = SLANG_FORMAT_R8G8B8A8_UNORM;

   /* A last pass with no target of its own renders to the framebuffer,
    * whatever scale the preset gave it. */
   if (     !(pass->fbo.flags & FBO_SCALE_FLAG_VALID)
         || pass_idx + 1 == chain->num_passes)
   {
      bool scale_viewport = pass_idx + 1 == shader->passes;
      if (scale_viewport)
      {
         p_info.scale_type_x = GLSLANG_FILTER_CHAIN_SCALE_VIEWPORT;
         p_info.scale_type_y = GLSLANG_FILTER_CHAIN_SCALE_VIEWPORT;
      }
      else
      {
         p_info.scale_type_x = GLSLANG_FILTER_CHAIN_SCALE_SOURCE;
         p_info.scale_type_y = GLSLANG_FILTER_CHAIN_SCALE_SOURCE;
      }
      p_info.scale_x = 1.0f;
      p_info.scale_y = 1.0f;

      if (scale_viewport)
      {
         p_info.rt_format = 0;
         if (explicit_format)
            RARCH_WARN("[GLCore] Using explicit format for last pass in chain,"
                  " but it is not rendered to framebuffer,"
                  " using swapchain format instead.\n");
      }
      else
      {
         output.meta.rt_format = glslang_preset_format(
               shader, pass_idx, output.meta.rt_format);
         p_info.rt_format =
            convert_glslang_format(output.meta.rt_format);
      }
   }
   else
   {
      output.meta.rt_format = glslang_preset_format(
            shader, pass_idx, output.meta.rt_format);

      p_info.rt_format =
         convert_glslang_format(output.meta.rt_format);

      switch (pass->fbo.type_x)
      {
         case RARCH_SCALE_INPUT:
            p_info.scale_x      = pass->fbo.scale_x;
            p_info.scale_type_x = GLSLANG_FILTER_CHAIN_SCALE_SOURCE;
            break;
         case RARCH_SCALE_ABSOLUTE:
            p_info.scale_x      = (float)(pass->fbo.abs_x);
            p_info.scale_type_x = GLSLANG_FILTER_CHAIN_SCALE_ABSOLUTE;
            break;
         case RARCH_SCALE_VIEWPORT:
            p_info.scale_x      = pass->fbo.scale_x;
            p_info.scale_type_x = GLSLANG_FILTER_CHAIN_SCALE_VIEWPORT;
            break;
         case RARCH_SCALE_ORIGINAL:
            p_info.scale_x      = pass->fbo.scale_x;
            p_info.scale_type_x = GLSLANG_FILTER_CHAIN_SCALE_ORIGINAL;
            break;
      }

      switch (pass->fbo.type_y)
      {
         case RARCH_SCALE_INPUT:
            p_info.scale_y      = pass->fbo.scale_y;
            p_info.scale_type_y = GLSLANG_FILTER_CHAIN_SCALE_SOURCE;
            break;
         case RARCH_SCALE_ABSOLUTE:
            p_info.scale_y      = (float)(pass->fbo.abs_y);
            p_info.scale_type_y = GLSLANG_FILTER_CHAIN_SCALE_ABSOLUTE;
            break;
         case RARCH_SCALE_VIEWPORT:
            p_info.scale_y      = pass->fbo.scale_y;
            p_info.scale_type_y = GLSLANG_FILTER_CHAIN_SCALE_VIEWPORT;
            break;
         case RARCH_SCALE_ORIGINAL:
            p_info.scale_y      = pass->fbo.scale_y;
            p_info.scale_type_y = GLSLANG_FILTER_CHAIN_SCALE_ORIGINAL;
            break;
      }
   }

   gl3_chain_set_pass_info(chain, pass_idx, p_info);
   glslang_output_free(&output);

   /* ---- GPU compile/link (the expensive GL part) ---- */
   return gl3_chain_init_single_pass(chain, pass_idx);
}

static bool gl3_chain_init_alias_early(struct gl3_filter_chain *chain)
{
   if (chain->alias_initialized)
      return true;
   if (!gl3_chain_init_alias(chain))
      return false;
   chain->alias_initialized = true;
   return true;
}

static bool gl3_chain_finalize(struct gl3_filter_chain *chain)
{
   unsigned i;

   /* What a build away left for this thread */
   for (i = 0; i < chain->num_passes; i++)
      gl3_pass_take_program(chain->passes[i]);

   /* init_alias may have been called early for deferred loading;
    * skip it if already done. */
   if (!chain->alias_initialized)
   {
      if (!gl3_chain_init_alias(chain))
         return false;
      chain->alias_initialized = true;
   }

   if (!gl3_chain_load_luts(chain))
      return false;
   chain->require_clear = false;
   if (!gl3_chain_init_history(chain))
      return false;
   if (!gl3_chain_init_feedback(chain))
      return false;
   if (!gl3_texture_array_resize(&chain->common.pass_outputs,
            &chain->common.num_pass_outputs, chain->num_passes))
      return false;
   /* A rebuild remakes what a replay reads. */
   chain->drawn = false;
   gl3_chain_init_frame_in_place(chain);
   return true;
}

static void gl3_chain_clear_history_and_feedback(struct gl3_filter_chain *chain)
{
   unsigned i;
   gl3_chain_release_history_leases(chain, true);
   chain->history_ring.valid = false;
   if (chain->media_history) chain->media_history->copies = 0;
   for (i = 0; i < chain->num_original_history; i++)
   {
      if (chain->original_history[i]->complete)
      {
         GLuint id = chain->original_history[i]->framebuffer;
         glBindFramebuffer(GL_FRAMEBUFFER, id);
         glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
         glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
         glClear(GL_COLOR_BUFFER_BIT);
         glBindFramebuffer(GL_FRAMEBUFFER, 0);
      }
   }
   for (i = 0; i < chain->num_passes; i++)
   {
      struct gl3_framebuffer *fb = gl3_pass_get_feedback_framebuffer(chain->passes[i]);
      if (fb && fb->complete)
      {
         GLuint id = fb->framebuffer;
         glBindFramebuffer(GL_FRAMEBUFFER, id);
         glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
         glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
         glClear(GL_COLOR_BUFFER_BIT);
         glBindFramebuffer(GL_FRAMEBUFFER, 0);
      }
   }
}

static void gl3_chain_set_input_texture(struct gl3_filter_chain *chain, const gl3_filter_chain_texture texture)
{
   chain->input_texture = texture;

   /* A frame inside a larger texture is copied out to one of its own,
    * unless every pass reads it where it is. */
   if (     chain->input_texture.padded_dims
         && (   chain->input_texture.padded_dims != chain->input_texture.dims
             || chain->input_texture.origin)
         && !chain->frame_in_place)
   {
      if (!chain->copy_framebuffer)
         chain->copy_framebuffer = gl3_framebuffer_new(texture.format, 1);
      if (!chain->copy_framebuffer)
         return;

      if (     !chain->copy_framebuffer->complete
            || chain->input_texture.dims
                     != chain->copy_framebuffer->size_dims
            || (   chain->input_texture.format != 0
                && chain->input_texture.format
                     != chain->copy_framebuffer->format))
         gl3_framebuffer_set_size(chain->copy_framebuffer,
               chain->input_texture.dims, chain->input_texture.format);

      if (chain->copy_framebuffer->complete)
         gl3_framebuffer_copy_partial(
               chain->copy_framebuffer->framebuffer,
               chain->common.quad_program,
               chain->common.partial_vbo, chain->common.partial_rect,
               VIDEO_SCALE_W(chain->copy_framebuffer->size_dims),
               VIDEO_SCALE_H(chain->copy_framebuffer->size_dims),
               chain->input_texture.image,
               (float)VIDEO_SCALE_W(chain->input_texture.origin)
               / VIDEO_SCALE_W(chain->input_texture.padded_dims),
               (float)VIDEO_SCALE_H(chain->input_texture.origin)
               / VIDEO_SCALE_H(chain->input_texture.padded_dims),
               (float)VIDEO_SCALE_W(chain->input_texture.dims)
               / VIDEO_SCALE_W(chain->input_texture.padded_dims),
               (float)VIDEO_SCALE_H(chain->input_texture.dims)
               / VIDEO_SCALE_H(chain->input_texture.padded_dims));
      chain->input_texture.image       = chain->copy_framebuffer->image;
      chain->input_texture.padded_dims = chain->input_texture.dims;
      chain->input_texture.origin      = 0;
   }
}

static void gl3_chain_set_beside(struct gl3_filter_chain *chain,
      struct gl3_filter_chain *beside)
{
   chain->common.beside_passes = beside ? beside->passes     : NULL;
   chain->common.beside_count  = beside ? beside->num_passes : 0;
   chain->common.beside        = beside ? &beside->common    : NULL;
}

static bool gl3_chain_add_static_texture(struct gl3_filter_chain *chain, const struct gl3_static_texture *texture)
{
   struct gl3_static_texture *next =
      (struct gl3_static_texture*)realloc(chain->common.luts,
            (chain->common.num_luts + 1) * sizeof(*chain->common.luts));
   if (!next)
      return false;
   chain->common.luts                  = next;
   chain->common.luts[chain->common.num_luts] = *texture;
   chain->common.num_luts++;
   return true;
}

static void gl3_chain_set_frame_count(struct gl3_filter_chain *chain, uint64_t count)
{
   unsigned i;
   for (i = 0; i < chain->num_passes; i++)
      gl3_pass_set_frame_count(chain->passes[i], count);
}

static void gl3_chain_set_swap_count(struct gl3_filter_chain *chain, uint64_t count)
{
   unsigned i;
   for (i = 0; i < chain->num_passes; i++)
      chain->passes[i]->swap_count = count;
}

static void gl3_chain_set_frame_count_period(struct gl3_filter_chain *chain, unsigned pass, unsigned period)
{
   gl3_pass_set_frame_count_period(chain->passes[pass], period);
}

static void gl3_chain_set_frame_direction(struct gl3_filter_chain *chain, int32_t direction)
{
   unsigned i;
   for (i = 0; i < chain->num_passes; i++)
      gl3_pass_set_frame_direction(chain->passes[i], direction);
}

static void gl3_chain_set_frame_time_delta(struct gl3_filter_chain *chain, uint32_t time_delta)
{
   unsigned i;
   for (i = 0; i < chain->num_passes; i++)
      gl3_pass_set_frame_time_delta(chain->passes[i], time_delta);
}

static void gl3_chain_set_original_fps(struct gl3_filter_chain *chain, float fps)
{
   unsigned i;
   for (i = 0; i < chain->num_passes; i++)
      gl3_pass_set_original_fps(chain->passes[i], fps);
}

static void gl3_chain_set_rotation(struct gl3_filter_chain *chain, uint32_t rot)
{
   unsigned i;
   for (i = 0; i < chain->num_passes; i++)
      gl3_pass_set_rotation(chain->passes[i], rot);
}

static void gl3_chain_set_core_aspect(struct gl3_filter_chain *chain, float coreaspect)
{
   unsigned i;
   for (i = 0; i < chain->num_passes; i++)
      gl3_pass_set_core_aspect(chain->passes[i], coreaspect);
}

static void gl3_chain_set_core_aspect_rot(struct gl3_filter_chain *chain, float coreaspectrot)
{
   unsigned i;
   for (i = 0; i < chain->num_passes; i++)
      gl3_pass_set_core_aspect_rot(chain->passes[i], coreaspectrot);
}


static void gl3_chain_set_shader_subframes(struct gl3_filter_chain *chain, uint32_t tot_subframes)
{
   unsigned i;
   for (i = 0; i < chain->num_passes; i++)
      gl3_pass_set_shader_subframes(chain->passes[i], tot_subframes);
}

static void gl3_chain_set_current_shader_subframe(struct gl3_filter_chain *chain, uint32_t cur_subframe)
{
   unsigned i;
   for (i = 0; i < chain->num_passes; i++)
      gl3_pass_set_current_shader_subframe(chain->passes[i], cur_subframe);
}

#ifdef GL3_ROLLING_SCANLINE_SIMULATION
static void gl3_chain_set_simulate_scanline(struct gl3_filter_chain *chain, bool simulate_scanline)
{
   unsigned i;
   for (i = 0; i < chain->num_passes; i++)
      gl3_pass_set_simulate_scanline(chain->passes[i], simulate_scanline);
}
#endif /* GL3_ROLLING_SCANLINE_SIMULATION */

static void gl3_chain_set_pass_name(struct gl3_filter_chain *chain, unsigned pass, const char *name)
{
   gl3_pass_set_name(chain->passes[pass], name);
}

static bool gl3_filter_chain_load_lut(
      struct gl3_filter_chain *chain,
      const struct video_shader_lut *shader,
      struct gl3_static_texture *out)
{
   struct texture_image image;
   unsigned levels;
   GLuint tex                      = 0;

   memset(&image, 0, sizeof(image));
   image.supports_rgba             = true;

   if (!image_texture_load(&image, shader->path))
      return false;

   levels = shader->mipmap ? glslang_num_miplevels(image.width, image.height) : 1;

   glGenTextures(1, &tex);
   glBindTexture(GL_TEXTURE_2D, tex);
   glTexStorage2D(GL_TEXTURE_2D, levels,
                  GL_RGBA8, image.width, image.height);

   glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
   glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
   glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
   glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0,
                   image.width, image.height,
                   GL_RGBA, GL_UNSIGNED_BYTE, image.pixels);

   if (levels > 1)
      glGenerateMipmap(GL_TEXTURE_2D);
   glBindTexture(GL_TEXTURE_2D, 0);

   if (image.pixels)
      image_texture_free(&image);

   gl3_static_texture_init(out, shader->id,
         tex, image.width, image.height,
         shader->filter != RARCH_FILTER_NEAREST,
         levels > 1,
         rarch_wrap_to_address(shader->wrap));
   return true;
}

/* The same from @beside, where a LUT of its preset was loaded from the
 * same file the same way: its image, held by both. */
static bool gl3_common_share_lut(gl3_common_resources *beside,
      const struct video_shader_lut *lut, struct gl3_static_texture *out)
{
   unsigned i;
   const struct video_shader *preset = beside ? beside->shader_preset : NULL;
   if (!preset)
      return false;
   for (i = 0; i < beside->num_luts && i < preset->luts; i++)
   {
      struct gl3_static_texture *have    = &beside->luts[i];
      const struct video_shader_lut *its = &preset->lut[i];
      if (     !have->image
            || its->filter != lut->filter
            || its->wrap   != lut->wrap
            || its->mipmap != lut->mipmap
            || strcmp(its->path, lut->path))
         continue;
      if (!have->refs)
      {
         if (!(have->refs = (unsigned*)malloc(sizeof(*have->refs))))
            return false;
         *have->refs = 1;
      }
      *out    = *have;
      out->id = strdup(lut->id);
      ++*out->refs;
      return true;
   }
   return false;
}

/* The preset's LUTs, by name only: the semantic map is built from the
 * names, and each image is loaded once a pass is known to read it. */
static bool gl3_filter_chain_load_luts(
      struct gl3_filter_chain *chain,
      struct video_shader *shader)
{
   unsigned i;
   for (i = 0; i < shader->luts; i++)
   {
      struct gl3_static_texture entry;
      memset(&entry, 0, sizeof(entry));
      if (!(entry.id = strdup(shader->lut[i].id)))
         return false;
      if (!gl3_chain_add_static_texture(chain, &entry))
      {
         free(entry.id);
         return false;
      }
   }

   return true;
}

/* Loads the LUTs some pass reads and that are not loaded yet; one no
 * pass reads is never decoded or uploaded. */
static bool gl3_chain_load_luts(struct gl3_filter_chain *chain)
{
   unsigned i;
   uint8_t read[GFX_MAX_TEXTURES];
   struct video_shader *shader = chain->common.shader_preset;
   if (!shader || !chain->common.num_luts)
      return true;
   memset(read, 0, sizeof(read));
   for (i = 0; i < chain->num_passes; i++)
      slang_reflection_luts_read(&chain->passes[i]->reflection, read,
            (unsigned)chain->common.num_luts);
   for (i = 0; i < chain->common.num_luts; i++)
   {
      struct gl3_static_texture image;
      if (!read[i] || chain->common.luts[i].image)
         continue;
      if (     !gl3_common_share_lut(chain->common.beside, &shader->lut[i], &image)
            && !gl3_filter_chain_load_lut(chain, &shader->lut[i], &image))
      {
         RARCH_ERR("[GLCore] Failed to load LUT \"%s\".\n", shader->lut[i].path);
         return false;
      }
      gl3_static_texture_free(&chain->common.luts[i]);
      chain->common.luts[i] = image;
   }
   return true;
}

gl3_filter_chain_t *gl3_filter_chain_create_default(
      glslang_filter_chain_filter filter)
{
   struct gl3_filter_chain_pass_info pass_info;

   struct gl3_filter_chain *chain = gl3_chain_new(1);
   if (!chain)
      return NULL;

   pass_info.scale_type_x  = GLSLANG_FILTER_CHAIN_SCALE_VIEWPORT;
   pass_info.scale_type_y  = GLSLANG_FILTER_CHAIN_SCALE_VIEWPORT;
   pass_info.scale_x       = 1.0f;
   pass_info.scale_y       = 1.0f;
   pass_info.rt_format     = 0;
   pass_info.source_filter = filter;
   pass_info.mip_filter    = GLSLANG_FILTER_CHAIN_NEAREST;
   pass_info.address       = GLSLANG_FILTER_CHAIN_ADDRESS_CLAMP_TO_EDGE;
   pass_info.max_levels    = 0;

   gl3_chain_set_pass_info(chain, 0, pass_info);

   gl3_chain_set_shader(chain, 0, GL_VERTEX_SHADER,
         spirv_opaque_vert,
         spirv_opaque_vert_size / sizeof(uint32_t));
   gl3_chain_set_shader(chain, 0, GL_FRAGMENT_SHADER,
         spirv_opaque_frag,
         spirv_opaque_frag_size / sizeof(uint32_t));

   if (!gl3_chain_init(chain))
   {
      gl3_chain_free(chain);
      return NULL;
   }

   return chain;
}

gl3_filter_chain_t *gl3_filter_chain_create_shrink(void)
{
   unsigned i;
   struct gl3_filter_chain_pass_info pass_info;
   struct gl3_filter_chain *chain = gl3_chain_new(2);
   if (!chain)
      return NULL;

   /* A copy at the source's size; max_levels gives its framebuffer
    * every mip level, which the chain builds after the pass. */
   pass_info.scale_type_x  = GLSLANG_FILTER_CHAIN_SCALE_ORIGINAL;
   pass_info.scale_type_y  = GLSLANG_FILTER_CHAIN_SCALE_ORIGINAL;
   pass_info.scale_x       = 1.0f;
   pass_info.scale_y       = 1.0f;
   pass_info.rt_format     = GL_RGBA8;
   pass_info.source_filter = GLSLANG_FILTER_CHAIN_NEAREST;
   pass_info.mip_filter    = GLSLANG_FILTER_CHAIN_NEAREST;
   pass_info.address       = GLSLANG_FILTER_CHAIN_ADDRESS_CLAMP_TO_EDGE;
   pass_info.max_levels    = ~0u;
   gl3_chain_set_pass_info(chain, 0, pass_info);

   /* Trilinear from those mips into the viewport. */
   pass_info.scale_type_x  = GLSLANG_FILTER_CHAIN_SCALE_VIEWPORT;
   pass_info.scale_type_y  = GLSLANG_FILTER_CHAIN_SCALE_VIEWPORT;
   pass_info.rt_format     = 0;
   pass_info.source_filter = GLSLANG_FILTER_CHAIN_LINEAR;
   pass_info.mip_filter    = GLSLANG_FILTER_CHAIN_LINEAR;
   pass_info.max_levels    = 0;
   gl3_chain_set_pass_info(chain, 1, pass_info);

   for (i = 0; i < 2; i++)
   {
      gl3_chain_set_shader(chain, i, GL_VERTEX_SHADER,
            spirv_opaque_vert, spirv_opaque_vert_size / sizeof(uint32_t));
      gl3_chain_set_shader(chain, i, GL_FRAGMENT_SHADER,
            spirv_opaque_frag, spirv_opaque_frag_size / sizeof(uint32_t));
   }
   if (!gl3_chain_init(chain))
   {
      gl3_chain_free(chain);
      return NULL;
   }
   return chain;
}

gl3_filter_chain_t *gl3_filter_chain_create_from_preset(
      const char *path, glslang_filter_chain_filter filter, bool frame_rect,
      bool replay, bool viewer_colour, gl3_filter_chain_t *beside,
      void **files)
{
   size_t j;
   unsigned i;
   bool last_pass_is_fbo;
   struct glslang_last_pass last_pass;
   bool explicit_format;
   struct video_shader_parameter *itr;
   struct gl3_filter_chain *chain;
   void *include_cache;
   void *own                   = NULL;
   struct video_shader *shader = (struct video_shader*)calloc(1, sizeof(*shader));
   if (!shader)
      return NULL;

   if (!files)
      files = &own;
   if (!video_shader_load_preset_beside(path, shader,
            beside ? beside->common.shader_preset : NULL, files))
   {
      video_shader_files_free(own);
      free(shader);
      return NULL;
   }

   /* Every pass is compiled from what the parse read, each file once.
    * Each exit below frees this reference, next to the chain and preset
    * it already releases. */
   include_cache    = glslang_include_cache_ref(*files);
   glslang_include_cache_free(own);

   glslang_last_pass_init(shader, include_cache, &last_pass);
   last_pass_is_fbo = last_pass.needs_target || last_pass.inspect_feedback;

   chain = gl3_chain_new(shader->passes + (last_pass_is_fbo ? 1 : 0));
   if (!chain)
      {
         glslang_include_cache_free(include_cache);
         free(shader);
         gl3_chain_free(chain);
         return NULL;
      }
   gl3_common_set_sim_source_dims(&chain->common, shader);
   chain->common.frame_rect = frame_rect;
   chain->common.viewer_colour = viewer_colour;
#ifndef HAVE_RSLC
   chain->common.viewer_colour = false;
#endif
   chain->replay            = replay;
   chain->last_pass = last_pass;

   if (      shader->luts
         && !gl3_filter_chain_load_luts(chain, shader))
      {
         glslang_include_cache_free(include_cache);
         free(shader);
         gl3_chain_free(chain);
         return NULL;
      }

   shader->num_parameters = 0;

   {
   for (i = 0; i < shader->passes; i++)
   {
      glslang_output output;
      struct slang_text_target text;
      struct gl3_filter_chain_pass_info pass_info;
      const struct video_shader_pass *pass      = &shader->pass[i];
      const struct video_shader_pass *next_pass =
         i + 1 < shader->passes ? &shader->pass[i + 1] : NULL;

      pass_info.scale_type_x  = GLSLANG_FILTER_CHAIN_SCALE_ORIGINAL;
      pass_info.scale_type_y  = GLSLANG_FILTER_CHAIN_SCALE_ORIGINAL;
      pass_info.scale_x       = 0.0f;
      pass_info.scale_y       = 0.0f;
      pass_info.rt_format     = 0;
      pass_info.source_filter = GLSLANG_FILTER_CHAIN_LINEAR;
      pass_info.mip_filter    = GLSLANG_FILTER_CHAIN_LINEAR;
      pass_info.address       = GLSLANG_FILTER_CHAIN_ADDRESS_REPEAT;
      pass_info.max_levels    = 0;

      gl3_text_target(&text);
      if (!glslang_compile_shader_text(pass->source.path, &output,
               include_cache, &text))
      {
         RARCH_ERR("[GLCore] Failed to compile shader: \"%s\".\n",
               pass->source.path);
         {
         free(shader);
         gl3_chain_free(chain);
         glslang_include_cache_free(include_cache);
         return NULL;
      }
      }

      if (!gl3_chain_check_last_pass(chain, &output, i))
      {
         glslang_output_free(&output);
         glslang_include_cache_free(include_cache);
         free(shader);
         gl3_chain_free(chain);
         return NULL;
      }
      last_pass_is_fbo = chain->num_passes > shader->passes;

      for (j = 0; j < output.meta.num_parameters; j++)
      {
         const glslang_parameter *meta_param = &output.meta.parameters[j];

         if (shader->num_parameters >= GFX_MAX_PARAMETERS)
         {
            RARCH_ERR("[GLCore] Exceeded maximum number of parameters (%u).\n", GFX_MAX_PARAMETERS);
            glslang_output_free(&output);
            {
         free(shader);
         gl3_chain_free(chain);
         glslang_include_cache_free(include_cache);
         return NULL;
      }
         }

         itr = NULL;
         {
            unsigned k;
            {
               /* Gated memcmp: O(n^2) across Mega Bezel-scale
                * parameter counts. */
               size_t mid_len = strlen(meta_param->id);
               for (k = 0; k < shader->num_parameters; k++)
               {
                  const char *sid = shader->parameters[k].id;
                  if (sid[0] == meta_param->id[0] && sid[mid_len] == '\0'
                        && !memcmp(sid, meta_param->id, mid_len))
                  {
                     itr = &shader->parameters[k];
                     break;
                  }
               }
            }
         }

         if (itr)
         {
            /* Allow duplicate #pragma parameter, but
             * only if they are exactly the same. */
            if (   strcmp(meta_param->desc, itr->desc)
                || meta_param->initial != itr->initial
                || meta_param->minimum != itr->minimum
                || meta_param->maximum != itr->maximum
                || meta_param->step    != itr->step)
            {
               RARCH_ERR("[GLCore] Duplicate parameters found for \"%s\", but arguments do not match.\n",
                     itr->id);
               glslang_output_free(&output);
               {
         free(shader);
         gl3_chain_free(chain);
         glslang_include_cache_free(include_cache);
         return NULL;
      }
            }
            gl3_chain_add_parameter(chain, i, (unsigned)(itr - shader->parameters), meta_param->id);
         }
         else
         {
            struct video_shader_parameter *param = &shader->parameters[shader->num_parameters];
            strlcpy(param->id, meta_param->id, sizeof(param->id));
            strlcpy(param->desc, meta_param->desc, sizeof(param->desc));
            param->initial = meta_param->initial;
            param->minimum = meta_param->minimum;
            param->maximum = meta_param->maximum;
            param->step    = meta_param->step;
            gl3_chain_add_parameter(chain, i, shader->num_parameters, meta_param->id);
            shader->num_parameters++;
         }
      }

      gl3_chain_set_blob(chain, i, GL_VERTEX_SHADER,
            slang_blob_ref(output.vertex_blob));
      gl3_chain_set_blob(chain, i, GL_FRAGMENT_SHADER,
            slang_blob_ref(output.fragment_blob));
      gl3_chain_set_shader_text(chain, i, &output);

      gl3_chain_set_frame_count_period(chain, i, pass->frame_count_mod);

      if (output.meta.name[0])
         gl3_chain_set_pass_name(chain, i, output.meta.name);

      /* Preset overrides. */
      if (*pass->alias)
         gl3_chain_set_pass_name(chain, i, pass->alias);

      if (pass->filter == RARCH_FILTER_UNSPEC)
         pass_info.source_filter = filter;
      else
      {
         pass_info.source_filter =
            pass->filter == RARCH_FILTER_LINEAR
            ? GLSLANG_FILTER_CHAIN_LINEAR
            : GLSLANG_FILTER_CHAIN_NEAREST;
      }
      pass_info.address       = rarch_wrap_to_address(pass->wrap);
      pass_info.max_levels    = 1;

      /* TODO: Expose max_levels in slangp.
       * CGP format is a bit awkward in that it uses mipmap_input,
       * so we much check if next pass needs the mipmapping.
       */
      if (next_pass && next_pass->mipmap)
         pass_info.max_levels = ~0u;

      pass_info.mip_filter    = pass_info.source_filter == GLSLANG_FILTER_CHAIN_LINEAR
         && pass->mipmap
         ? GLSLANG_FILTER_CHAIN_LINEAR
         : GLSLANG_FILTER_CHAIN_NEAREST;
      output.meta.rt_format = glslang_hdr_output_format(
            shader, i, output.meta.rt_format);

      explicit_format = output.meta.rt_format != SLANG_FORMAT_UNKNOWN;

      /* Set a reasonable default. */
      if (output.meta.rt_format == SLANG_FORMAT_UNKNOWN)
         output.meta.rt_format = SLANG_FORMAT_R8G8B8A8_UNORM;

      /* A last pass with no target of its own renders to the
       * framebuffer, whatever scale the preset gave it. */
      if (     !(pass->fbo.flags & FBO_SCALE_FLAG_VALID)
            || (i + 1 == shader->passes && !last_pass_is_fbo))
      {
         bool scale_viewport       = i + 1 == shader->passes;
         if (scale_viewport)
         {
            pass_info.scale_type_x = GLSLANG_FILTER_CHAIN_SCALE_VIEWPORT;
            pass_info.scale_type_y = GLSLANG_FILTER_CHAIN_SCALE_VIEWPORT;
         }
         else
         {
            pass_info.scale_type_x = GLSLANG_FILTER_CHAIN_SCALE_SOURCE;
            pass_info.scale_type_y = GLSLANG_FILTER_CHAIN_SCALE_SOURCE;
         }
         pass_info.scale_x         = 1.0f;
         pass_info.scale_y         = 1.0f;

         if (scale_viewport)
         {
            pass_info.rt_format    = 0;

            if (explicit_format)
               RARCH_WARN("[GLCore] Using explicit format for last pass in chain,"
                     " but it is not rendered to framebuffer, using swapchain format instead.\n");
         }
         else
         {
            output.meta.rt_format = glslang_preset_format(
                  shader, i, output.meta.rt_format);
            pass_info.rt_format = convert_glslang_format(output.meta.rt_format);
            RARCH_LOG("[GLCore] Using render target format %s for pass output #%u.\n",
                  glslang_format_to_string(output.meta.rt_format), i);
         }
      }
      else
      {
         output.meta.rt_format = glslang_preset_format(
               shader, i, output.meta.rt_format);

         pass_info.rt_format = convert_glslang_format(output.meta.rt_format);
         RARCH_LOG("[GLCore] Using render target format %s for pass output #%u.\n",
               glslang_format_to_string(output.meta.rt_format), i);

         switch (pass->fbo.type_x)
         {
            case RARCH_SCALE_INPUT:
               pass_info.scale_x      = pass->fbo.scale_x;
               pass_info.scale_type_x = GLSLANG_FILTER_CHAIN_SCALE_SOURCE;
               break;

            case RARCH_SCALE_ABSOLUTE:
               pass_info.scale_x      = (float)(pass->fbo.abs_x);
               pass_info.scale_type_x = GLSLANG_FILTER_CHAIN_SCALE_ABSOLUTE;
               break;

            case RARCH_SCALE_VIEWPORT:
               pass_info.scale_x      = pass->fbo.scale_x;
               pass_info.scale_type_x = GLSLANG_FILTER_CHAIN_SCALE_VIEWPORT;
               break;

            case RARCH_SCALE_ORIGINAL:
               pass_info.scale_x      = pass->fbo.scale_x;
               pass_info.scale_type_x = GLSLANG_FILTER_CHAIN_SCALE_ORIGINAL;
               break;
         }

         switch (pass->fbo.type_y)
         {
            case RARCH_SCALE_INPUT:
               pass_info.scale_y      = pass->fbo.scale_y;
               pass_info.scale_type_y = GLSLANG_FILTER_CHAIN_SCALE_SOURCE;
               break;

            case RARCH_SCALE_ABSOLUTE:
               pass_info.scale_y      = (float)(pass->fbo.abs_y);
               pass_info.scale_type_y = GLSLANG_FILTER_CHAIN_SCALE_ABSOLUTE;
               break;

            case RARCH_SCALE_VIEWPORT:
               pass_info.scale_y      = pass->fbo.scale_y;
               pass_info.scale_type_y = GLSLANG_FILTER_CHAIN_SCALE_VIEWPORT;
               break;

            case RARCH_SCALE_ORIGINAL:
               pass_info.scale_y      = pass->fbo.scale_y;
               pass_info.scale_type_y = GLSLANG_FILTER_CHAIN_SCALE_ORIGINAL;
               break;
         }
      }

      gl3_chain_set_pass_info(chain, i, pass_info);
      glslang_output_free(&output);
   }
   }

   if (last_pass_is_fbo)
   {
      struct gl3_filter_chain_pass_info pass_info;

      pass_info.scale_type_x  = GLSLANG_FILTER_CHAIN_SCALE_VIEWPORT;
      pass_info.scale_type_y  = GLSLANG_FILTER_CHAIN_SCALE_VIEWPORT;
      pass_info.scale_x       = 1.0f;
      pass_info.scale_y       = 1.0f;

      pass_info.rt_format     = 0;

      pass_info.source_filter = filter;
      pass_info.mip_filter    = GLSLANG_FILTER_CHAIN_NEAREST;
      pass_info.address       = GLSLANG_FILTER_CHAIN_ADDRESS_CLAMP_TO_EDGE;

      pass_info.max_levels    = 0;

      gl3_chain_set_pass_info(chain, shader->passes, pass_info);

      gl3_chain_set_shader(chain, shader->passes,
            GL_VERTEX_SHADER,
            spirv_opaque_vert,
            spirv_opaque_vert_size / sizeof(uint32_t));

      gl3_chain_set_shader(chain, shader->passes,
            GL_FRAGMENT_SHADER,
            spirv_opaque_frag,
            spirv_opaque_frag_size / sizeof(uint32_t));
   }

   gl3_chain_set_shader_preset(chain, shader);
   shader = NULL;   /* the chain owns it now */

   {
      bool ok;
      chain->common.include_cache = include_cache;
      gl3_chain_set_beside(chain, beside);
      ok = gl3_chain_init(chain);
      gl3_chain_set_beside(chain, NULL);
      chain->common.include_cache = NULL;
      glslang_include_cache_free(include_cache);
      if (!ok)
      {
         gl3_chain_free(chain);
         return NULL;
      }
   }

   return chain;
}

/* ---- Deferred (per-frame) filter chain construction ---- */

/* A chain from @shader, which with @lent it only reads and never frees;
 * @its_last: what is known of its last pass, or NULL to read it */
static gl3_filter_chain_t *gl3_chain_create_deferred(
      struct video_shader *shader, bool lent,
      const struct glslang_last_pass *its_last,
      glslang_filter_chain_filter filter,
      bool frame_rect,
      unsigned *out_num_passes, bool viewer_colour)
{
   unsigned i;
   unsigned total_passes;
   bool last_pass_is_fbo;
   struct glslang_last_pass last_pass;
   struct gl3_filter_chain *chain;

   if (its_last)
      last_pass = *its_last;
   else
      glslang_last_pass_init(shader, NULL, &last_pass);
   last_pass_is_fbo = last_pass.needs_target || last_pass.inspect_feedback;

   total_passes = shader->passes + (last_pass_is_fbo ? 1 : 0);
   chain = gl3_chain_new(total_passes);
   if (!chain)
      {
         if (!lent)
            free(shader);
         gl3_chain_free(chain);
         return NULL;
      }
   chain->common.preset_lent = lent;
   gl3_common_set_sim_source_dims(&chain->common, shader);
   chain->common.frame_rect = frame_rect;
   chain->common.viewer_colour = viewer_colour;
#ifndef HAVE_RSLC
   chain->common.viewer_colour = false;
#endif
   chain->last_pass = last_pass;

   if (      shader->luts
         && !gl3_filter_chain_load_luts(chain, shader))
      {
         if (!lent)
            free(shader);
         gl3_chain_free(chain);
         return NULL;
      }

   /* Set pass names from preset aliases only (no SPIRV needed).
    * Names from #pragma in shader source will be set during
    * compile_full_pass. */
   for (i = 0; i < shader->passes; i++)
   {
      if (*shader->pass[i].alias)
         gl3_chain_set_pass_name(chain, i, shader->pass[i].alias);
   }

   if (last_pass.name[0])
      gl3_chain_set_pass_name(chain, shader->passes - 1, last_pass.name);

   if (last_pass_is_fbo)
   {
      struct gl3_filter_chain_pass_info pass_info;

      pass_info.scale_type_x  = GLSLANG_FILTER_CHAIN_SCALE_VIEWPORT;
      pass_info.scale_type_y  = GLSLANG_FILTER_CHAIN_SCALE_VIEWPORT;
      pass_info.scale_x       = 1.0f;
      pass_info.scale_y       = 1.0f;
      pass_info.rt_format     = 0;
      pass_info.source_filter = filter;
      pass_info.mip_filter    = GLSLANG_FILTER_CHAIN_NEAREST;
      pass_info.address       = GLSLANG_FILTER_CHAIN_ADDRESS_CLAMP_TO_EDGE;
      pass_info.max_levels    = 0;

      gl3_chain_set_pass_info(chain, shader->passes, pass_info);

      gl3_chain_set_shader(chain, shader->passes,
            GL_VERTEX_SHADER,
            spirv_opaque_vert,
            spirv_opaque_vert_size / sizeof(uint32_t));

      gl3_chain_set_shader(chain, shader->passes,
            GL_FRAGMENT_SHADER,
            spirv_opaque_frag,
            spirv_opaque_frag_size / sizeof(uint32_t));
   }

   gl3_chain_set_shader_preset(chain, shader);
   shader = NULL;   /* the chain owns it now */

   /* Populate the alias map with preset-defined aliases.
    * compile_full_pass() will incrementally update the map
    * when shaders add names via #pragma name. */
   if (!gl3_chain_init_alias_early(chain))
   {
      RARCH_ERR("[GLCore] Deferred: failed to initialize alias map.\n");
      {
         free(shader);
         gl3_chain_free(chain);
         return NULL;
      }
   }

   /* NOTE: We do NOT call gl3_chain_init(chain) here.
    * Passes are compiled one per frame via
    * gl3_filter_chain_compile_pass / gl3_filter_chain_finalize. */

   if (out_num_passes)
      *out_num_passes = total_passes;

   return chain;
}

gl3_filter_chain_t *gl3_filter_chain_create_deferred(
      struct video_shader *shader,
      const struct glslang_last_pass *last_pass,
      glslang_filter_chain_filter filter,
      bool frame_rect,
      unsigned *out_num_passes, bool viewer_colour)
{
   if (!shader)
      return NULL;
   return gl3_chain_create_deferred(shader, false, last_pass, filter,
         frame_rect,
         out_num_passes, viewer_colour);
}

gl3_filter_chain_t *gl3_filter_chain_create_deferred_beside(
      const gl3_filter_chain_t *from,
      const struct glslang_last_pass *last_pass,
      glslang_filter_chain_filter filter,
      bool frame_rect,
      unsigned *out_num_passes, bool viewer_colour)
{
   struct video_shader *shader = (struct video_shader*)malloc(sizeof(*shader));
   if (!shader)
      return NULL;
   video_shader_copy(shader, from->common.shader_preset);
   return gl3_chain_create_deferred(shader, false,
         last_pass ? last_pass : &from->last_pass, filter,
         frame_rect, out_num_passes, viewer_colour);
}

gl3_filter_chain_t *gl3_filter_chain_create_deferred_lent(
      const struct video_shader *lent,
      const struct glslang_last_pass *last_pass,
      glslang_filter_chain_filter filter,
      bool frame_rect,
      unsigned *out_num_passes, bool viewer_colour)
{
   return gl3_chain_create_deferred((struct video_shader*)lent, true,
         last_pass, filter, frame_rect, out_num_passes, viewer_colour);
}

bool gl3_filter_chain_compile_pass(
      gl3_filter_chain_t *chain,
      unsigned pass_index,
      glslang_filter_chain_filter filter, void *include_cache)
{
   bool ok;
   chain->common.include_cache = include_cache;
   ok = gl3_chain_compile_full_pass(chain, pass_index, filter,
         include_cache);
   chain->common.include_cache = NULL;
   return ok;
}

/* A small texture in the place of what @writer draws, or of the frame
 * where that is NULL: its format and whether it has mipmaps, and a size
 * that is a power of two only where its own always is. It is @names' to
 * delete. */
static GLuint gl3_chain_first_texture(const gl3_common_resources *common,
      GLuint *names, unsigned *count, const struct gl3_pass *writer,
      bool swapped)
{
   GLuint *name   = &names[(*count)++];
   GLenum format  = writer ? 0 : common->away_frame_format;
   GLsizei levels = 1;
   GLsizei width  = 5;
   GLsizei height = 5;
   if (writer && !writer->final_pass)
   {
      const gl3_filter_chain_pass_info *info = &writer->pass_info;
      format      = info->rt_format;
      if (info->max_levels > 1)
         levels   = 3;
      if (     info->scale_type_x == GLSLANG_FILTER_CHAIN_SCALE_ABSOLUTE
            && next_pow2((uint32_t)info->scale_x) == (uint32_t)info->scale_x)
         width    = 4;
      if (     info->scale_type_y == GLSLANG_FILTER_CHAIN_SCALE_ABSOLUTE
            && next_pow2((uint32_t)info->scale_y) == (uint32_t)info->scale_y)
         height   = 4;
   }
   glGenTextures(1, name);
   glBindTexture(GL_TEXTURE_2D, *name);
   glTexStorage2D(GL_TEXTURE_2D, levels, format ? format : GL_RGBA8,
         width, height);
   if (swapped)
   {
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
   }
   return *name;
}

/* A driver may leave the rest of a program's compile to the first draw
 * with it, when it knows the formats and the samplers. Pass @index has
 * that draw here, on the thread and in the context that built it, with
 * those as a frame has them: known once every pass is built, since one
 * can read a later one's last output. Its scissor is empty: no pixel is
 * shaded. */
static void gl3_chain_first_draw(struct gl3_filter_chain *chain,
      unsigned index)
{
   unsigned i, s;
   GLuint vao;
   GLuint fbo             = 0;
   GLuint names[SLANG_NUM_BINDINGS + 1];
   unsigned count         = 0;
   struct gl3_pass *pass  = chain->passes[index];

   glGenVertexArrays(1, &vao);
   glBindVertexArray(vao);
   /* The final pass draws in the window's format, which a surface made
    * for this context has */
   if (     !pass->final_pass || !chain->common.away_own_surface
         || glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
   {
      GLuint target = gl3_chain_first_texture(&chain->common, names,
            &count, pass, false);
      glGenFramebuffers(1, &fbo);
      glBindFramebuffer(GL_FRAMEBUFFER, fbo);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
            GL_TEXTURE_2D, target, 0);
   }
   /* gl3_framebuffer_build() draws such a pass into another format */
   if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
      goto end;
   glUseProgram(pass->pipeline);

   for (s = 0; s < SLANG_NUM_TEXTURE_SEMANTICS; s++)
   {
      const slang_texture_semantic_array *arr =
         &pass->reflection.semantic_textures[s];
      for (i = 0; i < arr->size; i++)
      {
         gl3_texture_t tex;
         struct gl3_pass *reader = pass;   /* whose filter it is read with */
         struct gl3_pass *writer = NULL;   /* what drew it */
         bool swapped            = false;
         if (!arr->data[i].texture || count == ARRAY_SIZE(names))
            continue;
         memset(&tex, 0, sizeof(tex));
         switch (s)
         {
            case SLANG_TEXTURE_SEMANTIC_USER:
               if (i < chain->common.num_luts)
                  tex   = chain->common.luts[i].texture;
               break;
            case SLANG_TEXTURE_SEMANTIC_SOURCE:
               if (index)
                  writer  = chain->passes[index - 1];
               else
                  swapped = chain->common.away_frame_swapped;
               break;
            case SLANG_TEXTURE_SEMANTIC_PASS_OUTPUT:
               if (i + 1 < chain->num_passes)
               {
                  writer  = chain->passes[i];
                  reader  = chain->passes[i + 1];
               }
               break;
            case SLANG_TEXTURE_SEMANTIC_PASS_FEEDBACK:
               if (i + 1 < chain->num_passes)
                  writer  = reader = chain->passes[i];
               break;
            default:
               /* The frame, or a copy of an earlier one */
               reader     = chain->passes[0];
               swapped    = chain->common.away_frame_swapped
                  && (s == SLANG_TEXTURE_SEMANTIC_ORIGINAL || !i);
               break;
         }
         /* Before one is made: making it binds it */
         glActiveTexture(GL_TEXTURE0 + arr->data[i].binding);
         if (!tex.texture.image)
         {
            tex.texture.image = gl3_chain_first_texture(&chain->common,
                  names, &count, writer, swapped);
            tex.filter        = gl3_pass_get_source_filter(reader);
            tex.mip_filter    = gl3_pass_get_mip_filter(reader);
            tex.address       = gl3_pass_get_address_mode(reader);
         }
         gl3_pass_bind_texture(arr->data[i].binding, &tex);
      }
   }

   if (     pass->locations.buffer_index_ubo_vertex   != GL_INVALID_INDEX
         || pass->locations.buffer_index_ubo_fragment != GL_INVALID_INDEX)
      gl3_ubo_ring_bind(&pass->ubo_ring, pass->uniforms,
            pass->reflection.ubo_size,
            pass->locations.buffer_index_ubo_vertex,
            pass->locations.buffer_index_ubo_fragment);
   if (     pass->locations.buffer_index_push_vertex   != GL_INVALID_INDEX
         || pass->locations.buffer_index_push_fragment != GL_INVALID_INDEX)
      gl3_ubo_ring_bind(&pass->push_ring, pass->push_constant_buffer,
            pass->reflection.push_constant_size,
            pass->locations.buffer_index_push_vertex,
            pass->locations.buffer_index_push_fragment);

#if !defined(HAVE_OPENGLES)
   if (!pass->final_pass && pass->pass_info.rt_format == GL_SRGB8_ALPHA8)
      glEnable(GL_FRAMEBUFFER_SRGB);
#endif
   glViewport(0, 0, 4, 4);
   glEnable(GL_SCISSOR_TEST);
   glScissor(0, 0, 0, 0);
   gl3_pass_draw_quad(pass);
   glDisable(GL_SCISSOR_TEST);
#if !defined(HAVE_OPENGLES)
   glDisable(GL_FRAMEBUFFER_SRGB);
#endif
   glUseProgram(0);

end:
   glBindFramebuffer(GL_FRAMEBUFFER, 0);
   if (fbo)
      glDeleteFramebuffers(1, &fbo);
   glBindVertexArray(0);
   glDeleteVertexArrays(1, &vao);
   glDeleteTextures((GLsizei)count, names);
}

void gl3_filter_chain_set_away_formats(gl3_filter_chain_t *chain,
      GLenum frame, bool swapped, bool own_surface)
{
   chain->common.away_frame_format  = frame;
   chain->common.away_frame_swapped = swapped;
   chain->common.away_own_surface   = own_surface;
}

bool gl3_filter_chain_compile_pass_away(
      gl3_filter_chain_t *chain,
      unsigned pass_index,
      glslang_filter_chain_filter filter, void *include_cache,
      gl3_filter_chain_t *beside)
{
   bool ok;
   chain->common.away_passes = chain->passes;
   chain->common.away_count  = pass_index;
   gl3_chain_set_beside(chain, beside);
   ok = gl3_filter_chain_compile_pass(chain, pass_index, filter,
         include_cache);
   chain->common.away_passes = NULL;
   chain->common.away_count  = 0;
   ok = ok && gl3_chain_load_luts(chain);
   gl3_chain_set_beside(chain, NULL);
   return ok;
}

void gl3_filter_chain_share_luts(gl3_filter_chain_t *chain,
      gl3_filter_chain_t *from)
{
   unsigned i;
   const struct video_shader *shader = chain->common.shader_preset;
   for (i = 0; i < chain->common.num_luts; i++)
   {
      struct gl3_static_texture image;
      if (     chain->common.luts[i].image
            || !gl3_common_share_lut(&from->common, &shader->lut[i], &image))
         continue;
      gl3_static_texture_free(&chain->common.luts[i]);
      chain->common.luts[i] = image;
   }
}

void gl3_filter_chain_text_target(struct slang_text_target *text)
{
   gl3_text_target(text);
}

void gl3_filter_chain_first_draw_away(gl3_filter_chain_t *chain,
      unsigned pass_index)
{
   /* A copy pass that was pruned still has its step */
   if (pass_index < chain->num_passes)
      gl3_chain_first_draw(chain, pass_index);
}

bool gl3_filter_chain_finalize(gl3_filter_chain_t *chain,
      gl3_filter_chain_t *beside)
{
   bool ok;
   gl3_chain_set_beside(chain, beside);
   ok = gl3_chain_finalize(chain);
   gl3_chain_set_beside(chain, NULL);
   return ok;
}

struct video_shader *gl3_filter_chain_get_preset(
      gl3_filter_chain_t *chain) { return gl3_chain_get_shader_preset(chain); }
void gl3_filter_chain_free(gl3_filter_chain_t *chain)
{
   gl3_chain_free(chain);
}

void gl3_filter_chain_free_retired(gl3_filter_chain_t *chain)
{
   gl3_chain_free(chain);
}

void gl3_filter_chain_set_shader(
      gl3_filter_chain_t *chain,
      unsigned pass,
      GLenum shader_stage,
      const uint32_t *spirv,
      size_t spirv_words)
{
   gl3_chain_set_shader(chain, pass, shader_stage, spirv, spirv_words);
}

void gl3_filter_chain_set_pass_info(
      gl3_filter_chain_t *chain,
      unsigned pass,
      const struct gl3_filter_chain_pass_info *info)
{
   gl3_chain_set_pass_info(chain, pass, *info);
}

bool gl3_filter_chain_init(gl3_filter_chain_t *chain)
{
   return gl3_chain_init(chain);
}

void gl3_filter_chain_set_passthrough(
      gl3_filter_chain_t *chain, unsigned passthrough)
{
   chain->common.passthrough = passthrough ? 1 : 0;
}

bool gl3_filter_chain_converts_viewer(const gl3_filter_chain_t *chain)
{
   unsigned i;
   if (!chain->common.viewer_colour)
      return false;
   for (i = 0; i < chain->num_passes; i++)
      if (chain->passes[i]->colour_missing)
         return false;
   return true;
}

void gl3_filter_chain_set_viewer_colour(
      gl3_filter_chain_t *chain, const float *rows)
{
   memcpy(chain->common.viewer_colour_rows, rows,
         sizeof(chain->common.viewer_colour_rows));
}

void gl3_filter_chain_set_source_hdr(
      gl3_filter_chain_t *chain, unsigned source_hdr)
{
   chain->common.source_hdr = source_hdr ? 1 : 0;
}

void gl3_filter_chain_set_input_texture(
      gl3_filter_chain_t *chain,
      const struct gl3_filter_chain_texture *texture)
{
   chain->media_history = NULL;
   chain->history_input_valid = false;
   gl3_chain_set_input_texture(chain, *texture);
}

void gl3_filter_chain_set_input_texture_history(
      gl3_filter_chain_t *chain,
      const struct gl3_filter_chain_texture *texture,
      struct gfx_media_history *history)
{
   bool same = chain->history_input_valid
         && texture->image == chain->history_input.image
         && texture->dims == chain->history_input.dims
         && texture->padded_dims == chain->history_input.padded_dims
         && texture->origin == chain->history_input.origin
         && texture->format == chain->history_input.format;
   if (!history)
   {
      gl3_filter_chain_set_input_texture(chain, texture);
      return;
   }
   gfx_media_history_begin(history, (uintptr_t)chain, same,
         !chain->require_clear && (!chain->copy_framebuffer || chain->copy_framebuffer->complete));
   /* A repeated source also reuses its normalized crop. */
   if (!(same && history->managed
            && (!chain->num_original_history || chain->history_ring.valid)
            && !gfx_media_history_needed(history, 1)
            && !chain->require_clear && chain->copy_framebuffer
            && chain->copy_framebuffer->complete
            && (chain->num_original_history
               || chain->input_texture.image == chain->copy_framebuffer->image)))
      gl3_chain_set_input_texture(chain, *texture);
   if (chain->copy_framebuffer && !chain->copy_framebuffer->complete) history->copies = 0;
   chain->history_input = *texture;
   chain->history_input_valid = true;
   chain->media_history = history;
}

bool gl3_filter_chain_reads_in_place(gl3_filter_chain_t *chain)
{
   return chain->frame_in_place;
}

void gl3_filter_chain_set_frame_count(
      gl3_filter_chain_t *chain,
      uint64_t count)
{
   gl3_chain_set_frame_count(chain, count);
}

void gl3_filter_chain_set_swap_count(
      gl3_filter_chain_t *chain,
      uint64_t count)
{
   gl3_chain_set_swap_count(chain, count);
}

void gl3_filter_chain_set_frame_direction(
      gl3_filter_chain_t *chain,
      int32_t direction)
{
   gl3_chain_set_frame_direction(chain, direction);
}

void gl3_filter_chain_set_frame_time_delta(
      gl3_filter_chain_t *chain,
      uint32_t time_delta)
{
   gl3_chain_set_frame_time_delta(chain, time_delta);
}

void gl3_filter_chain_set_hdr_parameters(
      gl3_filter_chain_t *chain, unsigned mode,
      float paper_white_nits, unsigned expand_gamut, float peak_nits)
{
   chain->common.hdr_mode         = mode;
   chain->common.paper_white_nits = paper_white_nits;
   chain->common.peak_nits        = peak_nits;
   chain->common.expand_gamut     = expand_gamut;
}

void gl3_filter_chain_set_original_fps(
      gl3_filter_chain_t *chain,
      float fps)
{
   gl3_chain_set_original_fps(chain, fps);
}

void gl3_filter_chain_set_rotation(
      gl3_filter_chain_t *chain,
      uint32_t rot)
{
   gl3_chain_set_rotation(chain, rot);
}

void gl3_filter_chain_set_core_aspect(
      gl3_filter_chain_t *chain,
      float coreaspect)
{
   gl3_chain_set_core_aspect(chain, coreaspect);
}

void gl3_filter_chain_set_core_aspect_rot(
      gl3_filter_chain_t *chain,
      float coreaspectrot)
{
   gl3_chain_set_core_aspect_rot(chain, coreaspectrot);
}

void gl3_filter_chain_set_shader_subframes(
      gl3_filter_chain_t *chain,
      uint32_t tot_subframes)
{
   gl3_chain_set_shader_subframes(chain, tot_subframes);
}

void gl3_filter_chain_set_current_shader_subframe(
      gl3_filter_chain_t *chain,
      uint32_t cur_subframe)
{
   gl3_chain_set_current_shader_subframe(chain, cur_subframe);
}

#ifdef GL3_ROLLING_SCANLINE_SIMULATION
void gl3_filter_chain_set_simulate_scanline(
      gl3_filter_chain_t *chain,
      bool simulate_scanline)
{
   gl3_chain_set_simulate_scanline(chain, simulate_scanline);
}
#endif /* GL3_ROLLING_SCANLINE_SIMULATION */

void gl3_filter_chain_set_scissor(
      gl3_filter_chain_t *chain,
      const struct gl3_viewport *scissor)
{
   struct gl3_pass *pass = chain->passes[chain->num_passes - 1];
   pass->scissor_set     = scissor != NULL;
   if (scissor)
      pass->scissor      = *scissor;
}

void gl3_filter_chain_set_frame_count_period(
      gl3_filter_chain_t *chain,
      unsigned pass,
      unsigned period)
{
   gl3_chain_set_frame_count_period(chain, pass, period);
}

void gl3_filter_chain_set_pass_name(
      gl3_filter_chain_t *chain,
      unsigned pass,
      const char *name)
{
   gl3_chain_set_pass_name(chain, pass, name);
}

void gl3_filter_chain_build_offscreen_passes(
      gl3_filter_chain_t *chain,
      const gl3_viewport *vp)
{
   gl3_chain_build_offscreen_passes(chain, *vp);
}

void gl3_filter_chain_build_viewport_pass(
      gl3_filter_chain_t *chain,
      const gl3_viewport *vp, const float *mvp)
{
   gl3_chain_build_viewport_pass(chain, *vp, mvp, false);
}

void gl3_filter_chain_build_viewport_pass_again(
      gl3_filter_chain_t *chain,
      const gl3_viewport *vp, const float *mvp)
{
   gl3_chain_build_viewport_pass(chain, *vp, mvp, true);
}

bool gl3_filter_chain_replay_ready(const gl3_filter_chain_t *chain)
{
   return chain->drawn;
}

void gl3_filter_chain_build_viewport_pass_replay(
      gl3_filter_chain_t *chain,
      const gl3_viewport *vp, const float *mvp)
{
   gl3_chain_replay_viewport_pass(chain, *vp, mvp);
}

void gl3_filter_chain_end_frame(gl3_filter_chain_t *chain)
{
   gl3_chain_end_frame(chain);
}
