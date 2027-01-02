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

#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <compat/posix_string.h>
#include <string/stdstring.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#if defined(HAVE_OPENGL) || defined(HAVE_OPENGLES)
#include <gfx/gl_capabilities.h>
#include "../common/gl2_common.h"
#include "../common/gl2_framebuffer.h"
#endif

#include "shader_glsl.h"
#include "glsl_rect.h"
#include "glsl_colour.h"
#ifdef HAVE_GL_PLANAR
#include "glsl_planar.h"
#endif
#include "../common/xmb_plastic.h"
#include "../common/music_visualizer_glsl.h"
#include "../video_shader_parse.h"
#ifdef HAVE_REWIND
#include "../../state_manager.h"
#endif
#include "../../core.h"
#include "../../retroarch.h"
#include "../../verbosity.h"
#include "../../input/input_driver.h"

#if defined(ORBIS)
#include <encodings/xxh64.h>
#endif

#if defined(VITA)
#include <psp2/kernel/threadmgr/thread.h>
#include <psp2/power.h>
#endif

#define PREV_TEXTURES (GFX_MAX_TEXTURES - 1)

/* Cache the VBO. */
struct cache_vbo
{
   GLuint vbo_primary;
   GLuint vbo_secondary;
   size_t len_primary;
   size_t len_secondary;
   size_t cap_primary;
   size_t cap_secondary;
   GLfloat *buffer_primary;
   GLfloat *buffer_secondary;
};

struct shader_program_glsl_data
{
   GLuint vprg;
   GLuint fprg;

   GLuint id;
};

struct glsl_attrib
{
   GLint loc;
   GLsizei size;
   GLsizei offset;
};

struct shader_uniforms_frame
{
   int texture;
   int input_size;
   int texture_size;
   int tex_coord;
};

/* A #pragma parameter a program reads */
struct glsl_param_loc
{
   GLint loc;
   unsigned idx;
};

struct shader_uniforms
{
#if defined(VITA)
   int time;
#endif
   int mvp;
   int tex_coord;
   int vertex_coord;
   int color;
   int lut_tex_coord;

   int input_size;
   int output_size;
   int texture_size;
   int final_vp_size;

   int frame_count;
   int swap_count;
   int frame_direction;
   int frame_time_delta;
   float original_fps;
   /* Use int for maximal compatibility despite other drivers using uint. */
   int rotation;

   float core_aspect;
   float core_aspect_rot;

   int gyroscope;
   int accelerometer;
   int accelerometer_rest;

   int lut_texture[GFX_MAX_TEXTURES];
   unsigned frame_count_mod;

   struct shader_uniforms_frame orig;
   struct shader_uniforms_frame feedback;
   struct shader_uniforms_frame pass[GFX_MAX_SHADERS];
   struct shader_uniforms_frame prev[PREV_TEXTURES];

   /* The parameters this program reads, looked up once; NULL with a
    * count when they could not be kept and are looked up each frame */
   struct glsl_param_loc *params;
   unsigned num_params;
};

static const char *glsl_prefixes[] = {
   "",
   "ruby",
};

#if defined(VITA)
#include "../drivers/gl_cg_shaders/opaque.cg.vert.h"
#include "../drivers/gl_cg_shaders/opaque.cg.frag.h"
#include "../drivers/gl_cg_shaders/alpha_blend.cg.vert.h"
#include "../drivers/gl_cg_shaders/alpha_blend.cg.frag.h"


#else
#include "../drivers/gl2_glsl_shaders/opaque.glsl.vert.h"
#include "../drivers/gl2_glsl_shaders/opaque.glsl.frag.h"
#include "../drivers/gl3_glsl_shaders/opaque.glsl.vert.h"
#include "../drivers/gl3_glsl_shaders/opaque.glsl.frag.h"
#include "../drivers/gl2_glsl_shaders/opaque_fixed_function.glsl.vert.h"
#include "../drivers/gl2_glsl_shaders/opaque_fixed_function.glsl.frag.h"
#include "../drivers/gl2_glsl_shaders/alpha_blend.glsl.vert.h"
#include "../drivers/gl2_glsl_shaders/alpha_blend.glsl.frag.h"
#include "../drivers/gl3_glsl_shaders/alpha_blend.glsl.vert.h"
#include "../drivers/gl3_glsl_shaders/alpha_blend.glsl.frag.h"

#endif

/* A pass rewritten to read the frame where it lies (glsl_rect.h) */
struct glsl_in_place_pass
{
   struct shader_program_glsl_data prg;
   struct shader_uniforms uni;
   /* RECT, CLAMP and TEXELS */
   GLint loc[3];
   /* Its program's index: 1 for the first pass */
   unsigned idx;
};

/* The passes that read the frame - the first, and those reading the
 * original - rewritten for the views of a hardware frame */
struct glsl_in_place
{
   struct glsl_in_place_pass *pass;
   unsigned count;
   /* 1 + the glsl_rect_mode last tried, 0 none */
   unsigned key;
   enum glsl_rect_mode mode;
   bool ok;
   /* In prg[] and uniforms[], the passes' own here */
   bool swapped;
};

#ifdef HAVE_GL_PLANAR
struct glsl_planar_state
{
   struct glsl_in_place_pass *pass;
   GLint (*loc)[6];
   GLint binding[3], sampler[3], active;
   unsigned count, unit;
   unsigned next, made;  /* passes looked at, and those rewritten */
   bool sampler_objects;
   bool ready;
};
#endif

struct glsl_mesh_program
{
   GLuint id;
   GLint mvp, tint, music, view, attr[3];
   bool failed;
};

typedef struct glsl_shader_data
{
   char alias_define[1024];
   GLint attribs_elems[32 * PREV_TEXTURES + 2 + 4 + GFX_MAX_SHADERS];
   unsigned attribs_index;
   unsigned media_source_dims;
   float media_source_aspect;
   uint8_t rotation_override; /* 0: none, 1..4: rot + 1 */
   unsigned active_idx;
   GLuint mvp_program;
   GLuint lut_textures[GFX_MAX_TEXTURES];
   math_matrix_4x4 last_mvp;
   struct shader_uniforms uniforms[VIDEO_SHADER_PROGRAM_COUNT];
   struct cache_vbo vbo[VIDEO_SHADER_PROGRAM_COUNT];
   struct shader_program_glsl_data prg[VIDEO_SHADER_PROGRAM_COUNT];
   struct video_shader *shader;
   /* Staging for set_coords on draws of more than four vertices (font
    * runs, the menu ribbon), grown on demand and kept for the shader's
    * lifetime; it was malloc'd and freed on every such draw. */
   GLfloat *coord_scratch;
   size_t   coord_scratch_cap;
   /* gfx_display meshes: made the first time one is drawn, and not
    * tried again once it could not be */
   struct glsl_mesh_program mesh, music_mesh;
   uint8_t plastic_tried;
   struct glsl_in_place in_place;
   /* Private viewer programs, for HDR pictures and for a movie's planes:
    * compiled a pass a draw from the first one drawn, or with the preset
    * where the last one drew some (GLSL_MEDIA_*). */
   unsigned media_ahead;
   struct glsl_in_place viewer;
   struct glsl_in_place_pass *viewer_pass[VIDEO_SHADER_PROGRAM_COUNT];
   unsigned viewer_next;
   bool viewer_tried;
   bool viewer_active;
#ifdef HAVE_GL_PLANAR
   struct glsl_planar_state *planar;
   bool planar_tried;
   bool planar_counted;
   uint8_t planar_reads[GFX_MAX_SHADERS]; /* of the movie, by each pass */
   bool planar_active;
#endif
   /* Compiling something that may fail, with the copy to fall back on */
   bool quiet;
   /* Counted once in the input driver's shader sensor readers */
   bool reads_sensors;
   /* shader is a screen's own preset, lent: only read. Its passes' text
    * is kept in lent_source. */
   bool lent;
   char *lent_source[GFX_MAX_SHADERS];
} glsl_shader_data_t;

/* Select immutable program metadata by borrow, without swapping its arrays
 * into the core chain for each viewer draw. */
static INLINE const struct glsl_in_place_pass *gl_glsl_variant(
      const glsl_shader_data_t *glsl, unsigned index)
{
#ifdef HAVE_GL_PLANAR
   if (glsl->planar_active && index && index <= glsl->planar->count
         && glsl->planar->pass[index - 1].prg.id)
      return &glsl->planar->pass[index - 1];
#endif
   return glsl->viewer_active ? glsl->viewer_pass[index] : NULL;
}

static const struct shader_program_glsl_data *gl_glsl_program(
      const glsl_shader_data_t *glsl, unsigned index)
{
   const struct glsl_in_place_pass *pass = gl_glsl_variant(glsl, index);
   return pass ? &pass->prg : &glsl->prg[index];
}

static const struct shader_uniforms *gl_glsl_uniforms(
      const glsl_shader_data_t *glsl, unsigned index)
{
   const struct glsl_in_place_pass *pass = gl_glsl_variant(glsl, index);
   return pass ? &pass->uni : &glsl->uniforms[index];
}

/* Pass @i's vertex and fragment text: a lent preset's are kept here */
static const char *gl_glsl_pass_vertex(const glsl_shader_data_t *glsl,
      unsigned i)
{
   return glsl->lent ? glsl->lent_source[i]
      : glsl->shader->pass[i].source.string.vertex;
}

static const char *gl_glsl_pass_fragment(const glsl_shader_data_t *glsl,
      unsigned i)
{
   const struct video_shader_pass *pass = &glsl->shader->pass[i];
   if (glsl->lent)
      return glsl->lent_source[i];
   /* A file is both stages */
   return pass->source.string.fragment
      ? pass->source.string.fragment : pass->source.string.vertex;
}

/* A lent preset's passes are modern, as a preset this loads is made */
static bool gl_glsl_modern(const glsl_shader_data_t *glsl)
{
   return glsl->lent || (glsl->shader->flags & SHDR_FLAG_MODERN);
}

static void gl_glsl_in_place_free(glsl_shader_data_t *glsl);
static void gl_glsl_viewer_prepare(glsl_shader_data_t *glsl);
static void gl_glsl_viewer_free(glsl_shader_data_t *glsl);
#ifdef HAVE_GL_PLANAR
static void gl_glsl_planar_prepare(glsl_shader_data_t *glsl);
static void gl_glsl_planar_free(glsl_shader_data_t *glsl);
#endif

/* A gfx_display mesh vertex: three floats, then texture coordinates and
 * colour as normalised integers the vertex fetch widens */
static const char *stock_music_fragment_core = "#version 130\n" GLSL(
   in vec2 tex_coord; in vec4 color; out vec4 FragColor;
   void main() { if(any(greaterThan(abs(tex_coord),vec2(1.0)))) discard; FragColor=color; }
);

static const char *stock_vertex_mesh_legacy = GLSL(
   attribute vec3 VertexCoord;
   attribute vec2 TexCoord;
   attribute vec4 Color;
   uniform mat4 MVPMatrix;
   uniform vec4 Tint;
   varying vec2 tex_coord;
   varying vec4 color;

   void main() {
      gl_Position = MVPMatrix * vec4(VertexCoord, 1.0);
      tex_coord   = TexCoord;
      color       = Color * Tint;
   }
);

static const char *stock_fragment_mesh_legacy = GLSL(
   uniform sampler2D Texture;
   varying vec2 tex_coord;
   varying vec4 color;

   void main() {
      gl_FragColor = color * texture2D(Texture, tex_coord);
   }
);

static const char *stock_vertex_mesh_core = GLSL(
   in vec3 VertexCoord;
   in vec2 TexCoord;
   in vec4 Color;
   uniform mat4 MVPMatrix;
   uniform vec4 Tint;
   out vec2 tex_coord;
   out vec4 color;

   void main() {
      gl_Position = MVPMatrix * vec4(VertexCoord, 1.0);
      tex_coord   = TexCoord;
      color       = Color * Tint;
   }
);

static const char *stock_fragment_mesh_core = GLSL(
   uniform sampler2D Texture;
   in vec2 tex_coord;
   in vec4 color;
   out vec4 FragColor;

   void main() {
      FragColor = color * texture(Texture, tex_coord);
   }
);

/* TODO/FIXME - static globals */
static bool glsl_core;
static bool glsl_viewer_hdr;
#define GLSL_MEDIA_HDR    1
#define GLSL_MEDIA_PLANES 2
/* What was drawn since the last preset was loaded */
static unsigned glsl_media_used;
/* A movie last drawn from its planes: its size and the size shown at */
static unsigned glsl_media_dims[2];
static unsigned glsl_major;
static unsigned glsl_minor;

static GLint gl_glsl_get_uniform(glsl_shader_data_t *glsl,
      GLuint prog, const char *base)
{
   unsigned i;
   GLint loc;
   char buf[80];
   size_t _len = strlcpy(buf, glsl->shader->prefix, sizeof(buf));
   strlcpy(buf + _len, base, sizeof(buf) - _len);
   if ((loc = glGetUniformLocation(prog, buf)) >= 0)
      return loc;

   for (i = 0; i < ARRAY_SIZE(glsl_prefixes); i++)
   {
      buf[0] = '\0';
      _len = strlcpy(buf, glsl_prefixes[i], sizeof(buf));
      strlcpy(buf + _len, base, sizeof(buf) - _len);
      if ((loc = glGetUniformLocation(prog, buf)) >= 0)
         return loc;
   }

   return -1;
}

static GLint gl_glsl_get_attrib(glsl_shader_data_t *glsl,
      GLuint prog, const char *base)
{
   unsigned i;
   GLint loc;
   char buf[80];
   size_t _len = strlcpy(buf, glsl->shader->prefix, sizeof(buf));
   strlcpy(buf + _len, base, sizeof(buf) - _len);
   if ((loc = glGetUniformLocation(prog, buf)) >= 0)
      return loc;

   for (i = 0; i < ARRAY_SIZE(glsl_prefixes); i++)
   {
      _len = strlcpy(buf, glsl_prefixes[i], sizeof(buf));
      strlcpy(buf + _len, base, sizeof(buf) - _len);
      if ((loc = glGetAttribLocation(prog, buf)) >= 0)
         return loc;
   }

   return -1;
}

static void gl_glsl_print_shader_log(GLuint obj)
{
   char *info_log = NULL;
   GLint max_len, info_len = 0;

   glGetShaderiv(obj, GL_INFO_LOG_LENGTH, &max_len);

   if (max_len == 0)
      return;

   info_log = (char*)malloc(max_len);
   if (!info_log)
      return;

   glGetShaderInfoLog(obj, max_len, &info_len, info_log);

   if (info_len > 0)
      RARCH_LOG("[GLSL] Shader log: %s.\n", info_log);

   free(info_log);
}

static void gl_glsl_print_linker_log(GLuint obj)
{
   char *info_log = NULL;
   GLint max_len, info_len = 0;

   glGetProgramiv(obj, GL_INFO_LOG_LENGTH, &max_len);

   if (max_len == 0)
      return;

   info_log = (char*)malloc(max_len);
   if (!info_log)
      return;

   glGetProgramInfoLog(obj, max_len, &info_len, info_log);

   if (info_len > 0)
      RARCH_LOG("[GLSL] Linker log: %s.\n", info_log);

   free(info_log);
}

#if defined(ORBIS)
static uint64_t gl_glsl_hash_shader(
      const char **source, const int source_length)
{
   int           n;
   xxh64_state_t state;

   xxh64_reset(&state, 0xAABBCCDDu);
   for (n = 0; n < source_length; n++)
      xxh64_update(&state, source[n], strlen(source[n]));
   return xxh64_digest(&state);
}

/* The shader binary stored under @hash, if there is one */
static bool gl_glsl_load_binary_shader(GLuint shader, uint64_t hash)
{
   GLint status;
   char key[32];
   video_shader_cache_view_t view;

   snprintf(key, sizeof(key), "%lx", (unsigned long)hash);
   if (!video_shader_cache_map(VIDEO_SHADER_CACHE_ORBIS_BINARY, key, &view))
      return false;
   if (view.len > 0x7fffffff)
   {
      video_shader_cache_unmap(&view);
      return false;
   }
   glShaderBinary(1, &shader, 2, view.data, (GLsizei)view.len);
   video_shader_cache_unmap(&view);
   glGetShaderiv(shader, GL_COMPILE_STATUS, &status);
   return status == GL_TRUE;
}
#endif

static bool gl_glsl_compile_shader(glsl_shader_data_t *glsl,
      GLuint shader,
      const char *define, const char *program)
{
   GLint status;
   const char *source[4];
   char version[32];
   const char *existing_version = strstr(program, "#version");

   version[0]                   = '\0';

   if (existing_version)
   {
      const char* version_extra = "";
      unsigned version_no       = (unsigned)
         strtoul(existing_version + 8, (char**)&program, 10);

#ifdef HAVE_OPENGLES
      if (gl_check_capability(GL_CAPS_GLES3_SUPPORTED))
      {
         if (version_no >= 130 && version_no < 330)
         {
            version_extra = " es";
            version_no    = 300;
         }
         else if (version_no == 330)
         {
            version_extra = " es";
            version_no    = 310;
         }
         else if (version_no > 330)
         {
            version_extra = " es";
            version_no    = 320;
         }
         else version_no  = 100;
      }
      /* Avoid versions that definitely aren't supported. */
      else version_no     = 100;
#endif
      snprintf(version,
            sizeof(version), "#version %u%s\n", version_no, version_extra);
      RARCH_LOG("[GLSL] Using GLSL version %u%s.\n", version_no, version_extra);
   }
   else if (glsl_core)
   {
      unsigned version_no = 0;
#ifdef HAVE_OPENGLES
      /* glsl_core (the glcore/gl3 driver) uses modern in/out stock
       * shaders.  On GLES a desktop "#version 130" is rejected outright
       * ("GLSL 1.30 is not supported"), which broke every GLSL shader on
       * the glcore driver; emit an "... es" version instead, mirroring
       * the user-shader mapping above. */
      if (gl_check_capability(GL_CAPS_GLES3_SUPPORTED))
      {
         unsigned gl_ver = glsl_major * 100 + glsl_minor * 10;
         if      (gl_ver >= 320)
            version_no = 320;
         else if (gl_ver >= 310)
            version_no = 310;
         else
            version_no = 300;
         snprintf(version, sizeof(version), "#version %u es\n", version_no);
         RARCH_LOG("[GLSL] Using GLSL version %u es.\n", version_no);
      }
      else
      {
         snprintf(version, sizeof(version), "#version 100\n");
         RARCH_LOG("[GLSL] Using GLSL version 100.\n");
      }
#else
      unsigned gl_ver     = glsl_major * 100 + glsl_minor * 10;

      if (gl_ver >= 300)
         version_no = 130;
      else if (gl_ver >= 210)
         version_no = 120;
      else
         version_no = 110;

      snprintf(version, sizeof(version), "#version %u\n", version_no);
      RARCH_LOG("[GLSL] Using GLSL version %u.\n", version_no);
#endif
   }

   source[0] = version;
   source[1] = define;
   source[2] = glsl->alias_define;
   source[3] = program;

#if defined(ORBIS)
   if (gl_glsl_load_binary_shader(shader,
            gl_glsl_hash_shader(source, ARRAY_SIZE(source))))
      return true;
#endif

   glShaderSource(shader, ARRAY_SIZE(source), source, NULL);
   glCompileShader(shader);

   glGetShaderiv(shader, GL_COMPILE_STATUS, &status);
   if (!glsl->quiet)
      gl_glsl_print_shader_log(shader);

   return status == GL_TRUE;
}

static bool gl_glsl_link_program(GLuint prog, bool quiet)
{
   GLint status;

   glLinkProgram(prog);

   glGetProgramiv(prog, GL_LINK_STATUS, &status);
   if (!quiet)
      gl_glsl_print_linker_log(prog);

   if (status != GL_TRUE)
      return false;

   glUseProgram(prog);
   return true;
}

static bool gl_glsl_compile_program(
      void *data,
      unsigned idx,
      void *program_data,
      struct shader_program_info *program_info)
{
   glsl_shader_data_t                 *glsl = (glsl_shader_data_t*)data;
   struct shader_program_glsl_data *program =
      (struct shader_program_glsl_data*)program_data;
   GLuint prog                              = glCreateProgram();

   if (!program)
      program = &glsl->prg[idx];

   if (!prog)
      goto error;

   if (program_info->vertex)
   {
      RARCH_LOG("[GLSL] Found GLSL vertex shader.\n");
      program->vprg = glCreateShader(GL_VERTEX_SHADER);

      if (!gl_glsl_compile_shader(
               glsl,
               program->vprg,
               "#define VERTEX\n#define PARAMETER_UNIFORM\n#define _HAS_ORIGINALASPECT_UNIFORMS\n#define _HAS_FRAMETIME_UNIFORMS\n#define _HAS_SENSOR_UNIFORMS\n#define _HAS_SWAPCOUNT_UNIFORM\n",
               program_info->vertex))
      {
         if (!glsl->quiet)
            RARCH_ERR("[GLSL] Failed to compile vertex shader #%u.\n", idx);
         goto error;
      }

      glAttachShader(prog, program->vprg);
   }

   if (program_info->fragment)
   {
      RARCH_LOG("[GLSL] Found GLSL fragment shader.\n");
      program->fprg = glCreateShader(GL_FRAGMENT_SHADER);
      if (!gl_glsl_compile_shader(glsl, program->fprg,
               "#define FRAGMENT\n#define PARAMETER_UNIFORM\n#define _HAS_ORIGINALASPECT_UNIFORMS\n#define _HAS_FRAMETIME_UNIFORMS\n#define _HAS_SENSOR_UNIFORMS\n#define _HAS_SWAPCOUNT_UNIFORM\n",
               program_info->fragment))
      {
         if (!glsl->quiet)
            RARCH_ERR("[GLSL] Failed to compile fragment shader #%u.\n", idx);
         goto error;
      }

      glAttachShader(prog, program->fprg);
   }

   if (program_info->vertex || program_info->fragment)
   {
      RARCH_LOG("[GLSL] Linking GLSL program.\n");
      if (!gl_glsl_link_program(prog, glsl->quiet))
         goto error;

      /* Clean up dead memory. We're not going to relink the program.
       * Detaching first seems to kill some mobile drivers
       * (according to the intertubes anyways). */
      if (program->vprg)
         glDeleteShader(program->vprg);
      if (program->fprg)
         glDeleteShader(program->fprg);
      program->vprg = 0;
      program->fprg = 0;

      glUseProgram(prog);
#if defined(VITA)
      glUniform1i(gl_glsl_get_uniform(glsl, prog, "vTexture"), 0);
#else
      glUniform1i(gl_glsl_get_uniform(glsl, prog, "Texture"), 0);
#endif
      glUseProgram(0);
   }

   program->id = prog;

   return true;

error:
   if (!glsl->quiet)
      RARCH_ERR("[GLSL] Failed to link program #%u.\n", idx);
   if (prog)
      glDeleteProgram(prog);
   if (program->vprg)
      glDeleteShader(program->vprg);
   if (program->fprg)
      glDeleteShader(program->fprg);
   program->vprg = 0;
   program->fprg = 0;
   program->id   = 0;
   return false;
}

static void gl_glsl_strip_parameter_pragmas(char *source, const char *str)
{
   /* #pragma parameter lines tend to have " characters in them,
    * which is not legal GLSL. */
   char *s = strstr(source, str);

   while (s)
   {
      /* #pragmas have to be on a single line,
       * so we can just replace the entire line with spaces. */
      while (*s != '\0' && *s != '\n')
         *s++ = ' ';
      s = strstr(s, str);
   }
}

/* The source at @path into *@out, the caller's to free: from @files, or
 * read where that does not have it */
static bool gl_glsl_load_source_path(const char *path, void *files,
      char **out)
{
   size_t size      = 0;
   int64_t len      = 0;
   const char *held = video_shader_files_text(files, path, &size);

   if (held && size)
   {
      if (!(*out = (char*)malloc(size + 1)))
         return false;
      memcpy(*out, held, size + 1);
   }
   else if (!video_shader_source_read(path, out, &len) || len <= 0)
      return false;

   gl_glsl_strip_parameter_pragmas(*out, "#pragma parameter");
   return true;
}

static bool gl_glsl_compile_pass(glsl_shader_data_t *glsl, unsigned i,
      void *files)
{
   struct shader_program_info shader_prog_info;
   const char *vertex             = NULL;
   const char *fragment           = NULL;
   struct video_shader_pass *pass = (struct video_shader_pass*)
      &glsl->shader->pass[i];

   if (!pass)
      return true;

   /* If we load from GLSLP (preset),
    * load the file here.
    */
   if (     (glsl->lent || *pass->source.path)
         && !gl_glsl_load_source_path(pass->source.path, files, glsl->lent
            ? &glsl->lent_source[i] : &pass->source.string.vertex))
   {
      RARCH_ERR("[GLSL] Failed to load GLSL shader: %s.\n",
            pass->source.path);
      return false;
   }

   vertex                    = gl_glsl_pass_vertex(glsl, i);
   fragment                  = gl_glsl_pass_fragment(glsl, i);

   shader_prog_info.vertex   = vertex;
   shader_prog_info.fragment = fragment;
   shader_prog_info.is_file  = false;

   if (!gl_glsl_compile_program(glsl, i,
         &glsl->prg[i + 1],
         &shader_prog_info))
   {
      RARCH_ERR("[GLSL] Failed to create GL program #%u.\n", i);
      return false;
   }

   return true;
}

static void gl_glsl_reset_attrib(glsl_shader_data_t *glsl)
{
   unsigned i;
   for (i = 0; i < glsl->attribs_index; i++)
      glDisableVertexAttribArray(glsl->attribs_elems[i]);
   glsl->attribs_index = 0;
}

/* Coords change from one draw to the next (each font flush, each menu
 * quad), so the buffer is re-specified many times a frame: GL_STREAM_DRAW
 * says so, and lets the driver keep it where the CPU writes it cheaply. */
static void gl_glsl_set_vbo(glsl_shader_data_t *glsl,
      GLfloat **buffer, size_t *buffer_elems, size_t *capacity,
      const GLfloat *data, size_t elems)
{
   /* A short draw changes the comparison length, not the allocation. */
   if (elems > *capacity)
   {
      GLfloat *new_buffer = (GLfloat*)
         realloc(*buffer, elems * sizeof(GLfloat));

      /* The buffer is only a copy of what was last uploaded, so that an
       * identical set of coords can skip the upload next time. Upload
       * straight from the caller's data and leave the existing
       * allocation - realloc keeps it on failure - marked empty, so the
       * comparison in gl_glsl_set_attribs cannot read it and the next
       * call retries the grow. */
      if (!new_buffer)
      {
         glBufferData(GL_ARRAY_BUFFER, elems * sizeof(GLfloat),
               data, GL_STREAM_DRAW);
         *buffer_elems = 0;
         return;
      }

      *buffer   = new_buffer;
      *capacity = elems;
   }

   /* For long draws the packed coordinates are already in owned
    * storage. Trade equal-sized buffers without shrinking scratch
    * or moving an oversized cache between shader programs. */
   if (data == glsl->coord_scratch
         && *capacity * sizeof(GLfloat) == glsl->coord_scratch_cap)
   {
      GLfloat *previous = *buffer;
      *buffer = glsl->coord_scratch;
      glsl->coord_scratch = previous;
   }
   else
      memcpy(*buffer, data, elems * sizeof(GLfloat));
   glBufferData(GL_ARRAY_BUFFER, elems * sizeof(GLfloat),
         data, GL_STREAM_DRAW);
   *buffer_elems = elems;
}

static INLINE void gl_glsl_set_attribs(glsl_shader_data_t *glsl,
      GLuint vbo,
      GLfloat **buffer, size_t *buffer_elems, size_t *capacity,
      const GLfloat *data, size_t elems,
      const struct glsl_attrib *attrs, size_t num_attrs)
{
   size_t i;

   glBindBuffer(GL_ARRAY_BUFFER, vbo);

   if (elems != *buffer_elems ||
         memcmp(data, *buffer, elems * sizeof(GLfloat)))
      gl_glsl_set_vbo(glsl, buffer, buffer_elems, capacity, data, elems);

   for (i = 0; i < num_attrs; i++)
   {
      if (glsl->attribs_index < ARRAY_SIZE(glsl->attribs_elems))
      {
         GLint loc = attrs[i].loc;

         glEnableVertexAttribArray(loc);
         glVertexAttribPointer(loc, attrs[i].size, GL_FLOAT, GL_FALSE, 0,
               (const GLvoid*)(uintptr_t)attrs[i].offset);
         glsl->attribs_elems[glsl->attribs_index++] = loc;
      }
      else
         RARCH_WARN("[GLSL] Attrib array buffer was overflown.\n");
   }

   glBindBuffer(GL_ARRAY_BUFFER, 0);
}

static void gl_glsl_clear_uniforms_frame(
      struct shader_uniforms_frame *frame)
{
   frame->texture      = -1;
   frame->texture_size = -1;
   frame->input_size   = -1;
   frame->tex_coord    = -1;
}

static void gl_glsl_find_uniforms_frame(glsl_shader_data_t *glsl,
      GLuint prog,
      struct shader_uniforms_frame *frame, const char *base)
{
   char uni[64];
   size_t _len = strlcpy(uni, base, sizeof(uni));

   if (frame->texture < 0)
   {
      strlcpy_lit(uni + _len, "Texture", sizeof(uni) - _len);
      frame->texture = gl_glsl_get_uniform(glsl, prog, uni);
   }

   if (frame->tex_coord < 0)
   {
      strlcpy_lit(uni + _len, "TexCoord", sizeof(uni) - _len);
      frame->tex_coord = gl_glsl_get_attrib(glsl, prog, uni);
   }

   if (frame->input_size < 0)
   {
      strlcpy_lit(uni + _len, "InputSize",   sizeof(uni) - _len);
      frame->input_size = gl_glsl_get_uniform(glsl, prog, uni);
   }

   if (frame->texture_size < 0)
   {
      strlcpy_lit(uni + _len, "TextureSize", sizeof(uni) - _len);
      frame->texture_size = gl_glsl_get_uniform(glsl, prog, uni);
   }

}

static void gl_glsl_find_params(const glsl_shader_data_t *glsl,
      GLuint prog, struct shader_uniforms *uni)
{
   unsigned i, n = 0;
   const struct video_shader_parameter *param = glsl->shader->parameters;
   for (i = 0; i < glsl->shader->num_parameters; i++)
      if (glGetUniformLocation(prog, param[i].id) >= 0)
         n++;
   uni->params     = NULL;
   uni->num_params = n;
   if (!n || !(uni->params = (struct glsl_param_loc*)
            malloc(n * sizeof(*uni->params))))
      return;
   for (i = 0, n = 0; i < glsl->shader->num_parameters
         && n < uni->num_params; i++)
   {
      GLint loc = glGetUniformLocation(prog, param[i].id);
      if (loc >= 0)
      {
         uni->params[n].loc = loc;
         uni->params[n].idx = i;
         n++;
      }
   }
   uni->num_params = n;
}

static void gl_glsl_params_free(struct shader_uniforms *uni)
{
   free(uni->params);
   uni->params     = NULL;
   uni->num_params = 0;
}

/* Programs past the first that share its uniforms are aliases of it */
static void gl_glsl_uniforms_free(glsl_shader_data_t *glsl)
{
   unsigned i;
   for (i = 1; i < VIDEO_SHADER_PROGRAM_COUNT; i++)
      if (glsl->uniforms[i].params != glsl->uniforms[0].params)
         gl_glsl_params_free(&glsl->uniforms[i]);
   gl_glsl_params_free(&glsl->uniforms[0]);
}

/* The bound program @prog's parameters */
static void gl_glsl_set_parameters(const glsl_shader_data_t *glsl,
      GLuint prog, const struct shader_uniforms *uni)
{
   unsigned i;
   const struct video_shader_parameter *param = glsl->shader->parameters;
   if (uni->params)
      for (i = 0; i < uni->num_params; i++)
         glUniform1f(uni->params[i].loc,
               video_shader_param_get(&param[uni->params[i].idx]));
   else if (uni->num_params)
      for (i = 0; i < glsl->shader->num_parameters; i++)
         glUniform1f(glGetUniformLocation(prog, param[i].id),
               video_shader_param_get(&param[i]));
}

static void gl_glsl_find_uniforms(glsl_shader_data_t *glsl,
      unsigned pass, GLuint prog,
      struct shader_uniforms *uni)
{
   unsigned i;
   char frame_base[64];

   frame_base[0] = '\0';

   glUseProgram(prog);

#if defined(VITA)
   uni->time             = gl_glsl_get_uniform(glsl, prog, "Time");
#endif

   uni->mvp              = gl_glsl_get_uniform(glsl, prog, "MVPMatrix");
   uni->tex_coord        = gl_glsl_get_attrib(glsl, prog, "TexCoord");
   uni->vertex_coord     = gl_glsl_get_attrib(glsl, prog, "VertexCoord");
   uni->color            = gl_glsl_get_attrib(glsl, prog, "Color");
   uni->lut_tex_coord    = gl_glsl_get_attrib(glsl, prog, "LUTTexCoord");

   uni->input_size       = gl_glsl_get_uniform(glsl, prog, "InputSize");
   uni->output_size      = gl_glsl_get_uniform(glsl, prog, "OutputSize");
   uni->texture_size     = gl_glsl_get_uniform(glsl, prog, "TextureSize");
   uni->final_vp_size    = gl_glsl_get_uniform(glsl, prog, "FinalViewportSize");

   uni->frame_count      = gl_glsl_get_uniform(glsl, prog, "FrameCount");
   uni->swap_count       = gl_glsl_get_uniform(glsl, prog, "SwapCount");
   uni->frame_direction  = gl_glsl_get_uniform(glsl, prog, "FrameDirection");
   uni->frame_time_delta = gl_glsl_get_uniform(glsl, prog, "FrameTimeDelta");
   uni->original_fps         = gl_glsl_get_uniform(glsl, prog, "OriginalFPS");
   uni->rotation         = gl_glsl_get_uniform(glsl, prog, "Rotation");
   uni->core_aspect      = gl_glsl_get_uniform(glsl, prog, "OriginalAspect");
   uni->core_aspect_rot  = gl_glsl_get_uniform(glsl, prog, "OriginalAspectRotated");

   uni->gyroscope             = gl_glsl_get_uniform(glsl, prog, "Gyroscope");
   uni->accelerometer         = gl_glsl_get_uniform(glsl, prog, "Accelerometer");
   uni->accelerometer_rest    = gl_glsl_get_uniform(glsl, prog, "AccelerometerRest");

   if (     !glsl->reads_sensors
         && (   uni->gyroscope >= 0
             || uni->accelerometer >= 0
             || uni->accelerometer_rest >= 0))
   {
      glsl->reads_sensors = true;
      input_driver_shader_sensors_ref();
   }

   for (i = 0; i < glsl->shader->luts; i++)
      uni->lut_texture[i] = glGetUniformLocation(prog, glsl->shader->lut[i].id);

   gl_glsl_clear_uniforms_frame(&uni->orig);
   gl_glsl_find_uniforms_frame(glsl, prog, &uni->orig, "Orig");
   gl_glsl_clear_uniforms_frame(&uni->feedback);
   gl_glsl_find_uniforms_frame(glsl, prog, &uni->feedback, "Feedback");

   if (pass > 1)
   {
      snprintf(frame_base, sizeof(frame_base), "PassPrev%u", pass);
      gl_glsl_find_uniforms_frame(glsl, prog, &uni->orig, frame_base);
   }

   for (i = 0; i + 1 < pass; i++)
   {
      snprintf(frame_base, sizeof(frame_base), "Pass%u", i + 1);
      gl_glsl_clear_uniforms_frame(&uni->pass[i]);
      gl_glsl_find_uniforms_frame(glsl, prog, &uni->pass[i], frame_base);
      snprintf(frame_base, sizeof(frame_base), "PassPrev%u", pass - (i + 1));
      gl_glsl_find_uniforms_frame(glsl, prog, &uni->pass[i], frame_base);

      if (*glsl->shader->pass[i].alias)
         gl_glsl_find_uniforms_frame(glsl, prog, &uni->pass[i], glsl->shader->pass[i].alias);
   }

   gl_glsl_clear_uniforms_frame(&uni->prev[0]);
   gl_glsl_find_uniforms_frame(glsl, prog, &uni->prev[0], "Prev");
   for (i = 1; i < PREV_TEXTURES; i++)
   {
      snprintf(frame_base, sizeof(frame_base), "Prev%u", i);
      gl_glsl_clear_uniforms_frame(&uni->prev[i]);
      gl_glsl_find_uniforms_frame(glsl, prog, &uni->prev[i], frame_base);
   }

   gl_glsl_find_params(glsl, prog, uni);

   glUseProgram(0);
}

static void gl_glsl_deinit_shader(glsl_shader_data_t *glsl)
{
   unsigned i;

   if (!glsl || !glsl->shader)
      return;

   if (glsl->lent)
   {
      for (i = 0; i < GFX_MAX_SHADERS; i++)
      {
         free(glsl->lent_source[i]);
         glsl->lent_source[i] = NULL;
      }
      glsl->shader = NULL;
      return;
   }

   for (i = 0; i < glsl->shader->passes; i++)
   {
      free(glsl->shader->pass[i].source.string.vertex);
      free(glsl->shader->pass[i].source.string.fragment);
   }

   free(glsl->shader);
   glsl->shader = NULL;
}

static void gl_glsl_destroy_resources(glsl_shader_data_t *glsl)
{
   unsigned i;

   if (!glsl)
      return;

   if (glsl->reads_sensors)
   {
      glsl->reads_sensors = false;
      input_driver_shader_sensors_unref();
   }

   glsl->mvp_program = 0;

   glUseProgram(0);

   if (glsl->mesh.id) glDeleteProgram(glsl->mesh.id);
   if (glsl->music_mesh.id) glDeleteProgram(glsl->music_mesh.id);
   memset(&glsl->mesh, 0, sizeof(glsl->mesh));
   memset(&glsl->music_mesh, 0, sizeof(glsl->music_mesh));

   /* Delete slot zero last so aliases still match its ID. */
   for (i = VIDEO_SHADER_PROGRAM_COUNT; i-- > 0; )
   {
      if (glsl->prg[i].id == 0 || (i && glsl->prg[i].id == glsl->prg[0].id))
         continue;
      if (!glIsProgram(glsl->prg[i].id))
         continue;

      glDeleteProgram(glsl->prg[i].id);
      glsl->prg[i].id = 0;
   }

   if (glsl->shader && glsl->shader->luts)
      glDeleteTextures(glsl->shader->luts, glsl->lut_textures);

   /* The rewritten passes, or the passes themselves while those are
    * swapped in */
   gl_glsl_in_place_free(glsl);
   gl_glsl_viewer_free(glsl);
#ifdef HAVE_GL_PLANAR
   gl_glsl_planar_free(glsl);
#endif

   gl_glsl_uniforms_free(glsl);
   memset(glsl->prg, 0, sizeof(glsl->prg));
   memset(glsl->uniforms, 0, sizeof(glsl->uniforms));
   glsl->active_idx         = 0;
   glsl->plastic_tried      = false;

   gl_glsl_deinit_shader(glsl);

   gl_glsl_reset_attrib(glsl);

   for (i = 0; i < VIDEO_SHADER_PROGRAM_COUNT; i++)
   {
      if (glsl->vbo[i].vbo_primary)
         glDeleteBuffers(1, &glsl->vbo[i].vbo_primary);
      if (glsl->vbo[i].vbo_secondary)
         glDeleteBuffers(1, &glsl->vbo[i].vbo_secondary);

      free(glsl->vbo[i].buffer_primary);
      free(glsl->vbo[i].buffer_secondary);
   }
   memset(&glsl->vbo, 0, sizeof(glsl->vbo));
}

static void gl_glsl_deinit(void *data)
{
   glsl_shader_data_t *glsl = (glsl_shader_data_t*)data;

   if (!glsl)
      return;

   gl_glsl_destroy_resources(glsl);

   free(glsl->coord_scratch);
   free(glsl);
}


/* Stock program, alias defines, and context compatibility checks */
static bool gl_glsl_build_begin(glsl_shader_data_t *glsl)
{
   unsigned i;
   struct shader_program_info shader_prog_info;
   const char *stock_vertex   = NULL;
   const char *stock_fragment = NULL;

#if defined(VITA)
   stock_vertex   = stock_vertex_modern;
   stock_fragment = stock_fragment_modern;
#else
   stock_vertex = gl_glsl_modern(glsl) ?
      stock_vertex_modern : stock_vertex_legacy;
   stock_fragment = gl_glsl_modern(glsl) ?
      stock_fragment_modern : stock_fragment_legacy;

   if (glsl_core)
   {
      stock_vertex   = stock_vertex_core;
      stock_fragment = stock_fragment_core;
   }
#endif

#ifdef HAVE_OPENGLES
   if (!gl_glsl_modern(glsl))
   {
      RARCH_ERR("[GLSL] GLES context is used, but shader is not modern. Cannot use it.\n");
      return false;
   }
#else
   if (      glsl_core
         && (!gl_glsl_modern(glsl)))
   {
      RARCH_ERR("[GLSL] GL core context is used, but shader is not core compatible. Cannot use it.\n");
      return false;
   }
#endif

   /* Find all aliases we use in our GLSLP and add #defines for them so
    * that a shader can choose a fallback if we are not using a preset.
    *
    * Track a running offset into alias_define and let snprintf write
    * directly at that offset; the prior strlcat-in-loop form scanned
    * the buffer from the start on every iteration to find its end,
    * giving O(passes^2) total cost. */
   {
      size_t alias_len   = 0;
      size_t alias_avail = sizeof(glsl->alias_define);
      glsl->alias_define[0] = '\0';
      for (i = 0; i < glsl->shader->passes; i++)
      {
         int n;
         if (!*glsl->shader->pass[i].alias)
            continue;
         if (alias_len + 1 >= alias_avail)
            break;
         n = snprintf(glsl->alias_define + alias_len,
               alias_avail - alias_len,
               "#define %s_ALIAS\n",
               glsl->shader->pass[i].alias);
         if (n < 0 || (size_t)n >= alias_avail - alias_len)
            break;
         alias_len += (size_t)n;
      }
   }

   shader_prog_info.vertex   = stock_vertex;
   shader_prog_info.fragment = stock_fragment;
   shader_prog_info.is_file  = false;

   if (!gl_glsl_compile_program(glsl, 0, &glsl->prg[0], &shader_prog_info))
   {
      RARCH_ERR("[GLSL] GLSL stock programs failed to compile.\n");
      return false;
   }

   return true;
}

/* LUTs, uniforms, viewer/planar variants, stock blend, attribs and VBOs
 * after every pass has been compiled */
static bool gl_glsl_build_finalize(glsl_shader_data_t *glsl)
{
   unsigned i;
   struct shader_program_info shader_prog_info;
#ifdef GLSL_DEBUG
   char *err_string = NULL;
#endif

   if (!gl2_load_luts(glsl->shader, glsl->lut_textures))
   {
      RARCH_ERR("[GLSL] Failed to load LUTs.\n");
      return false;
   }

   gl_glsl_find_uniforms(glsl, 0, glsl->prg[0].id, &glsl->uniforms[0]);
   for (i = 1; i <= glsl->shader->passes; i++)
   {
      if (glsl->prg[i].id == glsl->prg[0].id)
         glsl->uniforms[i] = glsl->uniforms[0];
      else
         gl_glsl_find_uniforms(glsl, i, glsl->prg[i].id, &glsl->uniforms[i]);
   }

#ifdef GLSL_DEBUG
   if (!gl_check_error(&err_string))
   {
      RARCH_ERR("%s\n", err_string);
      free(err_string);
      RARCH_WARN("[GLSL] Detected GL error in GLSL.\n");
   }
#endif

   /* A screen's own preset draws views only: no viewer or media
    * variants */
   if (!glsl->lent)
   {
      if (glsl_viewer_hdr && (glsl->media_ahead & GLSL_MEDIA_HDR))
         gl_glsl_viewer_prepare(glsl);
#ifdef HAVE_GL_PLANAR
      if (     (glsl->media_ahead & GLSL_MEDIA_PLANES)
            && gl_glsl_media_planar_pays(glsl, glsl_media_dims[0],
               glsl_media_dims[1]))
         gl_glsl_planar_prepare(glsl);
#endif
   }

   glsl->prg[glsl->shader->passes  + 1]     = glsl->prg[0];
   glsl->uniforms[glsl->shader->passes + 1] = glsl->uniforms[0];

   if (gl_glsl_modern(glsl))
   {
#if defined(VITA)
      shader_prog_info.vertex   = stock_vertex_modern_blend;
      shader_prog_info.fragment = stock_fragment_modern_blend;
#else
      shader_prog_info.vertex   =
            glsl_core ?
            stock_vertex_core_blend : stock_vertex_modern_blend;
      shader_prog_info.fragment =
            glsl_core ?
            stock_fragment_core_blend : stock_fragment_modern_blend;
#endif
      shader_prog_info.is_file  = false;

      gl_glsl_compile_program(
            glsl,
            VIDEO_SHADER_STOCK_BLEND,
            &glsl->prg[VIDEO_SHADER_STOCK_BLEND],
            &shader_prog_info
            );

      gl_glsl_find_uniforms(glsl, 0, glsl->prg[VIDEO_SHADER_STOCK_BLEND].id,
            &glsl->uniforms[VIDEO_SHADER_STOCK_BLEND]);
   }
   else
   {
      glsl->prg[VIDEO_SHADER_STOCK_BLEND]      = glsl->prg[0];
      glsl->uniforms[VIDEO_SHADER_STOCK_BLEND] = glsl->uniforms[0];
   }

   gl_glsl_reset_attrib(glsl);

   for (i = 0; i < VIDEO_SHADER_PROGRAM_COUNT; i++)
   {
      glGenBuffers(1, &glsl->vbo[i].vbo_primary);
      glGenBuffers(1, &glsl->vbo[i].vbo_secondary);
   }

   return true;
}

/* @glsl's programs, LUTs and buffers from its preset, parsed already:
 * false when they can't be made */
static bool gl_glsl_build(glsl_shader_data_t *glsl, bool stock, void *files)
{
   unsigned i;
   if (!gl_glsl_build_begin(glsl))
      return false;
   /* The default pass uses the program just built for slot zero.
    * Keep its source available for viewer and planar variants. */
   if (stock)
      glsl->prg[1] = glsl->prg[0];
   else
      for (i = 0; i < glsl->shader->passes; i++)
         if (!gl_glsl_compile_pass(glsl, i, files))
            return false;
   return gl_glsl_build_finalize(glsl);
}

/* The preset, or the lone shader, at @path into @shader, which is zeroed.
 * @files: as video_shader_load_preset_beside() has it. */
static bool gl_glsl_parse(struct video_shader *shader, const char *path,
      void **files)
{
   bool is_preset = false;
   bool ret       = true;

   if (video_shader_get_type_from_ext(path_get_extension(path), &is_preset)
         != RARCH_SHADER_GLSL)
      return false;
   if (is_preset)
      ret = video_shader_load_preset_beside(path, shader, NULL, files);
   else
   {
      strlcpy(shader->pass[0].source.path, path,
            sizeof(shader->pass[0].source.path));
      shader->passes = 1;
   }
   shader->flags |= SHDR_FLAG_MODERN;
   return ret;
}

/* The media drawn with the last preset is drawn with this one */
static void gl_glsl_media_ahead(glsl_shader_data_t *glsl)
{
   glsl->media_ahead = glsl_media_used;
   glsl_media_used   = 0;
}

static void *gl_glsl_init(void *data, const char *path)
{
   bool shader_support        = false;
   void *files                = NULL;
   glsl_shader_data_t   *glsl = (glsl_shader_data_t*)
      calloc(1, sizeof(glsl_shader_data_t));

   if (!glsl)
      return NULL;

   (void)shader_support;

#ifndef HAVE_OPENGLES
   RARCH_LOG("[GLSL] Checking GLSL shader support...\n");
   shader_support = glCreateProgram && glUseProgram && glCreateShader
      && glDeleteShader && glShaderSource && glCompileShader && glAttachShader
      && glDetachShader && glLinkProgram && glGetUniformLocation
      && glUniform1i && glUniform1f && glUniform2fv && glUniform4fv
      && glUniformMatrix4fv
      && glGetShaderiv && glGetShaderInfoLog && glGetProgramiv
      && glGetProgramInfoLog
      && glDeleteProgram && glGetAttachedShaders
      && glGetAttribLocation && glEnableVertexAttribArray
      && glDisableVertexAttribArray
      && glVertexAttribPointer
      && glGenBuffers && glBufferData && glDeleteBuffers && glBindBuffer;

   if (!shader_support)
   {
      RARCH_ERR("[GLSL] GLSL shaders aren't supported by your OpenGL driver.\n");
      goto error;
   }
#endif

   glsl->shader = (struct video_shader*)calloc(1, sizeof(*glsl->shader));
   if (!glsl->shader)
      goto error;

   {
      bool is_preset;
      enum rarch_shader_type type =
         video_shader_get_type_from_ext(path_get_extension(path), &is_preset);

      if (path && *path && type != RARCH_SHADER_GLSL)
      {
         RARCH_ERR("[GLSL] Invalid shader type, falling back to stock.\n");
         path = NULL;
      }

      if (path && *path)
      {
         if (!gl_glsl_parse(glsl->shader, path, &files))
         {
            RARCH_ERR("[GLSL] Failed to parse GLSL shader.\n");
            goto error;
         }
         gl_glsl_media_ahead(glsl);
      }
      else
      {
         RARCH_WARN("[GLSL] Stock GLSL shaders will be used.\n");
         glsl->shader->passes = 1;
#if defined(VITA)
         glsl->shader->pass[0].source.string.vertex   = strdup(stock_vertex_modern);
         glsl->shader->pass[0].source.string.fragment = strdup(stock_fragment_modern);
#else
         glsl->shader->pass[0].source.string.vertex   =
            strdup(glsl_core ? stock_vertex_core : stock_vertex_modern);
         glsl->shader->pass[0].source.string.fragment =
            strdup(glsl_core ? stock_fragment_core : stock_fragment_modern);
#endif
         glsl->shader->flags |= SHDR_FLAG_MODERN;
      }
   }

   if (!gl_glsl_build(glsl, !path || !*path, files))
      goto error;
   video_shader_files_free(files);

   return glsl;

error:
   video_shader_files_free(files);
   gl_glsl_destroy_resources(glsl);

   if (glsl)
      free(glsl);

   {
      size_t _len;
      char msg[NAME_MAX_LENGTH];

      _len = snprintf(msg, sizeof(msg), "Failed to compile shader: \"%s\".",
            path_basename(path));

      runloop_msg_queue_push(msg, _len, 1, 120, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
   }

   return NULL;
}

void *gl_glsl_load_begin(const char *path, const struct video_shader *lent,
      struct video_shader *parsed)
{
   glsl_shader_data_t *glsl;
   if (     (lent ? lent->passes > GFX_MAX_SHADERS : (!path || !*path))
         || !(glsl = (glsl_shader_data_t*)calloc(1, sizeof(*glsl))))
   {
      free(parsed);
      return NULL;
   }
   if (parsed)
   {
      parsed->flags |= SHDR_FLAG_MODERN;
      glsl->shader   = parsed;
      gl_glsl_media_ahead(glsl);
      return glsl;
   }
   if (lent)
   {
      /* Only read, through the field the main preset's instance writes */
      glsl->shader = (struct video_shader*)lent;
      glsl->lent   = true;
      return glsl;
   }
   if (     (glsl->shader = (struct video_shader*)
               calloc(1, sizeof(*glsl->shader)))
         && gl_glsl_parse(glsl->shader, path, NULL))
   {
      gl_glsl_media_ahead(glsl);
      return glsl;
   }
   free(glsl->shader);
   free(glsl);
   return NULL;
}

unsigned gl_glsl_load_steps(const void *data)
{
   /* The stock program before the passes; LUTs, uniforms and variants
    * after them */
   return ((const glsl_shader_data_t*)data)->shader->passes + 2;
}

bool gl_glsl_load_step(void *data, unsigned step, void *files)
{
   glsl_shader_data_t *glsl = (glsl_shader_data_t*)data;
   if (!step)
      return gl_glsl_build_begin(glsl);
   if (step <= glsl->shader->passes)
      return gl_glsl_compile_pass(glsl, step - 1, files);
   return gl_glsl_build_finalize(glsl);
}

static void gl_glsl_set_uniform_parameter(
      void *data,
      struct uniform_info *param,
      void *uniform_data)
{
   GLint            location = 0;
   glsl_shader_data_t  *glsl = (glsl_shader_data_t*)data;

   if (!glsl || !param)
      return;

   if (param->lookup.enable)
      location = glGetUniformLocation(gl_glsl_program(glsl, param->lookup.idx)->id, param->lookup.ident);
   else
      location = param->location;

   switch (param->type)
   {
      case UNIFORM_1F:
         glUniform1f(location, param->result.f.v0);
         break;
      case UNIFORM_2F:
         glUniform2f(location, param->result.f.v0,
               param->result.f.v1);
         break;
      case UNIFORM_3F:
         glUniform3f(location, param->result.f.v0,
               param->result.f.v1, param->result.f.v2);
         break;
      case UNIFORM_4F:
         glUniform4f(location, param->result.f.v0,
               param->result.f.v1, param->result.f.v2,
               param->result.f.v3);
         break;
      case UNIFORM_1FV:
         glUniform1fv(location, 1, param->result.floatv);
         break;
      case UNIFORM_2FV:
         glUniform2fv(location, 1, param->result.floatv);
         break;
      case UNIFORM_3FV:
         glUniform3fv(location, 1, param->result.floatv);
         break;
      case UNIFORM_4FV:
         glUniform4fv(location, param->count ? param->count : 1, param->result.floatv);
         break;
      case UNIFORM_1I:
         glUniform1i(location, (GLint)param->result.integer.v0);
         break;
   }
}

/* A borrowed preset's source's aspect: the one it was given, else its
 * size's */
static float gl_glsl_media_aspect(const glsl_shader_data_t *glsl)
{
   if (glsl->media_source_aspect > 0.0f)
      return glsl->media_source_aspect;
   return (float)VIDEO_SCALE_W(glsl->media_source_dims)
      / VIDEO_SCALE_H(glsl->media_source_dims);
}

static void gl_glsl_set_params(void *dat, void *shader_data)
{
   unsigned i;
   GLfloat buffer[512];
   struct glsl_attrib attribs[32];
   float input_size[2], output_size[2], texture_size[2], final_vp_size[2];
   video_shader_ctx_params_t          *params = (video_shader_ctx_params_t*)dat;
   unsigned vp_width                          = VIDEO_SCALE_W(params->vp_dims);
   unsigned vp_height                         = VIDEO_SCALE_H(params->vp_dims);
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
   unsigned                           texunit = 1;
   const struct glsl_in_place_pass *variant;
   const struct shader_uniforms *uni;
   GLuint program;
   size_t                                size = 0;
   size_t                        attribs_size = 0;
   const struct video_tex_info          *info = (const struct video_tex_info*)_info;
   const struct video_tex_info     *prev_info = (const struct video_tex_info*)_prev_info;
   const struct video_tex_info *feedback_info = (const struct video_tex_info*)_feedback_info;
   const struct video_tex_info      *fbo_info = (const struct video_tex_info*)_fbo_info;
   struct glsl_attrib                   *attr = (struct glsl_attrib*)attribs;
   glsl_shader_data_t                   *glsl = (glsl_shader_data_t*)shader_data;

   if (!glsl)
      return;

   variant = gl_glsl_variant(glsl, glsl->active_idx);
   program = variant ? variant->prg.id : glsl->prg[glsl->active_idx].id;
   uni     = variant ? &variant->uni : &glsl->uniforms[glsl->active_idx];
   if (!program)
      return;

   input_size [0]   = (float)width;
   input_size [1]   = (float)height;
   output_size[0]   = (float)out_width;
   output_size[1]   = (float)out_height;
   texture_size[0]  = (float)tex_width;
   texture_size[1]  = (float)tex_height;
   final_vp_size[0] = (float)vp_width;
   final_vp_size[1] = (float)vp_height;

   if (uni->input_size >= 0)
      glUniform2fv(uni->input_size, 1, input_size);

   if (uni->output_size >= 0)
      glUniform2fv(uni->output_size, 1, output_size);

   if (uni->texture_size >= 0)
      glUniform2fv(uni->texture_size, 1, texture_size);

   if (uni->final_vp_size >= 0)
      glUniform2fv(uni->final_vp_size, 1, final_vp_size);

   if (uni->frame_count >= 0 && glsl->active_idx)
   {
      unsigned modulo = glsl->shader->pass[glsl->active_idx - 1].frame_count_mod;

      if (modulo)
         frame_count %= modulo;

      glUniform1i(uni->frame_count, frame_count);
   }

   /* Not modulo'd: SwapCount counts what the display was shown, so a
    * pass's frame_count_mod has nothing to say about it. */
   if (uni->swap_count >= 0)
      glUniform1i(uni->swap_count, (int)params->swap_counter);

   if (uni->frame_direction >= 0)
   {
#ifdef HAVE_REWIND
      if (!glsl->media_source_dims && state_manager_frame_is_reversed())
         glUniform1i(uni->frame_direction, -1);
      else
#endif
         glUniform1i(uni->frame_direction, 1);
   }

  if (uni->frame_time_delta >= 0)
      glUniform1i(uni->frame_time_delta, (GLint)video_driver_get_frame_time_delta_usec());

  if (uni->original_fps >= 0)
      glUniform1f(uni->original_fps, video_driver_get_original_fps());

  if (uni->rotation >= 0)
      glUniform1i(uni->rotation, (glsl->rotation_override
            ? (int)(glsl->rotation_override - 1)
            : (int)(glsl->media_source_dims
               ? 0u : video_driver_get_rotation_snapshot())));

  if (uni->core_aspect >= 0)
      glUniform1f(uni->core_aspect, (glsl->media_source_dims
            ? gl_glsl_media_aspect(glsl)
            : video_driver_get_core_aspect()));

  if (uni->core_aspect_rot >= 0)
  {
     /* OriginalAspectRotated: return 1/aspect for 90 and 270 rotated content */
     float core_aspect_rot = (glsl->media_source_dims
            ? gl_glsl_media_aspect(glsl)
            : video_driver_get_core_aspect());
     uint32_t rot = (glsl->rotation_override
            ? (uint32_t)(glsl->rotation_override - 1)
            : (glsl->media_source_dims
               ? 0 : video_driver_get_rotation_snapshot()));
     if (rot == 1 || rot == 3)
        core_aspect_rot = 1/core_aspect_rot;
     glUniform1f(uni->core_aspect_rot, core_aspect_rot);
  }

   /* Set lookup textures. */
   for (i = 0; i < glsl->shader->luts; i++)
   {
      if (uni->lut_texture[i] < 0)
         continue;

      /* Have to rebind as HW render could override this. */
      glActiveTexture(GL_TEXTURE0 + texunit);
      glBindTexture(GL_TEXTURE_2D, glsl->lut_textures[i]);
      glUniform1i(uni->lut_texture[i], texunit);
      texunit++;
   }

#ifdef HAVE_GL_PLANAR
   if (glsl->planar_active) texunit = glsl->planar->unit + 3;
#endif
   if (glsl->active_idx)
   {
      /* Set original texture. */
      if (uni->orig.texture >= 0)
      {
         /* Bind original texture. */
         glActiveTexture(GL_TEXTURE0 + texunit);
         glUniform1i(uni->orig.texture, texunit);
         glBindTexture(GL_TEXTURE_2D, info->tex);
         texunit++;
      }

      if (uni->orig.texture_size >= 0)
         glUniform2fv(uni->orig.texture_size, 1, info->tex_size);

      if (uni->orig.input_size >= 0)
         glUniform2fv(uni->orig.input_size, 1, info->input_size);

      /* Pass texture coordinates. */
      if (uni->orig.tex_coord >= 0)
      {
         attr->loc    = uni->orig.tex_coord;
         attr->size   = 2;
         attr->offset = (GLsizei)(size * sizeof(GLfloat));
         attribs_size++;
         attr++;

         buffer[size ]       = info->coord[0];
         buffer[size + 1]    = info->coord[1];
         buffer[size + 2]    = info->coord[2];
         buffer[size + 3]    = info->coord[3];
         buffer[size + 4]    = info->coord[4];
         buffer[size + 5]    = info->coord[5];
         buffer[size + 6]    = info->coord[6];
         buffer[size + 7]    = info->coord[7];
         size += 8;
      }

      /* Set feedback texture. */
      if (uni->feedback.texture >= 0)
      {
         /* Bind original texture. */
         glActiveTexture(GL_TEXTURE0 + texunit);
         glUniform1i(uni->feedback.texture, texunit);
         glBindTexture(GL_TEXTURE_2D, feedback_info->tex);
         texunit++;
      }

      if (uni->feedback.texture_size >= 0)
         glUniform2fv(uni->feedback.texture_size, 1, feedback_info->tex_size);

      if (uni->feedback.input_size >= 0)
         glUniform2fv(uni->feedback.input_size, 1, feedback_info->input_size);

      /* Pass texture coordinates. */
      if (uni->feedback.tex_coord >= 0)
      {
         attr->loc    = uni->feedback.tex_coord;
         attr->size   = 2;
         attr->offset = (GLsizei)(size * sizeof(GLfloat));
         attribs_size++;
         attr++;

         buffer[size  ]      = feedback_info->coord[0];
         buffer[size + 1]    = feedback_info->coord[1];
         buffer[size + 2]    = feedback_info->coord[2];
         buffer[size + 3]    = feedback_info->coord[3];
         buffer[size + 4]    = feedback_info->coord[4];
         buffer[size + 5]    = feedback_info->coord[5];
         buffer[size + 6]    = feedback_info->coord[6];
         buffer[size + 7]    = feedback_info->coord[7];
         size += 8;
      }

      /* Bind FBO textures. */
      for (i = 0; i < fbo_info_cnt; i++)
      {
         if (uni->pass[i].texture >= 0)
         {
            glActiveTexture(GL_TEXTURE0 + texunit);
            glBindTexture(GL_TEXTURE_2D, fbo_info[i].tex);
            glUniform1i(uni->pass[i].texture, texunit);
            texunit++;
         }

          if (uni->pass[i].texture_size >= 0)
            glUniform2fv(uni->pass[i].texture_size, 1, fbo_info[i].tex_size);

         if (uni->pass[i].input_size >= 0)
            glUniform2fv(uni->pass[i].input_size, 1, fbo_info[i].input_size);

         if (uni->pass[i].tex_coord >= 0)
         {
            attr->loc    = uni->pass[i].tex_coord;
            attr->size   = 2;
            attr->offset = (GLsizei)(size * sizeof(GLfloat));
            attribs_size++;
            attr++;

            buffer[size  ]      = fbo_info[i].coord[0];
            buffer[size + 1]    = fbo_info[i].coord[1];
            buffer[size + 2]    = fbo_info[i].coord[2];
            buffer[size + 3]    = fbo_info[i].coord[3];
            buffer[size + 4]    = fbo_info[i].coord[4];
            buffer[size + 5]    = fbo_info[i].coord[5];
            buffer[size + 6]    = fbo_info[i].coord[6];
            buffer[size + 7]    = fbo_info[i].coord[7];
            size += 8;
         }
      }
   }

   /* Set previous textures. Only bind if they're actually used. */
   for (i = 0; i < PREV_TEXTURES; i++)
   {
      if (uni->prev[i].texture >= 0)
      {
         glActiveTexture(GL_TEXTURE0 + texunit);
         glBindTexture(GL_TEXTURE_2D, prev_info[i].tex);
         glUniform1i(uni->prev[i].texture, texunit);
         texunit++;
      }

      if (uni->prev[i].texture_size >= 0)
         glUniform2fv(uni->prev[i].texture_size, 1, prev_info[i].tex_size);

      if (uni->prev[i].input_size >= 0)
         glUniform2fv(uni->prev[i].input_size, 1, prev_info[i].input_size);

      /* Pass texture coordinates. */
      if (uni->prev[i].tex_coord >= 0)
      {
         attr->loc    = uni->prev[i].tex_coord;
         attr->size   = 2;
         attr->offset = (GLsizei)(size * sizeof(GLfloat));
         attribs_size++;
         attr++;

         buffer[size  ]      = prev_info[i].coord[0];
         buffer[size + 1]    = prev_info[i].coord[1];
         buffer[size + 2]    = prev_info[i].coord[2];
         buffer[size + 3]    = prev_info[i].coord[3];
         buffer[size + 4]    = prev_info[i].coord[4];
         buffer[size + 5]    = prev_info[i].coord[5];
         buffer[size + 6]    = prev_info[i].coord[6];
         buffer[size + 7]    = prev_info[i].coord[7];
         size += 8;
      }
   }

   if (size)
      gl_glsl_set_attribs(glsl, glsl->vbo[glsl->active_idx].vbo_secondary,
            &glsl->vbo[glsl->active_idx].buffer_secondary,
            &glsl->vbo[glsl->active_idx].len_secondary,
            &glsl->vbo[glsl->active_idx].cap_secondary,
            buffer, size, attribs, attribs_size);

   glActiveTexture(GL_TEXTURE0);

   gl_glsl_set_parameters(glsl, program, uni);

   if (     uni->gyroscope          >= 0
         || uni->accelerometer      >= 0
         || uni->accelerometer_rest >= 0)
   {
      const float *v = input_driver_sensor_snapshot_borrow(
            params->frame_counter);
      if (uni->gyroscope >= 0)
         glUniform3fv(uni->gyroscope, 1, v + INPUT_SENSOR_SNAP_GYRO);
      if (uni->accelerometer >= 0)
         glUniform3fv(uni->accelerometer, 1, v + INPUT_SENSOR_SNAP_ACCEL);
      if (uni->accelerometer_rest >= 0)
         glUniform3fv(uni->accelerometer_rest, 1, v + INPUT_SENSOR_SNAP_REST);
   }
}

static bool gl_glsl_set_mvp(void *shader_data, const void *mat_data)
{
   const struct glsl_in_place_pass *variant;
   int loc;
   glsl_shader_data_t *glsl   = (glsl_shader_data_t*)shader_data;

   if (      !glsl
         || !gl_glsl_modern(glsl))
      return false;

   variant = gl_glsl_variant(glsl, glsl->active_idx);
   loc = variant ? variant->uni.mvp : glsl->uniforms[glsl->active_idx].mvp;
   if (loc >= 0)
   {
      const math_matrix_4x4 *mat = (const math_matrix_4x4*)mat_data;
      GLuint program = variant ? variant->prg.id : glsl->prg[glsl->active_idx].id;

      /* A caller may reuse the same storage for different transforms.
       * Pass indices can also alias a single linked program. */
      if (glsl->mvp_program != program
            || memcmp(glsl->last_mvp.data, mat->data, sizeof(mat->data)))
      {
         glUniformMatrix4fv(loc, 1, GL_FALSE, mat->data);
         glsl->mvp_program = program;
         glsl->last_mvp    = *mat;
      }
   }

   return true;
}

#define gl_glsl_set_coord_array(attribs, coord1, coord2, coords, size, multiplier) \
   unsigned y; \
   attribs[attribs_size].loc            = (GLint)coord1; \
   attribs[attribs_size].size           = (GLsizei)multiplier; \
   attribs[attribs_size].offset         = (GLsizei)(size * sizeof(GLfloat)); \
   for (y = 0; y < (multiplier * coords->vertices); y++) \
      buffer[y + size]  = coord2[y]; \
   size                += multiplier * coords->vertices; \

static bool gl_glsl_set_coords(void *shader_data,
      const struct video_coords *coords)
{
   GLfloat short_buffer[4 * (2 + 2 + 4 + 2)];
   struct glsl_attrib attribs[4];
   size_t               attribs_size = 0;
   size_t                       size = 0;
   GLfloat *buffer                   = short_buffer;
   glsl_shader_data_t          *glsl = (glsl_shader_data_t*)shader_data;
   const struct shader_uniforms *uni = glsl
      ? gl_glsl_uniforms(glsl, glsl->active_idx) : NULL;

   if (     !glsl
         || !gl_glsl_modern(glsl)
         || !coords)
   {
      if (coords)
         return false;
      return true;
   }

   if (coords->vertices > 4)
   {
      /* Avoid hitting malloc on every single regular quad draw. */

      /* Must match the four bind conditions below exactly: a stream
       * the caller did not supply is not bound and takes no room. */
      size_t elems  = 0;
      elems        += (uni->color         >= 0 && coords->color)         * 4;
      elems        += (uni->tex_coord     >= 0 && coords->tex_coord)     * 2;
      elems        += (uni->vertex_coord  >= 0 && coords->vertex)        * 2;
      elems        += (uni->lut_tex_coord >= 0 && coords->lut_tex_coord) * 2;

      elems        *= coords->vertices * sizeof(GLfloat);

      if (elems > glsl->coord_scratch_cap)
      {
         GLfloat *grown = (GLfloat*)realloc(glsl->coord_scratch, elems);
         if (!grown)
            return false;
         glsl->coord_scratch     = grown;
         glsl->coord_scratch_cap = elems;
      }
      buffer        = glsl->coord_scratch;
   }

#if defined(VITA)
   if (uni->time >= 0)
   {
      float t = (sceKernelGetSystemTimeWide()) / (scePowerGetArmClockFrequency() * 1000.0);
      glUniform1f(uni->time, t);
   }
#endif



   if (uni->tex_coord >= 0 && coords->tex_coord)
   {
      gl_glsl_set_coord_array(attribs, uni->tex_coord,
            coords->tex_coord, coords, size, 2);
      attribs_size++;
   }

   if (uni->vertex_coord >= 0 && coords->vertex)
   {
      gl_glsl_set_coord_array(attribs, uni->vertex_coord,
            coords->vertex, coords, size, 2);
      attribs_size++;
   }

   if (uni->color >= 0 && coords->color)
   {
      gl_glsl_set_coord_array(attribs, uni->color,
            coords->color, coords, size, 4);
      attribs_size++;
   }

   if (uni->lut_tex_coord >= 0 && coords->lut_tex_coord)
   {
      gl_glsl_set_coord_array(attribs, uni->lut_tex_coord,
            coords->lut_tex_coord, coords, size, 2);
      attribs_size++;
   }

   if (size)
      gl_glsl_set_attribs(glsl,
            glsl->vbo[glsl->active_idx].vbo_primary,
            &glsl->vbo[glsl->active_idx].buffer_primary,
            &glsl->vbo[glsl->active_idx].len_primary,
            &glsl->vbo[glsl->active_idx].cap_primary,
            buffer, size,
            attribs, attribs_size);

   return true;
}

#ifdef HAVE_SHADERPIPELINE
bool gl_glsl_effect_compile(gl_glsl_effect_t *fx,
      const gfx_display_effect_desc_t *desc, const float *mvp)
{
   /* The settings the compile reads: no alias defines, not quiet */
   static glsl_shader_data_t compile;
   unsigned dialect = glsl_core ? 1 : 0;
   GLuint vs, fs, id;
   bool ok;
#if defined(HAVE_OPENGLES) && !defined(VITA)
   /* Outside glsl_core only a source naming its own version is given
    * one; the in/out sources that leave it to glsl_core would be read
    * as GLSL ES 1.00 */
   if (     gl_check_capability(GL_CAPS_GLES3_SUPPORTED)
         && desc->glsl_vertex[1] && strstr(desc->glsl_vertex[1], "#version"))
      dialect = 1;
#endif
   memset(fx, 0, sizeof(*fx));
   if (!desc->glsl_vertex[dialect] || !desc->glsl_fragment[dialect])
      return false;
   if (!(id = glCreateProgram()))
      return false;
   vs = glCreateShader(GL_VERTEX_SHADER);
   fs = glCreateShader(GL_FRAGMENT_SHADER);
   ok =     gl_glsl_compile_shader(&compile, vs,
               "#define VERTEX\n#define PARAMETER_UNIFORM\n#define _HAS_ORIGINALASPECT_UNIFORMS\n#define _HAS_FRAMETIME_UNIFORMS\n#define _HAS_SENSOR_UNIFORMS\n#define _HAS_SWAPCOUNT_UNIFORM\n",
               desc->glsl_vertex[dialect])
         && gl_glsl_compile_shader(&compile, fs,
               "#define FRAGMENT\n#define PARAMETER_UNIFORM\n#define _HAS_ORIGINALASPECT_UNIFORMS\n#define _HAS_FRAMETIME_UNIFORMS\n#define _HAS_SENSOR_UNIFORMS\n#define _HAS_SWAPCOUNT_UNIFORM\n",
               desc->glsl_fragment[dialect]);
   if (ok)
   {
      glAttachShader(id, vs);
      glAttachShader(id, fs);
      ok = gl_glsl_link_program(id, false);
      if (ok)
      {
         /* Linking leaves the program bound. Its projection is fixed. */
         GLint loc = glGetUniformLocation(id, "MVPMatrix");
         if (loc >= 0)
            glUniformMatrix4fv(loc, 1, GL_FALSE, mvp);
      }
      glUseProgram(0);
   }
   glDeleteShader(vs);
   glDeleteShader(fs);
   if (!ok)
   {
      glDeleteProgram(id);
      return false;
   }
   fx->prog          = id;
   fx->vertex_coord  = glGetAttribLocation(id, "VertexCoord");
   fx->tex_coord     = glGetAttribLocation(id, "TexCoord");
   fx->color         = glGetAttribLocation(id, "Color");
   fx->time          = glGetUniformLocation(id, "time");
   if (fx->time < 0)
      fx->time       = glGetUniformLocation(id, "Time");
   fx->ribbon        = glGetUniformLocation(id, "Ribbon");
   fx->output_size   = glGetUniformLocation(id, "OutputSize");
   return true;
}
#endif

static void gl_glsl_compile_plastic(glsl_shader_data_t *glsl, unsigned idx)
{
   char source[2048];
   struct shader_program_info info;
   bool font = idx == VIDEO_SHADER_XMB_FONT_PLASTIC;
#if defined(VITA)
   const char *prefix =
      "#define vec2 float2\n#define vec3 float3\n#define vec4 float4\n"
      "#define mix lerp\n#define XMB_SAMPLE(p) tex2D(vTexture,p)\n"
      "#define dFdx ddx\n#define dFdy ddy\n"
      "#define XMB_COVERAGE(p) XMB_SAMPLE(p).a\n"
      "void main(uniform sampler2D vTexture,float2 uv:TEXCOORD0,"
      "float4 tint:COLOR,out float4 result:COLOR){";
   const char *suffix = "result=plastic;}";
   info.vertex = stock_vertex_modern_blend;
#else
   const char *prefix = glsl_core
      ? "#if defined(GL_ES) && __VERSION__ < 300\n"
        "#extension GL_OES_standard_derivatives : enable\n#endif\n"
        "#ifdef GL_ES\n#ifdef GL_FRAGMENT_PRECISION_HIGH\n"
        "precision highp float;\n#else\nprecision mediump float;\n#endif\n#endif\n"
        "#define XMB_SAMPLE(p) texture(Texture,p)\n"
        "#define XMB_COVERAGE(p) XMB_SAMPLE(p).a\n"
        "uniform sampler2D Texture;in vec2 tex_coord;in vec4 color;"
        "out vec4 FragColor;void main(){vec2 uv=tex_coord;vec4 tint=color;"
      : "#if defined(GL_ES) && __VERSION__ < 300\n"
        "#extension GL_OES_standard_derivatives : enable\n#endif\n"
        "#ifdef GL_ES\n#ifdef GL_FRAGMENT_PRECISION_HIGH\n"
        "precision highp float;\n#else\nprecision mediump float;\n#endif\n#endif\n"
        "#define XMB_SAMPLE(p) texture2D(Texture,p)\n"
        "#define XMB_COVERAGE(p) XMB_SAMPLE(p).a\n"
        "uniform sampler2D Texture;varying vec2 tex_coord;varying vec4 color;"
        "void main(){vec2 uv=tex_coord;vec4 tint=color;";
   const char *suffix = glsl_core
      ? "FragColor=plastic;}" : "gl_FragColor=plastic;}";
   info.vertex = glsl_core ? stock_vertex_core_blend : stock_vertex_modern_blend;
#endif
   glsl->plastic_tried |= font ? 2 : 1;
   if (!xmb_plastic_source(source, sizeof(source), prefix, suffix, font))
      return;
   info.fragment = source;
   info.is_file  = false;
   if (gl_glsl_compile_program(glsl, idx,
            &glsl->prg[idx], &info))
      gl_glsl_find_uniforms(glsl, 0,
            glsl->prg[idx].id,
            &glsl->uniforms[idx]);
}

static void gl_glsl_use(void *data, void *shader_data, unsigned idx, bool set_active)
{
   GLuint id;

   if (set_active)
   {
      glsl_shader_data_t *glsl = (glsl_shader_data_t*)shader_data;
      if (!glsl)
         return;

      if (idx == VIDEO_SHADER_XMB_PLASTIC
            || idx == VIDEO_SHADER_XMB_FONT_PLASTIC)
      {
         unsigned bit = idx == VIDEO_SHADER_XMB_PLASTIC ? 1 : 2;
         if (!(glsl->plastic_tried & bit))
            gl_glsl_compile_plastic(glsl, idx);
         if (!glsl->prg[idx].id)
            idx = VIDEO_SHADER_STOCK_BLEND;
      }
      gl_glsl_reset_attrib(glsl);
      glsl->active_idx        = idx;
      id                      = gl_glsl_program(glsl, idx)->id;
   }
   else
      id = (GLuint)idx;

   glUseProgram(id);
}

static unsigned gl_glsl_num(void *data)
{
   glsl_shader_data_t *glsl = (glsl_shader_data_t*)data;
   if (glsl && glsl->shader)
      return glsl->shader->passes;
   return 0;
}

static bool gl_glsl_filter_type(void *data, unsigned idx, bool *smooth)
{
   glsl_shader_data_t *glsl = (glsl_shader_data_t*)data;
   if (glsl && idx
         && (glsl->shader->pass[idx - 1].filter != RARCH_FILTER_UNSPEC)
      )
   {
      *smooth = (glsl->shader->pass[idx - 1].filter == RARCH_FILTER_LINEAR);
      return true;
   }
   return false;
}

static enum gfx_wrap_type gl_glsl_wrap_type(void *data, unsigned idx)
{
   glsl_shader_data_t *glsl = (glsl_shader_data_t*)data;
   if (glsl && idx)
      return glsl->shader->pass[idx - 1].wrap;
   return RARCH_WRAP_BORDER;
}

static void gl_glsl_shader_scale(void *data, unsigned idx, struct gfx_fbo_scale *scale)
{
   glsl_shader_data_t *glsl = (glsl_shader_data_t*)data;
   if (glsl && idx)
      *scale        = glsl->shader->pass[idx - 1].fbo;
   else
      scale->flags &= ~FBO_SCALE_FLAG_VALID;
}

static unsigned gl_glsl_get_prev_textures(void *data)
{
   unsigned i, j;
   unsigned max_prev = 0;
   glsl_shader_data_t *glsl = (glsl_shader_data_t*)data;

   if (!glsl)
      return 0;

   for (i = 1; i <= glsl->shader->passes; i++)
      for (j = 0; j < PREV_TEXTURES; j++)
         if (glsl->uniforms[i].prev[j].texture >= 0)
            max_prev = MAX(j + 1, max_prev);

   return max_prev;
}

static bool gl_glsl_mipmap_input(void *data, unsigned idx)
{
   glsl_shader_data_t *glsl = (glsl_shader_data_t*)data;
   if (glsl && idx)
      return glsl->shader->pass[idx - 1].mipmap;
   return false;
}

static bool gl_glsl_get_feedback_pass(void *data, unsigned *index)
{
   glsl_shader_data_t *glsl = (glsl_shader_data_t*)data;
   if (!glsl || glsl->shader->feedback_pass < 0)
      return false;

   *index = glsl->shader->feedback_pass;
   return true;
}

/* The last pass has a target of its own, drawn to the window by the stock
 * program after it: the drivers' rule */
static bool gl_glsl_last_has_target(const struct video_shader *shader)
{
   const struct gfx_fbo_scale *scale;
   if (!shader->passes)
      return false;
   scale = &shader->pass[shader->passes - 1].fbo;
   return (scale->flags & FBO_SCALE_FLAG_VALID)
      && (  !GFX_FBO_SCALE_IS_VIEWPORT(scale)
         || shader->feedback_pass == (int)shader->passes - 1);
}

unsigned gl_glsl_first_draws(const void *data)
{
#if defined(HAVE_PSGL) || defined(VITA)
   return 0;
#else
   const struct video_shader *shader =
      ((const glsl_shader_data_t*)data)->shader;
   return shader->passes + (gl_glsl_last_has_target(shader) ? 1 : 0);
#endif
}

#if !defined(HAVE_PSGL) && !defined(VITA)
/* A small texture like the one that pass @writer draws, or like the
 * core's frame for 0, with the filter and wrap that pass @reader reads it
 * with. It is @names' to delete. */
static GLuint gl_glsl_first_texture(const glsl_shader_data_t *glsl,
      const gl_glsl_targets_t *targets, unsigned writer, unsigned reader,
      GLuint *names, unsigned *count)
{
   struct gl_glsl_texel texel = writer ? targets->unorm : targets->frame;
   bool smooth                = targets->smooth;
   bool mipmap                = gl_glsl_mipmap_input((void*)glsl, reader);
   GLint wrap                 = GL_CLAMP_TO_EDGE;
   GLsizei side               = (writer || targets->frame_pow2) ? 4 : 5;
   GLuint *name               = &names[(*count)++];

   gl_glsl_filter_type((void*)glsl, reader, &smooth);
   /* The stock program after the passes draws to the window */
   if (writer && writer <= glsl->shader->passes)
   {
      unsigned flags = glsl->shader->pass[writer - 1].fbo.flags;
      if ((flags & FBO_SCALE_FLAG_FP_FBO) && targets->fp)
      {
#ifdef HAVE_OPENGLES2
         texel.internal = GL_RGBA;
#else
         texel.internal = GL_RGBA32F;
#endif
         texel.format   = GL_RGBA;
         texel.type     = GL_FLOAT;
      }
      else if ((flags & FBO_SCALE_FLAG_SRGB_FBO) && targets->srgb)
      {
#ifdef HAVE_OPENGLES2
         texel.internal = GL_SRGB_ALPHA_EXT;
         texel.format   = GL_SRGB_ALPHA_EXT;
#else
         texel.internal = GL_SRGB8_ALPHA8;
         texel.format   = GL_RGBA;
#endif
         texel.type     = GL_UNSIGNED_BYTE;
      }
   }
   if (!targets->edge)
      switch (gl_glsl_wrap_type((void*)glsl, reader))
      {
         case RARCH_WRAP_REPEAT:
            wrap = GL_REPEAT;
            break;
         case RARCH_WRAP_MIRRORED_REPEAT:
            wrap = GL_MIRRORED_REPEAT;
            break;
#ifndef HAVE_OPENGLES
         case RARCH_WRAP_BORDER:
            wrap = GL_CLAMP_TO_BORDER;
            break;
#endif
         default:
            break;
      }

   glGenTextures(1, name);
   glBindTexture(GL_TEXTURE_2D, *name);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER,
         smooth ? GL_LINEAR : GL_NEAREST);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, mipmap
         ? (smooth ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_NEAREST)
         : (smooth ? GL_LINEAR : GL_NEAREST));
#ifndef HAVE_OPENGLES2
   if (!writer && targets->frame_storage)
      glTexStorage2D(GL_TEXTURE_2D, 1, (GLenum)texel.internal, side, side);
   else
#endif
   glTexImage2D(GL_TEXTURE_2D, 0, (GLint)texel.internal, side, side, 0,
         (GLenum)texel.format, (GLenum)texel.type, NULL);
#if defined(GL_TEXTURE_SWIZZLE_R) && defined(GL_TEXTURE_SWIZZLE_B)
   if (!writer && targets->frame_swapped)
   {
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
   }
#endif
   if (mipmap)
      glGenerateMipmap(GL_TEXTURE_2D);
   return *name;
}

struct gl_glsl_first_inputs
{
   const gl_glsl_targets_t *targets;
   struct glsl_attrib attribs[32];
   GLuint names[GFX_MAX_SHADERS + PREV_TEXTURES + 4];
   unsigned num_attribs;
   unsigned count;
   unsigned unit;
};

/* What set_params binds for @frame, on the unit it would have there */
static void gl_glsl_first_input(const glsl_shader_data_t *glsl,
      struct gl_glsl_first_inputs *in,
      const struct shader_uniforms_frame *frame,
      unsigned writer, unsigned reader)
{
   if (frame->texture >= 0)
   {
      glActiveTexture(GL_TEXTURE0 + in->unit);
      gl_glsl_first_texture(glsl, in->targets, writer, reader,
            in->names, &in->count);
      glUniform1i(frame->texture, in->unit++);
   }
   if (frame->tex_coord >= 0 && in->num_attribs < ARRAY_SIZE(in->attribs))
   {
      struct glsl_attrib *attr = &in->attribs[in->num_attribs++];
      attr->loc                = frame->tex_coord;
      attr->size               = 2;
      attr->offset             = 0;
   }
}
#endif

void gl_glsl_first_draw(void *data, unsigned draw,
      const gl_glsl_targets_t *targets)
{
#if !defined(HAVE_PSGL) && !defined(VITA)
   static const GLfloat quad[8]   = { 0, 0, 1, 0, 0, 1, 1, 1 };
   static const GLfloat white[16] = {
      1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 };
   unsigned i;
   struct video_coords coords;
   struct gl_glsl_first_inputs in;
   const struct shader_uniforms *uni;
   glsl_shader_data_t *glsl = (glsl_shader_data_t*)data;
   unsigned passes          = glsl->shader->passes;
   unsigned idx             = draw + 1;
   bool last                = draw + 1 == gl_glsl_first_draws(data);
   GLuint fbo               = 0;
#ifndef HAVE_OPENGLES
   GLuint vao               = 0;
#endif

   if (!glsl->prg[idx].id)
      return;

   memset(&in, 0, sizeof(in));
   in.targets = targets;
   in.unit    = 1;
#ifndef HAVE_OPENGLES
   if (glsl_core)
   {
      glGenVertexArrays(1, &vao);
      glBindVertexArray(vao);
   }
#endif

   /* The last draws in the window's format */
   glActiveTexture(GL_TEXTURE0);
   if (     !last || !targets->own_surface
         || gl2_check_fb_status(RARCH_GL_FRAMEBUFFER) != RARCH_GL_FRAMEBUFFER_COMPLETE)
   {
      GLuint tex = gl_glsl_first_texture(glsl, targets,
            idx, 0, in.names, &in.count);
      gl2_gen_fb(1, &fbo);
      gl2_bind_fb(fbo);
      gl2_fb_texture_2d(RARCH_GL_FRAMEBUFFER, RARCH_GL_COLOR_ATTACHMENT0,
            GL_TEXTURE_2D, tex, 0);
   }

   if (gl2_check_fb_status(RARCH_GL_FRAMEBUFFER) == RARCH_GL_FRAMEBUFFER_COMPLETE)
   {
      gl_glsl_use(NULL, glsl, idx, true);
      uni = &glsl->uniforms[idx];

      /* As set_params numbers the units */
      gl_glsl_first_texture(glsl, targets, idx - 1, idx, in.names, &in.count);
      for (i = 0; i < glsl->shader->luts; i++)
      {
         if (uni->lut_texture[i] < 0)
            continue;
         glActiveTexture(GL_TEXTURE0 + in.unit);
         glBindTexture(GL_TEXTURE_2D, glsl->lut_textures[i]);
         glUniform1i(uni->lut_texture[i], in.unit++);
      }
      gl_glsl_first_input(glsl, &in, &uni->orig, 0, 1);
      gl_glsl_first_input(glsl, &in, &uni->feedback,
            (unsigned)(glsl->shader->feedback_pass + 1),
            (unsigned)(glsl->shader->feedback_pass + 2));
      if (idx <= passes)
         for (i = 0; i + 1 < idx; i++)
            gl_glsl_first_input(glsl, &in, &uni->pass[i], i + 1, i + 2);
      for (i = 0; i < PREV_TEXTURES; i++)
         gl_glsl_first_input(glsl, &in, &uni->prev[i], 0, 1);
      if (in.num_attribs)
         gl_glsl_set_attribs(glsl, glsl->vbo[idx].vbo_secondary,
               &glsl->vbo[idx].buffer_secondary,
               &glsl->vbo[idx].len_secondary,
               &glsl->vbo[idx].cap_secondary,
               quad, ARRAY_SIZE(quad), in.attribs, in.num_attribs);
      memset(&coords, 0, sizeof(coords));
      coords.vertices      = 4;
      coords.vertex        = quad;
      coords.tex_coord     = quad;
      coords.lut_tex_coord = quad;
      coords.color         = white;
      gl_glsl_set_coords(glsl, &coords);

#if defined(GL_FRAMEBUFFER_SRGB) && !defined(HAVE_OPENGLES)
      if (!last && targets->srgb)
         glEnable(GL_FRAMEBUFFER_SRGB);
#endif
      if (!targets->dither)
         glDisable(GL_DITHER);
      glViewport(0, 0, 4, 4);
      glEnable(GL_SCISSOR_TEST);
      glScissor(0, 0, 0, 0);
      glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
      glDisable(GL_SCISSOR_TEST);
#if defined(GL_FRAMEBUFFER_SRGB) && !defined(HAVE_OPENGLES)
      if (!last && targets->srgb)
         glDisable(GL_FRAMEBUFFER_SRGB);
#endif
      gl_glsl_reset_attrib(glsl);
      glsl->active_idx = 0;
      glUseProgram(0);
   }

   glActiveTexture(GL_TEXTURE0);
   gl2_bind_fb(0);
   if (fbo)
      gl2_delete_fb(1, &fbo);
#ifndef HAVE_OPENGLES
   if (vao)
   {
      glBindVertexArray(0);
      glDeleteVertexArrays(1, &vao);
   }
#endif
   glDeleteTextures((GLsizei)in.count, in.names);
#endif
}

static struct video_shader *gl_glsl_get_current_shader(void *data)
{
   glsl_shader_data_t *glsl = (glsl_shader_data_t*)data;
   if (!glsl)
      return NULL;
   return glsl->shader;
}

static void gl_glsl_get_flags(uint32_t *flags)
{
   BIT32_SET(*flags, GFX_CTX_FLAGS_SHADERS_GLSL);
}

void gl_glsl_set_context_type(bool core_profile,
      unsigned major, unsigned minor)
{
   glsl_viewer_hdr = false;
   glsl_core  = core_profile;
   glsl_major = major;
   glsl_minor = minor;
}


void gl_glsl_set_viewer_hdr(bool enabled)
{
   glsl_viewer_hdr = enabled;
}

static bool gl_glsl_draw_mesh_program(void *shader_data, unsigned vbo, unsigned ibo,
      unsigned count, bool strip, const float *mvp, const float *tint, const float *music)
{
   static const char *attr_names[3] = { "VertexCoord", "TexCoord", "Color" };
   static const GLint attr_sizes[3] = { 3, 2, 4 };
   static const GLenum attr_types[3] = { GL_FLOAT, GL_UNSIGNED_SHORT,
      GL_UNSIGNED_BYTE };
   static const size_t attr_offsets[3] = { 0, 12, 16 };
   glsl_shader_data_t *glsl = (glsl_shader_data_t*)shader_data;
   GLenum mode              = strip ? GL_TRIANGLE_STRIP : GL_TRIANGLES;
   unsigned i;
   struct glsl_mesh_program *state;

   if (!glsl) return false;
   state = music ? &glsl->music_mesh : &glsl->mesh;
   if (state->failed) return false;
   if (!state->id)
   {
      struct shader_program_glsl_data program;
      struct shader_program_info info;
      char *source = music ? gfx_music_deform_glsl() : NULL;
      if (music && !source) return false;
      memset(&program, 0, sizeof(program));
      info.data     = NULL;
      info.vertex   = glsl_core ? stock_vertex_mesh_core   : stock_vertex_mesh_legacy;
      info.fragment = glsl_core ? stock_fragment_mesh_core : stock_fragment_mesh_legacy;
      if (music)
      {
         info.vertex = source;
         info.fragment = stock_music_fragment_core;
      }
      info.combined = NULL;
      info.idx      = 0;
      info.is_file  = false;
      if (!gl_glsl_compile_program(glsl, 0, &program, &info) || !program.id)
      {
         free(source);
         state->failed = true;
         return false;
      }
      free(source);
      state->id  = program.id;
      state->mvp  = glGetUniformLocation(program.id, "MVPMatrix");
      state->tint = glGetUniformLocation(program.id, "Tint");
      state->music = glGetUniformLocation(program.id, "Music");
      state->view = glGetUniformLocation(program.id, "MusicView");
      glUseProgram(program.id);
      {
         GLint sampler = glGetUniformLocation(program.id, "Texture");
         if (sampler >= 0) glUniform1i(sampler, 0);
      }
      for (i = 0; i < 3; i++)
         state->attr[i] = glGetAttribLocation(program.id, attr_names[i]);
      if (state->mvp < 0 || state->attr[0] < 0)
      {
         glDeleteProgram(state->id);
         state->id    = 0;
         state->failed = true;
         return false;
      }
   }

   glUseProgram(state->id);
   glUniformMatrix4fv(state->mvp, 1, GL_FALSE, mvp);
   if (state->tint >= 0)
      glUniform4fv(state->tint, 1, tint);

   if (music)
   {
      if (state->music >= 0) glUniform4fv(state->music, 1, music);
      if (state->view >= 0) glUniform4fv(state->view, 1, music + 4);
   }
   /* Read as the mesh stores it, 20 bytes a vertex */
   glBindBuffer(GL_ARRAY_BUFFER, vbo);
   for (i = 0; i < 3; i++)
   {
      if (state->attr[i] < 0)
         continue;
      glEnableVertexAttribArray(state->attr[i]);
      glVertexAttribPointer(state->attr[i], attr_sizes[i],
            attr_types[i], i ? GL_TRUE : GL_FALSE, 20,
            (const GLvoid*)(uintptr_t)attr_offsets[i]);
   }
   if (ibo)
   {
      glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
      glDrawElements(mode, count, GL_UNSIGNED_SHORT, (const GLvoid*)0);
      glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
   }
   else
      glDrawArrays(mode, 0, count);
   for (i = 0; i < 3; i++)
      if (state->attr[i] >= 0)
         glDisableVertexAttribArray(state->attr[i]);
   glBindBuffer(GL_ARRAY_BUFFER, 0);

   /* Whatever the caller draws next draws with its own program */
   glUseProgram(gl_glsl_program(glsl, glsl->active_idx)->id);
   return true;
}
bool gl_glsl_draw_mesh(void *data, unsigned vbo, unsigned ibo,
      unsigned count, bool strip, const float *mvp, const float *tint)
{
   return gl_glsl_draw_mesh_program(data, vbo, ibo, count, strip, mvp, tint, NULL);
}
bool gl_glsl_draw_music_mesh(void *data, unsigned vbo, unsigned count,
      const float *mvp, const float *tint, const float *music)
{
   return gl_glsl_draw_mesh_program(data, vbo, 0, count, false, mvp, tint, music);
}


#ifndef GL_CLAMP_TO_BORDER
#define GL_CLAMP_TO_BORDER 0x812D
#endif

/* The in-place record's programs let go of */
static void gl_glsl_in_place_free(glsl_shader_data_t *glsl)
{
   unsigned i;
   struct glsl_in_place *ip = &glsl->in_place;
   for (i = 0; i < ip->count; i++)
   {
      if (ip->pass[i].prg.id)
         glDeleteProgram(ip->pass[i].prg.id);
      gl_glsl_params_free(&ip->pass[i].uni);
   }
   free(ip->pass);
   memset(ip, 0, sizeof(*ip));
}

/* 1 when @name is the frame in program @p (the first pass's input, the
 * original, or PassPrev@p, which is the original too), 0 when it is a
 * sampler the pass is given otherwise, -1 when it is anything else:
 * earlier frames, which only copies hold, or a *Texture name nothing
 * binds. A name not ending in Texture is never bound, so it keeps the
 * unit 0 every sampler links with, which holds the pass's input */
static int gl_glsl_in_place_sampler(const glsl_shader_data_t *glsl,
      unsigned p, const char *name)
{
   unsigned k;
   const char *pre[3];
   size_t len = strlen(name);
   for (k = 0; k < glsl->shader->luts; k++)
      if (string_is_equal(name, glsl->shader->lut[k].id))
         return 0;
   if (len < 7 || !string_is_equal(name + len - 7, "Texture"))
      return p == 1 ? 1 : 0;
   pre[0] = glsl->shader->prefix;
   pre[1] = glsl_prefixes[0];
   pre[2] = glsl_prefixes[1];
   for (k = 0; k < 3; k++)
   {
      char base[64];
      size_t pl = strlen(pre[k]);
      unsigned n, i;
      char tail;
      if (pl + 7 > len || strncmp(name, pre[k], pl))
         continue;
      if (len - 7 - pl >= sizeof(base))
         continue;
      memcpy(base, name + pl, len - 7 - pl);
      base[len - 7 - pl] = '\0';
      if (!*base)
         return p == 1 ? 1 : 0;
      if (string_is_equal(base, "Orig"))
         return 1;
      if (string_is_equal(base, "Feedback"))
         return 0;
      if (sscanf(base, "PassPrev%u%c", &n, &tail) == 1)
         return n == p ? 1 : n < p ? 0 : -1;
      if (sscanf(base, "Pass%u%c", &n, &tail) == 1)
         return n && n < p ? 0 : -1;
      for (i = 0; i + 1 < p; i++)
         if (     *glsl->shader->pass[i].alias
               && string_is_equal(base, glsl->shader->pass[i].alias))
            return 0;
   }
   return -1;
}

/* Program @p's frame sampler names into @names (up to @cap, @len each),
 * their count, or -1 when it reads something only a copy can give */
static int gl_glsl_in_place_names(const glsl_shader_data_t *glsl,
      unsigned p, char (*names)[64], unsigned cap)
{
   GLint i, count = 0;
   int num        = 0;
   GLuint prog    = glsl->prg[p].id;
   if (!prog)
      return -1;
   glGetProgramiv(prog, GL_ACTIVE_UNIFORMS, &count);
   for (i = 0; i < count; i++)
   {
      char name[64];
      char *bracket;
      int kind;
      GLint size  = 0;
      GLenum type = 0;
      name[0]     = '\0';
      glGetActiveUniform(prog, (GLuint)i, sizeof(name), NULL, &size, &type,
            name);
      if (type != GL_SAMPLER_2D)
         continue;
      if ((bracket = strchr(name, '[')))
         *bracket = '\0';
      if ((kind = gl_glsl_in_place_sampler(glsl, p, name)) < 0)
         return -1;
      if (kind)
      {
         if ((unsigned)num == cap)
            return -1;
         strlcpy(names[num++], name, sizeof(names[0]));
      }
   }
   return num;
}

bool gl_glsl_in_place(void *shader_data, unsigned filter, unsigned wrap)
{
   unsigned key;
   enum glsl_rect_mode mode;
   unsigned p, passes;
   glsl_shader_data_t *glsl = (glsl_shader_data_t*)shader_data;
   struct glsl_in_place *ip;

#if defined(VITA)
   /* Its shaders name the frame vTexture, which is not looked for */
   return false;
#endif
   if (!glsl || !glsl->shader)
      return false;
   ip = &glsl->in_place;
   if (filter == GL_LINEAR && wrap == GL_CLAMP_TO_EDGE)
      mode = GLSL_RECT_LINEAR_EDGE;
   else if (filter == GL_NEAREST && wrap == GL_CLAMP_TO_EDGE)
      mode = GLSL_RECT_NEAREST_EDGE;
   else if (filter == GL_NEAREST && wrap == GL_REPEAT)
      mode = GLSL_RECT_NEAREST_REPEAT;
   else if (filter == GL_NEAREST && wrap == GL_MIRRORED_REPEAT)
      mode = GLSL_RECT_NEAREST_MIRROR;
   else if (filter == GL_NEAREST && wrap == GL_CLAMP_TO_BORDER)
      mode = GLSL_RECT_NEAREST_BORDER;
   else
      return false;
   key = 1 + (unsigned)mode;
   if (ip->key == key)
      return ip->ok;

   /* Another filter or wrap: the rewrite for it, tried once */
   gl_glsl_in_place_end(glsl);
   gl_glsl_in_place_free(glsl);
   ip->key  = key;
   ip->mode = mode;
   passes   = glsl->shader->passes;
   if (     !passes || passes + 1 >= GFX_MAX_SHADERS
         || !(ip->pass = (struct glsl_in_place_pass*)
            calloc(passes, sizeof(*ip->pass))))
      return false;
   for (p = 1; p <= passes; p++)
   {
      char names[4][64];
      const char *list[4];
      struct shader_program_info info;
      struct glsl_in_place_pass *ipp;
      char *vertex, *fragment;
      int i, num = gl_glsl_in_place_names(glsl, p, names, 4);
      bool made  = false;
      if (num < 0)
         return false;
      if (!num)
         continue;
      for (i = 0; i < num; i++)
         list[i] = names[i];
      ipp      = &ip->pass[ip->count];
      vertex   = glsl_rect_rewrite(
            gl_glsl_pass_vertex(glsl, p - 1), list, (unsigned)num, mode);
      fragment = glsl_rect_rewrite(
            gl_glsl_pass_fragment(glsl, p - 1), list, (unsigned)num, mode);
      if (vertex && fragment)
      {
         info.vertex   = vertex;
         info.fragment = fragment;
         info.is_file  = false;
         glsl->quiet   = true;
         made          = gl_glsl_compile_program(glsl, p, &ipp->prg, &info);
         glsl->quiet   = false;
      }
      free(vertex);
      free(fragment);
      if (!made)
         return false;
      ip->count++;
      ipp->idx = p;
      gl_glsl_find_uniforms(glsl, p, ipp->prg.id, &ipp->uni);
      ipp->loc[0] = glGetUniformLocation(ipp->prg.id, GLSL_RECT_NAME_RECT);
      ipp->loc[1] = glGetUniformLocation(ipp->prg.id, GLSL_RECT_NAME_CLAMP);
      ipp->loc[2] = glGetUniformLocation(ipp->prg.id, GLSL_RECT_NAME_TEXELS);
   }
   if ((ip->ok = ip->count > 0))
      RARCH_LOG("[GLSL] %u of %u passes read a hardware frame's views "
            "where they lie.\n", ip->count, passes);
   return ip->ok;
}

/* @a and @b exchanged, @size bytes, through a little stack */
static void gl_glsl_swap_bytes(void *a, void *b, size_t size)
{
   unsigned char tmp[256];
   unsigned char *x = (unsigned char*)a;
   unsigned char *y = (unsigned char*)b;
   while (size)
   {
      size_t n = size < sizeof(tmp) ? size : sizeof(tmp);
      memcpy(tmp, x, n);
      memcpy(x, y, n);
      memcpy(y, tmp, n);
      x    += n;
      y    += n;
      size -= n;
   }
}

/* The passes' programs and uniforms, and the rewritten ones, change
 * places */
static void gl_glsl_in_place_swap(glsl_shader_data_t *glsl)
{
   unsigned i;
   struct glsl_in_place *ip = &glsl->in_place;
   for (i = 0; i < ip->count; i++)
   {
      struct glsl_in_place_pass *ipp = &ip->pass[i];
      gl_glsl_swap_bytes(&glsl->prg[ipp->idx], &ipp->prg, sizeof(ipp->prg));
      gl_glsl_swap_bytes(&glsl->uniforms[ipp->idx], &ipp->uni,
            sizeof(ipp->uni));
   }
   glsl->mvp_program = 0;
   ip->swapped = !ip->swapped;
}

void gl_glsl_in_place_begin(void *shader_data, bool flipped,
      unsigned view_pos, unsigned view_dims, unsigned frame_h,
      unsigned tex_dims)
{
   unsigned i;
   float v[12];
   glsl_shader_data_t *glsl = (glsl_shader_data_t*)shader_data;
   struct glsl_in_place *ip;
   if (!glsl || !glsl->in_place.ok)
      return;
   ip = &glsl->in_place;
   if (!ip->swapped)
      gl_glsl_in_place_swap(glsl);
   glsl_rect_values(ip->mode, flipped, (unsigned)VIDEO_POS_X(view_pos),
         (unsigned)VIDEO_POS_Y(view_pos), VIDEO_SCALE_W(view_dims),
         VIDEO_SCALE_H(view_dims), frame_h, VIDEO_SCALE_W(tex_dims),
         VIDEO_SCALE_H(tex_dims), v);
   for (i = 0; i < ip->count; i++)
   {
      const struct glsl_in_place_pass *ipp = &ip->pass[i];
      glUseProgram(glsl->prg[ipp->idx].id);
      if (ipp->loc[0] >= 0)
         glUniform4fv(ipp->loc[0], 1, v);
      if (ipp->loc[1] >= 0)
         glUniform4fv(ipp->loc[1], 1, v + 4);
      if (ipp->loc[2] >= 0)
         glUniform4fv(ipp->loc[2], 1, v + 8);
   }
}

void gl_glsl_in_place_end(void *shader_data)
{
   glsl_shader_data_t *glsl = (glsl_shader_data_t*)shader_data;
   if (glsl && glsl->in_place.swapped)
      gl_glsl_in_place_swap(glsl);
}

static void gl_glsl_viewer_free(glsl_shader_data_t *glsl)
{
   unsigned i;
   for (i = 0; i < glsl->viewer.count; i++)
   {
      if (glsl->viewer.pass[i].prg.id)
         glDeleteProgram(glsl->viewer.pass[i].prg.id);
      gl_glsl_params_free(&glsl->viewer.pass[i].uni);
   }
   free(glsl->viewer.pass);
   memset(&glsl->viewer, 0, sizeof(glsl->viewer));
   memset(glsl->viewer_pass, 0, sizeof(glsl->viewer_pass));
   glsl->viewer_active = false;
   glsl->viewer_next   = 0;
}

/* Reflect the programs which were actually linked: inactive stage samplers
 * need no rewrite. History, unlike pass output and LUTs, holds raw frames. */
static int gl_glsl_viewer_names(const glsl_shader_data_t *glsl,
      unsigned p, char (*names)[64], unsigned cap)
{
   GLint i, count = 0;
   int num = 0;
   glGetProgramiv(glsl->prg[p].id, GL_ACTIVE_UNIFORMS, &count);
   for (i = 0; i < count; i++)
   {
      char name[64], *bracket;
      GLint size = 0, location;
      GLsizei length = 0;
      GLenum type = 0;
      unsigned j;
      int kind;
      glGetActiveUniform(glsl->prg[p].id, (GLuint)i, sizeof(name),
            &length, &size, &type, name);
      if (type != GL_SAMPLER_2D) continue;
      if (length >= (GLsizei)sizeof(name) - 1) return -1;
      location = glGetUniformLocation(glsl->prg[p].id, name);
      if ((bracket = strchr(name, '['))) *bracket = '\0';
      kind = gl_glsl_in_place_sampler(glsl, p, name);
      for (j = 0; j < PREV_TEXTURES; j++)
         if (location >= 0 && location == glsl->uniforms[p].prev[j].texture)
            kind = 1;
      if (kind < 0) return -1;
      if (kind)
      {
         if ((unsigned)num == cap) return -1;
         strlcpy(names[num++], name, sizeof(names[0]));
      }
   }
   return num;
}

/* Through the passes to the next that has to be compiled, that included. There is
 * more to do while viewer.pass is there and viewer.ok is not. */
static void gl_glsl_viewer_step(glsl_shader_data_t *glsl)
{
   struct glsl_in_place *viewer = &glsl->viewer;
   unsigned p, passes = glsl->shader->passes;
   if (!viewer->pass)
   {
      glsl->viewer_tried = true;
      if (!passes || passes + 1 >= GFX_MAX_SHADERS
            || !(viewer->pass = (struct glsl_in_place_pass*)
               calloc(passes, sizeof(*viewer->pass)))) return;
   }
   while ((p = ++glsl->viewer_next) <= passes)
   {
      GLint count = 0;
      char (*names)[64];
      const char **list;
      struct shader_program_info info;
      struct glsl_in_place_pass *pass = &viewer->pass[viewer->count];
      char *vertex = NULL, *fragment = NULL;
      bool vertex_changed = false, fragment_changed = false, made = false;
      int i, num;
      glGetProgramiv(glsl->prg[p].id, GL_ACTIVE_UNIFORMS, &count);
      if (count < 0 || (size_t)count > (size_t)-1 / sizeof(*names)
            || (size_t)count > (size_t)-1 / sizeof(*list)) goto fail;
      if (!count) continue;
      names = (char (*)[64])calloc((size_t)count, sizeof(*names));
      list = (const char**)calloc((size_t)count, sizeof(*list));
      if (!names || !list) { free(names); free((void*)list); goto fail; }
      num = gl_glsl_viewer_names(glsl, p, names, (unsigned)count);
      for (i = 0; i < num; i++) list[i] = names[i];
      if (num > 0)
      {
         vertex = glsl_colour_rewrite(gl_glsl_pass_vertex(glsl, p - 1),
               list, (unsigned)num, &vertex_changed);
         fragment = glsl_colour_rewrite(gl_glsl_pass_fragment(glsl, p - 1),
               list, (unsigned)num, &fragment_changed);
      }
      free(names);
      free((void*)list);
      if (!num) continue;
      if (vertex && fragment)
      {
         if (!vertex_changed && !fragment_changed)
         {
            free(vertex);
            free(fragment);
            continue;
         }
         info.vertex = vertex;
         info.fragment = fragment;
         info.is_file = false;
         glsl->quiet = true;
         made = gl_glsl_compile_program(glsl, p, &pass->prg, &info);
         glsl->quiet = false;
      }
      free(vertex);
      free(fragment);
      if (!made) goto fail;
      viewer->count++;
      pass->idx = p;
      glsl->viewer_pass[p] = pass;
      gl_glsl_find_uniforms(glsl, p, pass->prg.id, &pass->uni);
      pass->loc[0] = glGetUniformLocation(pass->prg.id, GLSL_COLOUR_ROW0);
      pass->loc[1] = glGetUniformLocation(pass->prg.id, GLSL_COLOUR_ROW1);
      pass->loc[2] = glGetUniformLocation(pass->prg.id, GLSL_COLOUR_ROW2);
      if (p < passes) return;
   }
   viewer->ok = true;
   return;
fail:
   /* Unsupported sampling keeps the correctly coloured plain viewer. */
   gl_glsl_viewer_free(glsl);
}

static void gl_glsl_viewer_prepare(glsl_shader_data_t *glsl)
{
   gl_glsl_viewer_free(glsl);
   do gl_glsl_viewer_step(glsl);
   while (glsl->viewer.pass && !glsl->viewer.ok);
}

#ifdef HAVE_GL_PLANAR
static void gl_glsl_planar_dispose(struct glsl_planar_state *state)
{
   unsigned i;
   if (!state) return;
   if (state->pass)
      for (i = 0; i < state->count; i++)
      {
         if (state->pass[i].prg.id) glDeleteProgram(state->pass[i].prg.id);
         gl_glsl_params_free(&state->pass[i].uni);
      }
   free(state->pass); free(state->loc); free(state);
}

static void gl_glsl_planar_free(glsl_shader_data_t *glsl)
{
   if (!glsl->planar) return;
   gl_glsl_set_media_planar(glsl, NULL, true);
   gl_glsl_planar_dispose(glsl->planar);
   glsl->planar = NULL;
}

static bool gl_glsl_planar_eligible(const glsl_shader_data_t *glsl)
{
   const struct video_shader_pass *pass;
   if (!glsl->shader || !(glsl->shader->flags & SHDR_FLAG_MODERN)
         || !glsl->shader->passes || glsl->shader->passes >= GFX_MAX_SHADERS
         || glsl->shader->luts >= GFX_MAX_TEXTURES
         || glsl->shader->feedback_pass >= 0) return false;
   pass = &glsl->shader->pass[0];
   if (pass->mipmap || pass->wrap != RARCH_WRAP_EDGE
         || (pass->fbo.flags & (FBO_SCALE_FLAG_RGB10_FBO | FBO_SCALE_FLAG_SRGB_FBO))) return false;
   return glsl->shader->passes > 1
      || ((!(pass->fbo.flags & FBO_SCALE_FLAG_VALID) || GFX_FBO_SCALE_IS_VIEWPORT(&pass->fbo))
            && !(pass->fbo.flags & (FBO_SCALE_FLAG_FP_FBO | FBO_SCALE_FLAG_SRGB_FBO)));
}

static bool gl_glsl_planar_lut(const glsl_shader_data_t *glsl,
      const char *name)
{
   unsigned i;
   for (i = 0; i < glsl->shader->luts; i++)
      if (string_is_equal(name, glsl->shader->lut[i].id)) return true;
   return false;
}

static struct glsl_planar_state *gl_glsl_planar_begin(
      const glsl_shader_data_t *glsl)
{
   GLint combined = 0, fragment_limit = 0;
   struct glsl_planar_state *state;
   if (!gl_glsl_planar_eligible(glsl)
         || gl_glsl_get_prev_textures((void*)glsl)) return NULL;
   glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &combined);
   glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &fragment_limit);
   if (combined < (GLint)glsl->shader->luts + 4
         || fragment_limit < (GLint)glsl->shader->luts + 3) return NULL;
   if (!(state = (struct glsl_planar_state*)calloc(1, sizeof(*state)))) return NULL;
   state->count = glsl->shader->passes;
   state->unit = glsl->shader->luts + 1;
   state->pass = (struct glsl_in_place_pass*)calloc(state->count, sizeof(*state->pass));
   state->loc = (GLint (*)[6])calloc(state->count, sizeof(*state->loc));
   if (state->pass && state->loc) return state;
   gl_glsl_planar_dispose(state);
   return NULL;
}

/* As gl_glsl_viewer_step(): more to do while there is a state, not ready */
static void gl_glsl_planar_step(glsl_shader_data_t *glsl)
{
   static const char *const uniforms[6] = { "RARCH_P_Y", "RARCH_P_C0", "RARCH_P_C1",
      "RARCH_P_Size", "RARCH_P_Coef", "RARCH_P_Filter" };
   struct glsl_planar_state *state = glsl->planar;
   char (*names)[64] = NULL;
   const char **list = NULL;
   char *vertex = NULL, *fragment = NULL;
   GLint combined = 0, fragment_limit = 0;
   unsigned p;
   if (!state)
   {
      glsl->planar_tried = true;
      if (!(state = gl_glsl_planar_begin(glsl))) return;
      glsl->planar = state;
   }
   /* changed since it was begun */
   if (     state->count != glsl->shader->passes
         || state->unit != glsl->shader->luts + 1) goto fail;
   glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &combined);
   glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &fragment_limit);
   while ((p = ++state->next) <= state->count)
   {
      struct shader_program_info info;
      struct glsl_in_place_pass *out = &state->pass[p - 1];
      const struct shader_uniforms *uni = &glsl->uniforms[p];
      GLint count = 0;
      int num, i;
      unsigned aux = 0, samplers = 0;
      bool vc = false, fc = false, compiled;
      glGetProgramiv(glsl->prg[p].id, GL_ACTIVE_UNIFORMS, &count);
      if (count < 0 || (size_t)count > (size_t)-1 / sizeof(*names)
            || (size_t)count > (size_t)-1 / sizeof(*list)) goto fail;
      if (count)
      {
         names = (char (*)[64])calloc((size_t)count, sizeof(*names));
         list = (const char**)calloc((size_t)count, sizeof(*list));
         if (!names || !list) goto fail;
      }
      num = gl_glsl_viewer_names(glsl, p, names, (unsigned)count);
      if (num < 0) goto fail;
      if (num)
      {
         for (i = 0; i < num; i++) list[i] = names[i];
         vertex = glsl_planar_rewrite(gl_glsl_pass_vertex(glsl, p - 1), list, (unsigned)num, &vc);
         fragment = glsl_planar_rewrite(gl_glsl_pass_fragment(glsl, p - 1), list, (unsigned)num, &fc);
         if (!vertex || !fragment || (!vc && !fc)) goto fail;
         info.vertex = vertex; info.fragment = fragment; info.is_file = false;
         glsl->quiet = true;
         compiled = gl_glsl_compile_program(glsl, p, &out->prg, &info);
         glsl->quiet = false;
         if (!compiled) goto fail;
         gl_glsl_find_uniforms(glsl, p, out->prg.id, &out->uni);
         out->idx = p;
         uni = &out->uni;
         for (i = 0; i < 6; i++) state->loc[p - 1][i] = glGetUniformLocation(out->prg.id, uniforms[i]);
         state->made++;
      }
      /* No pass may retain an unconverted raw-frame binding. */
      if (uni->orig.texture >= 0 || uni->feedback.texture >= 0) goto fail;
      for (i = 0; i < PREV_TEXTURES; i++)
         if (uni->prev[i].texture >= 0) goto fail;
      for (i = 0; i + 1 < (int)p; i++)
         if (uni->pass[i].texture >= 0) aux++;
      if ((unsigned)combined < state->unit + 3 + aux) goto fail;
      glGetProgramiv(out->prg.id ? out->prg.id : glsl->prg[p].id, GL_ACTIVE_UNIFORMS, &count);
      for (i = 0; i < count; i++)
      {
         char name[64]; GLenum type = 0; GLint size = 0; GLsizei len = 0;
         int kind;
         glGetActiveUniform(out->prg.id ? out->prg.id : glsl->prg[p].id,
               (GLuint)i, sizeof(name), &len, &size, &type, name);
         if (type != GL_SAMPLER_2D) continue;
         samplers++;
         if (out->prg.id && !strncmp(name, "RARCH_P_", 8)) continue;
         kind = gl_glsl_in_place_sampler(glsl, p, name);
         if (kind < 0 || kind == 1) goto fail;
         if (p == 1 && !gl_glsl_planar_lut(glsl, name)) goto fail;
      }
      if (samplers > (unsigned)fragment_limit) goto fail;
      free(vertex); vertex = NULL; free(fragment); fragment = NULL;
      free(names); names = NULL; free((void*)list); list = NULL;
      if (num && p < state->count) return;
   }
   if (!state->made) goto fail;
#if !defined(HAVE_OPENGLES) || defined(HAVE_OPENGLES3)
#ifdef HAVE_OPENGLES
   state->sampler_objects = gl_check_capability(GL_CAPS_GLES3_SUPPORTED);
#else
   {
      const char *version = (const char*)glGetString(GL_VERSION);
      unsigned major = 0, minor = 0;
      if (version) sscanf(version, "%u.%u", &major, &minor);
      state->sampler_objects = major > 3 || (major == 3 && minor >= 3)
         || gl_query_extension("GL_ARB_sampler_objects");
   }
#endif
#endif
   state->ready = true;
   return;
fail:
   gl_glsl_planar_free(glsl);
   free(vertex); free(fragment); free(names); free((void*)list);
}

static void gl_glsl_planar_prepare(glsl_shader_data_t *glsl)
{
   gl_glsl_planar_free(glsl);
   do gl_glsl_planar_step(glsl);
   while (glsl->planar && !glsl->planar->ready);
}

static unsigned gl_glsl_planar_size(unsigned input, unsigned viewport,
      unsigned original, enum gfx_scale_type type, float scale, unsigned absolute)
{
   switch (type)
   {
      case RARCH_SCALE_ABSOLUTE: return absolute;
      case RARCH_SCALE_VIEWPORT: return (unsigned)(viewport * scale);
      case RARCH_SCALE_ORIGINAL: return (unsigned)(original * scale);
      default: break;
   }
   return (unsigned)(input * scale);
}

/* How often each pass reads the movie, found once */
static void gl_glsl_planar_count(glsl_shader_data_t *glsl)
{
   unsigned p;
   glsl->planar_counted = true;
   for (p = 1; p <= glsl->shader->passes; p++)
   {
      GLint count           = 0;
      char (*names)[64]     = NULL;
      const char **list     = NULL;
      unsigned reads        = GLSL_PLANAR_READS_MAX;
      glGetProgramiv(glsl->prg[p].id, GL_ACTIVE_UNIFORMS, &count);
      if (count <= 0)
         reads              = 0;
      else if (  (names = (char (*)[64])calloc((size_t)count, sizeof(*names)))
              && (list  = (const char**)calloc((size_t)count, sizeof(*list))))
      {
         int i, num         = gl_glsl_viewer_names(glsl, p, names, (unsigned)count);
         for (i = 0; i < num; i++)
            list[i]         = names[i];
         if (num >= 0)
            reads           = num ? glsl_planar_reads(
                  gl_glsl_pass_fragment(glsl, p - 1), list, (unsigned)num) : 0;
      }
      free(names);
      free((void*)list);
      glsl->planar_reads[p - 1] = (uint8_t)reads;
   }
}

/* As measured: what the conversion costs for each of the movie's pixels, and
 * what a read of the planes does beyond one of an RGB texture, where a linear
 * one takes four pixels */
#define GLSL_PLANAR_COST_CONVERT 6.0f
#define GLSL_PLANAR_COST_NEAREST 3.0f
#define GLSL_PLANAR_COST_LINEAR  10.0f

bool gl_glsl_media_planar_pays(void *data, unsigned source_dims, unsigned dims)
{
   glsl_shader_data_t *glsl = (glsl_shader_data_t*)data;
   unsigned p, sw = VIDEO_SCALE_W(source_dims), sh = VIDEO_SCALE_H(source_dims);
   unsigned w  = sw, h = sh;
   bool smooth = true;
   float cost  = 0.0f;
   if (     !glsl || glsl->lent || glsl->in_place.swapped
         || !gl_glsl_planar_eligible(glsl))
      return false;
   if (!glsl->planar_counted)
      gl_glsl_planar_count(glsl);
   gl_glsl_filter_type(glsl, 1, &smooth);
   for (p = 0; p < glsl->shader->passes; p++)
   {
      const struct gfx_fbo_scale *scale = &glsl->shader->pass[p].fbo;
      if (scale->flags & FBO_SCALE_FLAG_VALID)
      {
         w = gl_glsl_planar_size(w, VIDEO_SCALE_W(dims), sw, scale->type_x,
               scale->scale_x, scale->abs_x);
         h = gl_glsl_planar_size(h, VIDEO_SCALE_H(dims), sh, scale->type_y,
               scale->scale_y, scale->abs_y);
      }
      else if (p + 1 == glsl->shader->passes)
      {
         w = VIDEO_SCALE_W(dims);
         h = VIDEO_SCALE_H(dims);
      }
      cost += (float)w * h * glsl->planar_reads[p];
   }
   cost *= smooth ? GLSL_PLANAR_COST_LINEAR : GLSL_PLANAR_COST_NEAREST;
   if (cost > GLSL_PLANAR_COST_CONVERT * sw * sh)
      return false;
   glsl_media_dims[0] = source_dims;
   glsl_media_dims[1] = dims;
   return true;
}

bool gl_glsl_set_media_planar(void *data, const struct gl_planar_sample *sample,
      bool ask)
{
   glsl_shader_data_t *glsl = (glsl_shader_data_t*)data;
   struct glsl_planar_state *state;
   GLint program = 0, active = GL_TEXTURE0;
   unsigned i;
   bool smooth = true;
   if (!glsl) return false;
   state = glsl->planar;
   if (!sample)
   {
      if (!glsl->planar_active) return true;
      glsl->planar_active = false;
      glsl->mvp_program = 0;
      if (ask) glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
      for (i = 0; i < 3; i++)
      {
         glActiveTexture(GL_TEXTURE0 + state->unit + i);
         /* A history release can retire an old binding during the draw.
          * Rebinding its deleted name would create an empty texture. */
         if (state->binding[i] && !glIsTexture((GLuint)state->binding[i])) state->binding[i] = 0;
         glBindTexture(GL_TEXTURE_2D, (GLuint)state->binding[i]);
#if !defined(HAVE_OPENGLES) || defined(HAVE_OPENGLES3)
         if (state->sampler_objects) glBindSampler(state->unit + i, (GLuint)state->sampler[i]);
#endif
      }
      glActiveTexture((GLenum)active);
      return true;
   }
   glsl_media_used |= GLSL_MEDIA_PLANES;
   /* Until its programs are there it is drawn from RGB */
   if (     !glsl->lent && !glsl->in_place.swapped
         && (state ? !state->ready : !glsl->planar_tried))
   {
      glGetIntegerv(GL_CURRENT_PROGRAM, &program);
      gl_glsl_planar_step(glsl);
      glUseProgram((GLuint)program);
      state = glsl->planar;
   }
   if (!state || !state->ready || !gl_glsl_planar_eligible(glsl)
         || state->unit != glsl->shader->luts + 1
         || state->count != glsl->shader->passes || glsl->planar_active
         || glsl->viewer_active || glsl->in_place.swapped
         || !sample->planes[0] || !sample->planes[1] || !sample->planes[2]) return false;
   state->active = GL_TEXTURE0;
   if (ask)
   {
      glGetIntegerv(GL_ACTIVE_TEXTURE, &state->active);
      glGetIntegerv(GL_CURRENT_PROGRAM, &program);
   }
   else /* the one use() bound last */
      program = (GLint)gl_glsl_program(glsl, glsl->active_idx)->id;
   for (i = 0; i < 3; i++)
   {
      glActiveTexture(GL_TEXTURE0 + state->unit + i);
      state->binding[i] = 0;
      if (ask) glGetIntegerv(GL_TEXTURE_BINDING_2D, &state->binding[i]);
#if !defined(HAVE_OPENGLES) || defined(HAVE_OPENGLES3)
      if (state->sampler_objects)
      {
         state->sampler[i] = 0;
         if (ask) glGetIntegerv(GL_SAMPLER_BINDING, &state->sampler[i]);
         glBindSampler(state->unit + i, 0);
      }
#endif
      glBindTexture(GL_TEXTURE_2D, sample->planes[i]);
   }
   gl_glsl_filter_type(glsl, 1, &smooth);
   for (i = 0; i < state->count; i++)
   {
      unsigned j;
      const GLint *loc = state->loc[i];
      if (!state->pass[i].prg.id) continue;
      glUseProgram(state->pass[i].prg.id);
      for (j = 0; j < 3; j++) glUniform1i(loc[j], state->unit + j);
      glUniform4fv(loc[3], 1, sample->size);
      glUniform4fv(loc[4], 2, sample->coef);
      glUniform2f(loc[5], smooth ? 1.0f : 0.0f, sample->rg ? 1.0f : 0.0f);
   }
   glsl->mvp_program = 0;
   glsl->planar_active = true;
   glUseProgram((GLuint)program);
   glActiveTexture((GLenum)state->active);
   return true;
}
#endif


static bool gl_glsl_set_media_colour(void *data, const float *rows)
{
   glsl_shader_data_t *glsl = (glsl_shader_data_t*)data;
   struct glsl_in_place *viewer = &glsl->viewer;
   unsigned i, j;
   if (rows)
   {
      glsl_media_used |= GLSL_MEDIA_HDR;
      /* Until its programs are there it is drawn without the preset */
      if (     !viewer->ok && !glsl->lent && !glsl->in_place.swapped
            && (viewer->pass || !glsl->viewer_tried))
      {
         GLint program = 0;
         glGetIntegerv(GL_CURRENT_PROGRAM, &program);
         gl_glsl_viewer_step(glsl);
         glUseProgram((GLuint)program);
      }
      if (!viewer->ok || glsl->in_place.swapped) return false;
   }
   if ((rows != NULL) != glsl->viewer_active)
   {
      glsl->mvp_program = 0;
      glsl->viewer_active = rows != NULL;
   }
   if (rows)
      for (i = 0; i < viewer->count; i++)
      {
         const struct glsl_in_place_pass *pass = &viewer->pass[i];
         glUseProgram(pass->prg.id);
         for (j = 0; j < 3; j++)
            if (pass->loc[j] >= 0) glUniform4fv(pass->loc[j], 1, rows + j * 4);
      }
   return true;
}

static void gl_glsl_set_media_source(void *data, unsigned dims)
{
   glsl_shader_data_t *glsl  = (glsl_shader_data_t*)data;
   glsl->media_source_dims   = dims;
   glsl->media_source_aspect = 0.0f;
}

void gl_glsl_set_media_aspect(void *data, float aspect)
{
   ((glsl_shader_data_t*)data)->media_source_aspect = aspect;
}

void gl_glsl_set_rotation_override(void *data, int rot)
{
   ((glsl_shader_data_t*)data)->rotation_override = (rot < 0)
      ? 0 : (uint8_t)((rot & 3) + 1);
}

const shader_backend_t gl_glsl_backend = {
   gl_glsl_init,
   gl_glsl_deinit,
   gl_glsl_set_params,
   gl_glsl_set_uniform_parameter,
   gl_glsl_compile_program,
   gl_glsl_use,
   gl_glsl_num,
   gl_glsl_filter_type,
   gl_glsl_wrap_type,
   gl_glsl_shader_scale,
   gl_glsl_set_coords,
   gl_glsl_set_mvp,
   gl_glsl_get_prev_textures,
   gl_glsl_get_feedback_pass,
   gl_glsl_mipmap_input,
   gl_glsl_get_current_shader,
   gl_glsl_get_flags,

   RARCH_SHADER_GLSL,
   "glsl",
   gl_glsl_set_media_source,
   gl_glsl_set_media_colour
};
