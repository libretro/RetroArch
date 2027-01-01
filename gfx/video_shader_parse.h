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

#ifndef __VIDEO_SHADER_PARSE_H
#define __VIDEO_SHADER_PARSE_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <boolean.h>
#include <retro_atomic.h>
#include <retro_inline.h>
#include <retro_common_api.h>
#include <retro_miscellaneous.h>
#include <file/config_file.h>
#include <file/file_path.h>

#include "../configuration.h"

#ifndef GFX_MAX_SHADERS
#define GFX_MAX_SHADERS 64
#endif

#ifndef GFX_MAX_TEXTURES
#define GFX_MAX_TEXTURES 64
#endif

#ifndef GFX_MAX_PARAMETERS
#define GFX_MAX_PARAMETERS 1024
#endif

#ifndef GFX_MAX_FRAME_HISTORY
#define GFX_MAX_FRAME_HISTORY 128
#endif

#define RARCH_WILDCARD_DELIMITER "$"

/**
 * video_shader_parse_type:
 * @path              : Shader path.
 *
 * Parses type of shader.
 *
 * Returns: value of shader type if it could be determined,
 * otherwise RARCH_SHADER_NONE.
 **/
#define video_shader_parse_type(path) video_shader_get_type_from_ext(path_get_extension((path)), NULL)

RETRO_BEGIN_DECLS

enum rarch_shader_type
{
   RARCH_SHADER_NONE = 0,
   RARCH_SHADER_CG,
   RARCH_SHADER_HLSL,
   RARCH_SHADER_GLSL,
   RARCH_SHADER_SLANG,
   RARCH_SHADER_METAL
};

enum gfx_scale_type
{
   RARCH_SCALE_INPUT = 0,
   RARCH_SCALE_ABSOLUTE,
   RARCH_SCALE_VIEWPORT,
   RARCH_SCALE_ORIGINAL
};

enum
{
   RARCH_FILTER_UNSPEC = 0,
   RARCH_FILTER_LINEAR,
   RARCH_FILTER_NEAREST,
   RARCH_FILTER_MAX
};

enum video_shader_flags
{
   SHDR_FLAG_MODERN    = (1 << 0), /* Only used for XML shaders. */
   /* Indicative of whether shader was modified -
    * for instance from the menus */
   SHDR_FLAG_MODIFIED  = (1 << 1),
   SHDR_FLAG_DISABLED  = (1 << 2),
   SHDR_FLAG_TEMPORARY = (1 << 3)
};

enum gfx_wrap_type
{
   RARCH_WRAP_BORDER = 0, /* Kinda deprecated, but keep as default.
                             Will be translated to EDGE in GLES. */
   RARCH_WRAP_DEFAULT = RARCH_WRAP_BORDER,
   RARCH_WRAP_EDGE,
   RARCH_WRAP_REPEAT,
   RARCH_WRAP_MIRRORED_REPEAT,
   RARCH_WRAP_MAX
};

enum gfx_fbo_scale_flags
{
   FBO_SCALE_FLAG_FP_FBO    = (1 << 0),
   FBO_SCALE_FLAG_SRGB_FBO  = (1 << 1),
   FBO_SCALE_FLAG_VALID     = (1 << 2),
   FBO_SCALE_FLAG_RGB10_FBO = (1 << 3)
};

struct gfx_fbo_scale
{
   unsigned abs_x;
   unsigned abs_y;
   float scale_x;
   float scale_y;
   enum gfx_scale_type type_x;
   enum gfx_scale_type type_y;
   uint8_t flags;
};

/* Whether @s, a pass's scale, is the viewport at 1.0 with no render
 * target format of its own: as the last pass, such a pass draws the
 * same image straight into the backbuffer as through a target of its
 * own copied there. */
#define GFX_FBO_SCALE_IS_VIEWPORT(s) ( \
         ((s)->flags & (FBO_SCALE_FLAG_VALID | FBO_SCALE_FLAG_FP_FBO \
            | FBO_SCALE_FLAG_SRGB_FBO | FBO_SCALE_FLAG_RGB10_FBO)) \
            == FBO_SCALE_FLAG_VALID \
      && (s)->type_x  == RARCH_SCALE_VIEWPORT \
      && (s)->type_y  == RARCH_SCALE_VIEWPORT \
      && (s)->scale_x == 1.0f \
      && (s)->scale_y == 1.0f)

struct video_shader_parameter
{
   int pass;
   /* The value it runs at: the float's bits, set by the frontend while
    * the video thread reads it each frame. Through
    * video_shader_param_get() and video_shader_param_set() only. */
   retro_atomic_int_t current_bits;
   float minimum;
   float initial;
   float maximum;
   float step;
   char id[64];
   char desc[64];
};

static INLINE void video_shader_param_copy(struct video_shader_parameter *dst,
      const struct video_shader_parameter *src)
{
   dst->pass = src->pass;
   retro_atomic_store_relaxed_int(&dst->current_bits,
         retro_atomic_load_relaxed_int((retro_atomic_int_t*)&src->current_bits));
   dst->minimum = src->minimum;
   dst->initial = src->initial;
   dst->maximum = src->maximum;
   dst->step    = src->step;
   memcpy(dst->id, src->id, sizeof(dst->id));
   memcpy(dst->desc, src->desc, sizeof(dst->desc));
}

static INLINE float video_shader_param_get(
      const struct video_shader_parameter *p)
{
   int   bits = retro_atomic_load_relaxed_int(
         (retro_atomic_int_t*)&p->current_bits);
   float v;
   memcpy(&v, &bits, sizeof(v));
   return v;
}

static INLINE void video_shader_param_set(
      struct video_shader_parameter *p, float v)
{
   int bits;
   memcpy(&bits, &v, sizeof(bits));
   retro_atomic_store_relaxed_int(&p->current_bits, bits);
}

struct rarch_dir_shader_list
{
   struct video_shader_path_index *shader_list;
   char *directory;
   char *failed_apply_loaded_path;
   size_t selection;
   bool shader_loaded;
   bool remember_last_preset_dir;
};

struct video_shader_pass
{
   struct gfx_fbo_scale fbo; /* unsigned alignment */
   unsigned filter;
   unsigned frame_count_mod;
   enum gfx_wrap_type wrap;
   struct
   {
      struct
      {
         char *vertex; /* Dynamically allocated. Must be free'd. */
         char *fragment; /* Dynamically allocated. Must be free'd. */
      } string;
      char path[NAME_MAX_LENGTH*2];
   } source;
   char alias[64];
   bool mipmap;
   bool feedback;
   bool use_simulated_res;
};

struct video_shader_lut
{
   unsigned filter;
   enum gfx_wrap_type wrap;
   char id[64];
   char path[NAME_MAX_LENGTH*2];
   bool mipmap;
};

/* This is pretty big, shouldn't be put on the stack.
 * Avoid lots of allocation for convenience. */
struct video_shader
{
   struct video_shader_parameter parameters[GFX_MAX_PARAMETERS]; /* int alignment */
   /* If < 0, no feedback pass is used. Otherwise,
    * the FBO after pass #N is passed a texture to next frame. */
   int feedback_pass;
   int history_size;

   struct video_shader_pass pass[GFX_MAX_SHADERS]; /* unsigned alignment */
   struct video_shader_lut lut[GFX_MAX_TEXTURES];  /* unsigned alignment */
   unsigned passes;
   unsigned luts;
   unsigned num_parameters;
   unsigned variables;

   uint8_t flags;

   char prefix[64];

   /* Path to the root preset */
   char path[PATH_MAX_LENGTH];

   /* Path to the original preset loaded, if this is a preset
    * with the #reference directive, then this will be different
    * than the path */
   char loaded_preset_path[PATH_MAX_LENGTH];

   /* Identifies the pass sources 'parameters' was resolved from: one
    * entry per pass that has a source, in pass order. Appended rather
    * than placed by alignment, so that it leaves every offset ahead of
    * it where it was. */
   int64_t  param_src_mtime[GFX_MAX_SHADERS];
   int64_t  param_src_size[GFX_MAX_SHADERS];
   uint32_t param_src_hash[GFX_MAX_SHADERS];
   unsigned param_src_count;
   /* 0: legacy; 1/2/3: explicit SDR/PQ/scRGB final-pass encoding. */
   unsigned hdr_mode;
   /* The size slang's first pass is told its source has, packed as
    * VIDEO_SCALE_PACK, or 0 for the real one. Taken from the settings
    * when the preset is loaded. */
   unsigned sim_source_dims;
   /* HDR inferred from the final Slang pass's format declaration. */
   bool slang_final_hdr;
};

static INLINE int video_shader_get_hdr_mode(const struct video_shader *shader)
{
   return shader && shader->passes && shader->hdr_mode
      ? (int)shader->hdr_mode - 1 : -1;
}

static INLINE bool video_shader_hdr_output_compatible(
      const struct video_shader *shader, unsigned active_hdr_mode)
{
   int mode = video_shader_get_hdr_mode(shader);
   return mode <= 0 || (unsigned)mode == active_hdr_mode;
}

bool video_shader_check_hdr_output(
      const struct video_shader *shader, unsigned output_mode);

/**
 * video_shader_resolve_parameters:
 * @conf              : Preset file to read from.
 * @shader            : Shader passes handle.
 *
 * Resolves all shader parameters belonging to shaders
 * from the #pragma parameter lines in the shader for each pass.
 *
 * The sources are walked when the set of pass sources, or any of the
 * files behind it, differs from the one the parameters currently held
 * came from. Otherwise those parameters stand, reset to their initial
 * values as a walk would leave them.
 **/
void video_shader_resolve_parameters(struct video_shader *shader);

/**
 * video_shader_load_current_parameter_values:
 * @conf              : Preset file to read from.
 * @shader            : Shader passes handle.
 *
 * Reads the current value for all parameters from config file.
 *
 * Returns: true (1) if successful, otherwise false (0).
 **/
bool video_shader_load_current_parameter_values(config_file_t *conf, struct video_shader *shader);

/**
 * video_shader_load_preset_into_shader:
 * @path              : Path to preset file, could be a Simple Preset (including a #reference) or Full Preset
 * @shader            : Shader
 *
 * Loads preset file to a shader including passes, textures and parameters
 *
 * Returns: true (1) if successful, otherwise false (0).
 **/
/* Struct copy of a driver's loaded shader for menu use: everything
 * but the driver-owned pass source strings, which are cleared in
 * the copy. Replaces a full re-parse of the preset chain when the
 * driver has already done it. */
void video_shader_copy_for_menu(struct video_shader *dst,
      const struct video_shader *src);

/* @src as a chain of its own would hold it: without the source text its
 * driver may keep in it. */
void video_shader_copy(struct video_shader *dst,
      const struct video_shader *src);

/* The preset at @path into @shader for one more chain of it: a copy of
 * @beside's, with what its parameters are set to, when that is the same
 * preset, and the files parsed when it is not or is NULL. @files, unless
 * NULL, is what to compile it from, with what the parse has read of it
 * (video_shader_files_text()): *@files, made when that is NULL. It is
 * the caller's to free, also after a failure. */
bool video_shader_load_preset_beside(const char *path,
      struct video_shader *shader, const struct video_shader *beside,
      void **files);

bool video_shader_load_preset_into_shader(const char *path, struct video_shader *shader);

/* The source files a preset was parsed from, for what compiles it to
 * read them no more. NULL is none, and what a build without slang has.
 * text() lends the file at @path, NUL-terminated, or is NULL if it is
 * not one of them; ref() and free() are a reference each. */
const char *video_shader_files_text(void *files, const char *path,
      size_t *len);
void *video_shader_files_ref(void *files);
void video_shader_files_free(void *files);

/* The same parse in parts, for its files to be read off the main thread.
 * new and adopt are the main thread's; run goes between them on any, and
 * touches nothing but @read and the files. new is NULL where @path is not
 * a preset. adopt frees @read, and is NULL if the parse failed; what is
 * known of the last pass is the caller's to free, NULL if not a slang,
 * as is the reference to the files. */
struct glslang_last_pass;
typedef struct video_shader_read video_shader_read_t;
video_shader_read_t *video_shader_read_new(const char *path);
void video_shader_read_run(video_shader_read_t *read);
struct video_shader *video_shader_read_adopt(video_shader_read_t *read,
      bool watch,
      struct glslang_last_pass **last_pass, void **files);
void video_shader_read_free(video_shader_read_t *read);

/* For a driver's shader_load_begin: the preset of @d, which is the
 * driver's to keep and free. It was parsed ahead, or is here, and @d has
 * the files (include_cache). NULL if it could not be. */
struct shader_load_deferred;
struct video_shader *video_shader_deferred_preset(
      struct shader_load_deferred *d);
/* Queue a temporary shader chain on an idle, unwrapped driver. */
bool video_shader_preview_start(const char *path);
/* Sets @d, which is idle, out for the filter chains that views lack */
void video_shader_load_views(struct shader_load_deferred *d);
/* What d->next asks for, once the load before it has ended */
void video_shader_load_follow(struct shader_load_deferred *d);
/* Drops what was parsed for a load that has not begun */
void video_shader_deferred_parsed_free(struct shader_load_deferred *d);
/* The load whose preset was read (d->parsed), begun by the driver or,
 * where it takes none in steps, set at once. Under threaded video the
 * begin is posted, and a later call takes the answer. */
void video_shader_deferred_begin(struct shader_load_deferred *d);

/* As video_shader_load_preset_into_shader, registering no file watch;
 * parameters resolved. */
bool video_shader_load_preset_unwatched(const char *path,
      struct video_shader *shader);

/**
 * video_shader_write_preset:
 * @path              : File to write to
 * @shader            : Shader to write
 * @reference         : Whether a simple preset should be written with the #reference to another preset in it
 *
 * Writes a preset to disk. Can be written as a simple preset (With the #reference directive in it) or a full preset.
 **/
bool video_shader_write_preset(const char *path,
      const struct video_shader *shader,
      bool reference);

enum rarch_shader_type video_shader_get_type_from_ext(const char *ext, bool *is_preset);

enum display_flags video_shader_type_to_flag(enum rarch_shader_type type);

bool video_shader_check_for_changes(void);

const char *video_shader_type_to_str(enum rarch_shader_type type);

void video_shader_dir_free_shader(
      struct rarch_dir_shader_list *dir_list,
      bool shader_remember_last_dir);

/**
 * video_shader_dir_check_shader:
 * @pressed_next         : Was next shader key pressed?
 * @pressed_prev         : Was previous shader key pressed?
 *
 * Checks if any one of the shader keys has been pressed for this frame:
 * a) Next shader index.
 * b) Previous shader index.
 *
 * Will also immediately apply the shader.
 **/
void video_shader_dir_check_shader(
      void *menu_driver_data_,
      settings_t *settings,
      struct rarch_dir_shader_list *dir_list,
      bool pressed_next,
      bool pressed_prev);

bool video_shader_combine_preset_and_apply(
      enum rarch_shader_type type,
      struct video_shader *menu_shader,
      const char *preset_path,
      const char *temp_dir,
      bool prepend,
      bool message);

/**
 * video_shader_get_display_name:
 * @preset_path          : Path to a shader preset
 * @shader_dir           : Video shaders directory
 *
 * Returns: path of @preset_path relative to @shader_dir if it lies
 * inside it, otherwise its file name, or NULL if @preset_path is empty.
 **/
const char *video_shader_get_display_name(const char *preset_path,
      const char *shader_dir);

bool video_shader_apply_shader(
      settings_t *settings,
      enum rarch_shader_type type,
      const char *preset_path, bool message);

const char *video_shader_get_preset_extension(enum rarch_shader_type type);

void video_shader_toggle(settings_t *settings, bool write);

/**
 * video_shader_source_read:
 * @ident  : what names the source - a path, as presets carry them
 * @buf    : receives the bytes, NUL terminated, for the caller to free
 * @len    : receives their length, not counting the terminator
 *
 * Hands a shader driver the bytes it is to compile. The drivers under
 * gfx/drivers_shader ask for a source by name and are given it; where
 * those bytes live, and how the name resolves, is decided here and not
 * by them. The caller owns what comes back, as it did when it read the
 * file itself.
 *
 * Returns: true if the source was found and read.
 **/
bool video_shader_source_read(const char *ident, char **buf, int64_t *len);

/**
 * video_shader_source_resolve:
 * @parent : what named the source doing the referring, or NULL
 * @name   : the reference, as it was written in the source
 * @s      : receives what to ask for with video_shader_source_read()
 * @len    : size of @s
 *
 * Turns a reference inside one source into a name for another. A
 * shader driver hands back what it read out of an #include line and
 * gets a name it can ask for; how that resolves - relative to the
 * referring file, or otherwise - is decided here.
 *
 * Returns: true when the reference resolved.
 **/
bool video_shader_source_resolve(const char *parent, const char *name,
      char *s, size_t len);

/**
 * video_shader_source_ident_name:
 * @ident : a name video_shader_source_read() would take
 *
 * The short name of a source, for the #line directives a preprocessor
 * writes into what it hands the compiler. Points into @ident.
 **/
const char *video_shader_source_ident_name(const char *ident);

/**
 * video_shader_source_ident_is_slang:
 * @ident : a name video_shader_source_read() would take
 *
 * Whether a source is a slang one, which a preprocessor checks the
 * #version line of.
 **/
bool video_shader_source_ident_is_slang(const char *ident);

/* What a shader driver keeps between runs, by key: the SPIR-V the
 * slang compiler produced, or a console's precompiled shader binary.
 * Where it lives is decided here, not by the driver. */
enum video_shader_cache_kind
{
   VIDEO_SHADER_CACHE_SPIRV = 0,
   VIDEO_SHADER_CACHE_ORBIS_BINARY,
   /* The Vulkan driver's VkPipelineCache blob, one entry per GPU */
   VIDEO_SHADER_CACHE_VULKAN_PIPELINE,
   /* One stage's bytecode, as D3DCompile made it */
   VIDEO_SHADER_CACHE_DXBC
};

/* A cache entry's bytes, read-only, until video_shader_cache_unmap() */
typedef struct video_shader_cache_view
{
   const uint8_t *data;
   int64_t        len;
   void          *mapped;   /* the file, while its pages are mapped */
   void          *heap;     /* the copy, where they are read instead */
} video_shader_cache_view_t;

/**
 * video_shader_cache_map:
 * @kind : which cache
 * @key  : the entry, letters and digits only
 * @view : receives the bytes
 *
 * Hands a shader driver an entry it stored before, mapped where the
 * platform maps files and read in one go where it does not.
 *
 * Returns: true when there is such an entry; then release @view with
 * video_shader_cache_unmap().
 **/
bool video_shader_cache_map(enum video_shader_cache_kind kind,
      const char *key, video_shader_cache_view_t *view);

void video_shader_cache_unmap(video_shader_cache_view_t *view);

/**
 * video_shader_cache_write:
 * @kind : which cache
 * @key  : the entry, letters and digits only
 * @data : the bytes, @len of them
 *
 * Stores an entry whole, replacing the one there: it is written beside
 * it and renamed into place, so a reader never sees part of one.
 *
 * Returns: true when it was stored.
 **/
bool video_shader_cache_write(enum video_shader_cache_kind kind,
      const char *key, const void *data, size_t len);

/* The same two with @root for the cache directory, as
 * video_shader_cache_root() copied it from the settings (the caller's to
 * free, NULL for none): for a task that may outlast those. */
char *video_shader_cache_root(void);
bool video_shader_cache_map_in(enum video_shader_cache_kind kind,
      const char *root, const char *key, video_shader_cache_view_t *view);
bool video_shader_cache_write_in(enum video_shader_cache_kind kind,
      const char *root, const char *key, const void *data, size_t len);

RETRO_END_DECLS

#endif
